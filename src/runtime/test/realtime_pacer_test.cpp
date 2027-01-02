// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "runtime/realtime_pacer.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;
using Nanoseconds = std::chrono::nanoseconds;

constexpr std::uint64_t one_guest_second = 1'000'000'000ULL;
constexpr std::int64_t tolerance_nanoseconds = 60'000'000;

int failures = 0;

void expect(bool condition, const std::string& what)
{
    if (condition)
        return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

bool near(std::int64_t value, std::int64_t expected)
{
    return value >= expected - tolerance_nanoseconds &&
           value <= expected + tolerance_nanoseconds;
}

void one_guest_second_takes_the_scale_in_every_clock_path()
{
    for (const double scale : { 1.0, 10.0 }) {
        const emulator::RealtimePacer pacer { 0, scale };
        const auto expected = static_cast<std::int64_t>(scale * one_guest_second);
        const auto until_deadline = std::chrono::duration_cast<Nanoseconds>(
            pacer.host_deadline_for(one_guest_second) - Clock::now()).count();
        const auto delay = pacer.delay_until(one_guest_second).count();
        const auto label = " at scale " + std::to_string(scale);
        expect(near(until_deadline, expected),
            "host_deadline_for one guest second is the scale in host time" + label);
        expect(near(delay, expected),
            "delay_until one guest second is the scale in host time" + label);
    }
}

void guest_time_advances_at_one_over_the_scale()
{
    for (const double scale : { 1.0, 10.0 }) {
        const auto begin = Clock::now();
        const emulator::RealtimePacer pacer { 0, scale };
        std::this_thread::sleep_for(std::chrono::milliseconds { 200 });
        const auto allowed = static_cast<std::int64_t>(
            pacer.allowed_device_monotonic_time());
        const auto elapsed = std::chrono::duration_cast<Nanoseconds>(Clock::now() - begin).count();
        const auto expected = static_cast<std::int64_t>(static_cast<double>(elapsed) / scale);
        expect(allowed >= expected - 5'000'000 && allowed <= expected + 5'000'000,
            "the allowed guest time is the host time since the anchor over the scale, whatever the sleep took, at scale " +
                std::to_string(scale));
    }
}

void guest_time_never_runs_ahead_of_the_scale()
{
    const emulator::RealtimePacer pacer { 0, 10.0 };
    const auto allowed = pacer.allowed_device_monotonic_time();
    expect(allowed <= 50'000'000ULL,
        "a pacer at scale 10 allows no more than 50 guest ms in the first host instants");
}

}

int main()
{
    one_guest_second_takes_the_scale_in_every_clock_path();
    guest_time_advances_at_one_over_the_scale();
    guest_time_never_runs_ahead_of_the_scale();
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "realtime pacer: every clock path runs at the same scale\n";
    return 0;
}
