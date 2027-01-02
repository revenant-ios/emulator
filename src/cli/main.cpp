// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Command-line client of the emulator sessions: list, start, stop and act on sessions, and serve them to agents.

#include "cli/mcp.hpp"
#include "session_client/client.hpp"
#include "session_client/firmware_download.hpp"
#include "session_client/package.hpp"
#include "session_protocol/session_registry.hpp"

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using emulator::client::ClientError;
using emulator::client::Connection;
using emulator::protocol::JsonValue;
using emulator::protocol::SessionRecord;

constexpr int exit_ok = 0;
constexpr int exit_failed = 1;
constexpr int exit_usage = 2;
constexpr int exit_no_session = 3;
constexpr int exit_timeout = 4;
constexpr int exit_system = 5;

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Arguments {
    std::vector<std::string> positional;
    std::map<std::string, std::string> options;
    std::vector<std::string> flags;

    [[nodiscard]] bool flag(const std::string& name) const
    {
        for (const auto& item : flags) {
            if (item == name)
                return true;
        }
        return false;
    }
    [[nodiscard]] std::optional<std::string> option(const std::string& name) const
    {
        const auto found = options.find(name);
        if (found == options.end())
            return std::nullopt;
        return found->second;
    }
};

const std::vector<std::string> value_options {
    "--session", "--sessions-folder", "--timeout", "--count", "--hold-ms", "--duration-ms", "--steps",
    "--label", "--device", "--firmware", "--rootfs", "--time-dilation", "--network", "--graphics",
    "--cache-folder", "--application-folder", "--emulator", "--dialect", "--firmware-folder", "--for", "--timeout-ms",
    "--boot-args", "--setup-version",
};

Arguments parse_arguments(int argc, char** argv, int first)
{
    Arguments result;
    for (int index = first; index < argc; ++index) {
        const std::string item = argv[index];
        if (item == "--json" || item == "--follow" || item == "--keep-locked") {
            result.flags.push_back(item);
        } else if (item.starts_with("--")) {
            bool known = false;
            for (const auto& option : value_options) {
                if (option == item)
                    known = true;
            }
            if (!known)
                throw UsageError { "unknown option " + item };
            if (index + 1 >= argc)
                throw UsageError { item + " needs a value" };
            result.options[item] = argv[++index];
        } else {
            result.positional.push_back(item);
        }
    }
    return result;
}

