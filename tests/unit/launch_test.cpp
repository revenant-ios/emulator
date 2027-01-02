// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <signal.h>
#include <sys/stat.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

extern char** environ;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "launch_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void script(const std::filesystem::path& file, const std::string& body)
{
    std::ofstream { file } << "#!/bin/sh\n" << body;
    std::filesystem::permissions(file, std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
        std::filesystem::perms::group_exec | std::filesystem::perms::others_read | std::filesystem::perms::others_exec);
}

std::filesystem::path sessions_folder_of()
{
    const auto short_folder = std::filesystem::path { std::getenv("HOME") } / "Library" / "Caches" / "Revenant" /
        ("launch-test-" + std::to_string(::getpid()));
    return short_folder / "sessions";
}

emulator::client::LaunchOptions options_for(const std::filesystem::path& root, const std::filesystem::path& supervisor)
{
    emulator::client::LaunchOptions options;
    options.supervisor_program = supervisor;
    options.emulator_program = root / "stub-emulator";
    options.device = "iPhone4,1";
    options.release = "6.1.3";
    options.firmware_rootfs = root / "firmware";
    options.runs_folder = root / "runs";
    options.sessions_folder = sessions_folder_of();
    options.cache_folder = root / "cache";
    options.installer_program = root / "no-installer";
    return options;
}

bool alive(pid_t pid)
{
    return ::kill(pid, 0) == 0 || errno == EPERM;
}

pid_t read_pid(const std::filesystem::path& file)
{
    std::ifstream input { file };
    pid_t pid = 0;
    input >> pid;
    return pid;
}

}

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: launch_test FOLDER SUPERVISOR\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    const std::filesystem::path supervisor = argv[2];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "firmware");
    std::ofstream { root / "firmware" / "marker" } << "rootfs\n";
    script(root / "stub-emulator", "if [ \"$1\" = profile ]; then echo iPhone4,1; exit 0; fi\nexit 0\n");

    const auto quick = root / "quick-supervisor";
    script(quick, "exit 0\n");
    {
        const auto launched = emulator::client::launch_session(options_for(root, quick));
        CHECK(launched.pid > 0);
        struct stat folder { };
        CHECK(::stat(launched.run_folder.c_str(), &folder) == 0 && (folder.st_mode & 0777) == 0700);
        struct stat log { };
        CHECK(::stat(launched.log_file.c_str(), &log) == 0 && (log.st_mode & 0777) == 0600);
        std::this_thread::sleep_for(std::chrono::milliseconds { 500 });
        CHECK(emulator::client::reap_spawned_supervisors() == 1);
        CHECK(emulator::client::reap_spawned_supervisors() == 0);
    }

    {
        auto too_fast = options_for(root, quick);
        too_fast.time_dilation = 17;
        bool refused_dilation = false;
        try {
            static_cast<void>(emulator::client::launch_session(too_fast));
        } catch (const emulator::client::ClientError&) {
            refused_dilation = true;
        }
        CHECK(refused_dilation);
    }

    const auto hanging = root / "hanging-supervisor";
    script(hanging, "echo $$ > \"$(dirname \"$0\")/hanging.pid\"\nexec sleep 600\n");
    bool threw = false;
    try {
        static_cast<void>(emulator::client::start_session(options_for(root, hanging), std::chrono::seconds { 2 }, true));
    } catch (const emulator::client::ClientError&) {
        threw = true;
    }
    CHECK(threw);
    const auto hanging_pid = read_pid(root / "hanging.pid");
    CHECK(hanging_pid > 0);
    std::this_thread::sleep_for(std::chrono::milliseconds { 200 });
    CHECK(!alive(hanging_pid));

    const auto stubborn = root / "stubborn-emulator";
    script(stubborn, "exec 1>&- 2>&-\ntrap '' TERM HUP INT\nexec sleep 600\n");
    const auto supervisor_folder = std::filesystem::path { std::getenv("HOME") } / "Library" / "Caches" / "Revenant" /
        ("test-" + std::to_string(::getpid()));
    std::filesystem::create_directories(supervisor_folder / "sessions");
    std::filesystem::create_directories(supervisor_folder / "run");
    std::vector<std::string> arguments { supervisor.string(), "--sessions-folder", (supervisor_folder / "sessions").string(),
        "--run-folder", (supervisor_folder / "run").string(), "--emulator", stubborn.string(), "--", "--x" };
    std::vector<char*> argv_list;
    for (auto& argument : arguments)
        argv_list.push_back(argument.data());
    argv_list.push_back(nullptr);
    pid_t supervised = 0;
    const auto spawned = posix_spawn(&supervised, supervisor.c_str(), nullptr, nullptr, argv_list.data(), environ);
    CHECK(spawned == 0);
    const auto started = std::chrono::steady_clock::now();
    int status = 0;
    pid_t done = 0;
    while (std::chrono::steady_clock::now() - started < std::chrono::seconds { 60 }) {
        done = ::waitpid(supervised, &status, WNOHANG);
        if (done == supervised)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
    CHECK(done == supervised);
    CHECK(elapsed >= 9);
    CHECK(elapsed < 40);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) != 0);
    if (done != supervised)
        ::kill(supervised, SIGKILL);
    struct stat session_log { };
    CHECK(::stat((supervisor_folder / "run" / "session.log").c_str(), &session_log) == 0 &&
        (session_log.st_mode & 0777) == 0600);
    std::error_code ignored;
    std::filesystem::remove_all(supervisor_folder, ignored);
    std::filesystem::remove_all(sessions_folder_of().parent_path(), ignored);

    if (failures == 0)
        std::printf("LAUNCH_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
