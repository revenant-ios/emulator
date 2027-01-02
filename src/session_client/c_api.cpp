// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Call the session client library from other languages with JSON in and JSON out.

#include "session_client/c_api.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "session_client/client.hpp"
#include "session_client/firmware_download.hpp"
#include "session_protocol/session_registry.hpp"

namespace {

using emulator::client::Connection;
using emulator::protocol::JsonValue;

std::mutex connections_mutex;
std::map<std::int64_t, std::shared_ptr<Connection>> connections;
std::int64_t next_connection = 1;

struct FirmwareJob {
    std::string device;
    std::string release;
    std::atomic<bool> cancel { false };
    std::atomic<std::uintmax_t> bytes_done { 0 };
    std::atomic<std::uintmax_t> bytes_total { 0 };
    std::mutex mutex;
    bool running { true };
    std::string status { "running" };
    std::string message;
};

std::mutex firmware_jobs_mutex;
std::map<std::string, std::shared_ptr<FirmwareJob>> firmware_jobs;

std::chrono::milliseconds milliseconds_argument(const JsonValue& arguments, const char* name, std::int64_t fallback)
{
    const auto* value = arguments.find(name);
    if (!value || !value->as_integer())
        return std::chrono::milliseconds { fallback };
    return std::chrono::milliseconds { *value->as_integer() };
}

std::string text_argument(const JsonValue& arguments, const char* name, std::string fallback = { })
{
    const auto* value = arguments.find(name);
    return value && value->as_string() ? *value->as_string() : fallback;
}

std::int64_t integer_argument(const JsonValue& arguments, const char* name)
{
    const auto* value = arguments.find(name);
    if (!value || !value->as_integer())
        throw std::invalid_argument { std::string { "missing integer argument " } + name };
    return *value->as_integer();
}

std::shared_ptr<Connection> connection_argument(const JsonValue& arguments)
{
    const auto id = integer_argument(arguments, "connection");
    std::lock_guard lock { connections_mutex };
    const auto found = connections.find(id);
    if (found == connections.end())
        throw std::invalid_argument { "no such connection" };
    return found->second;
}

JsonValue dispatch(const std::string& function, const JsonValue& arguments)
{
    if (function == "sessions") {
        auto array = JsonValue::array();
        for (const auto& session : emulator::protocol::list_sessions(emulator::protocol::default_sessions_folder()))
            array.push_back(emulator::protocol::session_record_to_json(session));
        return array;
    }
    if (function == "firmware") {
        auto array = JsonValue::array();
        const auto folder = text_argument(arguments, "application_folder");
        auto firmware = emulator::client::firmware_catalog(emulator::client::firmware_recipes(),
            folder.empty() ? std::nullopt : std::optional<std::filesystem::path> { folder });
        emulator::client::mark_startable(firmware, emulator::client::bundled_emulator_program());
        emulator::client::learn_download_sizes(firmware, emulator::client::firmware_recipes());
        for (const auto& item : firmware)
            array.push_back(emulator::client::firmware_json(item));
        return array;
    }
    if (function == "firmware_download") {
        const auto device = text_argument(arguments, "device");
        const auto release = text_argument(arguments, "release");
        if (device.empty() || release.empty())
            throw std::invalid_argument { "firmware_download needs device and release" };
        const auto folder = text_argument(arguments, "application_folder");
        const auto key = device + "/" + release;
        auto job = std::make_shared<FirmwareJob>();
        job->device = device;
        job->release = release;
        {
            std::lock_guard lock { firmware_jobs_mutex };
            const auto existing = firmware_jobs.find(key);
            if (existing != firmware_jobs.end()) {
                std::lock_guard job_lock { existing->second->mutex };
                if (existing->second->running)
                    throw std::runtime_error { "iOS " + release + " for " + device + " is already downloading" };
            }
            firmware_jobs[key] = job;
        }
        std::thread([job, folder]() {
            emulator::client::FirmwareDownloadOptions options;
            options.application_folder = folder.empty() ? std::nullopt : std::optional<std::filesystem::path> { folder };
            options.progress = [job](const emulator::client::FirmwareDownloadProgress& progress) {
                job->bytes_done = progress.bytes_done;
                job->bytes_total = progress.bytes_total;
                return job->cancel.load();
            };
            std::string status;
            std::string message;
            try {
                const auto result = emulator::client::download_firmware(job->device, job->release, options);
                status = std::string { emulator::client::download_status_name(result.status) };
                message = result.message;
            } catch (const std::exception& error) {
                status = "failed";
                message = error.what();
            }
            std::lock_guard lock { job->mutex };
            job->running = false;
            job->status = status;
            job->message = message;
        }).detach();
        auto object = JsonValue::object();
        object["started"] = true;
        return object;
    }
    if (function == "firmware_download_status") {
        auto array = JsonValue::array();
        std::lock_guard lock { firmware_jobs_mutex };
        for (const auto& [key, job] : firmware_jobs) {
            std::lock_guard job_lock { job->mutex };
            auto entry = JsonValue::object();
            entry["device"] = job->device;
            entry["release"] = job->release;
            entry["status"] = job->status;
            entry["message"] = job->message;
            entry["bytes_done"] = static_cast<std::int64_t>(job->bytes_done.load());
            entry["bytes_total"] = static_cast<std::int64_t>(job->bytes_total.load());
            array.push_back(entry);
        }
        return array;
    }
    if (function == "firmware_download_cancel") {
        const auto key = text_argument(arguments, "device") + "/" + text_argument(arguments, "release");
        std::lock_guard lock { firmware_jobs_mutex };
        const auto found = firmware_jobs.find(key);
        if (found != firmware_jobs.end())
            found->second->cancel = true;
        return JsonValue::object();
    }
    if (function == "devices") {
        auto array = JsonValue::array();
        for (const auto& device : emulator::client::list_devices(emulator::client::bundled_emulator_program()))
            array.push_back(device);
        return array;
    }
    if (function == "device_names") {
        auto array = JsonValue::array();
        for (const auto& device : emulator::client::known_device_names()) {
            auto entry = JsonValue::object();
            entry["identifier"] = device.identifier;
            entry["name"] = device.name;
            entry["family"] = device.family;
            array.push_back(entry);
        }
        return array;
    }
    if (function == "defaults") {
        auto object = JsonValue::object();
        const auto sessions = emulator::protocol::default_sessions_folder();
        object["sessions_folder"] = sessions.string();
        object["runs_folder"] = emulator::protocol::default_runs_folder().string();
        object["settings_file"] = emulator::client::default_settings_file().string();
        object["application_firmware_folder"] = emulator::client::application_firmware_folder().string();
        object["supervisor"] = emulator::client::bundled_supervisor_program().string();
        object["emulator"] = emulator::client::bundled_emulator_program().string();
        object["cli"] = (emulator::client::bundled_helper_folder() / "revenant-emulator").string();
        return object;
    }
    if (function == "settings.load") {
        const auto settings = emulator::client::load_settings(emulator::client::default_settings_file());
        auto object = JsonValue::object();
        object["time_dilation"] = settings.time_dilation;
        object["network"] = settings.network;
        object["graphics"] = settings.graphics;
        object["cache_folder"] = settings.cache_folder.string();
        object["firmware_folder"] = text_argument(arguments, "firmware_folder");
        return object;
    }
    if (function == "settings.save") {
        emulator::client::Settings settings;
        settings.time_dilation = static_cast<int>(integer_argument(arguments, "time_dilation"));
        settings.network = text_argument(arguments, "network", "host");
        settings.graphics = text_argument(arguments, "graphics", "software");
        settings.cache_folder = text_argument(arguments, "cache_folder");
        emulator::client::save_settings(emulator::client::default_settings_file(), settings);
        return JsonValue::object();
    }
    if (function == "folder_bytes") {
        auto object = JsonValue::object();
        object["bytes"] = static_cast<std::int64_t>(emulator::client::folder_bytes(text_argument(arguments, "path")));
        return object;
    }
    if (function == "launch") {
        const auto settings = emulator::client::load_settings(emulator::client::default_settings_file());
        const auto sessions = emulator::protocol::default_sessions_folder();
        emulator::client::LaunchOptions options;
        options.supervisor_program = text_argument(arguments, "supervisor", emulator::client::bundled_supervisor_program().string());
        options.emulator_program = text_argument(arguments, "emulator", emulator::client::bundled_emulator_program().string());
        options.device = text_argument(arguments, "device");
        options.release = text_argument(arguments, "release");
        options.firmware_rootfs = text_argument(arguments, "rootfs");
        options.runs_folder = emulator::protocol::default_runs_folder();
        options.sessions_folder = sessions;
        options.cache_folder = text_argument(arguments, "cache_folder", settings.cache_folder.string());
        options.label = text_argument(arguments, "label");
        options.time_dilation = arguments.find("time_dilation") && arguments.find("time_dilation")->as_integer()
            ? static_cast<int>(*arguments.find("time_dilation")->as_integer())
            : settings.time_dilation;
        options.network = text_argument(arguments, "network", settings.network);
        options.graphics = text_argument(arguments, "graphics", settings.graphics);
        if (options.device.empty() || options.firmware_rootfs.empty())
            throw std::invalid_argument { "launch needs device and rootfs" };
        const auto timeout = milliseconds_argument(arguments, "timeout_ms", 300000);
        const auto* unlock = arguments.find("unlock");
        const auto started = emulator::client::start_session(options, timeout, !unlock || unlock->as_bool().value_or(true));
        auto object = emulator::protocol::session_record_to_json(started.record);
        object["run_folder"] = started.run_folder.string();
        return object;
    }
    if (function == "home" || function == "lock" || function == "unlock" || function == "screenshot") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            text_argument(arguments, "session"));
        if (!record)
            throw std::invalid_argument { "no session matches" };
        auto connection = Connection::open(record->socket, milliseconds_argument(arguments, "timeout_ms", 10000));
        auto operation_arguments = JsonValue::object();
        if (function == "screenshot")
            operation_arguments["path"] = text_argument(arguments, "path");
        return emulator::client::execute(*connection, function, operation_arguments,
            milliseconds_argument(arguments, "timeout_ms", 30000));
    }
    if (function == "stop") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            text_argument(arguments, "session"));
        if (!record)
            throw std::invalid_argument { "no session matches" };
        emulator::client::stop_session(*record, milliseconds_argument(arguments, "timeout_ms", 60000));
        auto object = JsonValue::object();
        object["stopped"] = record->id;
        return object;
    }
    if (function == "inspect_package") {
        const auto info = emulator::client::inspect_package(text_argument(arguments, "path"));
        auto object = JsonValue::object();
        object["kind"] = info.kind == emulator::client::PackageKind::Ipa ? "ipa"
            : info.kind == emulator::client::PackageKind::Deb ? "deb"
            : info.kind == emulator::client::PackageKind::Application ? "app" : "unknown";
        object["bundle_identifier"] = info.bundle_identifier;
        object["display_name"] = info.display_name;
        object["version"] = info.version;
        if (info.encrypted) {
            object["encrypted"] = *info.encrypted;
            if (*info.encrypted)
                object["refusal"] = emulator::client::encrypted_app_refusal(info.display_name);
        }
        return object;
    }
    if (function == "apps") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            text_argument(arguments, "session"));
        if (!record)
            throw std::invalid_argument { "no session matches" };
        const auto timeout = milliseconds_argument(arguments, "timeout_ms", 60000);
        auto list = JsonValue::array();
        for (const auto* type : { "System", "User" }) {
            for (const auto& application : emulator::client::installed_applications(*record, type, timeout)) {
                auto entry = JsonValue::object();
                entry["identifier"] = application.bundle_identifier;
                entry["type"] = application.type;
                entry["path"] = application.path;
                entry["name"] = application.name;
                entry["deletable"] = application.deletable;
                list.push_back(entry);
            }
        }
        auto object = JsonValue::object();
        object["applications"] = list;
        return object;
    }
    if (function == "launch-app" || function == "quit-app" || function == "delete-app") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            text_argument(arguments, "session"));
        if (!record)
            throw std::invalid_argument { "no session matches" };
        const auto identifier = text_argument(arguments, "identifier");
        const auto timeout = milliseconds_argument(arguments, "timeout_ms", 120000);
        const auto answer = function == "launch-app" ? emulator::client::launch_application(*record, identifier, timeout)
            : function == "quit-app" ? emulator::client::quit_application(*record, identifier, timeout)
            : emulator::client::delete_application(*record, identifier, timeout);
        auto object = JsonValue::object();
        object["ok"] = answer.ok;
        object["error"] = answer.error;
        return object;
    }
    if (function == "device_state") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            text_argument(arguments, "session"));
        if (!record)
            throw std::invalid_argument { "no session matches" };
        const auto state = emulator::client::device_state(*record, milliseconds_argument(arguments, "timeout_ms", 10000));
        auto object = JsonValue::object();
        object["supported"] = state.has_value();
        if (state) {
            object["front"] = state->front;
            object["locked"] = state->locked;
            object["passcode"] = state->passcode;
        }
        return object;
    }
    if (function == "install") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            text_argument(arguments, "session"));
        if (!record)
            throw std::invalid_argument { "no session matches" };
        const auto result = emulator::client::install_package(*record, text_argument(arguments, "package"),
            milliseconds_argument(arguments, "timeout_ms", 600000));
        if (!result.answer.ok)
            throw std::runtime_error { result.answer.error };
        auto object = JsonValue::object();
        object["installed"] = true;
        object["bundle_identifier"] = result.package.bundle_identifier;
        object["path"] = result.installed_path;
        return object;
    }
    if (function == "connect") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            text_argument(arguments, "session"));
        if (!record)
            throw std::invalid_argument { "no session matches" };
        std::shared_ptr<Connection> connection = Connection::open(record->socket,
            milliseconds_argument(arguments, "timeout_ms", 10000));
        std::lock_guard lock { connections_mutex };
        const auto id = next_connection++;
        connections[id] = connection;
        auto object = JsonValue::object();
        object["connection"] = id;
        object["hello"] = connection->hello();
        return object;
    }
    if (function == "close") {
        std::lock_guard lock { connections_mutex };
        connections.erase(integer_argument(arguments, "connection"));
        return JsonValue::object();
    }
    if (function == "request") {
        return connection_argument(arguments)->request(text_argument(arguments, "command"),
            milliseconds_argument(arguments, "timeout_ms", 30000));
    }
    if (function == "execute") {
        const auto* operation_arguments = arguments.find("arguments");
        return emulator::client::execute(*connection_argument(arguments), text_argument(arguments, "operation"),
            operation_arguments ? *operation_arguments : JsonValue::object(),
            milliseconds_argument(arguments, "timeout_ms", 30000));
    }
    if (function == "next_event") {
        const auto event = connection_argument(arguments)->next_event(milliseconds_argument(arguments, "timeout_ms", 200));
        return event ? *event : JsonValue { };
    }
    throw std::invalid_argument { "unknown function " + function };
}

}

char* rc_call(const char* function, const char* arguments_json)
{
    JsonValue result;
    try {
        const auto arguments = JsonValue::parse(arguments_json ? arguments_json : "{}");
        if (!arguments || !arguments->is_object())
            throw std::invalid_argument { "arguments must be a JSON object" };
        result = dispatch(function ? function : "", *arguments);
    } catch (const std::exception& error) {
        result = JsonValue::object();
        result["error"] = std::string { error.what() };
    }
    const auto text = result.dump();
    char* output = static_cast<char*>(std::malloc(text.size() + 1U));
    std::memcpy(output, text.c_str(), text.size() + 1U);
    return output;
}

void rc_free(char* text)
{
    std::free(text);
}
