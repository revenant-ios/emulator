// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_protocol/json.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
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
    std::fprintf(stderr, "mcp_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

const JsonValue* field(const JsonValue* value, const char* key)
{
    return value ? value->find(key) : nullptr;
}

int code_of(const JsonValue& reply)
{
    const auto* error = field(&reply, "error");
    const auto* code = field(error, "code");
    return code && code->as_number() ? static_cast<int>(*code->as_number()) : 0;
}

std::string id_of(const JsonValue& reply)
{
    const auto* id = field(&reply, "id");
    return id ? id->dump() : std::string { "<none>" };
}

}

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: mcp_test FOLDER REVENANT_EMULATOR\n");
        return 2;
    }
    const std::filesystem::path root = std::filesystem::absolute(argv[1]);
    const std::filesystem::path program = std::filesystem::absolute(argv[2]);
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "home");
    setenv("HOME", (root / "home").c_str(), 1);

    const auto requests = root / "requests.jsonl";
    const auto replies = root / "replies.jsonl";
    {
        std::ofstream input { requests };
        input << R"({"jsonrpc":"2.0","id":1,"method":"initialize"})" << '\n'
              << R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})" << '\n'
              << R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"no_such_tool","arguments":{}}})" << '\n'
              << R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"arguments":{}}})" << '\n'
              << R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"tap","arguments":{"x":1,"y":2}}})" << '\n'
              << R"({"jsonrpc":"2.0","id":6,"method":"no/such/method"})" << '\n'
              << "this is not json\n"
              << R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"list_sessions","arguments":{}}})" << '\n';
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, requests.c_str(), O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, replies.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&actions, 2, (root / "errors.txt").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    std::string program_text = program.string();
    std::string mode = "mcp";
    std::vector<char*> arguments { program_text.data(), mode.data(), nullptr };
    pid_t child = 0;
    if (posix_spawn(&child, program_text.c_str(), &actions, nullptr, arguments.data(), environ) != 0) {
        std::fprintf(stderr, "mcp_test: cannot start %s\n", program_text.c_str());
        return 1;
    }
    posix_spawn_file_actions_destroy(&actions);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }

    std::vector<JsonValue> answers;
    std::ifstream output { replies };
    for (std::string line; std::getline(output, line);) {
        const auto parsed = JsonValue::parse(line);
        if (parsed && parsed->is_object())
            answers.push_back(*parsed);
    }
    CHECK(answers.size() == 8);
    if (answers.size() == 8) {
        CHECK(field(&answers[0], "result") && field(field(&answers[0], "result"), "protocolVersion"));
        const auto* tools = field(field(&answers[1], "result"), "tools");
        bool listed_tap = false;
        bool listed_list_sessions = false;
        if (tools && tools->as_array()) {
            for (const auto& tool : *tools->as_array()) {
                const auto* name = field(&tool, "name");
                listed_tap = listed_tap || (name && name->as_string() && *name->as_string() == "tap");
                listed_list_sessions = listed_list_sessions || (name && name->as_string() && *name->as_string() == "list_sessions");
            }
        }
        CHECK(listed_tap);
        CHECK(listed_list_sessions);
        CHECK(id_of(answers[2]) == "3");
        CHECK(code_of(answers[2]) == -32602);
        CHECK(field(&answers[2], "result") == nullptr);
        CHECK(id_of(answers[3]) == "4");
        CHECK(code_of(answers[3]) == -32602);
        CHECK(id_of(answers[4]) == "5");
        CHECK(field(&answers[4], "error") == nullptr);
        const auto* is_error = field(field(&answers[4], "result"), "isError");
        CHECK(is_error && is_error->as_bool() == true);
        CHECK(id_of(answers[5]) == "6");
        CHECK(code_of(answers[5]) == -32601);
        CHECK(code_of(answers[6]) == -32700);
        CHECK(field(&answers[7], "result") && field(&answers[7], "error") == nullptr);
    }

    if (failures == 0)
        std::printf("MCP_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
