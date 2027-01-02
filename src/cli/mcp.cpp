// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Serve the emulator operations to an agent over the Model Context Protocol on standard input and output.

#include "cli/mcp.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstdint>
#include <iterator>
#include <system_error>
#include <unistd.h>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "session_client/client.hpp"
#include "session_client/firmware_download.hpp"
#include "session_protocol/base64.hpp"
#include "session_protocol/session_registry.hpp"

namespace revenant_emulator {
namespace {

using emulator::client::ClientError;
using emulator::client::Connection;
using emulator::protocol::JsonValue;

constexpr auto protocol_version = "2024-11-05";
constexpr int error_method_not_found = -32601;
constexpr int error_invalid_params = -32602;

JsonValue text_content(const std::string& text, bool is_error)
{
    auto content = JsonValue::array();
    auto item = JsonValue::object();
    item["type"] = "text";
    item["text"] = text;
    content.push_back(item);
    auto result = JsonValue::object();
    result["content"] = content;
    if (is_error)
        result["isError"] = true;
    return result;
}

JsonValue tool_list()
{
    auto tools = JsonValue::array();
    const auto operations = emulator::client::operation_schema();
    for (const auto& operation : *operations.as_array()) {
        auto tool = JsonValue::object();
        tool["name"] = *operation.find("name")->as_string();
        tool["description"] = *operation.find("description")->as_string();
        auto schema = *operation.find("arguments");
        auto properties = *schema.find("properties");
        auto session = JsonValue::object();
        session["type"] = "string";
        session["description"] = "session id, pid or label; optional when one session runs";
        properties["session"] = session;
        schema["properties"] = properties;
        tool["inputSchema"] = schema;
        tools.push_back(tool);
    }
    auto devices = JsonValue::object();
    devices["name"] = "list_devices";
    devices["description"] = "the devices the emulator describes, with the names people know";
    auto devices_schema = JsonValue::object();
    devices_schema["type"] = "object";
    devices_schema["properties"] = JsonValue::object();
    devices["inputSchema"] = devices_schema;
    tools.push_back(devices);

    auto list = JsonValue::object();
    list["name"] = "list_sessions";
    list["description"] = "every emulator session running on this Mac";
    auto list_schema = JsonValue::object();
    list_schema["type"] = "object";
    list_schema["properties"] = JsonValue::object();
    list["inputSchema"] = list_schema;
    tools.push_back(list);

    auto start = JsonValue::object();
    start["name"] = "start_session";
    start["description"] = "start an emulator on an installed firmware; returns when the session announces itself";
    auto start_properties = JsonValue::object();
    auto device = JsonValue::object();
    device["type"] = "string";
    device["description"] = "device identifier, e.g. iPhone4,1";
    start_properties["device"] = device;
    auto release = JsonValue::object();
    release["type"] = "string";
    release["description"] = "iOS release installed for the device, e.g. 6.1.3";
    start_properties["release"] = release;
    auto label = JsonValue::object();
    label["type"] = "string";
    label["description"] = "what the session is for";
    start_properties["label"] = label;
    auto start_schema = JsonValue::object();
    start_schema["type"] = "object";
    start_schema["properties"] = start_properties;
    start_schema["required"] = JsonValue::array();
    start_schema["required"].push_back("device");
    start_schema["required"].push_back("release");
    start["inputSchema"] = start_schema;
    tools.push_back(start);

    auto stop = JsonValue::object();
    stop["name"] = "stop_session";
    stop["description"] = "quit a session and wait until it has exited";
    auto stop_properties = JsonValue::object();
    auto session = JsonValue::object();
    session["type"] = "string";
    stop_properties["session"] = session;
    auto stop_schema = JsonValue::object();
    stop_schema["type"] = "object";
    stop_schema["properties"] = stop_properties;
    stop["inputSchema"] = stop_schema;
    tools.push_back(stop);

    for (const auto& [tool_name, description] : std::vector<std::pair<std::string, std::string>> {
            { "quit_app", "quit a running application of a session through SpringBoard; arguments: identifier" },
            { "delete_app", "delete an installed user application of a session through installd; arguments: identifier" },
            { "launch_app", "launch an installed application of a session through SpringBoard; arguments: identifier" },
            { "install_app", "install an .ipa, .deb or .app folder into a session; arguments: path" } }) {
        auto entry = JsonValue::object();
        entry["name"] = tool_name;
        entry["description"] = description;
        auto properties = JsonValue::object();
        auto session_property = JsonValue::object();
        session_property["type"] = "string";
        properties["session"] = session_property;
        auto identifier_property = JsonValue::object();
        identifier_property["type"] = "string";
        properties["identifier"] = identifier_property;
        auto path_property = JsonValue::object();
        path_property["type"] = "string";
        properties["path"] = path_property;
        auto schema = JsonValue::object();
        schema["type"] = "object";
        schema["properties"] = properties;
        entry["inputSchema"] = schema;
        tools.push_back(entry);
    }
    auto apps = JsonValue::object();
    apps["name"] = "list_apps";
    apps["description"] = "the applications of a session, System and User: identifier, type, path, name and whether delete_app can remove it";
    auto apps_schema = JsonValue::object();
    apps_schema["type"] = "object";
    auto apps_properties = JsonValue::object();
    auto apps_session = JsonValue::object();
    apps_session["type"] = "string";
    apps_session["description"] = "session id, pid or label; optional when one session runs";
    apps_properties["session"] = apps_session;
    apps_schema["properties"] = apps_properties;
    apps["inputSchema"] = apps_schema;
    tools.push_back(apps);

    auto state = JsonValue::object();
    state["name"] = "device_state";
    state["description"] = "the application in front of a session, whether the device is locked and whether it has a passcode; an installer older than the one that reports state answers with an error";
    auto state_schema = JsonValue::object();
    state_schema["type"] = "object";
    auto state_properties = JsonValue::object();
    auto state_session = JsonValue::object();
    state_session["type"] = "string";
    state_session["description"] = "session id, pid or label; optional when one session runs";
    state_properties["session"] = state_session;
    state_schema["properties"] = state_properties;
    state["inputSchema"] = state_schema;
    tools.push_back(state);

    auto firmware_list = JsonValue::object();
    firmware_list["name"] = "list_firmware";
    firmware_list["description"] = "the releases the emulator supports per device, with state downloaded, downloading or not_downloaded";
    auto firmware_list_schema = JsonValue::object();
    firmware_list_schema["type"] = "object";
    firmware_list_schema["properties"] = JsonValue::object();
    firmware_list["inputSchema"] = firmware_list_schema;
    tools.push_back(firmware_list);

    auto download = JsonValue::object();
    download["name"] = "download_firmware";
    download["description"] = "download one release from Apple's server into the firmware folder, check its checksum and prepare it; returns when done, which takes minutes";
    auto download_properties = JsonValue::object();
    auto download_device = JsonValue::object();
    download_device["type"] = "string";
    download_device["description"] = "device identifier, e.g. iPhone4,1";
    download_properties["device"] = download_device;
    auto download_release = JsonValue::object();
    download_release["type"] = "string";
    download_release["description"] = "iOS release listed for the device, e.g. 6.1.3";
    download_properties["release"] = download_release;
    auto download_schema = JsonValue::object();
    download_schema["type"] = "object";
    download_schema["properties"] = download_properties;
    download_schema["required"] = JsonValue::array();
    download_schema["required"].push_back("device");
    download_schema["required"].push_back("release");
    download["inputSchema"] = download_schema;
    tools.push_back(download);

    auto result = JsonValue::object();
    result["tools"] = tools;
    return result;
}

std::string session_argument(const JsonValue& arguments)
{
    const auto* value = arguments.find("session");
    return value && value->as_string() ? *value->as_string() : std::string { };
}

JsonValue call_list_sessions()
{
    const auto sessions = emulator::protocol::list_sessions(emulator::protocol::default_sessions_folder());
    auto array = JsonValue::array();
    for (const auto& session : sessions) {
        auto entry = emulator::protocol::session_record_to_json(session);
        entry["device_name"] = emulator::client::device_display_name(session.device);
        array.push_back(entry);
    }
    return text_content(array.dump(), false);
}

JsonValue call_list_apps(const JsonValue& arguments)
{
    const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
        session_argument(arguments));
    if (!record)
        throw ClientError { "no session matches; start one or pass session" };
    auto array = JsonValue::array();
    for (const auto* type : { "System", "User" }) {
        for (const auto& application : emulator::client::installed_applications(*record, type, std::chrono::seconds { 60 })) {
            auto entry = JsonValue::object();
            entry["identifier"] = application.bundle_identifier;
            entry["type"] = application.type;
            entry["path"] = application.path;
            entry["name"] = application.name;
            entry["deletable"] = application.deletable;
            array.push_back(entry);
        }
    }
    return text_content(array.dump(), false);
}

JsonValue call_device_state(const JsonValue& arguments)
{
    const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
        session_argument(arguments));
    if (!record)
        throw ClientError { "no session matches; start one or pass session" };
    const auto state = emulator::client::device_state(*record, std::chrono::seconds { 10 });
    auto object = JsonValue::object();
    object["supported"] = state.has_value();
    if (state) {
        object["front"] = state->front;
        object["locked"] = state->locked;
        object["passcode"] = state->passcode;
    }
    return text_content(object.dump(), !state.has_value());
}

