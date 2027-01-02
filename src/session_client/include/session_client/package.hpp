// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Identify an application package, tell whether its executable is encrypted, and read the Mach-O slices it carries.

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace emulator::client {

struct MachOSlice {
    std::uint32_t cpu_type { 0 };
    std::uint32_t cpu_subtype { 0 };
    bool encrypted { false };
    bool signed_code { false };
};

bool macho_is_encrypted(const std::vector<std::uint8_t>& bytes);
std::optional<bool> macho_encryption(const std::vector<std::uint8_t>& bytes);
std::optional<std::vector<MachOSlice>> macho_slices(const std::vector<std::uint8_t>& bytes);
std::optional<bool> executable_is_encrypted(const std::filesystem::path& executable);
std::optional<std::vector<MachOSlice>> executable_slices(const std::filesystem::path& executable);

enum class PackageKind { Application, Ipa, Deb, Unknown };

struct PackageInfo {
    PackageKind kind { PackageKind::Unknown };
    std::string bundle_identifier;
    std::string display_name;
    std::string version;
    std::optional<bool> encrypted;
};

struct ApplicationInfo {
    std::string bundle_identifier;
    std::string display_name;
    std::string version;
    std::string minimum_os;
    std::string executable_name;
    std::filesystem::path executable;
    std::optional<std::vector<MachOSlice>> slices;
};

[[nodiscard]] std::string plist_value(const std::filesystem::path& plist, std::string_view key);
[[nodiscard]] ApplicationInfo application_info(const std::filesystem::path& bundle);
[[nodiscard]] PackageInfo inspect_package(const std::filesystem::path& package);
struct ArchiveMember {
    std::string name;
    std::string bytes;
};

[[nodiscard]] std::vector<ArchiveMember> ar_members(const std::filesystem::path& archive);
[[nodiscard]] bool plain_file_name(std::string_view name);
[[nodiscard]] std::string encrypted_app_refusal(std::string_view name);
void refuse_unsafe_tree(const std::filesystem::path& folder);
void check_deb_data_archive(const std::filesystem::path& archive, const std::filesystem::path& scratch);
std::optional<std::filesystem::path> resolve_guest_path(const std::filesystem::path& root, const std::string& folder,
    const std::string& guest);

}
