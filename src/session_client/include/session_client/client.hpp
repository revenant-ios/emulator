// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Connect to running emulator sessions, start and stop them, and run the operations every client offers.

#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <sys/types.h>

#include "session_client/package.hpp"
#include "session_protocol/json.hpp"
#include "session_protocol/session_record.hpp"

namespace emulator::client {

using protocol::JsonValue;
using protocol::SessionRecord;

class ClientError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class RefusedError : public ClientError {
public:
    using ClientError::ClientError;
};

class Connection {
public:
    [[nodiscard]] static std::unique_ptr<Connection> open(
        const std::filesystem::path& socket, std::chrono::milliseconds timeout);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    [[nodiscard]] const JsonValue& hello() const;
    [[nodiscard]] JsonValue request(std::string_view command, std::chrono::milliseconds timeout);
    [[nodiscard]] std::optional<JsonValue> next_event(std::chrono::milliseconds timeout);
    [[nodiscard]] bool closed() const;

private:
    struct Impl;
    explicit Connection(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const std::vector<std::string>& operation_names();
[[nodiscard]] JsonValue operation_schema();
[[nodiscard]] JsonValue execute(Connection& connection, std::string_view operation,
    const JsonValue& arguments, std::chrono::milliseconds timeout);

[[nodiscard]] std::optional<SessionRecord> find_session(
    const std::filesystem::path& folder, std::string_view selector);

enum class EmulatorDialect { Revenant, ILEmu };

[[nodiscard]] EmulatorDialect dialect_from_name(std::string_view name);
[[nodiscard]] std::string_view dialect_name(EmulatorDialect dialect);

struct LaunchOptions {
    EmulatorDialect dialect { EmulatorDialect::Revenant };
    std::filesystem::path supervisor_program;
    std::filesystem::path emulator_program;
    std::string release;
    std::string device;
    std::filesystem::path firmware_rootfs;
    std::filesystem::path runs_folder;
    std::filesystem::path sessions_folder;
    std::filesystem::path cache_folder;
    std::string label;
    int time_dilation { 1 };
    std::string network { "host" };
    std::string graphics { "software" };
    std::string boot_arguments;
    std::filesystem::path installer_program;
    std::optional<int> setup_version;
};

struct LaunchResult {
    pid_t pid { 0 };
    std::filesystem::path run_folder;
    std::filesystem::path log_file;
};

[[nodiscard]] LaunchResult launch_session(const LaunchOptions& options);
std::size_t reap_spawned_supervisors();
void check_control_text(std::string_view name, std::string_view text);
std::vector<std::uint8_t> capture_screenshot(Connection& connection, const std::filesystem::path& folder,
    std::chrono::milliseconds timeout);

struct StartedSession {
    SessionRecord record;
    std::filesystem::path run_folder;
};

[[nodiscard]] StartedSession start_session(const LaunchOptions& options, std::chrono::milliseconds timeout, bool unlock);
void unlock_after_boot(const SessionRecord& record, std::chrono::milliseconds timeout);
[[nodiscard]] SessionRecord wait_for_announcement(const std::filesystem::path& sessions_folder,
    pid_t pid, std::chrono::milliseconds timeout);
void stop_session(const SessionRecord& record, std::chrono::milliseconds timeout);

struct GuestAnswer {
    bool ok { false };
    std::vector<std::string> details;
    std::string error;
    std::string output;
};

struct InstallResult {
    PackageInfo package;
    std::string installed_path;
    GuestAnswer answer;
};

[[nodiscard]] InstallResult install_package(const SessionRecord& session,
    const std::filesystem::path& package, std::chrono::milliseconds timeout);
struct InstalledApplication {
    std::string bundle_identifier;
    std::string type;
    std::string path;
    std::string name;
    bool deletable { false };
};

[[nodiscard]] std::vector<InstalledApplication> installed_applications(const SessionRecord& session,
    std::string_view application_type, std::chrono::milliseconds timeout);
[[nodiscard]] std::optional<int> setup_version_of(const std::filesystem::path& rootfs);
[[nodiscard]] std::optional<int> setup_version_in(const std::vector<std::uint8_t>& data);
[[nodiscard]] GuestAnswer launch_application(const SessionRecord& session, std::string_view bundle_identifier,
    std::chrono::milliseconds timeout);
[[nodiscard]] GuestAnswer quit_application(const SessionRecord& session, std::string_view bundle_identifier,
    std::chrono::milliseconds timeout);
[[nodiscard]] GuestAnswer delete_application(const SessionRecord& session, std::string_view bundle_identifier,
    std::chrono::milliseconds timeout);

struct DeviceState {
    std::string front;
    bool locked { false };
    bool passcode { false };
};

[[nodiscard]] std::optional<DeviceState> device_state(const SessionRecord& session, std::chrono::milliseconds timeout);

enum class FirmwareState { NotDownloaded, Downloading, Installed };

struct Firmware {
    std::string device;
    std::string release;
    std::string build;
    FirmwareState state { FirmwareState::Installed };
    std::filesystem::path rootfs;
    std::uintmax_t bytes { 0 };
    std::uintmax_t download_bytes { 0 };
    bool owned_by_application { false };
    bool startable { false };
};

[[nodiscard]] std::filesystem::path application_firmware_folder(
    const std::optional<std::filesystem::path>& override_folder = std::nullopt);
[[nodiscard]] std::vector<Firmware> installed_firmware(
    const std::optional<std::filesystem::path>& application_folder = std::nullopt);
[[nodiscard]] std::filesystem::path firmware_rootfs(const std::string& device,
    const std::string& release, const std::optional<std::filesystem::path>& application_folder = std::nullopt);

[[nodiscard]] std::vector<std::string> list_devices(const std::filesystem::path& emulator_program);
void mark_startable(std::vector<Firmware>& firmware, const std::filesystem::path& emulator_program);
[[nodiscard]] std::optional<std::string> capture_output(const std::filesystem::path& program,
    const std::vector<std::string>& arguments);

struct DeviceName {
    std::string identifier;
    std::string name;
    std::string family;
};

[[nodiscard]] const std::vector<DeviceName>& known_device_names();
[[nodiscard]] std::string device_display_name(std::string_view identifier);

struct Settings {
    EmulatorDialect dialect { EmulatorDialect::Revenant };
    int time_dilation { 1 };
    std::string network { "host" };
    std::string graphics { "software" };
    std::filesystem::path cache_folder;
    std::optional<std::filesystem::path> emulator_program;
};

[[nodiscard]] Settings load_settings(const std::filesystem::path& file);
void save_settings(const std::filesystem::path& file, const Settings& settings);
[[nodiscard]] std::uintmax_t folder_bytes(const std::filesystem::path& folder);
[[nodiscard]] std::filesystem::path default_settings_file();
[[nodiscard]] std::filesystem::path executable_folder();
[[nodiscard]] std::filesystem::path bundled_helper_folder();
[[nodiscard]] std::filesystem::path bundled_emulator_program();
[[nodiscard]] std::filesystem::path bundled_supervisor_program();
[[nodiscard]] std::filesystem::path bundled_installer_program();

}
