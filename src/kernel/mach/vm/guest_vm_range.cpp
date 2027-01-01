// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
#include "kernel/guest_vm_range.hpp"

#include "foundation/cpu.hpp"
#include "kernel/darwin_abi.hpp"

#include <algorithm>

namespace emulator {

bool overwrites_guest_range(std::uint32_t flags)
{
    return (flags & darwin::mach::vm_flags_overwrite) != 0U &&
           (flags & darwin::mach::vm_flags_anywhere) == 0U;
}

GuestRangeReplacement replace_guest_range(
    AddressSpace& memory, std::uint32_t address, std::uint32_t size)
{
    const auto unmapped = memory.unmap_with_result(address, size);
    return { unmapped.succeeded, unmapped.executable_unmapped };
}

void invalidate_replaced_code(Cpu& cpu, std::uint32_t address, std::uint32_t size)
{
    constexpr std::uint64_t page_mask =
        static_cast<std::uint64_t>(AddressSpace::page_size - 1U);
    const auto first = static_cast<std::uint64_t>(address) & ~page_mask;
    const auto rounded_end =
        (static_cast<std::uint64_t>(address) + size + page_mask) & ~page_mask;
    const auto end =
        std::min<std::uint64_t>(rounded_end, std::uint64_t { 1 } << 32U);
    if (end > first)
        cpu.invalidate_cache_range(static_cast<std::uint32_t>(first),
            static_cast<std::size_t>(end - first));
}

}
