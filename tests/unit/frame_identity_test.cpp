// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "supervisor/frame_source.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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
    std::fprintf(stderr, "frame_identity_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void put32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8U));
}

std::vector<std::uint8_t> raw_frame(std::uint32_t sequence, std::uint8_t pixel)
{
    std::vector<std::uint8_t> bytes(32 + 2 * 2 * 4, pixel);
    std::memcpy(bytes.data(), "RFRM", 4);
    put32(bytes, 8, 2);
    put32(bytes, 12, 2);
    put32(bytes, 24, sequence);
    return bytes;
}

void write(const std::filesystem::path& file, const std::vector<std::uint8_t>& bytes)
{
    std::ofstream output { file, std::ios::binary | std::ios::trunc };
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::optional<std::uint64_t> identity_of(const std::filesystem::path& file, emulator::supervisor::FrameFormat format)
{
    return emulator::supervisor::FrameSource { file, format }.identity();
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: frame_identity_test FOLDER\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    using emulator::supervisor::FrameFormat;

    const auto first = root / "first.raw";
    const auto again = root / "again.raw";
    const auto other = root / "other.raw";
    write(first, raw_frame(2, 0x11));
    write(again, raw_frame(4, 0x11));
    write(other, raw_frame(2, 0x22));
    const auto before = identity_of(first, FrameFormat::SharedRaw);
    CHECK(before.has_value());
    CHECK(before == identity_of(again, FrameFormat::SharedRaw));
    CHECK(before != identity_of(other, FrameFormat::SharedRaw));

    const auto torn = root / "torn.raw";
    auto bad = raw_frame(2, 0x11);
    bad[0] = 'X';
    write(torn, bad);
    CHECK(!identity_of(torn, FrameFormat::SharedRaw).has_value());

    const auto missing = root / "missing.raw";
    CHECK(!identity_of(missing, FrameFormat::SharedRaw).has_value());

    const auto png_a = root / "a.png";
    const auto png_b = root / "b.png";
    write(png_a, std::vector<std::uint8_t>(64, 0x5a));
    write(png_b, std::vector<std::uint8_t>(64, 0x5b));
    CHECK(identity_of(png_a, FrameFormat::Png) != identity_of(png_b, FrameFormat::Png));
    CHECK(identity_of(png_a, FrameFormat::Png) == identity_of(png_a, FrameFormat::Png));

    if (failures == 0)
        std::printf("FRAME_IDENTITY_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
