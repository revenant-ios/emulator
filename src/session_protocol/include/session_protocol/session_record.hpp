// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Describe a running emulator session as it is announced in the sessions folder.

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "session_protocol/json.hpp"

namespace emulator::protocol {

inline constexpr int protocol_version = 1;

struct SessionRecord {
    std::string id;
    std::int64_t pid { 0 };
    std::uint64_t process_started_ms { 0 };
    std::uint64_t started_ms { 0 };
    std::string socket;
    std::string label;
    std::string device;
    std::string release;
    double time_scale { 1.0 };
    std::string network;
    std::string graphics;
    std::string host_cache;
    std::string run_folder;
};

[[nodiscard]] JsonValue session_record_to_json(const SessionRecord& record);
[[nodiscard]] std::optional<SessionRecord> session_record_from_json(const JsonValue& value);

}
