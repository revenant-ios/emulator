// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_protocol/json.hpp"
#include "session_protocol/session_registry.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <signal.h>
#include <spawn.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace {

using emulator::protocol::JsonValue;

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "supervisor_requests_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void script(const std::filesystem::path& file, const std::string& body)
{
    std::ofstream { file } << "#!/bin/sh\n" << body;
    std::filesystem::permissions(file, std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
        std::filesystem::perms::group_exec | std::filesystem::perms::others_read | std::filesystem::perms::others_exec);
}

class Wire {
public:
    explicit Wire(const std::filesystem::path& socket_path) : socket_path_ { socket_path }
    {
        descriptor_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un address { };
        address.sun_family = AF_UNIX;
        const auto text = socket_path.string();
        std::memcpy(address.sun_path, text.c_str(), text.size() + 1U);
        const int on = 1;
        ::setsockopt(descriptor_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
        timeval wait { 5, 0 };
        ::setsockopt(descriptor_, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
        connected_ = ::connect(descriptor_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
        if (connected_)
            static_cast<void>(line());
    }

    ~Wire()
    {
        if (descriptor_ >= 0)
            ::close(descriptor_);
    }

    Wire(const Wire&) = delete;
    Wire& operator=(const Wire&) = delete;

    [[nodiscard]] bool connected() const { return connected_; }
    [[nodiscard]] const std::filesystem::path& socket_path() const { return socket_path_; }

    bool send(const std::string& bytes)
    {
        std::size_t sent_total = 0;
        while (sent_total < bytes.size()) {
            const auto sent = ::send(descriptor_, bytes.data() + sent_total, bytes.size() - sent_total, 0);
            if (sent <= 0)
                return false;
            sent_total += static_cast<std::size_t>(sent);
        }
        return true;
    }

    std::optional<JsonValue> next_message()
    {
        while (true) {
            const auto text = line();
            if (!text)
                return std::nullopt;
            const auto parsed = JsonValue::parse(*text);
            if (parsed && parsed->is_object())
                return parsed;
        }
    }

    std::optional<JsonValue> reply()
    {
        while (true) {
            const auto message = next_message();
            if (!message)
                return std::nullopt;
            const auto* type = message->find("type");
            if (type && type->as_string() && *type->as_string() == "reply")
                return message;
        }
    }

private:
    std::optional<std::string> line()
    {
        while (true) {
            const auto newline = buffer_.find('\n');
            if (newline != std::string::npos) {
                auto text = buffer_.substr(0, newline);
                buffer_.erase(0, newline + 1U);
                return text;
            }
            char chunk[4096];
            const auto count = ::read(descriptor_, chunk, sizeof(chunk));
            if (count <= 0)
                return std::nullopt;
            buffer_.append(chunk, static_cast<std::size_t>(count));
        }
    }

    std::filesystem::path socket_path_;
    int descriptor_ { -1 };
    bool connected_ { false };
    std::string buffer_;
};

std::string id_of(const std::optional<JsonValue>& reply)
{
    const auto* id = reply ? reply->find("id") : nullptr;
    return id ? id->dump() : std::string { "<none>" };
}

bool ok_of(const std::optional<JsonValue>& reply)
{
    const auto* ok = reply ? reply->find("ok") : nullptr;
    return ok && ok->as_bool() == true;
}

bool records_contain(const std::optional<JsonValue>& reply, const std::string& text)
{
    const auto* records = reply ? reply->find("records") : nullptr;
    if (!records || !records->as_array())
        return false;
    for (const auto& record : *records->as_array()) {
        if (record.as_string() && *record.as_string() == text)
            return true;
    }
    return false;
}

}

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: supervisor_requests_test FOLDER SUPERVISOR\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    const std::filesystem::path supervisor = argv[2];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto stub = root / "stub-emulator";
    const auto commands_log = root / "commands.log";
    script(stub, "echo '[control] ready; use help for commands'\n"
        "while IFS= read -r line; do\n"
        "  echo \"$line\" >> '" + commands_log.string() + "'\n"
        "  case \"$line\" in\n"
        "    quit) echo '[control] quit requested'; exit 0 ;;\n"
        "    status) echo '[control] status frame=1' ;;\n"
        "    'button home down') echo '[control] error: button refused' ;;\n"
        "    *) echo \"[control] echo $line\" ;;\n"
        "  esac\n"
        "done\n");
    const auto home = std::filesystem::path { std::getenv("HOME") } / "Library" / "Caches" / "Revenant" /
        ("sv-" + std::to_string(::getpid()));
    std::filesystem::create_directories(home / "sessions");
    std::filesystem::create_directories(home / "run");
    std::vector<std::string> arguments { supervisor.string(), "--sessions-folder", (home / "sessions").string(),
        "--run-folder", (home / "run").string(), "--emulator", stub.string(), "--" };
    std::vector<char*> argv_list;
    for (auto& argument : arguments)
        argv_list.push_back(argument.data());
    argv_list.push_back(nullptr);
    pid_t supervised = 0;
    CHECK(posix_spawn(&supervised, supervisor.c_str(), nullptr, nullptr, argv_list.data(), environ) == 0);
    std::vector<emulator::protocol::SessionRecord> records;
    for (int attempt = 0; attempt < 200 && records.empty(); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
        records = emulator::protocol::list_sessions(home / "sessions");
    }
    CHECK(records.size() == 1);
    if (records.size() == 1) {
        Wire wire { records.front().socket };
        CHECK(wire.connected());
        wire.send("{\"id\":1,\"command\":\"status\"}\n");
        CHECK(id_of(wire.reply()) == "1");
        wire.send("{\"id\":2,\"command\":\"status\\nstatus\"}\n");
        const auto split = wire.reply();
        CHECK(id_of(split) == "2");
        CHECK(!ok_of(split));
        wire.send("{\"id\":3,\"command\":\"status\"}\n");
        const auto after = wire.reply();
        CHECK(id_of(after) == "3");
        CHECK(ok_of(after));
        wire.send("{\"id\":4,\"command\":\"tap 1 2\\nquit\"}\n");
        const auto quit_attempt = wire.reply();
        CHECK(id_of(quit_attempt) == "4");
        CHECK(!ok_of(quit_attempt));
        wire.send("{\"id\":5,\"command\":\"tap 1 2\"}\n");
        const auto tap = wire.reply();
        CHECK(id_of(tap) == "5");
        CHECK(ok_of(tap));
        CHECK(records_contain(tap, "[control] echo tap 1 2"));
        wire.send("{\"id\":6,\"command\":\"log abc\"}\n");
        const auto bad_log = wire.reply();
        CHECK(id_of(bad_log) == "6");
        CHECK(!ok_of(bad_log));
        wire.send("{\"id\":7,\"command\":\"subscribe frames x 5x\"}\n");
        const auto bad_rate = wire.reply();
        CHECK(id_of(bad_rate) == "7");
        CHECK(!ok_of(bad_rate));
        wire.send("{\"id\":8,\"command\":\"subscribe frames x 99999999999999999999999999\"}\n");
        const auto overflow_rate = wire.reply();
        CHECK(id_of(overflow_rate) == "8");
        CHECK(!ok_of(overflow_rate));
        wire.send("{\"id\":9,\"command\":\"log 2\"}\n");
        const auto log = wire.reply();
        CHECK(id_of(log) == "9");
        CHECK(ok_of(log));
        std::atomic<bool> dropped { false };
        std::thread flood { [&] {
            Wire flooder { records.front().socket };
            const std::string chunk(4096, 'x');
            const auto stop = std::chrono::steady_clock::now() + std::chrono::seconds { 3 };
            while (std::chrono::steady_clock::now() < stop) {
                if (!flooder.send(chunk)) {
                    dropped = true;
                    break;
                }
            }
        } };
        std::this_thread::sleep_for(std::chrono::milliseconds { 500 });
        Wire third { records.front().socket };
        CHECK(third.connected());
        CHECK(third.send("{\"id\":10,\"command\":\"status\"}\n"));
        const auto during_flood = third.reply();
        CHECK(id_of(during_flood) == "10");
        CHECK(ok_of(during_flood));
        flood.join();
        CHECK(dropped.load());
        auto connection = emulator::client::Connection::open(records.front().socket, std::chrono::seconds { 5 });
        bool refused = false;
        try {
            static_cast<void>(connection->request("status\nstatus", std::chrono::seconds { 5 }));
        } catch (const emulator::client::ClientError&) {
            refused = true;
        }
        CHECK(refused);
        CHECK(ok_of(std::optional<JsonValue> { connection->request("status", std::chrono::seconds { 5 }) }));
        JsonValue button = JsonValue::object();
        button["button"] = "home";
        const auto pressed = emulator::client::execute(*connection, "button", button, std::chrono::seconds { 5 });
        CHECK(!ok_of(std::optional<JsonValue> { pressed }));
        const auto* error = pressed.find("error");
        CHECK(error && error->as_string() && *error->as_string() == "button refused");
        std::ifstream log_input { commands_log };
        std::string sent { std::istreambuf_iterator<char> { log_input }, std::istreambuf_iterator<char> { } };
        CHECK(sent.find("button home down\n") != std::string::npos);
        CHECK(sent.find("button home up") == std::string::npos);
    }
    ::kill(supervised, SIGTERM);
    int status = 0;
    for (int attempt = 0; attempt < 300 && ::waitpid(supervised, &status, WNOHANG) != supervised; ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
    std::error_code ignored;
    std::filesystem::remove_all(home, ignored);
    if (failures == 0)
        std::printf("SUPERVISOR_REQUESTS_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
