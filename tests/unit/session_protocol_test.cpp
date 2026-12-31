// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_protocol/base64.hpp"
#include "session_protocol/json.hpp"
#include "session_protocol/session_record.hpp"
#include "session_protocol/session_registry.hpp"
#include "session_protocol/settle.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "session_protocol_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

using emulator::protocol::JsonValue;
using emulator::protocol::SessionRecord;

void json_tests()
{
    const auto parsed = JsonValue::parse(R"({"b":[1,2.5,true,null],"a":"x\"y\\z\n\u00e9\ud83d\ude00"})");
    CHECK(parsed.has_value());
    if (!parsed)
        return;
    const auto* values = parsed->find("b");
    CHECK(values && values->as_array() && values->as_array()->size() == 4);
    CHECK(values && (*values->as_array())[0].as_integer() == 1);
    CHECK(values && (*values->as_array())[1].as_number() == 2.5);
    CHECK(values && (*values->as_array())[2].as_bool() == true);
    CHECK(values && (*values->as_array())[3].is_null());
    const auto* text = parsed->find("a");
    CHECK(text && text->as_string() && *text->as_string() == "x\"y\\z\n\xC3\xA9\xF0\x9F\x98\x80");
    CHECK(parsed->dump() == "{\"a\":\"x\\\"y\\\\z\\n\xC3\xA9\xF0\x9F\x98\x80\",\"b\":[1,2.5,true,null]}");

    for (const auto* invalid : {"{", "[1,]", "01x", "\"abc", "nul", "{} x", "", "{\"a\" 1}", "\"\x01\"", "\"\\q\""}) {
        CHECK(!JsonValue::parse(invalid).has_value());
    }
    std::string deep(100, '[');
    deep += std::string(100, ']');
    CHECK(!JsonValue::parse(deep).has_value());

    auto built = JsonValue::object();
    built["id"] = 7;
    built["command"] = "tap 10 20";
    built["ok"] = true;
    CHECK(built.dump() == R"({"command":"tap 10 20","id":7,"ok":true})");
    CHECK(JsonValue { 0.25 }.dump() == "0.25");
    CHECK(JsonValue::parse(built.dump())->find("id")->as_integer() == 7);
}

void base64_tests()
{
    const std::vector<std::pair<std::string, std::string>> vectors {
        { "", "" }, { "f", "Zg==" }, { "fo", "Zm8=" }, { "foo", "Zm9v" },
        { "foob", "Zm9vYg==" }, { "fooba", "Zm9vYmE=" }, { "foobar", "Zm9vYmFy" } };
    for (const auto& [plain, encoded] : vectors) {
        const std::vector<std::uint8_t> bytes { plain.begin(), plain.end() };
        CHECK(emulator::protocol::base64_encode(bytes) == encoded);
        const auto decoded = emulator::protocol::base64_decode(encoded);
        CHECK(decoded.has_value());
        CHECK(decoded && std::string(decoded->begin(), decoded->end()) == plain);
    }
    CHECK(!emulator::protocol::base64_decode("Zm9").has_value());
    CHECK(!emulator::protocol::base64_decode("Zm$v").has_value());
    CHECK(!emulator::protocol::base64_decode("Zg==Zm8=").has_value());
}

void record_tests()
{
    SessionRecord record;
    record.id = "123-0a1b2c3d";
    record.pid = 123;
    record.process_started_ms = 1700000000123ULL;
    record.started_ms = 1700000000999ULL;
    record.socket = "/Users/someone/.revenant/emulator/sessions/123-0a1b2c3d.sock";
    record.label = "tests: boot";
    record.device = "iPhone4,1";
    record.release = "6.1.3";
    record.time_scale = 10.0;
    record.network = "host";
    record.graphics = "software";
    record.host_cache = "/cache";
    const auto json = emulator::protocol::session_record_to_json(record);
    const auto parsed = emulator::protocol::session_record_from_json(*JsonValue::parse(json.dump()));
    CHECK(parsed.has_value());
    CHECK(parsed && parsed->id == record.id && parsed->pid == 123);
    CHECK(parsed && parsed->process_started_ms == record.process_started_ms);
    CHECK(parsed && parsed->label == record.label && parsed->time_scale == 10.0);

    auto without_device = JsonValue::object();
    for (const auto* key : {"protocol", "id", "pid", "process_started_ms", "started_ms", "socket", "label", "release", "time_scale", "network", "graphics", "host_cache"}) {
        without_device[key] = *json.find(key);
    }
    CHECK(!emulator::protocol::session_record_from_json(without_device).has_value());
    auto wrong_version = json;
    wrong_version["protocol"] = 2;
    CHECK(!emulator::protocol::session_record_from_json(wrong_version).has_value());
}