JsonValue call_list_firmware()
{
    auto firmware = emulator::client::firmware_catalog(emulator::client::firmware_recipes());
    emulator::client::mark_startable(firmware, emulator::client::bundled_emulator_program());
    auto array = JsonValue::array();
    for (auto& item : firmware) {
        if (item.state == emulator::client::FirmwareState::Installed)
            item.bytes = emulator::client::folder_bytes(item.rootfs.parent_path());
        array.push_back(emulator::client::firmware_json(item));
    }
    return text_content(array.dump(), false);
}

JsonValue call_download_firmware(const JsonValue& arguments)
{
    const auto* device = arguments.find("device");
    const auto* release = arguments.find("release");
    if (!device || !device->as_string() || !release || !release->as_string())
        throw ClientError { "download_firmware needs device and release" };
    const auto result = emulator::client::download_firmware(*device->as_string(), *release->as_string());
    auto object = JsonValue::object();
    object["device"] = *device->as_string();
    object["release"] = *release->as_string();
    object["status"] = std::string { emulator::client::download_status_name(result.status) };
    object["message"] = result.message;
    object["rootfs"] = result.rootfs.string();
    return text_content(object.dump(), result.status != emulator::client::FirmwareDownloadStatus::Installed);
}

JsonValue call_start_session(const JsonValue& arguments)
{
    const auto* device = arguments.find("device");
    const auto* release = arguments.find("release");
    if (!device || !device->as_string() || !release || !release->as_string())
        throw ClientError { "start_session needs device and release" };
    const auto sessions_folder = emulator::protocol::default_sessions_folder();
    const auto settings = emulator::client::load_settings(emulator::client::default_settings_file());
    emulator::client::LaunchOptions options;
    options.supervisor_program = emulator::client::bundled_supervisor_program();
    options.emulator_program = settings.emulator_program.value_or(emulator::client::bundled_emulator_program());
    options.dialect = settings.dialect;
    options.device = *device->as_string();
    options.firmware_rootfs = emulator::client::firmware_rootfs(options.device, *release->as_string());
    options.release = *release->as_string();
    options.runs_folder = emulator::protocol::default_runs_folder();
    options.sessions_folder = sessions_folder;
    options.cache_folder = settings.cache_folder;
    options.label = arguments.find("label") && arguments.find("label")->as_string()
        ? *arguments.find("label")->as_string()
        : std::string { };
    options.time_dilation = settings.time_dilation;
    options.network = settings.network;
    options.graphics = settings.graphics;
    const auto started = emulator::client::start_session(options, std::chrono::seconds { 300 }, true);
    return text_content(emulator::protocol::session_record_to_json(started.record).dump(), false);
}

