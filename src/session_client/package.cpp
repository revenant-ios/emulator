// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Identify an application package, tell whether its executable is encrypted, and read the Mach-O slices it carries.

#include "session_client/package.hpp"

#include "session_client/client.hpp"
#include "session_protocol/session_registry.hpp"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace emulator::client {
namespace {

    constexpr std::uint32_t macho_magic_32 = 0xfeedfaceU;
    constexpr std::uint32_t macho_magic_64 = 0xfeedfacfU;
    constexpr std::uint32_t fat_magic = 0xcafebabeU;
    constexpr std::uint32_t load_encryption_info = 0x21U;
    constexpr std::uint32_t load_encryption_info_64 = 0x2cU;
    constexpr std::uint32_t load_code_signature = 0x1dU;

    std::uint32_t little32(const std::vector<std::uint8_t>& bytes, std::size_t offset)
    {
        return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
               (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) | (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
    }

    std::uint32_t big32(const std::vector<std::uint8_t>& bytes, std::size_t offset)
    {
        return (static_cast<std::uint32_t>(bytes[offset]) << 24U) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 16U) |
               (static_cast<std::uint32_t>(bytes[offset + 2]) << 8U) | static_cast<std::uint32_t>(bytes[offset + 3]);
    }

    std::optional<MachOSlice> thin_slice(const std::vector<std::uint8_t>& bytes, std::size_t base)
    {
        if (base + 28 > bytes.size())
            return std::nullopt;
        const auto magic = little32(bytes, base);
        const bool is_64 = magic == macho_magic_64;
        if (magic != macho_magic_32 && !is_64)
            return std::nullopt;
        const auto header_bytes = is_64 ? 32U : 28U;
        MachOSlice slice;
        slice.cpu_type = little32(bytes, base + 4);
        slice.cpu_subtype = little32(bytes, base + 8);
        const auto commands = little32(bytes, base + 16);
        std::size_t offset = base + header_bytes;
        for (std::uint32_t index = 0; index < commands; ++index) {
            if (offset + 8 > bytes.size())
                return std::nullopt;
            const auto command = little32(bytes, offset);
            const auto size = little32(bytes, offset + 4);
            if (size < 8 || offset + size > bytes.size())
                return std::nullopt;
            if ((command == load_encryption_info || command == load_encryption_info_64) && size >= 20 &&
                little32(bytes, offset + 16) != 0) {
                slice.encrypted = true;
            }
            if (command == load_code_signature)
                slice.signed_code = true;
            offset += size;
        }
        return slice;
    }

