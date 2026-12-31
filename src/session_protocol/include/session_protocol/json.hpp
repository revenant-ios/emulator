// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Model the JSON values of the session protocol and read and write them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace emulator::protocol {

class JsonValue {
public:
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;

    JsonValue() = default;
    JsonValue(std::nullptr_t) { }
    JsonValue(bool value) : value_ { value } { }
    JsonValue(int value) : value_ { static_cast<double>(value) } { }
    JsonValue(std::int64_t value) : value_ { static_cast<double>(value) } { }
    JsonValue(std::uint64_t value) : value_ { static_cast<double>(value) } { }
    JsonValue(double value) : value_ { value } { }
    JsonValue(std::string value) : value_ { std::move(value) } { }
    JsonValue(const char* value) : value_ { std::string { value } } { }
    JsonValue(Array value) : value_ { std::move(value) } { }
    JsonValue(Object value) : value_ { std::move(value) } { }

    [[nodiscard]] static JsonValue object() { return JsonValue { Object { } }; }
    [[nodiscard]] static JsonValue array() { return JsonValue { Array { } }; }

    [[nodiscard]] bool is_null() const { return std::holds_alternative<std::nullptr_t>(value_); }
    [[nodiscard]] bool is_bool() const { return std::holds_alternative<bool>(value_); }
    [[nodiscard]] bool is_number() const { return std::holds_alternative<double>(value_); }
    [[nodiscard]] bool is_string() const { return std::holds_alternative<std::string>(value_); }
    [[nodiscard]] bool is_array() const { return std::holds_alternative<Array>(value_); }
    [[nodiscard]] bool is_object() const { return std::holds_alternative<Object>(value_); }

    [[nodiscard]] std::optional<bool> as_bool() const;
    [[nodiscard]] std::optional<double> as_number() const;
    [[nodiscard]] std::optional<std::int64_t> as_integer() const;
    [[nodiscard]] const std::string* as_string() const;
    [[nodiscard]] const Array* as_array() const;
    [[nodiscard]] const Object* as_object() const;

    [[nodiscard]] const JsonValue* find(std::string_view key) const;
    [[nodiscard]] JsonValue& operator[](std::string_view key);
    void push_back(JsonValue value);

    [[nodiscard]] std::string dump() const;
    void dump_to(std::string& out) const;

    [[nodiscard]] static std::optional<JsonValue> parse(std::string_view text);

private:
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> value_ { nullptr };
};

}
