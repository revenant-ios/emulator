// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "setup_version_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void put32le(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8U));
}

void put32be(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<std::uint8_t>(value >> ((3 - index) * 8U));
}

}

int main(int argc, char** argv)
{
    using emulator::client::setup_version_in;
    if (argc == 2) {
        CHECK(emulator::client::setup_version_of(argv[1]) == std::optional<int> { 3 });
    } else if (argc != 1) {
        std::fprintf(stderr, "usage: setup_version_test [FIRMWARE_ROOTFS]\n");
        return 2;
    }

    CHECK(!setup_version_in({}));
    CHECK(!setup_version_in(std::vector<std::uint8_t>(3, 0xff)));

    std::vector<std::uint8_t> garbage(4096);
    std::uint32_t state = 0x12345678U;
    for (auto& byte : garbage) {
        state = state * 1664525U + 1013904223U;
        byte = static_cast<std::uint8_t>(state >> 24U);
    }
    CHECK(!setup_version_in(garbage));

    std::vector<std::uint8_t> marked(512, 0);
    const std::string needle { "\0SetupVersion\0", 14 };
    std::memcpy(marked.data() + 100, needle.data(), needle.size());
    CHECK(!setup_version_in(marked));

    std::vector<std::uint8_t> header(64, 0);
    put32le(header, 0, 0xfeedfaceU);
    put32le(header, 4, 12U);
    put32le(header, 8, 9U);
    put32le(header, 16, 2U);
    put32le(header, 20, 0x7fffffffU);
    CHECK(!setup_version_in(header));

    std::vector<std::uint8_t> fat(64, 0);
    put32be(fat, 0, 0xcafebabeU);
    put32be(fat, 4, 0x7fffffffU);
    CHECK(!setup_version_in(fat));

    std::vector<std::uint8_t> full(1024, 0);
    put32le(full, 0, 0xfeedfaceU);
    put32le(full, 4, 12U);
    put32le(full, 8, 9U);
    put32le(full, 16, 2U);
    put32le(full, 20, 512U);
    std::memcpy(full.data() + 600, needle.data(), needle.size());
    for (std::size_t length = 0; length <= full.size(); ++length) {
        const std::vector<std::uint8_t> prefix(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(length));
        CHECK(!setup_version_in(prefix));
    }

    if (failures == 0)
        std::printf("SETUP_VERSION_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
