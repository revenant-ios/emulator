// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern char** environ;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "cli_numbers_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

struct Run {
    int status { -1 };
    std::string errors;
};

Run run(const std::filesystem::path& program, const std::filesystem::path& folder, const std::vector<std::string>& arguments)
{
    const auto errors = folder / "stderr.txt";
    const auto output = folder / "stdout.txt";
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, output.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&actions, 2, errors.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    std::vector<std::string> owned { program.string() };
    owned.insert(owned.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& item : owned)
        argv.push_back(item.data());
    argv.push_back(nullptr);
    pid_t child = 0;
    const auto spawned = posix_spawn(&child, program.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    Run result;
    if (spawned != 0)
        return result;
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    result.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    std::ifstream input { errors };
    result.errors.assign(std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { });
    return result;
}

}

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: cli_numbers_test FOLDER REVENANT_EMULATOR\n");
        return 2;
    }
    const std::filesystem::path root = std::filesystem::absolute(argv[1]);
    const std::filesystem::path program = std::filesystem::absolute(argv[2]);
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "home");
    setenv("HOME", (root / "home").c_str(), 1);

    const auto trailing = run(program, root, { "tap", "1x", "2" });
    CHECK(trailing.status != 0);
    CHECK(trailing.errors.find("must be a number") != std::string::npos);

    const auto dotted = run(program, root, { "tap", "1", "2.5.6" });
    CHECK(dotted.status != 0);
    CHECK(dotted.errors.find("must be a number") != std::string::npos);

    const auto infinite = run(program, root, { "tap", "1e400", "2" });
    CHECK(infinite.status != 0);
    CHECK(infinite.errors.find("must be a number") != std::string::npos);

    const auto timeout_text = run(program, root, { "settle", "--timeout", "5s" });
    CHECK(timeout_text.status != 0);
    CHECK(timeout_text.errors.find("--timeout must be a number") != std::string::npos);

    const auto timeout_negative = run(program, root, { "settle", "--timeout", "-1" });
    CHECK(timeout_negative.status != 0);
    CHECK(timeout_negative.errors.find("--timeout must be a number") != std::string::npos);

    if (failures == 0)
        std::printf("CLI_NUMBERS_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
