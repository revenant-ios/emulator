// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Identify an application package and tell whether its executable is encrypted.

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace emulator::client {

bool macho_is_encrypted(const std::vector<std::uint8_t>& bytes);
std::optional<bool> macho_encryption(const std::vector<std::uint8_t>& bytes);
std::optional<bool> executable_is_encrypted(const std::filesystem::path& executable);

enum class PackageKind { Application, Ipa, Deb, Unknown };

struct PackageInfo {
    PackageKind kind { PackageKind::Unknown };
    std::string bundle_identifier;
    std::string display_name;
    std::string version;
    std::optional<bool> encrypted;
};

[[nodiscard]] PackageInfo inspect_package(const std::filesystem::path& package);

}
