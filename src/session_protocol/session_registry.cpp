// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Announce emulator sessions in a per-user folder, list them and remove the entries of processes that ended.

#include "session_protocol/session_registry.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

namespace emulator::protocol {
namespace {

    constexpr std::string_view announcement_suffix = ".json";
    constexpr std::string_view socket_suffix = ".sock";

    std::string read_text(const std::filesystem::path& path)
    {
        std::ifstream input { path, std::ios::binary };
        if (!input)
            return { };
        return { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    }

    std::filesystem::path home_directory()
    {
        if (const auto* home = std::getenv("HOME"); home && *home)
            return home;
        const auto* entry = getpwuid(getuid());
        if (!entry || !entry->pw_dir)
            throw std::runtime_error { "the home folder of this user is unknown" };
        return entry->pw_dir;
    }

}

std::filesystem::path default_runs_folder()
{
    return home_directory() / "Library" / "Caches" / "Revenant" / "runs.noindex";
}

std::filesystem::path default_cache_folder()
{
    return home_directory() / "Library" / "Caches" / "Revenant" / "cache";
}

std::filesystem::path default_settings_file()
{
    return home_directory() / "Library" / "Application Support" / "Revenant" / "settings.json";
}

std::filesystem::path default_sessions_folder()
{
    return home_directory() / "Library" / "Application Support" / "Revenant" / "sessions";
}

void ensure_private_folder(const std::filesystem::path& folder)
{
    std::error_code error;
    const bool existed = std::filesystem::is_directory(folder, error);
    std::filesystem::create_directories(folder, error);
    if (error)
        throw std::runtime_error { "cannot create " + folder.string() + ": " + error.message() };
    if (!existed && ::chmod(folder.c_str(), 0700) != 0)
        throw std::runtime_error { "cannot restrict " + folder.string() + " to its owner: " + std::strerror(errno) };
    struct stat status { };
    if (::stat(folder.c_str(), &status) != 0)
        throw std::runtime_error { "cannot read " + folder.string() + ": " + std::strerror(errno) };
    if (status.st_uid != geteuid())
        throw std::runtime_error { folder.string() + " belongs to another user" };
}

std::string make_session_id(pid_t pid)
{
    std::uint32_t random = 0;
    arc4random_buf(&random, sizeof(random));
    char suffix[9];
    std::snprintf(suffix, sizeof(suffix), "%08x", random);
    return std::to_string(pid) + "-" + suffix;
}

std::filesystem::path session_socket_path(const std::filesystem::path& folder, const std::string& id)
{
    return folder / (id + std::string { socket_suffix });
}

std::optional<std::uint64_t> process_start_milliseconds(pid_t pid)
{
    int name[4] { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    struct kinfo_proc info { };
    std::size_t size = sizeof(info);
    if (::sysctl(name, 4, &info, &size, nullptr, 0) != 0)
        return std::nullopt;
    if (size == 0 || info.kp_proc.p_pid != pid)
        return std::nullopt;
    const auto& started = info.kp_proc.p_starttime;
    return static_cast<std::uint64_t>(started.tv_sec) * 1000U +
           static_cast<std::uint64_t>(started.tv_usec) / 1000U;
}

bool session_process_alive(const SessionRecord& record)
{
    if (record.pid <= 0)
        return false;
    const auto pid = static_cast<pid_t>(record.pid);
    if (::kill(pid, 0) != 0 && errno != EPERM)
        return false;
    const auto started = process_start_milliseconds(pid);
    return started && *started == record.process_started_ms;
}

void announce_session(const std::filesystem::path& folder, const SessionRecord& record)
{
    ensure_private_folder(folder);
    const auto destination = folder / (record.id + std::string { announcement_suffix });
    const auto staging = folder / (record.id + ".json.partial");
    const auto text = session_record_to_json(record).dump() + "\n";
    {
        std::ofstream output { staging, std::ios::binary | std::ios::trunc };
        output << text;
        output.flush();
        if (!output)
            throw std::runtime_error { "cannot write " + staging.string() };
    }
    if (::chmod(staging.c_str(), 0600) != 0 || std::rename(staging.c_str(), destination.c_str()) != 0)
        throw std::runtime_error { "cannot announce session at " + destination.string() };
}

void withdraw_session(const std::filesystem::path& folder, const std::string& id)
{
    std::error_code error;
    std::filesystem::remove(folder / (id + std::string { announcement_suffix }), error);
    std::filesystem::remove(session_socket_path(folder, id), error);
}

std::vector<SessionRecord> list_sessions(const std::filesystem::path& folder)
{
    std::vector<SessionRecord> sessions;
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error))
        return sessions;
    for (const auto& entry : std::filesystem::directory_iterator { folder, error }) {
        const auto path = entry.path();
        if (path.extension() != announcement_suffix)
            continue;
        const auto id = path.stem().string();
        const auto parsed = JsonValue::parse(read_text(path));
        const auto record = parsed ? session_record_from_json(*parsed) : std::nullopt;
        if (!record || record->id != id || !session_process_alive(*record)) {
            withdraw_session(folder, id);
            continue;
        }
        sessions.push_back(*record);
    }
    return sessions;
}

}
