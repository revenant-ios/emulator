// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Model the JSON values of the session protocol and read and write them.

#include "session_protocol/json.hpp"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace emulator::protocol {
namespace {

    constexpr int maximum_depth = 64;

    class Parser {
    public:
        explicit Parser(std::string_view text) : text_ { text } { }

        std::optional<JsonValue> document()
        {
            auto value = parse_value(0);
            if (!value)
                return std::nullopt;
            skip_space();
            if (position_ != text_.size())
                return std::nullopt;
            return value;
        }

    private:
        void skip_space()
        {
            while (position_ < text_.size() &&
                   (text_[position_] == ' ' || text_[position_] == '\t' ||
                       text_[position_] == '\r' || text_[position_] == '\n'))
                ++position_;
        }

        bool consume(std::string_view literal)
        {
            if (text_.substr(position_, literal.size()) != literal)
                return false;
            position_ += literal.size();
            return true;
        }

        std::optional<JsonValue> parse_value(int depth)
        {
            if (depth > maximum_depth)
                return std::nullopt;
            skip_space();
            if (position_ >= text_.size())
                return std::nullopt;
            const auto next = text_[position_];
            if (next == '{')
                return parse_object(depth);
            if (next == '[')
                return parse_array(depth);
            if (next == '"') {
                auto value = parse_string();
                if (!value)
                    return std::nullopt;
                return JsonValue { std::move(*value) };
            }
            if (consume("true"))
                return JsonValue { true };
            if (consume("false"))
                return JsonValue { false };
            if (consume("null"))
                return JsonValue { };
            return parse_number();
        }

        std::optional<JsonValue> parse_object(int depth)
        {
            ++position_;
            JsonValue::Object object;
            skip_space();
            if (consume("}"))
                return JsonValue { std::move(object) };
            while (true) {
                skip_space();
                if (position_ >= text_.size() || text_[position_] != '"')
                    return std::nullopt;
                auto key = parse_string();
                if (!key)
                    return std::nullopt;
                skip_space();
                if (!consume(":"))
                    return std::nullopt;
                auto value = parse_value(depth + 1);
                if (!value)
                    return std::nullopt;
                object.insert_or_assign(std::move(*key), std::move(*value));
                skip_space();
                if (consume("}"))
                    return JsonValue { std::move(object) };
                if (!consume(","))
                    return std::nullopt;
            }
        }

        std::optional<JsonValue> parse_array(int depth)
        {
            ++position_;
            JsonValue::Array array;
            skip_space();
            if (consume("]"))
                return JsonValue { std::move(array) };
            while (true) {
                auto value = parse_value(depth + 1);
                if (!value)
                    return std::nullopt;
                array.push_back(std::move(*value));
                skip_space();
                if (consume("]"))
                    return JsonValue { std::move(array) };
                if (!consume(","))
                    return std::nullopt;
            }
        }

        static void append_utf8(std::string& out, std::uint32_t code_point)
        {
            if (code_point < 0x80U) {
                out.push_back(static_cast<char>(code_point));
            } else if (code_point < 0x800U) {
                out.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
                out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
            } else if (code_point < 0x10000U) {
                out.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
                out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
            } else {
                out.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
                out.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
            }
        }

        std::optional<std::uint32_t> parse_hex4()
        {
            if (position_ + 4 > text_.size())
                return std::nullopt;
            std::uint32_t value = 0;
            const auto digits = text_.substr(position_, 4);
            const auto result = std::from_chars(
                digits.data(), digits.data() + digits.size(), value, 16);
            if (result.ec != std::errc { } || result.ptr != digits.data() + 4)
                return std::nullopt;
            position_ += 4;
            return value;
        }

