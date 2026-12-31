// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Identify an application package and tell whether its executable is encrypted.

#include "session_client/package.hpp"

#include "session_client/client.hpp"
#include "session_protocol/session_registry.hpp"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>
#include <functional>
#include <string_view>
#include <filesystem>

namespace emulator::client {
namespace {

    constexpr std::uint32_t macho_magic_32 = 0xfeedfaceU;
    constexpr std::uint32_t macho_magic_64 = 0xfeedfacfU;
    constexpr std::uint32_t fat_magic = 0xcafebabeU;
    constexpr std::uint32_t load_encryption_info = 0x21U;
    constexpr std::uint32_t load_encryption_info_64 = 0x2cU;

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

    bool thin_encrypted(const std::vector<std::uint8_t>& bytes, std::size_t base)
    {
        if (base + 28 > bytes.size())
            return false;
        const auto magic = little32(bytes, base);
        const bool is_64 = magic == macho_magic_64;
        if (magic != macho_magic_32 && !is_64)
            return false;
        const auto header_bytes = is_64 ? 32U : 28U;
        const auto commands = little32(bytes, base + 16);
        std::size_t offset = base + header_bytes;
        for (std::uint32_t index = 0; index < commands; ++index) {
            if (offset + 8 > bytes.size())
                return false;
            const auto command = little32(bytes, offset);
            const auto size = little32(bytes, offset + 4);
            if (size < 8 || offset + size > bytes.size())
                return false;
            if ((command == load_encryption_info || command == load_encryption_info_64) && size >= 20) {
                if (little32(bytes, offset + 16) != 0)
                    return true;
            }
            offset += size;
        }
        return false;
    }

    std::optional<bool> encrypted_macho(const std::vector<std::uint8_t>& bytes)
    {
        if (bytes.size() < 8)
            return std::nullopt;
        if (big32(bytes, 0) == fat_magic) {
            const auto architectures = big32(bytes, 4);
            bool any = false;
            for (std::uint32_t index = 0; index < architectures; ++index) {
                const auto entry = 8 + static_cast<std::size_t>(index) * 20;
                if (entry + 20 > bytes.size())
                    return std::nullopt;
                const auto offset = big32(bytes, entry + 8);
                if (thin_encrypted(bytes, offset))
                    any = true;
            }
            return any;
        }
        const auto magic = little32(bytes, 0);
        if (magic != macho_magic_32 && magic != macho_magic_64)
            return std::nullopt;
        return thin_encrypted(bytes, 0);
    }

    std::optional<std::vector<std::uint8_t>> read_file_bytes(const std::filesystem::path& path)
    {
        std::ifstream input { path, std::ios::binary };
        if (!input)
            return std::nullopt;
        return std::vector<std::uint8_t> { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    }

}

bool macho_is_encrypted(const std::vector<std::uint8_t>& bytes)
{
    return encrypted_macho(bytes).value_or(false);
}

std::optional<bool> macho_encryption(const std::vector<std::uint8_t>& bytes)
{
    return encrypted_macho(bytes);
}

std::optional<bool> executable_is_encrypted(const std::filesystem::path& executable)
{
    const auto bytes = read_file_bytes(executable);
    if (!bytes)
        return std::nullopt;
    return encrypted_macho(*bytes);
}

PackageInfo inspect_package(const std::filesystem::path& package)
{
    PackageInfo info;
    const auto extension = package.extension().string();
    if (std::filesystem::is_directory(package) && extension == ".app") {
        info.kind = PackageKind::Application;
        const auto plist = package / "Info.plist";
        const auto identifier = capture_output("/usr/bin/plutil", { "-extract", "CFBundleIdentifier", "raw", "-o", "-", plist.string() });
        const auto name = capture_output("/usr/bin/plutil", { "-extract", "CFBundleDisplayName", "raw", "-o", "-", plist.string() });
        const auto short_name = capture_output("/usr/bin/plutil", { "-extract", "CFBundleName", "raw", "-o", "-", plist.string() });
        const auto version = capture_output("/usr/bin/plutil", { "-extract", "CFBundleShortVersionString", "raw", "-o", "-", plist.string() });
        const auto executable = capture_output("/usr/bin/plutil", { "-extract", "CFBundleExecutable", "raw", "-o", "-", plist.string() });
        if (!identifier || !executable)
            return info;
        info.bundle_identifier = identifier->substr(0, identifier->find_last_not_of('\n') + 1U);
        const auto trim = [](std::string value) { return value.substr(0, value.find_last_not_of('\n') + 1U); };
        info.display_name = trim(name ? *name : short_name ? *short_name : info.bundle_identifier);
        info.version = trim(version ? *version : std::string { });
        info.encrypted = executable_is_encrypted(package / trim(*executable));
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

}
