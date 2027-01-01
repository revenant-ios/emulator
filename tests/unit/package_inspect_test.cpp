// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/package.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "package_inspect_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void put32le(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8U));
}

bool run(const std::string& command)
{
    return std::system(command.c_str()) == 0;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: package_inspect_test FOLDER\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    const auto app = root / "Payload" / "Demo.app";
    std::filesystem::create_directories(app);
    const auto plist = app / "Info.plist";
    CHECK(run("/usr/bin/plutil -create xml1 '" + plist.string() + "'"));
    CHECK(run("/usr/bin/plutil -replace CFBundleIdentifier -string org.example.demo '" + plist.string() + "'"));
    CHECK(run("/usr/bin/plutil -replace CFBundleExecutable -string Demo '" + plist.string() + "'"));
    CHECK(run("/usr/bin/plutil -replace CFBundleDisplayName -string Demo '" + plist.string() + "'"));
    CHECK(run("/usr/bin/plutil -replace MinimumOSVersion -string 6.0 '" + plist.string() + "'"));

    std::vector<std::uint8_t> executable(0x2000, 0);
    put32le(executable, 0, 0xfeedfaceU);
    put32le(executable, 4, 12U);
    put32le(executable, 8, 9U);
    put32le(executable, 12, 2U);
    put32le(executable, 16, 1U);
    put32le(executable, 20, 20U);
    put32le(executable, 28, 0x21U);
    put32le(executable, 32, 20U);
    put32le(executable, 36, 0x1000U);
    put32le(executable, 40, 0x1000U);
    put32le(executable, 44, 1U);
    {
        std::ofstream output { app / "Demo", std::ios::binary };
        output.write(reinterpret_cast<const char*>(executable.data()), static_cast<std::streamsize>(executable.size()));
    }

    const auto ipa = root / "demo.ipa";
    CHECK(run("/usr/bin/ditto -c -k --keepParent '" + (root / "Payload").string() + "' '" + ipa.string() + "'"));
    const auto info = emulator::client::inspect_package(ipa);
    CHECK(info.kind == emulator::client::PackageKind::Ipa);
    CHECK(info.bundle_identifier == "org.example.demo");
    CHECK(info.display_name == "Demo");
    CHECK(info.encrypted.has_value() && *info.encrypted);

    if (failures == 0)
        std::printf("PACKAGE_INSPECT_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
