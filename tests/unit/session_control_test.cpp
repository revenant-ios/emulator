// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "app/session_control.hpp"

#include "session_protocol/json.hpp"
#include "session_protocol/session_registry.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <climits>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

using emulator::LiveControlCommand;
using emulator::LiveControlCommandKind;
using emulator::SessionAnnouncement;
using emulator::SessionControl;
using emulator::protocol::JsonValue;

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "session_control_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

int connect_to(const std::filesystem::path& path)
{
    const auto descriptor = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address { };
    address.sun_family = AF_UNIX;
    const auto text = path.string();
    std::memcpy(address.sun_path, text.c_str(), text.size() + 1U);
    if (::connect(descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        ::close(descriptor);
        return -1;
    }
    const auto flags = ::fcntl(descriptor, F_GETFL, 0);
    ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
    return descriptor;
}

SessionControl* active_control = nullptr;

std::string read_for(int descriptor, int milliseconds)
{
    std::string text;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds { milliseconds };
    char bytes[8192];
    while (true) {
        if (active_control && milliseconds > 0)
            active_control->wait_for(std::chrono::milliseconds { 2 });
        else if (active_control)
            active_control->poll();
        pollfd descriptor_poll { descriptor, POLLIN, 0 };
        if (::poll(&descriptor_poll, 1, 0) > 0) {
            const auto received = ::read(descriptor, bytes, sizeof(bytes));
            if (received <= 0)
                break;
            text.append(bytes, static_cast<std::size_t>(received));
            continue;
        }
        if (std::chrono::steady_clock::now() >= deadline)
            break;
    }
    return text;
}

std::vector<JsonValue> messages(const std::string& text)
{
    std::vector<JsonValue> result;
    std::size_t start = 0;
    while (start < text.size()) {
        const auto newline = text.find('\n', start);
        if (newline == std::string::npos)
            break;
        const auto parsed = JsonValue::parse(text.substr(start, newline - start));
        if (parsed)
            result.push_back(*parsed);
        start = newline + 1U;
    }
    return result;
}

void send_text(int descriptor, const std::string& text)
{
    const auto line = text + "\n";
    static_cast<void>(::send(descriptor, line.data(), line.size(), 0));
}

std::vector<LiveControlCommand> pump(SessionControl& control, int milliseconds)
{
    std::vector<LiveControlCommand> commands;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds { milliseconds };
    while (std::chrono::steady_clock::now() < deadline) {
        auto polled = control.poll();
        commands.insert(commands.end(), polled.begin(), polled.end());
        if (!commands.empty())
            break;
        control.wait_for(std::chrono::milliseconds { 5 });
    }
    return commands;
}

bool reply_matches(const JsonValue& value, const std::string& id, bool ok)
{
    const auto* type = value.find("type");
    const auto* identifier = value.find("id");
    const auto* ok_value = value.find("ok");
    return type && type->as_string() && *type->as_string() == "reply" && identifier &&
           identifier->dump() == id && ok_value && ok_value->as_bool() == ok;
}

}

