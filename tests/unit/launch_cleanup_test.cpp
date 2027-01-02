// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "launch_cleanup_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

int run_folders(const std::filesystem::path& runs)
{
    int count = 0;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator { runs, error }) {
        if (entry.path().filename().string().starts_with("run-"))
            ++count;
    }
    return count;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: launch_cleanup_test FOLDER\n");
        return 2;
    }
    const auto root = std::filesystem::absolute(argv[1]);
    std::filesystem::remove_all(root);
    const auto runs = root / "runs";
    std::filesystem::create_directories(runs);
    const auto home = std::filesystem::path { std::getenv("HOME") } / "Library" / "Caches" / "Revenant" /
        ("lc-" + std::to_string(::getpid()));
    std::filesystem::create_directories(home / "sessions");
    std::filesystem::create_directories(root / "firmware");
    std::ofstream { root / "firmware" / "file" } << "rootfs";
    const auto emulator = root / "stub-emulator";
    std::ofstream { emulator } << "#!/bin/sh\necho iPhone4,1\n";
    std::filesystem::permissions(emulator, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
    const auto supervisor = root / "not-executable-supervisor";
    std::ofstream { supervisor } << "not a program\n";
    std::filesystem::permissions(supervisor, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace);

    std::filesystem::create_directories(runs / "run-aaaa1111.noindex");
    std::ofstream { runs / "run-aaaa1111.lock" } << "";
    std::filesystem::create_directories(runs / "run-bbbb2222.noindex");
    const auto live = ::open((runs / "run-bbbb2222.lock").c_str(), O_RDWR | O_CREAT, 0600);
    CHECK(live >= 0);
    CHECK(::flock(live, LOCK_EX) == 0);

    emulator::client::LaunchOptions options;
    options.supervisor_program = supervisor;
    options.emulator_program = emulator;
    options.release = "6.1.3";
    options.device = "iPhone4,1";
    options.firmware_rootfs = root / "firmware";
    options.runs_folder = runs;
    options.sessions_folder = home / "sessions";
    options.cache_folder = root / "cache";
    bool failed = false;
    try {
        static_cast<void>(emulator::client::launch_session(options));
    } catch (const emulator::client::ClientError&) {
        failed = true;
    }
    CHECK(failed);
    CHECK(!std::filesystem::exists(runs / "run-aaaa1111.noindex"));
    CHECK(!std::filesystem::exists(runs / "run-aaaa1111.lock"));
    CHECK(std::filesystem::is_directory(runs / "run-bbbb2222.noindex"));
    CHECK(run_folders(runs) == 2);
    CHECK(::flock(live, LOCK_UN) == 0);
    ::close(live);
    std::error_code ignored;
    std::filesystem::remove_all(home, ignored);

    if (failures == 0)
        std::printf("LAUNCH_CLEANUP_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
