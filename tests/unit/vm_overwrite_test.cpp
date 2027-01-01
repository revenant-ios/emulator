// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
#include "foundation/address_space.hpp"
#include "foundation/file_page_cache.hpp"
#include "kernel/guest_vm_range.hpp"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

using namespace emulator;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "vm_overwrite_test.cpp:%d: check failed: %s\n", line,
        expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

constexpr std::uint32_t overwrite = 0x00004000U;
constexpr std::uint32_t anywhere = 0x00000001U;
constexpr auto read_write = MemoryPermission::Read | MemoryPermission::Write;

}

int main()
{
    CHECK(overwrites_guest_range(overwrite));
    CHECK(!overwrites_guest_range(0U));
    CHECK(!overwrites_guest_range(overwrite | anywhere));

    {
        AddressSpace memory;
        CHECK(memory.map(0x10000U, 0x2000U, read_write));
        CHECK(memory.write8(0x10000U, std::uint8_t { 7U }));
        const auto replaced = replace_guest_range(memory, 0x10000U, 0x2000U);
        CHECK(replaced.succeeded);
        CHECK(!replaced.executable_unmapped);
        CHECK(!memory.mapped(0x10000U, 1U));
        CHECK(memory.map(0x10000U, 0x2000U, read_write));
        CHECK(memory.read8(0x10000U, MemoryPermission::Read) ==
              std::optional<std::uint8_t> { 0U });
    }

    {
        AddressSpace memory;
        const auto replaced = replace_guest_range(memory, 0x20000U, 0x1000U);
        CHECK(replaced.succeeded);
        CHECK(!replaced.executable_unmapped);
        CHECK(memory.map(0x20000U, 0x1000U, read_write));
    }

    {
        AddressSpace memory;
        CHECK(memory.map(0x31000U, 0x1000U, read_write));
        const auto replaced = replace_guest_range(memory, 0x30000U, 0x3000U);
        CHECK(replaced.succeeded);
        CHECK(!memory.mapped(0x31000U, 1U));
        CHECK(memory.map(0x30000U, 0x3000U, read_write));
        CHECK(memory.mapped(0x32000U, 1U));
    }

    {
        AddressSpace memory;
        CHECK(memory.map(0x40000U, 0x1000U,
            MemoryPermission::Read | MemoryPermission::Execute));
        const auto replaced = replace_guest_range(memory, 0x40000U, 0x1000U);
        CHECK(replaced.succeeded);
        CHECK(replaced.executable_unmapped);
    }

    {
        AddressSpace memory;
        CHECK(memory.map(0x50000U, 0x1000U, read_write));
        std::vector<std::shared_ptr<GuestPageBacking>> pages {
            std::make_shared<GuestPageBacking>()
        };
        CHECK(!memory.map_page_backings(0x50000U, 0x1000U, read_write,
            pages, AddressSpace::PageMappingMode::Shared));
        CHECK(replace_guest_range(memory, 0x50000U, 0x1000U).succeeded);
        CHECK(memory.map_page_backings(0x50000U, 0x1000U, read_write,
            pages, AddressSpace::PageMappingMode::Shared));
        CHECK(memory.mapped(0x50000U, 0x1000U));
    }

    if (failures == 0)
        std::puts("vm_overwrite_test: ok");
    return failures == 0 ? 0 : 1;
}
