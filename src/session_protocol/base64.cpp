// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Encode and decode the base64 text that carries binary data in protocol messages.

#include "session_protocol/base64.hpp"

#include <array>

namespace emulator::protocol {
namespace {

    constexpr std::string_view alphabet {
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/" };

    std::optional<std::uint8_t> decode_symbol(char symbol)
    {
        const auto position = alphabet.find(symbol);
        if (position == std::string_view::npos)
            return std::nullopt;
        return static_cast<std::uint8_t>(position);
    }

}

std::string base64_encode(const std::vector<std::uint8_t>& bytes)
{
    std::string out;
    out.reserve((bytes.size() + 2U) / 3U * 4U);
    std::size_t index = 0;
    for (; index + 3U <= bytes.size(); index += 3U) {
        const auto value = (static_cast<std::uint32_t>(bytes[index]) << 16U) |
                           (static_cast<std::uint32_t>(bytes[index + 1U]) << 8U) |
                           static_cast<std::uint32_t>(bytes[index + 2U]);
        out.push_back(alphabet[(value >> 18U) & 0x3FU]);
        out.push_back(alphabet[(value >> 12U) & 0x3FU]);
        out.push_back(alphabet[(value >> 6U) & 0x3FU]);
        out.push_back(alphabet[value & 0x3FU]);
    }
    const auto remaining = bytes.size() - index;
    if (remaining == 1U) {
        const auto value = static_cast<std::uint32_t>(bytes[index]) << 16U;
        out.push_back(alphabet[(value >> 18U) & 0x3FU]);
        out.push_back(alphabet[(value >> 12U) & 0x3FU]);
        out += "==";
    } else if (remaining == 2U) {
        const auto value = (static_cast<std::uint32_t>(bytes[index]) << 16U) |
                           (static_cast<std::uint32_t>(bytes[index + 1U]) << 8U);
        out.push_back(alphabet[(value >> 18U) & 0x3FU]);
        out.push_back(alphabet[(value >> 12U) & 0x3FU]);
        out.push_back(alphabet[(value >> 6U) & 0x3FU]);
        out.push_back('=');
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> base64_decode(std::string_view text)
{
    if (text.size() % 4U != 0)
        return std::nullopt;
    std::vector<std::uint8_t> out;
    out.reserve(text.size() / 4U * 3U);
    for (std::size_t index = 0; index < text.size(); index += 4U) {
        const bool last = index + 4U == text.size();
        const auto padding = static_cast<std::size_t>(
            (text[index + 2U] == '=') + (text[index + 3U] == '='));
        if (padding > 0 && !last)
            return std::nullopt;
        std::uint32_t value = 0;
        for (std::size_t offset = 0; offset < 4U; ++offset) {
            const auto symbol = text[index + offset];
            if (offset >= 4U - padding) {
                if (symbol != '=')
                    return std::nullopt;
                value <<= 6U;
                continue;
            }
            const auto decoded = decode_symbol(symbol);
            if (!decoded)
                return std::nullopt;
            value = (value << 6U) | *decoded;
        }
        out.push_back(static_cast<std::uint8_t>(value >> 16U));
        if (padding < 2U)
            out.push_back(static_cast<std::uint8_t>(value >> 8U));
        if (padding < 1U)
            out.push_back(static_cast<std::uint8_t>(value));
    }
    return out;
}

}
