// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Write headless display frames atomically to image files.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <vector>

namespace emulator {

struct DisplayFrame;

[[nodiscard]] std::vector<std::uint8_t> encode_frame_png(const DisplayFrame& frame);

class FrameFilePresenter {
public:
    explicit FrameFilePresenter(std::filesystem::path path);

    void present(const DisplayFrame& frame);
    void set_enabled(bool enabled) noexcept;
    bool enabled() const noexcept;

private:
    std::filesystem::path path_;
    std::mutex mutex_;
    std::atomic_bool enabled_ { true };
};

}
