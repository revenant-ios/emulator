// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Describe a running emulator session as it is announced in the sessions folder.

#include "session_protocol/session_record.hpp"

namespace emulator::protocol {
namespace {

    std::optional<std::string> string_member(const JsonValue& object, std::string_view key)
    {
        const auto* member = object.find(key);
        if (!member || !member->as_string())
            return std::nullopt;
        return *member->as_string();
    }

    std::optional<std::int64_t> integer_member(const JsonValue& object, std::string_view key)
    {
        const auto* member = object.find(key);
        if (!member)
            return std::nullopt;
        return member->as_integer();
    }

}

JsonValue session_record_to_json(const SessionRecord& record)
{
    auto object = JsonValue::object();
    object["protocol"] = protocol_version;
    object["id"] = record.id;
    object["pid"] = record.pid;
    object["process_started_ms"] = record.process_started_ms;
    object["started_ms"] = record.started_ms;
    object["socket"] = record.socket;
    object["label"] = record.label;
    object["device"] = record.device;
    object["release"] = record.release;
    object["time_scale"] = record.time_scale;
    object["network"] = record.network;
    object["graphics"] = record.graphics;
    object["host_cache"] = record.host_cache;
    object["run_folder"] = record.run_folder;
    return object;
}

std::optional<SessionRecord> session_record_from_json(const JsonValue& value)
{
    if (!value.is_object())
        return std::nullopt;
    const auto version = integer_member(value, "protocol");
    if (!version || *version != protocol_version)
        return std::nullopt;
    SessionRecord record;
    const auto id = string_member(value, "id");
    const auto pid = integer_member(value, "pid");
    const auto process_started = integer_member(value, "process_started_ms");
    const auto started = integer_member(value, "started_ms");
    const auto socket = string_member(value, "socket");
    const auto label = string_member(value, "label");
    const auto device = string_member(value, "device");
    const auto release = string_member(value, "release");
    const auto network = string_member(value, "network");
    const auto graphics = string_member(value, "graphics");
    const auto host_cache = string_member(value, "host_cache");
    const auto* time_scale = value.find("time_scale");
    if (!id || !pid || !process_started || !started || !socket || !label ||
        !device || !release || !network || !graphics || !host_cache ||
        !time_scale || !time_scale->as_number()) {
        return std::nullopt;
    }
    record.id = *id;
    record.pid = static_cast<std::int64_t>(*pid);
    record.process_started_ms = static_cast<std::uint64_t>(*process_started);
    record.started_ms = static_cast<std::uint64_t>(*started);
    record.socket = *socket;
    record.label = *label;
    record.device = *device;
    record.release = *release;
    record.time_scale = *time_scale->as_number();
    record.network = *network;
    record.graphics = *graphics;
    record.host_cache = *host_cache;
    if (const auto run_folder = string_member(value, "run_folder"))
        record.run_folder = *run_folder;
    return record;
}

}
