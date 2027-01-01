// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <mach-o/loader.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

int failures = 0;

void expect(bool condition, const std::string& what)
{
    if (condition)
        return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

std::vector<std::uint8_t> read_file(const fs::path& path)
{
    std::ifstream input { path, std::ios::binary };
    return { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
}

std::optional<std::array<std::uint8_t, 16>> macho_uuid(const fs::path& path)
{
    const auto data = read_file(path);
    mach_header_64 header { };
    if (data.size() < sizeof(header))
        return std::nullopt;
    std::memcpy(&header, data.data(), sizeof(header));
    if (header.magic != MH_MAGIC_64)
        return std::nullopt;
    std::size_t offset = sizeof(mach_header_64);
    for (std::uint32_t index = 0; index < header.ncmds; ++index) {
        load_command command { };
        if (offset + sizeof(command) > data.size())
            return std::nullopt;
        std::memcpy(&command, data.data() + offset, sizeof(command));
        if (command.cmd == LC_UUID) {
            uuid_command uuid { };
            std::memcpy(&uuid, data.data() + offset, sizeof(uuid));
            std::array<std::uint8_t, 16> bytes { };
            std::memcpy(bytes.data(), uuid.uuid, bytes.size());
            return bytes;
        }
        offset += command.cmdsize;
    }
    return std::nullopt;
}

void expect_same_file(const fs::path& bundled, const fs::path& source)
{
    expect(fs::is_regular_file(bundled), bundled.string() + " is in the application");
    expect(fs::is_regular_file(source), source.string() + " is the package's file");
    if (fs::is_regular_file(bundled) && fs::is_regular_file(source)) {
        expect(read_file(bundled) == read_file(source),
            bundled.filename().string() + " is the package's program, byte for byte");
    }
}

void expect_same_build(const fs::path& bundled, const fs::path& built)
{
    expect(fs::is_regular_file(bundled), bundled.string() + " is in the application");
    expect(fs::is_regular_file(built), built.string() + " was built by this build");
    const auto bundled_uuid = macho_uuid(bundled);
    const auto built_uuid = macho_uuid(built);
    expect(bundled_uuid.has_value() && built_uuid.has_value() && *bundled_uuid == *built_uuid,
        bundled.filename().string() + " carries the UUID of the program this build made");
}

}

int main()
{
    const fs::path helpers { REVENANT_BUNDLE_HELPERS };
    const fs::path libexec { REVENANT_GUEST_LIBEXEC };
    expect_same_file(helpers / "revenant-installer", libexec / "revenant-installer");
    expect_same_file(helpers / "revenant-sblaunch", libexec / "revenant-sblaunch");
    expect_same_file(helpers / "revenant-runner", libexec / "revenant-runner");
    expect_same_file(helpers / "revenant-shot", libexec / "revenant-shot");
    expect_same_build(helpers / "ilemu", fs::path { REVENANT_BUILT_EMULATOR });
    expect_same_build(helpers / "revenant-session", fs::path { REVENANT_BUILT_SESSION });
    expect_same_build(helpers / "revenant-emulator", fs::path { REVENANT_BUILT_CLI });
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "bundle: every helper the launcher asks for is present and is the one just built\n";
    return 0;
}
