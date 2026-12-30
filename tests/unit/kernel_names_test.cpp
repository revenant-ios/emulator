// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
#include "kernel/darwin_sysctl.hpp"

#include <cstdio>

int main()
{
    namespace sysctl = emulator::darwin::sysctl;
    const auto object = sysctl::resolve_name("kern.bootargs");
    if (!object || object->size != 2U) {
        std::fputs("kern.bootargs has no number\n", stderr);
        return 1;
    }
    const auto described =
        sysctl::describe_object(object->components[0], object->components[1]);
    if (!described || described->name != "kern.bootargs" ||
        described->format != "A" || (described->kind & 0xfU) != 3U ||
        (described->kind & 0x40000000U) != 0U) {
        std::fputs("kern.bootargs is no read-only string\n", stderr);
        return 1;
    }
    return 0;
}
