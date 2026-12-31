// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Announce emulator sessions in a per-user folder, list them and remove the entries of processes that ended.

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <sys/types.h>

#include "session_protocol/session_record.hpp"

namespace emulator::protocol {

[[nodiscard]] std::filesystem::path default_sessions_folder();
[[nodiscard]] std::filesystem::path default_runs_folder();
[[nodiscard]] std::filesystem::path default_cache_folder();
[[nodiscard]] std::filesystem::path default_settings_file();
void ensure_private_folder(const std::filesystem::path& folder);
[[nodiscard]] std::string make_session_id(pid_t pid);
[[nodiscard]] std::filesystem::path session_socket_path(
    const std::filesystem::path& folder, const std::string& id);
[[nodiscard]] std::optional<std::uint64_t> process_start_milliseconds(pid_t pid);
[[nodiscard]] bool session_process_alive(const SessionRecord& record);

void announce_session(const std::filesystem::path& folder, const SessionRecord& record);
void withdraw_session(const std::filesystem::path& folder, const std::string& id);
[[nodiscard]] std::vector<SessionRecord> list_sessions(const std::filesystem::path& folder);

}
