// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_protocol/file_io.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "file_io_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: file_io_test FOLDER\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const auto file = root / "record.json";
    const std::string text = "{\"id\":\"1\"}\n";
    emulator::protocol::write_file_checked(file, text);
    std::ifstream input { file, std::ios::binary };
    const std::string read_back { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    CHECK(read_back == text);

    emulator::protocol::write_file_checked(file, "short");
    std::ifstream again { file, std::ios::binary };
    const std::string shorter { std::istreambuf_iterator<char> { again }, std::istreambuf_iterator<char> { } };
    CHECK(shorter == "short");

    bool threw = false;
    try {
        emulator::protocol::write_file_checked(root / "missing-folder" / "x", "data");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);

    if (failures == 0)
        std::printf("FILE_IO_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
