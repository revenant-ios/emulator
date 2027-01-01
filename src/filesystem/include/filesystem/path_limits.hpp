// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace emulator::hfs {

enum class PathKind : std::size_t {
    Volume,
    DeviceDirectory,
    Device,
    Stream,
};

[[nodiscard]] constexpr std::optional<std::uint32_t> path_limit(
    PathKind kind, std::uint32_t name)
{
    using Limit = std::optional<std::uint32_t>;
    constexpr auto none = std::nullopt;
    constexpr std::uint32_t posix = 200112;
    constexpr std::uint32_t pipe_buffer = 6;
    constexpr std::array<std::array<Limit, 3>, 19> specific { {
        { none, none, none },
        { 32767, 32767, 32767 },
        { none, none, 1024 },
        { none, none, 1024 },
        { 255, 31, none },
        { 1024, 127, none },
        { 512, none, 512 },
        { posix, posix, posix },
        { posix, 0, none },
        { none, none, 255 },
        { 255, none, none },
        { 1, 1, none },
        { 1, 1, none },
        { 1, 0, 0 },
        { 0, 0, 0 },
        { 1, 1, 1 },
        { 1, 1, 1 },
        { 1, 1, 1 },
        { 64, none, none },
    } };
    constexpr std::array<std::uint32_t, 8> common { 0, 4096, 65536, 4096, 4096,
        255, 0, 18 };
    if (kind == PathKind::Stream)
        return name == pipe_buffer ? Limit { 512 } : none;
    if (name < specific.size())
        return specific[name][static_cast<std::size_t>(kind)];
    if (name - specific.size() < common.size())
        return common[name - specific.size()];
    return none;
}

}
