// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_protocol/session_registry.hpp"

#include <sys/stat.h>

#include <cstdint>
#include <cstdio>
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
    std::fprintf(stderr, "rootfs_install_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void put32le(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0; index < 4; ++index)
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8U));
}

void write_macho(const std::filesystem::path& file)
{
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
    put32le(executable, 44, 0U);
    std::ofstream output { file, std::ios::binary };
    output.write(reinterpret_cast<const char*>(executable.data()), static_cast<std::streamsize>(executable.size()));
}

void write_plist(const std::filesystem::path& bundle)
{
    std::filesystem::create_directories(bundle);
    std::ofstream { bundle / "Info.plist" } <<
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>CFBundleIdentifier</key><string>org.example.demo</string>\n"
        "<key>CFBundleExecutable</key><string>Demo</string>\n"
        "<key>MinimumOSVersion</key><string>6.0</string>\n"
        "</dict></plist>\n";
}

mode_t mode_of(const std::filesystem::path& file)
{
    struct stat status { };
    return ::stat(file.c_str(), &status) == 0 ? status.st_mode & 07777 : 0;
}

bool install_refused(const emulator::protocol::SessionRecord& session, const std::filesystem::path& package)
{
    try {
        static_cast<void>(emulator::client::install_package(session, package, std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError&) {
        return true;
    }
    return false;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: rootfs_install_test FOLDER\n");
        return 2;
    }
    const auto base = std::filesystem::absolute(argv[1]);
    std::filesystem::remove_all(base);
    const auto outside = base / "outside";
    const auto outside_applications = base / "outside-applications";
    std::filesystem::create_directories(outside);
    std::filesystem::create_directories(outside_applications);
    write_macho(outside / "macho");
    std::filesystem::permissions(outside / "macho", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);

    const auto run = base / "run";
    const auto rootfs = run / "rootfs";
    std::filesystem::create_directories(rootfs / "private/var/revenant/install/requests");
    std::filesystem::create_symlink(outside_applications, rootfs / "Applications");

    const auto valid = base / "package" / "Demo.app";
    write_plist(valid);
    write_macho(valid / "Demo");

    emulator::protocol::SessionRecord session;
    session.id = "rootfs-install";
    session.release = "6.1.3";
    session.run_folder = run.string();

    CHECK(install_refused(session, valid));
    CHECK(!std::filesystem::exists(outside_applications / "Demo.app"));
    CHECK(std::filesystem::exists(rootfs / outside_applications.relative_path() / "Demo.app" / "Demo"));

    const auto linked = base / "linked" / "Link.app";
    write_plist(linked);
    std::filesystem::create_symlink(outside / "macho", linked / "Demo");
    CHECK(install_refused(session, linked));
    CHECK(mode_of(outside / "macho") == 0600);
    CHECK(!std::filesystem::exists(outside_applications / "Link.app"));
    CHECK(!std::filesystem::exists(rootfs / outside_applications.relative_path() / "Link.app"));

    if (failures == 0)
        std::printf("ROOTFS_INSTALL_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
