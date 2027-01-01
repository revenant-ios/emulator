// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "app/live_control.hpp"

#include <unistd.h>

#include <cstdio>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "live_control_eof_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}

int main()
{
    int pipe_descriptors[2];
    if (::pipe(pipe_descriptors) != 0) {
        std::fprintf(stderr, "live_control_eof_test: no pipe\n");
        return 1;
    }
    const char command[] = "status\n";
    CHECK(::write(pipe_descriptors[1], command, sizeof command - 1) == static_cast<ssize_t>(sizeof command - 1));
    ::close(pipe_descriptors[1]);

    emulator::LiveControl control { pipe_descriptors[0] };
    std::vector<emulator::LiveControlCommandKind> kinds;
    for (int attempt = 0; attempt < 8 && !control.closed(); ++attempt) {
        for (const auto& command_value : control.poll())
            kinds.push_back(command_value.kind);
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        for (const auto& command_value : control.poll())
            kinds.push_back(command_value.kind);
    }

    CHECK(control.closed());
    CHECK(kinds.size() == 2);
    if (kinds.size() == 2) {
        CHECK(kinds[0] == emulator::LiveControlCommandKind::Status);
        CHECK(kinds[1] == emulator::LiveControlCommandKind::Quit);
    }
    ::close(pipe_descriptors[0]);
    if (failures == 0)
        std::printf("LIVE_CONTROL_EOF_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
