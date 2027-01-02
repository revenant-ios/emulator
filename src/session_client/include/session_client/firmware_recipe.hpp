// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <string>
#include <vector>

namespace emulator::client {

struct FirmwareRecipe {
    std::string device;
    std::string release;
    std::string url;
    std::string sha256;
    std::string rootfs;
    std::string rootfs_key;
    std::string kernelcache;
    std::string kernelcache_key;
    std::string kernelcache_iv;
};

[[nodiscard]] const std::vector<FirmwareRecipe>& firmware_recipes();

}