    std::optional<std::vector<std::uint8_t>> read_file_bytes(const std::filesystem::path& path)
    {
        std::ifstream input { path, std::ios::binary };
        if (!input)
            return std::nullopt;
        return std::vector<std::uint8_t> { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    }

    std::string trimmed(std::string value)
    {
        return value.substr(0, value.find_last_not_of('\n') + 1U);
    }

}

std::optional<std::vector<MachOSlice>> macho_slices(const std::vector<std::uint8_t>& bytes)
{
    if (bytes.size() < 8)
        return std::nullopt;
    std::vector<MachOSlice> slices;
    if (big32(bytes, 0) == fat_magic) {
        const auto architectures = big32(bytes, 4);
        for (std::uint32_t index = 0; index < architectures; ++index) {
            const auto entry = 8 + static_cast<std::size_t>(index) * 20;
            if (entry + 20 > bytes.size())
                return std::nullopt;
            const auto slice = thin_slice(bytes, big32(bytes, entry + 8));
            if (!slice)
                return std::nullopt;
            slices.push_back(*slice);
        }
        return slices;
    }
    const auto slice = thin_slice(bytes, 0);
    if (!slice)
        return std::nullopt;
    slices.push_back(*slice);
    return slices;
}

bool macho_is_encrypted(const std::vector<std::uint8_t>& bytes)
{
    return macho_encryption(bytes).value_or(false);
}

std::optional<bool> macho_encryption(const std::vector<std::uint8_t>& bytes)
{
    const auto slices = macho_slices(bytes);
    if (!slices)
        return std::nullopt;
    bool any = false;
    for (const auto& slice : *slices)
        any = any || slice.encrypted;
    return any;
}

std::optional<bool> executable_is_encrypted(const std::filesystem::path& executable)
{
    const auto bytes = read_file_bytes(executable);
    if (!bytes)
        return std::nullopt;
    return macho_encryption(*bytes);
}

std::optional<std::vector<MachOSlice>> executable_slices(const std::filesystem::path& executable)
{
    const auto bytes = read_file_bytes(executable);
    if (!bytes)
        return std::nullopt;
    return macho_slices(*bytes);
}

std::string plist_value(const std::filesystem::path& plist, std::string_view key)
{
    const auto value = capture_output("/usr/bin/plutil", { "-extract", std::string { key }, "raw", "-o", "-", plist.string() });
    return value ? trimmed(*value) : std::string { };
}

ApplicationInfo application_info(const std::filesystem::path& bundle)
{
    ApplicationInfo info;
    const auto plist = bundle / "Info.plist";
    info.bundle_identifier = plist_value(plist, "CFBundleIdentifier");
    info.display_name = plist_value(plist, "CFBundleDisplayName");
    if (info.display_name.empty())
        info.display_name = plist_value(plist, "CFBundleName");
    if (info.display_name.empty())
        info.display_name = info.bundle_identifier;
    info.version = plist_value(plist, "CFBundleShortVersionString");
    info.minimum_os = plist_value(plist, "MinimumOSVersion");
    info.executable_name = plist_value(plist, "CFBundleExecutable");
    if (!info.executable_name.empty()) {
        info.executable = bundle / info.executable_name;
        info.slices = executable_slices(info.executable);
    }
    return info;
}

PackageInfo inspect_package(const std::filesystem::path& package)
{
    PackageInfo info;
    const auto extension = package.extension().string();
    if (std::filesystem::is_directory(package) && extension == ".app") {
        info.kind = PackageKind::Application;
        const auto application = application_info(package);
        if (application.bundle_identifier.empty() || application.executable_name.empty())
            return info;
        info.bundle_identifier = application.bundle_identifier;
        info.display_name = application.display_name;
        info.version = application.version;
        if (application.slices) {
            bool any = false;
            for (const auto& slice : *application.slices)
                any = any || slice.encrypted;
            info.encrypted = any;
        }
        return info;
    }
    if (std::filesystem::is_regular_file(package) && extension == ".ipa") {
        info.kind = PackageKind::Ipa;
        const auto root = protocol::default_runs_folder().parent_path() / "inspect";
        std::filesystem::create_directories(root);
        const auto folder = root / ("ipa-" + std::to_string(std::hash<std::string>{}(package.string())));
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder);
        if (!capture_output("/usr/bin/ditto", { "-x", "-k", package.string(), folder.string() })) {
            std::filesystem::remove_all(folder);
            return info;
        }
        try {
            refuse_unsafe_tree(folder);
        } catch (...) {
            std::filesystem::remove_all(folder);
            throw;
        }
        const auto payload = folder / "Payload";
        std::optional<std::filesystem::path> application;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator { payload, error }) {
            if (entry.path().extension() == ".app")
                application = entry.path();
        }
        if (application) {
            auto inner = inspect_package(*application);
            inner.kind = PackageKind::Ipa;
            info = inner;
        }
        std::filesystem::remove_all(folder);
        return info;
    }
    if (std::filesystem::is_regular_file(package)) {
        std::ifstream input { package, std::ios::binary };
        char magic[8] { };
        input.read(magic, sizeof(magic));
        if (std::string_view { magic, 7 } == "!<arch>") {
            info.kind = PackageKind::Deb;
            return info;
        }
    }
    return info;
}

void refuse_unsafe_tree(const std::filesystem::path& folder)
{
    constexpr std::uintmax_t maximum_bytes = 2ULL * 1024 * 1024 * 1024;
    std::uintmax_t total = 0;
    std::error_code error;
    std::filesystem::recursive_directory_iterator entries { folder, std::filesystem::directory_options::none, error };
    if (error)
        throw RefusedError { "cannot read the package: " + error.message() };
    for (std::filesystem::recursive_directory_iterator end; entries != end; entries.increment(error)) {
        if (error)
            throw RefusedError { "cannot read the package: " + error.message() };
        const auto relative = std::filesystem::relative(entries->path(), folder, error).string();
        if (entries->is_symlink(error))
            throw RefusedError { relative + " is a symbolic link; a package with links is refused" };
        if (entries->is_regular_file(error)) {
            total += entries->file_size(error);
            if (total > maximum_bytes)
                throw RefusedError { "the package holds more than 2 GiB of files, so it is refused" };
        }
    }
}

std::string encrypted_app_refusal(std::string_view name)
{
    return std::string { name } + " is an App Store app: its executable is encrypted with FairPlay, and it cannot run on the emulator. Use a decrypted copy of the app.";
}

}