        std::optional<std::string> parse_string()
        {
            ++position_;
            std::string out;
            while (position_ < text_.size()) {
                const auto next = text_[position_++];
                if (next == '"')
                    return out;
                if (static_cast<unsigned char>(next) < 0x20U)
                    return std::nullopt;
                if (next != '\\') {
                    out.push_back(next);
                    continue;
                }
                if (position_ >= text_.size())
                    return std::nullopt;
                const auto escape = text_[position_++];
                switch (escape) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    auto code = parse_hex4();
                    if (!code)
                        return std::nullopt;
                    if (*code >= 0xD800U && *code < 0xDC00U) {
                        if (!consume("\\u"))
                            return std::nullopt;
                        const auto low = parse_hex4();
                        if (!low || *low < 0xDC00U || *low > 0xDFFFU)
                            return std::nullopt;
                        *code = 0x10000U + ((*code - 0xD800U) << 10U) +
                                (*low - 0xDC00U);
                    }
                    append_utf8(out, *code);
                    break;
                }
                default:
                    return std::nullopt;
                }
            }
            return std::nullopt;
        }

        std::optional<JsonValue> parse_number()
        {
            const auto start = position_;
            if (position_ < text_.size() && text_[position_] == '-')
                ++position_;
            const auto digits_begin = position_;
            while (position_ < text_.size() &&
                   ((text_[position_] >= '0' && text_[position_] <= '9') ||
                       text_[position_] == '.' || text_[position_] == 'e' ||
                       text_[position_] == 'E' || text_[position_] == '+' ||
                       text_[position_] == '-'))
                ++position_;
            if (position_ == digits_begin)
                return std::nullopt;
            const auto token = std::string { text_.substr(start, position_ - start) };
            errno = 0;
            char* end = nullptr;
            const auto value = std::strtod(token.c_str(), &end);
            if (end != token.c_str() + token.size() || errno == ERANGE ||
                !std::isfinite(value))
                return std::nullopt;
            return JsonValue { value };
        }

        std::string_view text_;
        std::size_t position_ { 0 };
    };

    void dump_string(std::string& out, std::string_view value)
    {
        out.push_back('"');
        for (const auto character : value) {
            const auto byte = static_cast<unsigned char>(character);
            switch (character) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (byte < 0x20U) {
                    constexpr char digits[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(digits[byte >> 4U]);
                    out.push_back(digits[byte & 0xFU]);
                } else {
                    out.push_back(character);
                }
            }
        }
        out.push_back('"');
    }

}

std::optional<bool> JsonValue::as_bool() const
{
    if (const auto* value = std::get_if<bool>(&value_))
        return *value;
    return std::nullopt;
}

std::optional<double> JsonValue::as_number() const
{
    if (const auto* value = std::get_if<double>(&value_))
        return *value;
    return std::nullopt;
}

std::optional<std::int64_t> JsonValue::as_integer() const
{
    const auto number = as_number();
    if (!number || std::trunc(*number) != *number ||
        std::fabs(*number) > 9007199254740992.0)
        return std::nullopt;
    return static_cast<std::int64_t>(*number);
}

const std::string* JsonValue::as_string() const
{
    return std::get_if<std::string>(&value_);
}

const JsonValue::Array* JsonValue::as_array() const
{
    return std::get_if<Array>(&value_);
}

const JsonValue::Object* JsonValue::as_object() const
{
    return std::get_if<Object>(&value_);
}

const JsonValue* JsonValue::find(std::string_view key) const
{
    const auto* object = as_object();
    if (!object)
        return nullptr;
    const auto found = object->find(key);
    return found == object->end() ? nullptr : &found->second;
}

JsonValue& JsonValue::operator[](std::string_view key)
{
    if (is_null())
        value_ = Object { };
    auto* object = std::get_if<Object>(&value_);
    if (!object)
        throw std::logic_error { "JSON value is not an object" };
    return object->try_emplace(std::string { key }).first->second;
}

void JsonValue::push_back(JsonValue value)
{
    if (is_null())
        value_ = Array { };
    auto* array = std::get_if<Array>(&value_);
    if (!array)
        throw std::logic_error { "JSON value is not an array" };
    array->push_back(std::move(value));
}

std::string JsonValue::dump() const
{
    std::string out;
    dump_to(out);
    return out;
}

void JsonValue::dump_to(std::string& out) const
{
    if (is_null()) {
        out += "null";
    } else if (const auto* boolean = std::get_if<bool>(&value_)) {
        out += *boolean ? "true" : "false";
    } else if (const auto* number = std::get_if<double>(&value_)) {
        if (std::trunc(*number) == *number &&
            std::fabs(*number) < 9007199254740992.0) {
            out += std::to_string(static_cast<std::int64_t>(*number));
        } else {
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), *number);
            out.append(buffer, result.ptr);
        }
    } else if (const auto* text = std::get_if<std::string>(&value_)) {
        dump_string(out, *text);
    } else if (const auto* array = std::get_if<Array>(&value_)) {
        out.push_back('[');
        bool first = true;
        for (const auto& item : *array) {
            if (!first)
                out.push_back(',');
            first = false;
            item.dump_to(out);
        }
        out.push_back(']');
    } else if (const auto* object = std::get_if<Object>(&value_)) {
        out.push_back('{');
        bool first = true;
        for (const auto& [key, item] : *object) {
            if (!first)
                out.push_back(',');
            first = false;
            dump_string(out, key);
            out.push_back(':');
            item.dump_to(out);
        }
        out.push_back('}');
    }
}

std::optional<JsonValue> JsonValue::parse(std::string_view text)
{
    return Parser { text }.document();
}

}
