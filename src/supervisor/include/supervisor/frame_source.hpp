// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Read the latest frame of an emulator session from the file the emulator writes, as PNG or as raw pixels.

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace emulator::supervisor {

enum class FrameFormat { Png, SharedRaw };

struct EncodedFrame {
    std::uint32_t width { 0 };
    std::uint32_t height { 0 };
    std::vector<std::uint8_t> png;
};

class FrameSource {
public:
    FrameSource(std::filesystem::path path, FrameFormat format);

    [[nodiscard]] std::optional<std::uint64_t> identity() const;
    [[nodiscard]] std::optional<EncodedFrame> encode() const;

private:
    std::filesystem::path path_;
    FrameFormat format_;
};

[[nodiscard]] std::optional<FrameFormat> frame_format_from_name(const std::string& name);

}
