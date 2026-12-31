// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/package.hpp"

#include <cstdio>
#include <cstdint>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "macho_encryption_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void put32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (8U * index));
}

void put32_be(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (8U * (3U - index)));
}

std::vector<std::uint8_t> thin(bool is_64, std::uint32_t cryptid, bool with_encryption_command)
{
    const std::size_t header = is_64 ? 32U : 28U;
    const std::size_t command_bytes = with_encryption_command ? 24U : 8U;
    std::vector<std::uint8_t> bytes(header + command_bytes, 0);
    put32(bytes, 0, is_64 ? 0xfeedfacfU : 0xfeedfaceU);
    put32(bytes, 16, 1);
    put32(bytes, 20, static_cast<std::uint32_t>(command_bytes));
    if (with_encryption_command) {
        put32(bytes, header, is_64 ? 0x2cU : 0x21U);
        put32(bytes, header + 4, 24);
        put32(bytes, header + 16, cryptid);
    } else {
        put32(bytes, header, 0x19U);
        put32(bytes, header + 4, 8);
    }
    return bytes;
}

}

int main()
{
    using emulator::client::macho_encryption;
    using emulator::client::macho_is_encrypted;

    CHECK(macho_is_encrypted(thin(true, 1, true)));
    CHECK(!macho_is_encrypted(thin(true, 0, true)));
    CHECK(macho_is_encrypted(thin(false, 1, true)));
    CHECK(!macho_is_encrypted(thin(false, 0, true)));
    CHECK(!macho_is_encrypted(thin(true, 0, false)));
    CHECK(macho_encryption(thin(true, 1, true)) == std::optional<bool> { true });
    CHECK(!macho_encryption(std::vector<std::uint8_t>(16, 0x41)).has_value());

    std::vector<std::uint8_t> fat(8 + 2 * 20, 0);
    put32_be(fat, 0, 0xcafebabeU);
    put32_be(fat, 4, 2);
    const auto first = thin(true, 0, true);
    const auto second = thin(true, 1, true);
    const std::size_t first_offset = fat.size();
    fat.insert(fat.end(), first.begin(), first.end());
    const std::size_t second_offset = fat.size();
    fat.insert(fat.end(), second.begin(), second.end());
    put32_be(fat, 8 + 8, static_cast<std::uint32_t>(first_offset));
    put32_be(fat, 8 + 20 + 8, static_cast<std::uint32_t>(second_offset));
    CHECK(macho_is_encrypted(fat));

    if (failures != 0) {
        std::fprintf(stderr, "macho_encryption_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("macho_encryption_test: passed\n");
    return 0;
}
