// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_protocol/session_registry.hpp"

#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "settle_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void script(const std::filesystem::path& file, const std::string& body)
{
    std::ofstream { file } << "#!/bin/sh\n" << body;
    std::filesystem::permissions(file, std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
        std::filesystem::perms::group_exec | std::filesystem::perms::others_read | std::filesystem::perms::others_exec);
}

bool settle_refused_at_deadline(emulator::client::Connection& connection, std::chrono::milliseconds& took)
{
    emulator::protocol::JsonValue arguments = emulator::protocol::JsonValue::object();
    arguments["timeout_ms"] = 20000.0;
    const auto started = std::chrono::steady_clock::now();
    try {
        static_cast<void>(emulator::client::execute(connection, "settle", arguments, std::chrono::seconds { 30 }));
    } catch (const emulator::client::ClientError& error) {
        took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        return std::string { error.what() }.find("deadline") != std::string::npos;
    }
    return false;
}

}

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: settle_test FOLDER SUPERVISOR\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    const std::filesystem::path supervisor = argv[2];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto stub = root / "stub-emulator";
    script(stub, "echo '[control] ready; use help for commands'\necho '[boot] milestone=springboard-finished-startup pid=65'\nexec sleep 120\n");

    const auto home = std::filesystem::path { std::getenv("HOME") } / "Library" / "Caches" / "Revenant" /
        ("test-settle-" + std::to_string(::getpid()));
    std::filesystem::create_directories(home / "sessions");
    std::filesystem::create_directories(home / "run");
    std::vector<std::string> arguments { supervisor.string(), "--sessions-folder", (home / "sessions").string(),
        "--run-folder", (home / "run").string(), "--emulator", stub.string(), "--settle-timeout-ms", "2000", "--" };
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
        auto connection = emulator::client::Connection::open(records.front().socket, std::chrono::seconds { 5 });
        CHECK(connection != nullptr);
        if (connection) {
            std::chrono::milliseconds first { 0 };
            std::chrono::milliseconds second { 0 };
            CHECK(settle_refused_at_deadline(*connection, first));
            CHECK(first.count() < 15000);
            CHECK(settle_refused_at_deadline(*connection, second));
            CHECK(second.count() < 15000);
        }
    }
    ::kill(supervised, SIGTERM);
    int status = 0;
    for (int attempt = 0; attempt < 300 && ::waitpid(supervised, &status, WNOHANG) != supervised; ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
    std::error_code ignored;
    std::filesystem::remove_all(home, ignored);
    if (failures == 0)
        std::printf("SETTLE_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
