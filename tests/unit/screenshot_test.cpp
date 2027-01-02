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
    std::fprintf(stderr, "screenshot_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void script(const std::filesystem::path& file, const std::string& body)
{
    std::ofstream { file } << "#!/bin/sh\n" << body;
    std::filesystem::permissions(file, std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
        std::filesystem::perms::group_exec | std::filesystem::perms::others_read | std::filesystem::perms::others_exec);
}

}

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: screenshot_test FOLDER SUPERVISOR\n");
        return 2;
    }
    const auto root = std::filesystem::absolute(argv[1]);
    const std::filesystem::path supervisor = argv[2];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto stub = root / "stub-emulator";
    script(stub, "dir=\"$(cd \"$(dirname \"$0\")\" && pwd)\"\n"
        "echo '[control] ready; use help for commands'\n"
        "while IFS= read -r line; do\n"
        "  case \"$line\" in\n"
        "    snapshot\\ *)\n"
        "      if [ -f \"$dir/silent\" ]; then continue; fi\n"
        "      p=\"${line#snapshot }\"\n"
        "      printf 'PNGBYTES' > \"$p\"\n"
        "      echo \"[control] snapshot=$p frame=1\";;\n"
        "    status)\n"
        "      echo '[control] status frame=1 submitted-frame=1 processes=1 threads=1 runnable=0 active-process=none display-power=on';;\n"
        "  esac\n"
        "done\n");

    const auto home = std::filesystem::path { std::getenv("HOME") } / "Library" / "Caches" / "Revenant" /
        ("test-shot-" + std::to_string(::getpid()));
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
        auto connection = emulator::client::Connection::open(records.front().socket, std::chrono::seconds { 5 });
        CHECK(connection != nullptr);
        if (connection) try {
            const auto shots = root / "screenshots";
            const auto bytes = emulator::client::capture_screenshot(*connection, shots, std::chrono::seconds { 10 });
            CHECK(std::string(bytes.begin(), bytes.end()) == "PNGBYTES");
            std::size_t left = 0;
            for (const auto& entry : std::filesystem::directory_iterator { shots })
                ++left;
            CHECK(left == 0);

            const auto silent = root / "silent";
            std::ofstream { silent } << "";
            bool refused = false;
            try {
                static_cast<void>(emulator::client::capture_screenshot(*connection, shots, std::chrono::seconds { 2 }));
            } catch (const emulator::client::ClientError&) {
                refused = true;
            }
            CHECK(refused);
            std::filesystem::remove(silent);
        } catch (const std::exception& error) {
            ++failures;
            std::fprintf(stderr, "screenshot_test.cpp: %s\n", error.what());
        }
    }
    ::kill(supervised, SIGTERM);
    int status = 0;
    for (int attempt = 0; attempt < 300 && ::waitpid(supervised, &status, WNOHANG) != supervised; ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
    std::error_code ignored;
    std::filesystem::remove_all(home, ignored);
    if (failures == 0)
        std::printf("SCREENSHOT_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