std::optional<double> parse_number(const std::string& text)
{
    if (text.empty() || std::isspace(static_cast<unsigned char>(text.front())))
        return std::nullopt;
    char* end = nullptr;
    const auto value = std::strtod(text.c_str(), &end);
    if (end != text.c_str() + text.size() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

double number_argument(const std::string& name, const std::string& text, double minimum, double maximum)
{
    const auto value = parse_number(text);
    if (!value || *value < minimum || *value > maximum) {
        throw UsageError { name + " must be a number from " + std::to_string(minimum) + " to " + std::to_string(maximum) +
            ", not " + text };
    }
    return *value;
}

std::int64_t integer_argument(const std::string& name, const std::string& text, std::int64_t minimum, std::int64_t maximum)
{
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc { } || end != text.data() + text.size() || value < minimum || value > maximum) {
        throw UsageError { name + " must be a whole number from " + std::to_string(minimum) + " to " +
            std::to_string(maximum) + ", not " + text };
    }
    return value;
}

std::chrono::milliseconds timeout_of(const Arguments& arguments, std::int64_t default_seconds)
{
    if (const auto value = arguments.option("--timeout")) {
        const auto seconds = number_argument("--timeout", *value, 0.001, 86400.0);
        return std::chrono::milliseconds { static_cast<std::int64_t>(seconds * 1000.0) };
    }
    return std::chrono::milliseconds { default_seconds * 1000 };
}

std::filesystem::path sessions_folder_of(const Arguments& arguments)
{
    if (const auto value = arguments.option("--sessions-folder"))
        return *value;
    return emulator::protocol::default_sessions_folder();
}

SessionRecord select_session(const Arguments& arguments)
{
    const auto selector = arguments.option("--session").value_or("");
    const auto found = emulator::client::find_session(sessions_folder_of(arguments), selector);
    if (!found)
        throw ClientError { selector.empty() ? "no session is running" : "no session matches " + selector };
    return *found;
}

void print_json(const JsonValue& value)
{
    std::cout << value.dump() << '\n';
}

int report_reply(const JsonValue& reply, bool json)
{
    if (json) {
        print_json(reply);
    } else if (const auto* records = reply.find("records"); records && records->as_array()) {
        for (const auto& record : *records->as_array()) {
            if (record.as_string())
                std::cout << *record.as_string() << '\n';
        }
    }
    const auto* ok = reply.find("ok");
    if (ok && ok->as_bool() == true)
        return exit_ok;
    const auto* error = reply.find("error");
    std::cerr << "error: " << (error && error->as_string() ? *error->as_string() : std::string { "the session refused the command" }) << '\n';
    return exit_failed;
}

JsonValue arguments_of(const Arguments& arguments, std::initializer_list<std::pair<const char*, const char*>> names)
{
    auto object = JsonValue::object();
    for (const auto& [option, key] : names) {
        if (const auto value = arguments.option(option)) {
            if (const auto number = parse_number(*value))
                object[key] = *number;
            else
                object[key] = *value;
        }
    }
    return object;
}

int run_operation(const std::string& operation, const Arguments& arguments, JsonValue args)
{
    const auto record = select_session(arguments);
    auto connection = Connection::open(record.socket, timeout_of(arguments, 10));
    const auto reply = emulator::client::execute(*connection, operation, args, timeout_of(arguments, 30));
    if (operation == "settle") {
        if (arguments.flag("--json"))
            print_json(reply);
        else
            std::cout << "settled\n";
        return exit_ok;
    }
    return report_reply(reply, arguments.flag("--json"));
}

int command_list(const Arguments& arguments)
{
    const auto sessions = emulator::protocol::list_sessions(sessions_folder_of(arguments));
    if (arguments.flag("--json")) {
        auto array = JsonValue::array();
        for (const auto& session : sessions)
            array.push_back(emulator::protocol::session_record_to_json(session));
        print_json(array);
        return exit_ok;
    }
    if (sessions.empty()) {
        std::cout << "no session is running\n";
        return exit_ok;
    }
    std::cout << "ID\tDEVICE\tRELEASE\tUPTIME-S\tLABEL\n";
    const auto now_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    for (const auto& session : sessions) {
        const auto uptime_seconds = now_ms > session.started_ms ? (now_ms - session.started_ms) / 1000U : 0U;
        std::cout << session.id << '\t' << session.device << " (" << emulator::client::device_display_name(session.device) << ")\t"
                  << session.release << '\t'
                  << uptime_seconds << '\t' << session.label << '\n';
    }
    return exit_ok;
}

int command_start(const Arguments& arguments)
{
    const auto firmware = arguments.option("--firmware").value_or("");
    std::filesystem::path rootfs;
    std::string release;
    std::string device = arguments.option("--device").value_or("");
    if (const auto explicit_rootfs = arguments.option("--rootfs")) {
        rootfs = *explicit_rootfs;
    } else if (!firmware.empty()) {
        const auto separator = firmware.find('/');
        if (separator == std::string::npos)
            throw UsageError { "--firmware takes DEVICE/RELEASE" };
        device = firmware.substr(0, separator);
        release = firmware.substr(separator + 1U);
        rootfs = emulator::client::firmware_rootfs(device, release,
            arguments.option("--firmware-folder")
                ? std::optional<std::filesystem::path> { *arguments.option("--firmware-folder") }
                : std::nullopt);
    } else {
        throw UsageError { "start needs --firmware DEVICE/RELEASE or --rootfs PATH" };
    }
    if (device.empty())
        throw UsageError { "start needs --device" };
    const auto sessions_folder = sessions_folder_of(arguments);
    auto settings = emulator::client::load_settings(emulator::client::default_settings_file());
    emulator::client::LaunchOptions options;
    options.supervisor_program = emulator::client::bundled_supervisor_program();
    options.emulator_program = arguments.option("--emulator")
        ? std::filesystem::path { *arguments.option("--emulator") }
        : settings.emulator_program.value_or(emulator::client::bundled_emulator_program());
    options.dialect = arguments.option("--dialect")
        ? emulator::client::dialect_from_name(*arguments.option("--dialect"))
        : settings.dialect;
    options.device = device;
    options.firmware_rootfs = rootfs;
    options.release = release;
    options.runs_folder = emulator::protocol::default_runs_folder();
    options.sessions_folder = sessions_folder;
    options.cache_folder = arguments.option("--cache-folder")
        ? std::filesystem::path { *arguments.option("--cache-folder") }
        : settings.cache_folder;
    options.label = arguments.option("--label").value_or("");
    if (const auto boot = arguments.option("--boot-args"))
        options.boot_arguments = *boot;
    if (const auto version = arguments.option("--setup-version"))
        options.setup_version = static_cast<int>(integer_argument("--setup-version", *version, 1, 65535));
    options.time_dilation = arguments.option("--time-dilation")
        ? static_cast<int>(integer_argument("--time-dilation", *arguments.option("--time-dilation"), 1, 16))
        : settings.time_dilation;
    options.network = arguments.option("--network").value_or(settings.network);
    options.graphics = arguments.option("--graphics").value_or(settings.graphics);
    const auto timeout = timeout_of(arguments, 300);
    const auto started = emulator::client::start_session(options, timeout, !arguments.flag("--keep-locked"));
    const auto& record = started.record;
    if (arguments.flag("--json")) {
        auto result = emulator::protocol::session_record_to_json(record);
        result["run_folder"] = started.run_folder.string();
        print_json(result);
    } else {
        std::cout << record.id << '\n';
    }
    return exit_ok;
}

int command_stop(const Arguments& arguments)
{
    const auto record = select_session(arguments);
    emulator::client::stop_session(record, timeout_of(arguments, 60));
    if (arguments.flag("--json")) {
        auto result = JsonValue::object();
        result["stopped"] = record.id;
        print_json(result);
    } else {
        std::cout << "stopped " << record.id << '\n';
    }
    return exit_ok;
}

int command_log(const Arguments& arguments)
{
    const auto record = select_session(arguments);
    auto connection = Connection::open(record.socket, timeout_of(arguments, 10));
    if (!arguments.flag("--follow")) {
        auto args = JsonValue::object();
        if (const auto count = arguments.option("--count"))
            args["count"] = static_cast<double>(integer_argument("--count", *count, 1, 512));
        return run_operation("log", arguments, args);
    }
    connection->request("subscribe log", timeout_of(arguments, 10));
    const auto duration = arguments.option("--for")
        ? std::chrono::milliseconds { static_cast<std::int64_t>(number_argument("--for", *arguments.option("--for"), 0.0, 86400.0) * 1000.0) }
        : std::chrono::milliseconds { 0 };
    const auto end = std::chrono::steady_clock::now() + duration;
    while (duration.count() == 0 || std::chrono::steady_clock::now() < end) {
        const auto event = connection->next_event(std::chrono::milliseconds { 200 });
        if (!event)
            continue;
        const auto* type = event->find("type");
        if (type && type->as_string() && *type->as_string() == "bye") {
            std::cerr << "the session has ended\n";
            return exit_ok;
        }
        if (type && type->as_string() && *type->as_string() == "closed") {
            std::cerr << "error: the connection to the session was lost; the session may still be running\n";
            return exit_system;
        }
        if (type && type->as_string() && *type->as_string() == "record" && event->find("text")->as_string()) {
            if (arguments.flag("--json"))
                print_json(*event);
            else
                std::cout << *event->find("text")->as_string() << '\n';
        }
    }
    return exit_ok;
}

std::string package_kind_name(emulator::client::PackageKind kind)
{
    switch (kind) {
    case emulator::client::PackageKind::Application:
        return "application";
    case emulator::client::PackageKind::Ipa:
        return "ipa";
    case emulator::client::PackageKind::Deb:
        return "deb";
    case emulator::client::PackageKind::Unknown:
        break;
    }
    return "unknown";
}

std::string encryption_text(const std::optional<bool>& encrypted)
{
    if (!encrypted)
        return "unknown";
    return *encrypted ? "yes" : "no";
}

emulator::client::PackageInfo package_argument(const Arguments& arguments)
{
    if (arguments.positional.size() != 1)
        throw UsageError { "takes one package: an .ipa file, a .deb file or an .app folder" };
    const auto info = emulator::client::inspect_package(arguments.positional.front());
    if (info.kind == emulator::client::PackageKind::Unknown)
        throw ClientError { "not an IPA, DEB or application folder: " + arguments.positional.front() };
    return info;
}

int command_inspect(const Arguments& arguments)
{
    const auto info = package_argument(arguments);
    if (arguments.flag("--json")) {
        auto object = JsonValue::object();
        object["kind"] = package_kind_name(info.kind);
        object["bundle_identifier"] = info.bundle_identifier;
        object["display_name"] = info.display_name;
        object["version"] = info.version;
        object["encrypted"] = info.encrypted ? JsonValue { *info.encrypted } : JsonValue { };
        print_json(object);
        return exit_ok;
    }
    std::cout << "kind: " << package_kind_name(info.kind) << '\n';
    if (!info.bundle_identifier.empty())
        std::cout << "bundle identifier: " << info.bundle_identifier << '\n';
    if (!info.display_name.empty())
        std::cout << "name: " << info.display_name << '\n';
    if (!info.version.empty())
        std::cout << "version: " << info.version << '\n';
    std::cout << "encrypted: " << encryption_text(info.encrypted) << '\n';
    return exit_ok;
}

void print_guest_failure(const std::string& error, const std::vector<std::string>& details)
{
    std::cerr << "error: " << (error.empty() ? "the guest installer failed" : error) << '\n';
    for (const auto& detail : details)
        std::cerr << "detail: " << detail << '\n';
}

int command_install(const Arguments& arguments)
{
    if (arguments.positional.size() != 1)
        throw UsageError { "install takes one package: an .ipa file, a .deb file or an .app folder" };
    const auto record = select_session(arguments);
    const auto result = emulator::client::install_package(record, arguments.positional.front(), timeout_of(arguments, 600));
    if (arguments.flag("--json")) {
        auto object = JsonValue::object();
        object["installed"] = result.answer.ok;
        object["bundle_identifier"] = result.package.bundle_identifier;
        object["path"] = result.installed_path;
        object["error"] = result.answer.error;
        auto details = JsonValue::array();
        for (const auto& line : result.answer.details)
            details.push_back(line);
        object["details"] = details;
        print_json(object);
        return result.answer.ok ? exit_ok : exit_failed;
    }
    if (!result.answer.ok) {
        print_guest_failure(result.answer.error, result.answer.details);
        return exit_failed;
    }
    std::cout << "installed " << result.package.bundle_identifier << " at " << result.installed_path << '\n';
    return exit_ok;
}

int report_guest_answer(const Arguments& arguments, const emulator::client::GuestAnswer& answer, const std::string& verb,
    const std::string& identifier)
{
    if (arguments.flag("--json")) {
        auto object = JsonValue::object();
        object[verb] = answer.ok;
        object["error"] = answer.error;
        print_json(object);
        return answer.ok ? exit_ok : exit_failed;
    }
    if (!answer.ok) {
        print_guest_failure(answer.error, answer.details);
        return exit_failed;
    }
    std::cout << verb << " " << identifier << '\n';
    return exit_ok;
}

int command_quit_app(const Arguments& arguments)
{
    if (arguments.positional.size() != 1)
        throw UsageError { "quit-app takes one bundle identifier" };
    const auto record = select_session(arguments);
    const auto answer = emulator::client::quit_application(record, arguments.positional.front(), timeout_of(arguments, 60));
    return report_guest_answer(arguments, answer, "quit", arguments.positional.front());
}

int command_delete_app(const Arguments& arguments)
{
    if (arguments.positional.size() != 1)
        throw UsageError { "delete-app takes one bundle identifier" };
    const auto record = select_session(arguments);
    const auto answer = emulator::client::delete_application(record, arguments.positional.front(), timeout_of(arguments, 120));
    return report_guest_answer(arguments, answer, "deleted", arguments.positional.front());
}

int command_launch(const Arguments& arguments)
{
    if (arguments.positional.size() != 1)
        throw UsageError { "launch takes one bundle identifier" };
    const auto record = select_session(arguments);
    const auto answer = emulator::client::launch_application(record, arguments.positional.front(), timeout_of(arguments, 120));
    if (arguments.flag("--json")) {
        auto object = JsonValue::object();
        object["launched"] = answer.ok;
        object["error"] = answer.error;
        print_json(object);
        return answer.ok ? exit_ok : exit_failed;
    }
    if (!answer.ok) {
        print_guest_failure(answer.error, answer.details);
        return exit_failed;
    }
    std::cout << "launched " << arguments.positional.front() << '\n';
    return exit_ok;
}

int command_apps(const Arguments& arguments)
{
    if (!arguments.positional.empty())
        throw UsageError { "apps takes no argument" };
    const auto record = select_session(arguments);
    std::vector<emulator::client::InstalledApplication> applications;
    for (const auto* type : { "System", "User" }) {
        const auto listed = emulator::client::installed_applications(record, type, timeout_of(arguments, 120));
        applications.insert(applications.end(), listed.begin(), listed.end());
    }
    if (arguments.flag("--json")) {
        auto array = JsonValue::array();
        for (const auto& application : applications) {
            auto entry = JsonValue::object();
            entry["bundle_identifier"] = application.bundle_identifier;
            entry["type"] = application.type;
            entry["path"] = application.path;
            entry["name"] = application.name;
            entry["deletable"] = application.deletable;
            array.push_back(entry);
        }
        print_json(array);
        return exit_ok;
    }
    for (const auto& application : applications)
        std::cout << application.bundle_identifier << '\t' << application.type << '\t' << application.path << '\t' << application.name
                  << '\t' << (application.deletable ? "deletable" : "not-deletable") << '\n';
    return exit_ok;
}

int command_device_state(const Arguments& arguments)
{
    if (!arguments.positional.empty())
        throw UsageError { "device-state takes no argument" };
    const auto record = select_session(arguments);
    const auto state = emulator::client::device_state(record, timeout_of(arguments, 10));
    if (arguments.flag("--json")) {
        auto object = JsonValue::object();
        object["supported"] = state.has_value();
        if (state) {
            object["front"] = state->front;
            object["locked"] = state->locked;
            object["passcode"] = state->passcode;
        }
        print_json(object);
        return state ? exit_ok : exit_failed;
    }
    if (!state) {
        std::cerr << "error: the guest installer of this session does not report the device state\n";
        return exit_failed;
    }
    std::cout << "front=" << (state->front.empty() ? "none" : state->front) << '\n'
              << "locked=" << (state->locked ? "yes" : "no") << '\n'
              << "passcode=" << (state->passcode ? "yes" : "no") << '\n';
    return exit_ok;
}

int command_devices(const Arguments& arguments)
{
    if (arguments.flag("--json")) {
        auto array = JsonValue::array();
        for (const auto& device : emulator::client::known_device_names()) {
            auto entry = JsonValue::object();
            entry["identifier"] = device.identifier;
            entry["name"] = device.name;
            entry["family"] = device.family;
            array.push_back(entry);
        }
        print_json(array);
        return exit_ok;
    }
    for (const auto& device : emulator::client::known_device_names())
        std::cout << device.identifier << '\t' << device.name << '\n';
    return exit_ok;
}

std::optional<std::filesystem::path> firmware_folder_of(const Arguments& arguments)
{
    if (const auto folder = arguments.option("--firmware-folder"))
        return std::filesystem::path { *folder };
    return std::nullopt;
}

int command_firmware_list(const Arguments& arguments)
{
    auto firmware = emulator::client::firmware_catalog(emulator::client::firmware_recipes(), firmware_folder_of(arguments));
    emulator::client::mark_startable(firmware, emulator::client::bundled_emulator_program());
    for (auto& item : firmware) {
        if (item.state == emulator::client::FirmwareState::Installed)
            item.bytes = emulator::client::folder_bytes(item.rootfs.parent_path());
    }
    if (arguments.flag("--json")) {
        auto array = JsonValue::array();
        for (const auto& item : firmware)
            array.push_back(emulator::client::firmware_json(item));
        print_json(array);
        return exit_ok;
    }
    for (const auto& item : firmware) {
        std::cout << item.device << " (" << emulator::client::device_display_name(item.device) << ")\t"
                  << item.release << '\t' << emulator::client::firmware_state_name(item.state) << '\t';
        if (item.state == emulator::client::FirmwareState::NotDownloaded)
            std::cout << '-';
        else
            std::cout << item.bytes;
        std::cout << '\n';
    }
    return exit_ok;
}

int command_firmware_download(const Arguments& arguments)
{
    const auto target = arguments.positional.size() == 2 ? arguments.positional[1] : std::string { };
    const auto separator = target.find('/');
    if (separator == std::string::npos || separator == 0 || separator + 1U == target.size())
        throw UsageError { "firmware download takes DEVICE/RELEASE" };
    const auto device = target.substr(0, separator);
    const auto release = target.substr(separator + 1U);
    emulator::client::FirmwareDownloadOptions options;
    options.application_folder = firmware_folder_of(arguments);
    int last_percent = -1;
    options.progress = [&](const emulator::client::FirmwareDownloadProgress& progress) {
        const auto percent = progress.bytes_total > 0
            ? static_cast<int>(progress.bytes_done * 100U / progress.bytes_total) : 0;
        if (percent != last_percent) {
            last_percent = percent;
            std::fprintf(stderr, "downloading %s iOS %s: %ju of %ju bytes (%d%%)\n", device.c_str(), release.c_str(),
                static_cast<std::uintmax_t>(progress.bytes_done), static_cast<std::uintmax_t>(progress.bytes_total), percent);
        }
        return false;
    };
    const auto result = emulator::client::download_firmware(device, release, options);
    if (arguments.flag("--json")) {
        auto object = JsonValue::object();
        object["device"] = device;
        object["release"] = release;
        object["status"] = std::string { emulator::client::download_status_name(result.status) };
        object["message"] = result.message;
        object["rootfs"] = result.rootfs.string();
        print_json(object);
    } else {
        std::cout << result.message << '\n';
    }
    switch (result.status) {
    case emulator::client::FirmwareDownloadStatus::Installed:
        return exit_ok;
    case emulator::client::FirmwareDownloadStatus::Failed:
        return exit_system;
    case emulator::client::FirmwareDownloadStatus::Cancelled:
    case emulator::client::FirmwareDownloadStatus::Refused:
        return exit_failed;
    }
    return exit_system;
}

void usage()
{
    std::cerr <<
        "usage: revenant-emulator COMMAND [options]\n"
        "  list [--json]\n"
        "  start (--firmware DEVICE/RELEASE | --rootfs PATH) [--device ID] [--label TEXT]\n"
        "        [--time-dilation 1..16] [--network host|isolated|loopback] [--graphics software|vulkan|auto]\n"
        "        [--cache-folder DIR] [--boot-args ARGUMENTS] [--setup-version N] [--timeout SECONDS] [--json]\n"
        "  stop [--session SEL] [--timeout SECONDS]\n"
        "  screenshot [--session SEL] PATH\n"
        "  status | home | lock [--hold-ms N] | unlock | volume-up | volume-down [--session SEL]\n"
        "  tap X Y [--hold-ms N] | drag X1 Y1 X2 Y2 [--duration-ms N] [--steps N]\n"
        "  button home|lock|volume-up|volume-down [--hold-ms N]\n"
        "  processes [FILTER] | threads PROCESS\n"
        "  log [--count N] [--follow [--for SECONDS]]\n"
        "  settle [--timeout SECONDS]\n"
        "  devices [--json]\n"
        "  inspect PACKAGE [--json]   an .ipa, .deb or .app: kind, identifier, version, encryption\n"
        "  install PACKAGE [--session SEL] [--timeout SECONDS]   places it in the session's /Applications (or its .deb data) and refreshes it\n"
        "  launch BUNDLE-ID [--session SEL] [--timeout SECONDS]   launches an installed application through SpringBoard\n"
        "  quit-app BUNDLE-ID [--session SEL] [--timeout SECONDS]   quits a running application through SpringBoard\n"
        "  delete-app BUNDLE-ID [--session SEL] [--timeout SECONDS]   removes an installed user application through installd\n"
        "  apps [--session SEL] [--timeout SECONDS]   the applications installd lists, System and User: identifier, type, path, name, deletable\n"
        "  device-state [--session SEL] [--timeout SECONDS] [--json]   the application in front, whether the device is locked, passcode\n"
        "  firmware list [--firmware-folder DIR] [--json]   the releases per device: downloaded, downloading or not_downloaded\n"
        "  firmware download DEVICE/RELEASE [--firmware-folder DIR] [--json]   downloads from Apple, checks and prepares one release\n"
        "  mcp                      serve the operations to an agent over stdio (JSON-RPC)\n"
        "  every command takes --session SEL (id, pid or label; optional when one session runs),\n"
        "  --sessions-folder DIR and --json. exit: 0 ok, 1 refused, 2 usage, 3 no session, 4 timeout, 5 system\n";
}

}

