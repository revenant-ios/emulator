// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Identify an application package, tell whether its executable is encrypted, and read the Mach-O slices it carries.

#include "session_client/package.hpp"

#include "session_client/client.hpp"
#include "session_protocol/session_registry.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <crt_externs.h>
#include <fstream>
#include <sstream>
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

bool plain_file_name(std::string_view name)
{
    if (name.empty() || name == "." || name == "..")
        return false;
    for (const auto character : name) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 0x20U || byte == 0x7fU || character == '/' || character == '\\' || character == '*' ||
            character == '?' || character == '[')
            return false;
    }
    return true;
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

std::optional<std::string> member_prefix(const std::filesystem::path& archive, const std::string& member, std::size_t limit)
{
    int pipe_descriptors[2];
    if (::pipe(pipe_descriptors) != 0)
        return std::nullopt;
    for (const auto descriptor : pipe_descriptors)
        ::fcntl(descriptor, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipe_descriptors[1], 1);
    posix_spawn_file_actions_addclose(&actions, pipe_descriptors[0]);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    const std::string program = "/usr/bin/unzip";
    const std::string archive_text = archive.string();
    std::vector<char*> argv { const_cast<char*>(program.c_str()), const_cast<char*>("-p"),
        const_cast<char*>(archive_text.c_str()), const_cast<char*>(member.c_str()), nullptr };
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
    pid_t child = 0;
    const auto spawned = posix_spawn(&child, program.c_str(), &actions, &attributes, argv.data(), *_NSGetEnviron());
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    ::close(pipe_descriptors[1]);
    if (spawned != 0) {
        ::close(pipe_descriptors[0]);
        return std::nullopt;
    }
    std::string text;
    char buffer[65536];
    while (text.size() < limit) {
        const auto count = ::read(pipe_descriptors[0], buffer, std::min(sizeof(buffer), limit - text.size()));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        text.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(pipe_descriptors[0]);
    ::kill(child, SIGKILL);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) { }
    if (text.empty())
        return std::nullopt;
    return text;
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
    if (plain_file_name(info.executable_name)) {
        info.executable = bundle / info.executable_name;
        info.slices = executable_slices(info.executable);
    }
    return info;
}

namespace {

    PackageInfo package_of(const ApplicationInfo& application, PackageKind kind)
    {
        PackageInfo info;
        info.kind = kind;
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

}

PackageInfo inspect_package(const std::filesystem::path& package)
{
    PackageInfo info;
    const auto extension = package.extension().string();
    if (std::filesystem::is_directory(package) && extension == ".app") {
        return package_of(application_info(package), PackageKind::Application);
    }
    if (std::filesystem::is_regular_file(package) && extension == ".ipa") {
        info.kind = PackageKind::Ipa;
        const auto names = capture_output("/usr/bin/unzip", { "-Z1", package.string() });
        if (!names)
            return info;
        std::optional<std::string> plist_member;
        std::vector<std::string> listed;
        std::istringstream lines { *names };
        for (std::string line; std::getline(lines, line);)
            listed.push_back(line);
        for (const auto& name : listed) {
            const auto slash = name.find('/', std::string { "Payload/" }.size());
            if (name.starts_with("Payload/") && name.ends_with(".app/Info.plist") && slash != std::string::npos &&
                name.find('/', slash + 1) == std::string::npos) {
                plist_member = name;
                break;
            }
        }
        if (!plist_member)
            return info;
        const auto application_member = plist_member->substr(0, plist_member->size() - std::string { "Info.plist" }.size());
        const auto plist_bytes = member_prefix(package, *plist_member, 4U * 1024U * 1024U);
        if (!plist_bytes)
            return info;
        const auto root = protocol::default_runs_folder().parent_path() / "inspect";
        const auto folder = root / ("ipa-" + std::to_string(std::hash<std::string>{}(package.string())));
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
        auto bundle_name = application_member.substr(std::string { "Payload/" }.size());
        bundle_name.pop_back();
        if (!plain_file_name(bundle_name))
            return info;
        const auto bundle = folder / bundle_name;
        std::filesystem::create_directories(bundle);
        {
            std::ofstream output { bundle / "Info.plist", std::ios::binary };
            output << *plist_bytes;
        }
        auto application = application_info(bundle);
        if (plain_file_name(application.executable_name)) {
            if (const auto head = member_prefix(package, application_member + application.executable_name, 16U * 1024U * 1024U)) {
                application.slices = macho_slices(std::vector<std::uint8_t> { head->begin(), head->end() });
            }
        }
        std::filesystem::remove_all(folder, ignored);
        return package_of(application, PackageKind::Ipa);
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

namespace {

    constexpr std::size_t ar_header_bytes = 60;

    std::optional<std::size_t> ar_number(std::string_view field)
    {
        const auto end = field.find_last_not_of(' ');
        if (end == std::string_view::npos)
            return std::nullopt;
        const auto digits = field.substr(0, end + 1U);
        if (digits.size() > 18U || digits.find_first_not_of("0123456789") != std::string_view::npos)
            return std::nullopt;
        std::size_t value = 0;
        for (const auto digit : digits)
            value = value * 10U + static_cast<std::size_t>(digit - '0');
        return value;
    }

    [[noreturn]] void refuse_archive(const std::string& reason)
    {
        throw RefusedError { "the package archive " + reason + ", so it is refused" };
    }

}

std::vector<ArchiveMember> ar_members(const std::filesystem::path& archive)
{
    std::vector<ArchiveMember> members;
    std::ifstream input { archive, std::ios::binary };
    const std::string text { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    if (text.compare(0, 8, "!<arch>\n") != 0)
        return members;
    std::string long_names;
    std::size_t offset = 8;
    while (offset < text.size()) {
        if (text.size() - offset < ar_header_bytes)
            refuse_archive("has a truncated member header");
        auto name = text.substr(offset, 16);
        const auto declared = ar_number(std::string_view { text }.substr(offset + 48, 10));
        if (!declared || text.compare(offset + 58, 2, "`\n") != 0)
            refuse_archive("has a member header with no valid size");
        offset += ar_header_bytes;
        std::size_t size = *declared;
        if (name.starts_with("#1/")) {
            const auto name_length = ar_number(std::string_view { name }.substr(3));
            if (!name_length || *name_length > size || *name_length > text.size() - offset)
                refuse_archive("has a member name that runs past its member");
            name = text.substr(offset, *name_length);
            name = name.substr(0, name.find('\0'));
            offset += *name_length;
            size -= *name_length;
        } else if (name.starts_with("//")) {
            if (size > text.size() - offset)
                refuse_archive("has a member that runs past the end of the file");
            long_names = text.substr(offset, size);
            offset += size + (size % 2U);
            continue;
        } else if (name.starts_with("/") && name.size() > 1U && name[1] >= '0' && name[1] <= '9') {
            const auto start = ar_number(std::string_view { name }.substr(1));
            if (!start || *start >= long_names.size())
                refuse_archive("names a long name outside its name table");
            const auto end = long_names.find("/\n", *start);
            if (end == std::string::npos)
                refuse_archive("has a long name that is not terminated");
            name = long_names.substr(*start, end - *start);
        } else {
            name = name.substr(0, name.find_last_not_of(" /") + 1U);
        }
        if (size > text.size() - offset)
            refuse_archive("has a member that runs past the end of the file");
        if (name != "__.SYMDEF" && name != "__.SYMDEF SORTED")
            members.push_back({ name, text.substr(offset, size) });
        offset += size + (size % 2U);
    }
    return members;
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
