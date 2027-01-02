// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <set>
#include <sstream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "spawn_descriptors_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}

int main()
{
    const int leaked = ::fcntl(::open("/dev/null", O_RDONLY), F_DUPFD, 40);
    CHECK(leaked >= 40);
    const auto listing = emulator::client::capture_output("/bin/ls", { "/dev/fd" });
    CHECK(listing.has_value());
    std::set<std::string> descriptors;
    std::istringstream words { listing.value_or(std::string { }) };
    for (std::string word; words >> word;)
        descriptors.insert(word);
    CHECK(descriptors.contains("0"));
    CHECK(!descriptors.contains(std::to_string(leaked)));
    if (failures == 0)
        std::printf("SPAWN_DESCRIPTORS_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