int main(int argc, char** argv)
{
    if (argc < 2) {
        usage();
        return exit_usage;
    }
    const std::string command = argv[1];
    try {
        const auto arguments = parse_arguments(argc, argv, 2);
        if (command == "list")
            return command_list(arguments);
        if (command == "start")
            return command_start(arguments);
        if (command == "stop")
            return command_stop(arguments);
        if (command == "log")
            return command_log(arguments);
        if (command == "screenshot") {
            if (arguments.positional.size() != 1)
                throw UsageError { "screenshot takes one absolute PATH" };
            auto args = JsonValue::object();
            args["path"] = arguments.positional.front();
            return run_operation("screenshot", arguments, args);
        }
        if (command == "status" || command == "home" || command == "unlock" || command == "volume-up" ||
            command == "volume-down")
            return run_operation(command, arguments, JsonValue::object());
        if (command == "lock") {
            auto args = arguments_of(arguments, { { "--hold-ms", "hold_ms" } });
            return run_operation("lock", arguments, args);
        }
        if (command == "tap") {
            if (arguments.positional.size() != 2)
                throw UsageError { "tap takes X Y" };
            auto args = arguments_of(arguments, { { "--hold-ms", "hold_ms" } });
            args["x"] = number_argument("x", arguments.positional[0], -1.0e6, 1.0e6);
            args["y"] = number_argument("y", arguments.positional[1], -1.0e6, 1.0e6);
            return run_operation("tap", arguments, args);
        }
        if (command == "drag") {
            if (arguments.positional.size() != 4)
                throw UsageError { "drag takes X1 Y1 X2 Y2" };
            auto args = arguments_of(arguments, { { "--duration-ms", "duration_ms" }, { "--steps", "steps" } });
            args["x1"] = number_argument("x1", arguments.positional[0], -1.0e6, 1.0e6);
            args["y1"] = number_argument("y1", arguments.positional[1], -1.0e6, 1.0e6);
            args["x2"] = number_argument("x2", arguments.positional[2], -1.0e6, 1.0e6);
            args["y2"] = number_argument("y2", arguments.positional[3], -1.0e6, 1.0e6);
            return run_operation("drag", arguments, args);
        }
        if (command == "button") {
            if (arguments.positional.size() != 1)
                throw UsageError { "button takes home, lock, volume-up or volume-down" };
            auto args = arguments_of(arguments, { { "--hold-ms", "hold_ms" } });
            args["button"] = arguments.positional.front();
            return run_operation("button", arguments, args);
        }
        if (command == "processes") {
            auto args = JsonValue::object();
            if (!arguments.positional.empty())
                args["filter"] = arguments.positional.front();
            return run_operation("processes", arguments, args);
        }
        if (command == "threads") {
            if (arguments.positional.size() != 1)
                throw UsageError { "threads takes PROCESS" };
            auto args = JsonValue::object();
            args["process"] = arguments.positional.front();
            return run_operation("threads", arguments, args);
        }
        if (command == "settle") {
            auto args = arguments_of(arguments, { { "--timeout", "timeout_ms" } });
            if (const auto timeout = arguments.option("--timeout"))
                args["timeout_ms"] = number_argument("--timeout", *timeout, 0.001, 86400.0) * 1000.0;
            return run_operation("settle", arguments, args);
        }
        if (command == "devices")
            return command_devices(arguments);
        if (command == "inspect")
            return command_inspect(arguments);
        if (command == "install")
            return command_install(arguments);
        if (command == "launch")
            return command_launch(arguments);
        if (command == "quit-app")
            return command_quit_app(arguments);
        if (command == "delete-app")
            return command_delete_app(arguments);
        if (command == "apps")
            return command_apps(arguments);
        if (command == "device-state")
            return command_device_state(arguments);
        if (command == "firmware") {
            if (arguments.positional.size() == 1 && arguments.positional.front() == "list")
                return command_firmware_list(arguments);
            if (arguments.positional.size() == 2 && arguments.positional.front() == "download")
                return command_firmware_download(arguments);
            throw UsageError { "firmware takes list, or download DEVICE/RELEASE" };
        }
        if (command == "mcp")
            return revenant_emulator::run_mcp_server();
        usage();
        return exit_usage;
    } catch (const UsageError& error) {
        std::cerr << "usage: " << error.what() << '\n';
        return exit_usage;
    } catch (const emulator::client::RefusedError& error) {
        std::cerr << "error: " << error.what() << '\n';
        return exit_failed;
    } catch (const ClientError& error) {
        std::cerr << "error: " << error.what() << '\n';
        const std::string text = error.what();
        if (text.find("did not") != std::string::npos || text.find("no reply") != std::string::npos)
            return exit_timeout;
        if (text.find("no session") != std::string::npos || text.find("more than one") != std::string::npos)
            return exit_no_session;
        return text.find("cannot") != std::string::npos ? exit_system : exit_failed;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return exit_system;
    }
}
