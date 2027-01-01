// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "filesystem/hfs_volume_layout.hpp"
#include "filesystem/path_limits.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace emulator;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "line %d: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::uint32_t word(const std::vector<std::byte>& bytes, std::size_t index)
{
    std::uint32_t value = 0;
    std::memcpy(&value, bytes.data() + index * 4U, sizeof value);
    return value;
}

}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    const std::filesystem::path root { argv[1] };
    const auto data = root / "private/var";
    std::filesystem::create_directories(root / "private/etc");
    std::filesystem::create_directories(data / "folder");
    std::ofstream { root / "private/etc/fstab" }
        << "/dev/disk0s1s1 / hfs rw 0 1\n"
           "/dev/disk0s1s2 /private/var hfs rw,nosuid,nodev 0 2\n";
    const auto file = data / "folder/file";
    std::ofstream { file } << "12345";

    const hfs::VolumeLayout volumes { root, 16'000'000'000ULL };
    const auto& system = volumes.for_guest_path("/");
    const auto& user = volumes.for_guest_path("/private/var/folder");
    CHECK(system.device != user.device);
    CHECK(system.uuid != user.uuid);
    CHECK(volumes.for_device(system.device) == &system);
    CHECK(volumes.for_device(user.device) == &user);
    CHECK(volumes.for_device(4242) == nullptr);
    CHECK(&volumes.for_host_path(root) == &system);
    CHECK(&volumes.for_host_path(root / "private/etc/fstab") == &system);
    CHECK(&volumes.for_host_path(data) == &user);
    CHECK(&volumes.for_host_path(file) == &user);
    CHECK(&volumes.for_host_path(root / "private/various") == &system);

    const hfs::MetadataProvider provider { root };
    const auto metadata = provider.query(file, false);
    CHECK(metadata.has_value());
    const auto id = metadata->permanent_id;
    CHECK(provider.guest_path_of_id(id) == "/private/var/folder/file");
    std::filesystem::rename(data / "folder", data / "renamed");
    CHECK(provider.guest_path_of_id(id) == "/private/var/renamed/file");
    CHECK(!provider.guest_path_of_id(id + 1U));
    std::error_code error;
    CHECK(provider.remove_name(data / "renamed/file", error));
    CHECK(!provider.guest_path_of_id(id));

    const auto root_metadata = provider.query(root, false);
    using namespace hfs::attribute;
    const auto volume_answer = [&](std::uint32_t common, std::uint32_t mask) {
        const hfs::AttributeRequest request { common, mask, 0, 0, 0 };
        CHECK(hfs::MetadataProvider::valid_request(request));
        return hfs::MetadataProvider::pack_volume_attributes(
            *root_metadata, user, hfs::file_id_volume_support, request);
    };
    const auto uuid = volume_answer(0, volume_uuid);
    CHECK(uuid.size() == 20);
    CHECK(std::memcmp(uuid.data() + 4, user.uuid.data(), 16) == 0);
    const auto capabilities = volume_answer(0, volume_info | volume_capabilities);
    CHECK(capabilities.size() == 36);
    CHECK(word(capabilities, 1) == 0x00016f9fU);
    CHECK(word(capabilities, 2) == 0x000047dfU);
    CHECK(word(capabilities, 5) == 0x00017fffU);
    CHECK(word(capabilities, 6) == 0x000057ffU);
    CHECK(volume_answer(0, volume_attributes).size() == 44);
    const auto identity = volume_answer(common_fsid, volume_info);
    CHECK(word(identity, 1) == user.device);
    CHECK(word(identity, 2) == 17U);
    CHECK(!hfs::MetadataProvider::valid_request(
        { common_access_time, volume_info, 0, 0, 0 }));
    CHECK(hfs::path_limit(hfs::PathKind::Volume, 18) == 64U);
    CHECK(hfs::path_limit(hfs::PathKind::Volume, 26) == 18U);
    CHECK(!hfs::path_limit(hfs::PathKind::Volume, 27));
    CHECK(!hfs::path_limit(hfs::PathKind::Volume, 0));
    CHECK(!hfs::path_limit(hfs::PathKind::Volume, 0xffff'ffffU));
    CHECK(hfs::path_limit(hfs::PathKind::DeviceDirectory, 4) == 31U);
    CHECK(hfs::path_limit(hfs::PathKind::Device, 9) == 255U);
    CHECK(hfs::path_limit(hfs::PathKind::Stream, 6) == 512U);
    CHECK(!hfs::path_limit(hfs::PathKind::Stream, 7));
    return failures == 0 ? 0 : 1;
}
