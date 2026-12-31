// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "app/live_control.hpp"

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "live_control_parse_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}

int main()
{
    using emulator::LiveControl;
    using emulator::LiveControlCommand;
    using emulator::LiveControlCommandKind;

    LiveControl control { -1 };

    auto single = [&](const std::string& line) {
        auto commands = control.parse_line(line);
        return commands.size() == 1 ? commands.front() : LiveControlCommand { };
    };

    CHECK(single("subscribe frames").kind == LiveControlCommandKind::Subscribe);
    CHECK(single("subscribe frames").message == "frames");
    CHECK(single("subscribe frames").rate == 5);
    CHECK(single("subscribe frames 30").rate == 30);
    CHECK(single("subscribe frames 1").rate == 1);
    CHECK(single("subscribe log").kind == LiveControlCommandKind::Subscribe);
    CHECK(single("subscribe log").message == "log");
    CHECK(single("unsubscribe frames").kind == LiveControlCommandKind::Unsubscribe);
    CHECK(single("unsubscribe log").message == "log");
    CHECK(single("log").kind == LiveControlCommandKind::Log);
    CHECK(single("log").count == 100);
    CHECK(single("log 512").count == 512);
    CHECK(single("log 1").count == 1);

    CHECK(single("subscribe frames 0").kind == LiveControlCommandKind::Error);
    CHECK(single("subscribe frames 31").kind == LiveControlCommandKind::Error);
    CHECK(single("subscribe frames x").kind == LiveControlCommandKind::Error);
    CHECK(single("subscribe frames 5 6").kind == LiveControlCommandKind::Error);
    CHECK(single("subscribe").kind == LiveControlCommandKind::Error);
    CHECK(single("subscribe video").kind == LiveControlCommandKind::Error);
    CHECK(single("subscribe log 2").kind == LiveControlCommandKind::Error);
    CHECK(single("unsubscribe frames 5").kind == LiveControlCommandKind::Error);
    CHECK(single("log 0").kind == LiveControlCommandKind::Error);
    CHECK(single("log 513").kind == LiveControlCommandKind::Error);
    CHECK(single("log -1").kind == LiveControlCommandKind::Error);
    CHECK(single("log 2 3").kind == LiveControlCommandKind::Error);

    CHECK(single("status").kind == LiveControlCommandKind::Status);
    CHECK(single("snapshot screen.png").kind == LiveControlCommandKind::Snapshot);
    CHECK(single("tap 10 20").kind == LiveControlCommandKind::Gesture);
    CHECK(single("tap 10 20").gesture.size() == 2);
    CHECK(single("tap 400 20").kind == LiveControlCommandKind::Error);
    CHECK(single("touch down 10 20").kind == LiveControlCommandKind::Touch);
    CHECK(single("button home down").kind == LiveControlCommandKind::Button);
    CHECK(single("hold lock 500").kind == LiveControlCommandKind::ButtonHold);
    CHECK(single("unlock").kind == LiveControlCommandKind::Gesture);
    CHECK(single("unlock").wake_display);
    CHECK(single("ps launchd").message == "launchd");
    CHECK(single("threads 1").kind == LiveControlCommandKind::Threads);
    CHECK(single("threads").kind == LiveControlCommandKind::Error);
    CHECK(single("quit").kind == LiveControlCommandKind::Quit);
    CHECK(control.parse_line("# comment").empty());
    CHECK(control.parse_line("").empty());
    CHECK(control.parse_line("   ").empty());

    if (failures != 0) {
        std::fprintf(stderr, "live_control_parse_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("live_control_parse_test: passed\n");
    return 0;
}
