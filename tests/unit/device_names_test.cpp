// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <cstdio>
#include <set>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "device_names_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}

int main()
{
    using emulator::client::device_display_name;
    using emulator::client::known_device_names;

    CHECK(device_display_name("iPhone4,1") == "iPhone 4S");
    CHECK(device_display_name("iPhone3,1") == "iPhone 4");
    CHECK(device_display_name("iPad2,1") == "iPad 2");
    CHECK(device_display_name("iPhone5,1") == "iPhone 5");
    CHECK(device_display_name("iPhone9,9") == "iPhone9,9");

    std::set<std::string> identifiers;
    for (const auto& device : known_device_names()) {
        CHECK(!device.name.empty());
        CHECK(!device.family.empty());
        identifiers.insert(device.identifier);
    }
    CHECK(identifiers.size() == known_device_names().size());
    for (const auto* emulated : {"iPhone1,1", "iPhone1,2", "iPhone2,1", "iPhone3,1", "iPhone4,1",
             "iPod1,1", "iPod2,1", "iPod4,1", "iPad1,1", "iPad2,1"}) {
        CHECK(identifiers.contains(emulated));
    }

    if (failures != 0) {
        std::fprintf(stderr, "device_names_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("device_names_test: passed\n");
    return 0;
}
