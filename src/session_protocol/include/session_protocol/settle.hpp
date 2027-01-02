// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <string_view>

namespace emulator::protocol {

inline constexpr std::string_view springboard_started_line = "[boot] milestone=springboard-finished-startup";

[[nodiscard]] inline bool settle_is_stable(bool springboard_started, bool has_identity, std::int64_t quiet_ms,
    std::int64_t required_quiet_ms)
{
    return springboard_started && has_identity && quiet_ms >= required_quiet_ms;
}

}