int main()
{
    char temporary[PATH_MAX];
    if (confstr(_CS_DARWIN_USER_TEMP_DIR, temporary, sizeof(temporary)) == 0) {
        std::fprintf(stderr, "session_control_test: no per-user temporary folder\n");
        return 2;
    }
    std::signal(SIGPIPE, SIG_IGN);
    const std::filesystem::path root = std::filesystem::path { temporary } / "revenant-session-control-test";
    std::filesystem::remove_all(root);
    const auto folder = root / "s";

    SessionAnnouncement announcement {
        folder, "test label", "6.1.3", "iPhone4,1", 1.0, "isolated", "software", "/cache"
    };
    auto control = std::make_unique<SessionControl>(false,
        emulator::default_display_geometry, emulator::classic_compact_system_gestures,
        announcement);
    const auto sessions = emulator::protocol::list_sessions(folder);
    CHECK(sessions.size() == 1);
    if (sessions.size() != 1)
        return 1;
    const auto socket_path = std::filesystem::path { sessions.front().socket };
    active_control = control.get();

    const auto reader = connect_to(socket_path);
    CHECK(reader >= 0);
    const auto hello = messages(read_for(reader, 300));
    CHECK(!hello.empty() && hello.front().find("type") && *hello.front().find("type")->as_string() == "hello");
    CHECK(!hello.empty() && hello.front().find("session") &&
          hello.front().find("session")->find("label") &&
          *hello.front().find("session")->find("label")->as_string() == "test label");

    send_text(reader, R"({"id":7,"command":"status"})");
    auto commands = pump(*control, 2000);
    CHECK(commands.size() == 1);
    CHECK(commands.size() == 1 && commands.front().kind == LiveControlCommandKind::Status);
    CHECK(commands.size() == 1 && commands.front().client != 0);
    if (commands.size() == 1) {
        control->begin_command(commands.front());
        control->record("[control] status frame=1");
        control->finish_command();
    }
    auto replies = messages(read_for(reader, 300));
    CHECK(replies.size() == 1 && reply_matches(replies.front(), "7", true));
    CHECK(replies.size() == 1 && replies.front().find("records") &&
          replies.front().find("records")->as_array() &&
          replies.front().find("records")->as_array()->size() == 1);

    send_text(reader, R"({"id":"tap-bad","command":"tap 400 20"})");
    commands = pump(*control, 2000);
    CHECK(commands.size() == 1 && commands.front().kind == LiveControlCommandKind::Error);
    if (commands.size() == 1) {
        control->begin_command(commands.front());
        control->record("[control] error: tap coordinates must be inside 320x480");
        control->finish_command();
    }
    replies = messages(read_for(reader, 300));
    CHECK(replies.size() == 1 && reply_matches(replies.front(), "\"tap-bad\"", false));
    CHECK(replies.size() == 1 && replies.front().find("error") &&
          *replies.front().find("error")->as_string() == "tap coordinates must be inside 320x480");

    send_text(reader, "not json at all");
    replies = messages(read_for(reader, 300));
    CHECK(replies.size() == 1 && reply_matches(replies.front(), "null", false));
    pump(*control, 20);

    send_text(reader, R"({"id":9,"command":"subscribe log"})");
    commands = pump(*control, 2000);
    CHECK(commands.size() == 1 && commands.front().kind == LiveControlCommandKind::Subscribe);
    if (commands.size() == 1)
        control->set_subscription(commands.front(), true);
    static_cast<void>(read_for(reader, 50));
    control->record("[test] first");
    pump(*control, 50);
    const auto events = messages(read_for(reader, 300));
    bool saw_first = false;
    for (const auto& event : events) {
        if (event.find("type") && event.find("type")->as_string() &&
            *event.find("type")->as_string() == "record" && event.find("text") &&
            *event.find("text")->as_string() == "[test] first")
            saw_first = true;
    }
    CHECK(saw_first);

    const auto silent = connect_to(socket_path);
    CHECK(silent >= 0);
    static_cast<void>(read_for(silent, 100));
    send_text(silent, R"({"id":1,"command":"subscribe log"})");
    commands = pump(*control, 2000);
    CHECK(commands.size() == 1);
    if (commands.size() == 1)
        control->set_subscription(commands.front(), true);

    const auto started = std::chrono::steady_clock::now();
    std::size_t maximum_loop_milliseconds = 0;
    const std::string payload(1024, 'x');
    for (int index = 0; index < 12000; ++index) {
        const auto before = std::chrono::steady_clock::now();
        control->record("[flood] " + std::to_string(index) + " " + payload);
        static_cast<void>(control->poll());
        control->wait_for(std::chrono::nanoseconds { 0 });
        static_cast<void>(read_for(reader, 0));
        const auto spent = static_cast<std::size_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - before).count());
        if (spent > maximum_loop_milliseconds)
            maximum_loop_milliseconds = spent;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    CHECK(elapsed < 20000);
    CHECK(maximum_loop_milliseconds < 1000);

    bool silent_closed = false;
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds { 5 };
    char drain[65536];
    while (std::chrono::steady_clock::now() < give_up && !silent_closed) {
        pollfd descriptor_poll { silent, POLLIN, 0 };
        if (::poll(&descriptor_poll, 1, 100) > 0) {
            const auto received = ::read(silent, drain, sizeof(drain));
            if (received == 0)
                silent_closed = true;
        }
        static_cast<void>(control->poll());
    }
    CHECK(silent_closed);
    ::close(silent);

    send_text(reader, R"({"id":21,"command":"status"})");
    commands = pump(*control, 2000);
    CHECK(commands.size() == 1 && commands.front().client != 0);
    if (commands.size() == 1) {
        control->begin_command(commands.front());
        control->finish_command();
    }
    replies = messages(read_for(reader, 500));
    bool reader_still_served = false;
    for (const auto& reply : replies) {
        if (reply_matches(reply, "21", true))
            reader_still_served = true;
    }
    CHECK(reader_still_served);

    const auto vanished = connect_to(socket_path);
    CHECK(vanished >= 0);
    ::close(vanished);
    pump(*control, 50);
    CHECK(control->poll().empty());

    std::size_t idle_slow = 0;
    const auto idle_started = std::chrono::steady_clock::now();
    for (int index = 0; index < 50; ++index) {
        control->wait_for(std::chrono::milliseconds { 1 });
        ++idle_slow;
    }
    const auto idle_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - idle_started).count();
    CHECK(idle_slow == 50 && idle_elapsed < 5000);

    ::close(reader);
    active_control = nullptr;
    control.reset();
    CHECK(emulator::protocol::list_sessions(folder).empty());
    std::filesystem::remove_all(root);

    if (failures != 0) {
        std::fprintf(stderr, "session_control_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("session_control_test: passed\n");
    return 0;
}
