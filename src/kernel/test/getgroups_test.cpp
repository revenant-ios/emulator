// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "foundation/address_space.hpp"
#include "foundation/cpu.hpp"
#include "foundation/memory_permission.hpp"
#include "foundation/output.hpp"
#include "kernel/kernel.hpp"

#include <cstdint>
#include <cstdio>
#include <sstream>

using emulator::AddressSpace;
using emulator::CompatibilityKernel;
using emulator::Cpu;
using emulator::MemoryPermission;
using emulator::Output;

namespace {

constexpr std::uint32_t getgroups_number = 79U;
constexpr std::uint32_t bsd_svc = 0x80U;
constexpr std::uint32_t carry_flag = 1U << 29U;
constexpr std::uint32_t data_address = 0x1000'0000U;
constexpr std::uint32_t unmapped_address = 0x2000'0000U;
constexpr std::uint32_t untouched = 0xffff'ffffU;
constexpr std::uint32_t invalid_argument = 22U;
constexpr std::uint32_t bad_address = 14U;

int failures = 0;

void check(bool condition, const char* what)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
}

struct Machine {
    AddressSpace memory;
    std::ostringstream log;
    Output output { log };
    CompatibilityKernel kernel { memory, output };
    Dynarmic::ExclusiveMonitor monitor { 1U };
    Cpu cpu { 0, memory, monitor };

    Machine()
    {
        check(memory.map(data_address, AddressSpace::page_size,
                  MemoryPermission::Read | MemoryPermission::Write),
            "map the data page");
        check(memory.write32(data_address, untouched), "fill the first word");
        check(memory.write32(data_address + 4U, untouched),
            "fill the word after the first");
    }

    void call_getgroups(std::uint32_t capacity, std::uint32_t address)
    {
        cpu.registers()[12] = getgroups_number;
        cpu.registers()[0] = capacity;
        cpu.registers()[1] = address;
        kernel.dispatch(cpu, bsd_svc);
    }

    bool failed() const
    {
        return (cpu.cpsr() & carry_flag) != 0U;
    }

    std::uint32_t word(std::uint32_t address) const
    {
        return memory.read32(address).value_or(0U);
    }
};

void size_zero_asks_the_count_and_writes_nothing()
{
    Machine machine;
    machine.call_getgroups(0U, data_address);
    check(!machine.failed(), "getgroups with a size of 0 succeeds");
    check(machine.cpu.registers()[0] == 1U,
        "getgroups with a size of 0 returns the number of groups, 1");
    check(machine.word(data_address) == untouched,
        "getgroups with a size of 0 writes no group");
}

void enough_room_writes_the_effective_group()
{
    Machine machine;
    machine.call_getgroups(16U, data_address);
    check(!machine.failed(), "getgroups with room for the list succeeds");
    check(machine.cpu.registers()[0] == 1U,
        "getgroups with room for the list returns 1");
    check(machine.word(data_address) != untouched,
        "getgroups with room for the list writes the group");
    check(machine.word(data_address + 4U) == untouched,
        "getgroups writes only the group it lists");
}

void negative_size_is_invalid()
{
    Machine machine;
    machine.call_getgroups(0xffff'ffffU, data_address);
    check(machine.failed(), "getgroups with a negative size fails");
    check(machine.cpu.registers()[0] == invalid_argument,
        "getgroups with a negative size answers EINVAL");
    check(machine.word(data_address) == untouched,
        "getgroups with a negative size writes nothing");
}

void bad_address_is_refused()
{
    Machine machine;
    machine.call_getgroups(16U, unmapped_address);
    check(machine.failed(), "getgroups into an unmapped buffer fails");
    check(machine.cpu.registers()[0] == bad_address,
        "getgroups into an unmapped buffer answers EFAULT");
}

}

int main()
{
    size_zero_asks_the_count_and_writes_nothing();
    enough_room_writes_the_effective_group();
    negative_size_is_invalid();
    bad_address_is_refused();
    return failures == 0 ? 0 : 1;
}
