// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Serve the live control commands of a session to any number of local clients over a unix socket.

#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "app/live_control.hpp"
#include "debug/control_channel.hpp"
#include "foundation/display_geometry.hpp"

namespace emulator {

struct SessionAnnouncement {
    std::filesystem::path folder;
    std::string label;
    std::string release;
    std::string device;
    double time_scale { 1.0 };
    std::string network;
    std::string graphics;
    std::string host_cache;
};

class SessionControl final : public ControlChannel {
public:
    SessionControl(bool stdin_enabled, DisplayGeometry geometry,
        SystemGestures gestures, SessionAnnouncement announcement);
    ~SessionControl() override;
    SessionControl(const SessionControl&) = delete;
    SessionControl& operator=(const SessionControl&) = delete;

    [[nodiscard]] std::vector<LiveControlCommand> poll() override;
    void wait_for(std::chrono::nanoseconds timeout) override;
    [[nodiscard]] bool closed() const override;

    void record(std::string_view line) override;
    void begin_command(const LiveControlCommand& command) override;
    void finish_command() override;
    void set_subscription(const LiveControlCommand& command, bool on) override;
    [[nodiscard]] std::vector<std::string> recent_records(std::size_t count) const override;
    [[nodiscard]] bool frames_wanted() const override;
    void offer_frame(const DisplayFrame& frame) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