JsonValue call_stop_session(const JsonValue& arguments)
{
    const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
        session_argument(arguments));
    if (!record)
        throw ClientError { "no session matches" };
    emulator::client::stop_session(*record, std::chrono::seconds { 60 });
    return text_content("stopped " + record->id, false);
}

JsonValue call_operation(const std::string& name, const JsonValue& arguments)
{
    const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
        session_argument(arguments));
    if (!record)
        throw ClientError { "no session matches; start one or pass session" };
    auto connection = Connection::open(record->socket, std::chrono::seconds { 10 });
    if (name == "screenshot") {
        const auto folder = emulator::protocol::default_runs_folder().parent_path() / "screenshots";
        const auto bytes = emulator::client::capture_screenshot(*connection, folder, std::chrono::seconds { 60 });
        auto content = JsonValue::array();
        auto image = JsonValue::object();
        image["type"] = "image";
        image["data"] = emulator::protocol::base64_encode(bytes);
        image["mimeType"] = "image/png";
        content.push_back(image);
        auto result = JsonValue::object();
        result["content"] = content;
        return result;
    }
    const auto reply = emulator::client::execute(*connection, name, arguments, std::chrono::seconds { 60 });
    return text_content(reply.dump(), false);
}

JsonValue call_tool(const JsonValue& params)
{
    const auto* name = params.find("name");
    if (!name || !name->as_string())
        throw std::invalid_argument { "tools/call needs a tool name" };
    auto arguments = params.find("arguments") ? *params.find("arguments") : JsonValue::object();
    const auto tool = *name->as_string();
    if (tool == "list_sessions")
        return call_list_sessions();
    if (tool == "list_devices") {
        auto array = JsonValue::array();
        for (const auto& device : emulator::client::known_device_names()) {
            auto entry = JsonValue::object();
            entry["identifier"] = device.identifier;
            entry["name"] = device.name;
            entry["family"] = device.family;
            array.push_back(entry);
        }
        return text_content(array.dump(), false);
    }
    if (tool == "list_firmware")
        return call_list_firmware();
    if (tool == "device_state")
        return call_device_state(arguments);
    if (tool == "list_apps")
        return call_list_apps(arguments);
    if (tool == "download_firmware")
        return call_download_firmware(arguments);
    if (tool == "start_session")
        return call_start_session(arguments);
    if (tool == "stop_session")
        return call_stop_session(arguments);
    if (tool == "install_app") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            session_argument(arguments));
        if (!record)
            throw ClientError { "no session matches; start one or pass session" };
        const auto path = arguments.find("path") && arguments.find("path")->as_string() ? *arguments.find("path")->as_string() : std::string { };
        const auto installed = emulator::client::install_package(*record, path, std::chrono::seconds { 600 });
        return text_content("installed " + installed.package.bundle_identifier + " at " + installed.installed_path, false);
    }
    if (tool == "launch_app") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            session_argument(arguments));
        if (!record)
            throw ClientError { "no session matches; start one or pass session" };
        const auto identifier = arguments.find("identifier") && arguments.find("identifier")->as_string()
            ? *arguments.find("identifier")->as_string() : std::string { };
        const auto answer = emulator::client::launch_application(*record, identifier, std::chrono::seconds { 120 });
        if (!answer.ok)
            throw ClientError { answer.error.empty() ? "launch was refused by the session" : answer.error };
        return text_content("launched " + identifier, false);
    }
    if (tool == "quit_app" || tool == "delete_app") {
        const auto record = emulator::client::find_session(emulator::protocol::default_sessions_folder(),
            session_argument(arguments));
        if (!record)
            throw ClientError { "no session matches; start one or pass session" };
        const auto identifier = arguments.find("identifier") && arguments.find("identifier")->as_string()
            ? *arguments.find("identifier")->as_string()
            : std::string { };
        const auto answer = tool == "quit_app"
            ? emulator::client::quit_application(*record, identifier, std::chrono::seconds { 60 })
            : emulator::client::delete_application(*record, identifier, std::chrono::seconds { 120 });
        if (!answer.ok)
            throw ClientError { answer.error.empty() ? tool + " was refused by the session" : answer.error };
        return text_content((tool == "quit_app" ? "quit " : "deleted ") + identifier, false);
    }
    return call_operation(tool, arguments);
}