pid_t dead_process()
{
    const auto child = fork();
    if (child == 0)
        _exit(0);
    int status = 0;
    waitpid(child, &status, 0);
    return child;
}

void write_record(const std::filesystem::path& folder, const SessionRecord& record)
{
    emulator::protocol::announce_session(folder, record);
}

void registry_tests(const std::filesystem::path& folder)
{
    std::filesystem::remove_all(folder);
    emulator::protocol::ensure_private_folder(folder);
    struct stat status { };
    CHECK(::stat(folder.c_str(), &status) == 0 && (status.st_mode & 0777) == 0700);

    const auto self = getpid();
    const auto self_started = emulator::protocol::process_start_milliseconds(self);
    CHECK(self_started.has_value());

    SessionRecord live;
    live.id = emulator::protocol::make_session_id(self);
    live.pid = self;
    live.process_started_ms = self_started.value_or(0);
    live.started_ms = 1;
    live.socket = emulator::protocol::session_socket_path(folder, live.id).string();
    live.label = "live";
    live.device = "iPhone4,1";
    live.release = "6.1.3";
    live.network = "host";
    live.graphics = "software";
    live.host_cache = "/cache";
    write_record(folder, live);

    const auto gone = dead_process();
    SessionRecord dead = live;
    dead.id = emulator::protocol::make_session_id(gone);
    dead.pid = gone;
    dead.label = "dead";
    write_record(folder, dead);
    { std::ofstream socket { emulator::protocol::session_socket_path(folder, dead.id) }; }

    SessionRecord reused = live;
    reused.id = emulator::protocol::make_session_id(self);
    reused.process_started_ms = self_started.value_or(0) + 1000;
    reused.label = "reused pid";
    write_record(folder, reused);

    {
        std::ofstream corrupt { folder / "corrupt.json" };
        corrupt << "{\"protocol\":1,";
    }

    const auto sessions = emulator::protocol::list_sessions(folder);
    CHECK(sessions.size() == 1);
    CHECK(sessions.size() == 1 && sessions.front().label == "live");
    CHECK(!std::filesystem::exists(folder / (dead.id + ".json")));
    CHECK(!std::filesystem::exists(emulator::protocol::session_socket_path(folder, dead.id)));
    CHECK(!std::filesystem::exists(folder / (reused.id + ".json")));
    CHECK(!std::filesystem::exists(folder / "corrupt.json"));
    CHECK(std::filesystem::exists(folder / (live.id + ".json")));

    const auto id = emulator::protocol::make_session_id(self);
    CHECK(id.rfind(std::to_string(self) + "-", 0) == 0 && id.size() == std::to_string(self).size() + 9);

    emulator::protocol::withdraw_session(folder, live.id);
    CHECK(emulator::protocol::list_sessions(folder).empty());
    CHECK(!std::filesystem::exists(folder / (live.id + ".json")));
}

}

void settle_tests()
{
    using emulator::protocol::settle_is_stable;
    CHECK(!settle_is_stable(false, true, 5000, 2000));
    CHECK(!settle_is_stable(true, false, 5000, 2000));
    CHECK(!settle_is_stable(true, true, 1999, 2000));
    CHECK(settle_is_stable(true, true, 2000, 2000));
    CHECK(settle_is_stable(true, true, 9000, 2000));
}

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "session_protocol_test requires a scratch folder\n");
        return 2;
    }
    json_tests();
    base64_tests();
    record_tests();
    settle_tests();
    registry_tests(argv[1]);
    if (failures != 0) {
        std::fprintf(stderr, "session_protocol_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("session_protocol_test: passed\n");
    return 0;
}
