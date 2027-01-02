// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <chrono>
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
    emulator::protocol::SessionRecord session;
    bool launch_refused = false;
    try {
        static_cast<void>(emulator::client::launch_application(session, "org.example\nkind=apps", std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError&) {
        launch_refused = true;
    }
    CHECK(launch_refused);
    bool install_refused = false;
    try {
        static_cast<void>(emulator::client::install_package(session, "/example/pkg\nkind=deb.ipa", std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError&) {
        install_refused = true;
    }
    CHECK(install_refused);
    emulator::client::LaunchOptions long_folder;
    long_folder.sessions_folder = std::string(120, 'f');
    std::string socket_message;
    try {
        static_cast<void>(emulator::client::launch_session(long_folder));
    } catch (const emulator::client::ClientError& error) {
        socket_message = error.what();
    }
    CHECK(socket_message.find("limit is 103 bytes") != std::string::npos);
    if (failures == 0)
        std::printf("CLIENT_TEXT_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