bool listed_tool(const std::string& name)
{
    const auto listing = tool_list();
    const auto* tools = listing.find("tools");
    if (!tools || !tools->as_array())
        return false;
    for (const auto& tool : *tools->as_array()) {
        const auto* entry = tool.find("name");
        if (entry && entry->as_string() && *entry->as_string() == name)
            return true;
    }
    return false;
}

JsonValue response(const JsonValue& id, JsonValue result)
{
    auto message = JsonValue::object();
    message["jsonrpc"] = "2.0";
    message["id"] = id;
    message["result"] = std::move(result);
    return message;
}

JsonValue error_response(const JsonValue& id, int code, const std::string& text)
{
    auto message = JsonValue::object();
    message["jsonrpc"] = "2.0";
    message["id"] = id;
    auto error = JsonValue::object();
    error["code"] = code;
    error["message"] = text;
    message["error"] = error;
    return message;
}

std::optional<JsonValue> handle(const JsonValue& request)
{
    const auto* method = request.find("method");
    const auto* id = request.find("id");
    if (!method || !method->as_string())
        return id ? std::optional<JsonValue> { error_response(*id, -32600, "invalid request") } : std::nullopt;
    const auto name = *method->as_string();
    if (!id)
        return std::nullopt;
    const auto params = request.find("params") ? *request.find("params") : JsonValue::object();
    if (name == "initialize") {
        auto result = JsonValue::object();
        result["protocolVersion"] = protocol_version;
        auto capabilities = JsonValue::object();
        capabilities["tools"] = JsonValue::object();
        result["capabilities"] = capabilities;
        auto info = JsonValue::object();
        info["name"] = "revenant-emulator";
        info["version"] = "1";
        result["serverInfo"] = info;
        return response(*id, result);
    }
    if (name == "ping")
        return response(*id, JsonValue::object());
    if (name == "tools/list")
        return response(*id, tool_list());
    if (name == "tools/call") {
        const auto* tool = params.find("name");
        if (!tool || !tool->as_string())
            return error_response(*id, error_invalid_params, "tools/call needs a tool name");
        if (!listed_tool(*tool->as_string()))
            return error_response(*id, error_invalid_params, "unknown tool " + *tool->as_string());
        try {
            return response(*id, call_tool(params));
        } catch (const std::exception& error) {
            return response(*id, text_content(error.what(), true));
        }
    }
    return error_response(*id, error_method_not_found, "unknown method " + name);
}

}

int run_mcp_server()
{
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty())
            continue;
        constexpr std::size_t maximum_request_bytes = 1024 * 1024;
        const auto request = line.size() > maximum_request_bytes ? std::optional<JsonValue> { } : JsonValue::parse(line);
        std::string output;
        if (!request || !request->is_object()) {
            output = error_response(JsonValue { }, -32700, "parse error").dump();
        } else {
            const auto reply = handle(*request);
            if (!reply)
                continue;
            output = reply->dump();
        }
        std::cout << output << '\n' << std::flush;
    }
    return 0;
}

}
