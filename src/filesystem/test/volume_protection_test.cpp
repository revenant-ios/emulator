// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "filesystem/hfs_volume_layout.hpp"

#include <cstdio>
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

constexpr std::uint32_t mount_content_protection = 0x80U;

}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    const std::filesystem::path root { argv[1] };
    std::filesystem::create_directories(root / "etc");
    {
        std::ofstream fstab { root / "etc" / "fstab" };
        fstab << "/dev/disk0s1s1 / hfs ro,nosuid\n"
              << "/dev/disk0s1s2 /private/var hfs rw,nosuid,nodev\n";
    }
    const hfs::VolumeLayout volumes { root, 16ULL << 30 };

    const auto& system = volumes.for_guest_path("/usr/lib");
    const auto& data = volumes.for_guest_path("/private/var/mobile/Library");
    CHECK(system.mount_point == "/");
    CHECK(data.mount_point == "/private/var");
    CHECK((data.mount_flags & mount_content_protection) != 0U);
    CHECK((system.mount_flags & mount_content_protection) == 0U);

    return failures == 0 ? 0 : 1;
}
