// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
#pragma once

#include "foundation/address_space.hpp"

#include <cstdint>

namespace emulator {

class Cpu;

struct GuestRangeReplacement {
    bool succeeded { };
    bool executable_unmapped { };
};

[[nodiscard]] bool overwrites_guest_range(std::uint32_t flags);
[[nodiscard]] GuestRangeReplacement replace_guest_range(
    AddressSpace& memory, std::uint32_t address, std::uint32_t size);
void invalidate_replaced_code(Cpu& cpu, std::uint32_t address, std::uint32_t size);

}
