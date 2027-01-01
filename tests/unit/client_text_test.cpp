// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "client_text_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

bool refused(const std::string& text)
{
    try {
        emulator::client::check_control_text("argument", text);
    } catch (const emulator::client::ClientError&) {
        return true;
    }
    return false;
}

}

int main()
{
    CHECK(!refused("com.example.app"));
    CHECK(!refused("/Applications/Example.app/Example"));
    CHECK(refused("x\nhome"));
    CHECK(refused("x\rhome"));
    CHECK(refused("tab\there"));
    CHECK(refused(std::string { "nul\0inside", 10 }));
    CHECK(refused("delete\x7f"));
    if (failures == 0)
        std::printf("CLIENT_TEXT_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
