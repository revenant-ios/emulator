// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Connect to running emulator sessions, start and stop them, and run the operations every client offers.

#include "session_client/client.hpp"
#include "session_client/screen.hpp"

#include <algorithm>
#include <set>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <ctime>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <tuple>

#include <crt_externs.h>
#include <fcntl.h>
#include <poll.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <sys/clonefile.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "session_protocol/file_io.hpp"
#include "session_protocol/session_registry.hpp"
#include "session_client/rootfs.hpp"

namespace emulator::client {

namespace {
    std::mutex spawned_supervisors_mutex;
    std::set<pid_t> spawned_supervisors;
}

void check_control_text(std::string_view name, std::string_view text)
{
    for (const auto character : text) {
        if (static_cast<unsigned char>(character) < 0x20 || character == 0x7f)
            throw ClientError { "argument " + std::string { name } + " holds a control character, so it is refused" };
    }
}

void check_guest_text(std::string_view name, std::string_view text)
{
    check_control_text(name, text);
    for (const auto* separator : { "\xc2\x85", "\xe2\x80\xa8", "\xe2\x80\xa9" }) {
        if (text.find(separator) != std::string_view::npos)
            throw RefusedError { "argument " + std::string { name } + " holds a line separator, so it is refused" };
    }
}

void check_bundle_identifier(std::string_view identifier)
{
    if (identifier.empty() || identifier.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_") != std::string_view::npos)
        throw RefusedError { "the bundle identifier " + std::string { identifier } + " is not made of letters, digits, '.', '-' and '_'" };
}

namespace {

    using Clock = std::chrono::steady_clock;

    constexpr std::size_t maximum_events = 4096;
    constexpr std::string_view application_name = "Revenant Emulator";
    constexpr std::string_view guest_install_folder = "private/var/revenant/install";
    constexpr std::string_view guest_installer = "private/var/revenant/libexec/revenant-installer";
    constexpr std::string_view guest_installd_log = "private/var/mobile/Library/Logs/MobileInstallation/mobile_installation.log.0";

    std::string read_file_text(const std::filesystem::path& path)
    {
        std::ifstream input { path, std::ios::binary };
        if (!input)
            return { };
        return { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    }

    std::string errno_text() { return std::strerror(errno); }

    std::string random_token()
    {
        std::uint32_t value = 0;
        arc4random_buf(&value, sizeof(value));
        char text[9];
        std::snprintf(text, sizeof(text), "%08x", value);
        return text;
    }

    bool regular_file_at(const RootFolder& root, std::string_view guest)
    {
        const auto status = root.lstat(guest);
        return status && S_ISREG(status->st_mode);
    }

    void mark_setup_done(const std::filesystem::path& rootfs, std::optional<int> setup_version)
    {
        const auto plutil = std::string { "/usr/bin/plutil" };
        const RootFolder root { rootfs };
        const std::string preferences = "/private/var/mobile/Library/Preferences";
        root.make_directories(preferences);
        for (const auto* name : { "com.apple.purplebuddy", "com.apple.purplebuddy.notbackedup" }) {
            const auto guest = preferences + "/" + name + ".plist";
            const auto file = root.host_path(guest).string();
            if (!regular_file_at(root, guest))
                capture_output(plutil, { "-create", "binary1", file });
            for (const auto* key : { "SetupDone", "SetupFinishedAllSteps", "AssistantPresented" })
                capture_output(plutil, { "-replace", key, "-bool", "YES", file });
            if (setup_version)
                capture_output(plutil, { "-replace", "SetupVersion", "-integer", std::to_string(*setup_version), file });
        }
        const std::string ark = "/private/var/root/Library/Lockdown/data_ark.plist";
        root.make_directories("/private/var/root/Library/Lockdown");
        if (!regular_file_at(root, ark))
            capture_output(plutil, { "-create", "xml1", root.host_path(ark).string() });
        capture_output(plutil, { "-replace", "com\\.apple\\.purplebuddy-SetupState", "-string", "DONE", root.host_path(ark).string() });
    }

    void place_guest_installer(const std::filesystem::path& rootfs, const std::filesystem::path& program)
    {
        const RootFolder root { rootfs };
        root.copy_file(program, "/" + std::string { guest_installer }, 0755);
        const auto sblaunch = program.parent_path() / "revenant-sblaunch";
        if (std::filesystem::is_regular_file(sblaunch))
            root.copy_file(sblaunch, "/private/var/revenant/libexec/revenant-sblaunch", 0755);
        root.make_directories("/" + std::string { guest_install_folder } + "/requests");
        root.make_directories("/" + std::string { guest_install_folder } + "/staging");
        const auto line = "bsexec .. /" + std::string { guest_installer } + "\n";
        const std::string conf = "/private/etc/launchd.conf";
        auto text = root.read_file(conf).value_or(std::string { });
        if (text.find(line) == std::string::npos) {
            if (!text.empty() && text.back() != '\n')
                text += '\n';
            root.write_file(conf, text + line);
        }
    }

    std::filesystem::path home_folder()
    {
        if (const auto* home = std::getenv("HOME"); home && *home)
            return home;
        throw ClientError { "HOME is not set" };
    }

    std::int64_t milliseconds_of(std::chrono::milliseconds value)
    {
        return static_cast<std::int64_t>(value.count());
    }

    struct ProcessOutput {
        int status { -1 };
        std::string text;
    };

    ProcessOutput run_capture(const std::filesystem::path& program, const std::vector<std::string>& arguments)
    {
        int pipe_descriptors[2];
        if (::pipe(pipe_descriptors) != 0)
            throw ClientError { "cannot create a pipe: " + errno_text() };
        for (const auto descriptor : pipe_descriptors)
            ::fcntl(descriptor, F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, pipe_descriptors[1], 1);
        posix_spawn_file_actions_addclose(&actions, pipe_descriptors[0]);
        posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
        std::vector<char*> argv;
        const auto program_text = program.string();
        argv.push_back(const_cast<char*>(program_text.c_str()));
        std::vector<std::string> owned(arguments);
        for (auto& argument : owned)
            argv.push_back(argument.data());
        argv.push_back(nullptr);
        posix_spawnattr_t attributes;
        posix_spawnattr_init(&attributes);
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
        pid_t child = 0;
        const auto spawned = posix_spawn(&child, program_text.c_str(), &actions, &attributes, argv.data(), *_NSGetEnviron());
        posix_spawnattr_destroy(&attributes);
        posix_spawn_file_actions_destroy(&actions);
        ::close(pipe_descriptors[1]);
        if (spawned != 0) {
            ::close(pipe_descriptors[0]);
            throw ClientError { "cannot run " + program_text + ": " + std::strerror(spawned) };
        }
        ProcessOutput result;
        char buffer[4096];
        const auto deadline = Clock::now() + std::chrono::seconds { 30 };
        while (true) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (remaining <= 0) {
                ::kill(child, SIGKILL);
                ::close(pipe_descriptors[0]);
                int ignored = 0;
                while (::waitpid(child, &ignored, 0) < 0 && errno == EINTR) { }
                throw ClientError { program_text + " did not finish within 30 seconds" };
            }
            pollfd descriptor { pipe_descriptors[0], POLLIN, 0 };
            const auto ready = ::poll(&descriptor, 1, static_cast<int>(remaining));
            if (ready < 0 && errno == EINTR)
                continue;
            if (ready <= 0)
                continue;
            const auto count = ::read(pipe_descriptors[0], buffer, sizeof(buffer));
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
            result.text.append(buffer, static_cast<std::size_t>(count));
        }
        ::close(pipe_descriptors[0]);
        int status = 0;
        while (true) {
            const auto reaped = ::waitpid(child, &status, WNOHANG);
            if (reaped == child)
                break;
            if (reaped < 0 && errno != EINTR)
                break;
            if (Clock::now() >= deadline) {
                ::kill(child, SIGKILL);
                while (::waitpid(child, &status, 0) < 0 && errno == EINTR) { }
                throw ClientError { program_text + " did not exit within 30 seconds" };
            }
            ::usleep(10'000);
        }
        result.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        return result;
    }

    bool process_is_zombie(pid_t pid)
    {
        int name[4] { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
        struct kinfo_proc info { };
        std::size_t size = sizeof(info);
        if (::sysctl(name, 4, &info, &size, nullptr, 0) != 0 || size == 0)
            return false;
        return info.kp_proc.p_stat == SZOMB;
    }

    bool process_gone(const SessionRecord& record)
    {
        return !protocol::session_process_alive(record) || process_is_zombie(static_cast<pid_t>(record.pid));
    }

    std::string number_text(double value)
    {
        if (std::trunc(value) == value && std::fabs(value) < 1e15)
            return std::to_string(static_cast<std::int64_t>(value));
        std::ostringstream out;
        out.precision(12);
        out << value;
        return out.str();
    }

    enum class ArgumentKind { Number, Integer, Text };

    struct ArgumentSpec {
        std::string name;
        ArgumentKind kind;
        bool required;
        std::string help;
    };

    struct OperationSpec {
        std::string name;
        std::string help;
        std::vector<ArgumentSpec> arguments;
    };

    const std::vector<OperationSpec>& operation_table()
    {
        static const std::vector<OperationSpec> table {
            { "status", "frame counter, process and thread counts, display power", {} },
            { "tap", "touch and release at a point, in UI points (portrait, origin top-left)",
                { { "x", ArgumentKind::Number, true, "x in UI points" },
                  { "y", ArgumentKind::Number, true, "y in UI points" },
                  { "hold_ms", ArgumentKind::Integer, false, "hold time, 1..5000 ms" } } },
            { "drag", "drag from one point to another",
                { { "x1", ArgumentKind::Number, true, "start x" },
                  { "y1", ArgumentKind::Number, true, "start y" },
                  { "x2", ArgumentKind::Number, true, "end x" },
                  { "y2", ArgumentKind::Number, true, "end y" },
                  { "duration_ms", ArgumentKind::Integer, false, "duration, 1..5000 ms" },
                  { "steps", ArgumentKind::Integer, false, "moves, 1..64" } } },
            { "button", "press a hardware button: home, lock, volume-up, volume-down",
                { { "button", ArgumentKind::Text, true, "home, lock, volume-up or volume-down" },
                  { "hold_ms", ArgumentKind::Integer, false, "hold for this long instead of a press" } } },
            { "home", "press Home", {} },
            { "lock", "lock the display",
                { { "hold_ms", ArgumentKind::Integer, false, "hold the lock button for this long" } } },
            { "unlock", "press Home and slide to unlock", {} },
            { "volume-up", "press volume up", {} },
            { "volume-down", "press volume down", {} },
            { "screenshot", "write the screen to a PNG file",
                { { "path", ArgumentKind::Text, true, "absolute path of the PNG file" } } },
            { "processes", "list processes, optionally those whose name or pid matches",
                { { "filter", ArgumentKind::Text, false, "name or pid" } } },
            { "threads", "list the threads of one process",
                { { "process", ArgumentKind::Text, true, "pid or name" } } },
            { "log", "the most recent records of the session",
                { { "count", ArgumentKind::Integer, false, "1..512, default 100" } } },
            { "settle", "wait until the display content has stopped changing",
                { { "timeout_ms", ArgumentKind::Integer, false, "give up after this long, default 60000" } } },
        };
        return table;
    }

    const OperationSpec& find_operation(std::string_view name)
    {
        for (const auto& operation : operation_table()) {
            if (operation.name == name)
                return operation;
        }
        throw ClientError { "unknown operation: " + std::string { name } };
    }

    std::string text_argument(const JsonValue& arguments, const ArgumentSpec& argument)
    {
        const auto* value = arguments.find(argument.name);
        if (!value) {
            if (argument.required)
                throw ClientError { "missing argument: " + argument.name };
            return { };
        }
        if (argument.kind == ArgumentKind::Text) {
            if (!value->as_string())
                throw ClientError { "argument " + argument.name + " must be text" };
            check_control_text(argument.name, *value->as_string());
            return *value->as_string();
        }
        const auto number = value->as_number();
        if (!number || !std::isfinite(*number))
            throw ClientError { "argument " + argument.name + " must be a number" };
        if (argument.kind == ArgumentKind::Integer && std::trunc(*number) != *number)
            throw ClientError { "argument " + argument.name + " must be an integer" };
        return number_text(*number);
    }

    std::vector<std::string> build_commands(const OperationSpec& operation, const JsonValue& arguments)
    {
        std::map<std::string, std::string> values;
        for (const auto& argument : operation.arguments) {
            const auto value = text_argument(arguments, argument);
            if (!value.empty())
                values[argument.name] = value;
        }
        auto get = [&](const std::string& name) { return values.at(name); };
        const auto has = [&](const std::string& name) { return values.contains(name); };
        const auto& name = operation.name;
        if (name == "status" || name == "home" || name == "unlock" || name == "volume-up" || name == "volume-down")
            return { name };
        if (name == "tap")
            return { "tap " + get("x") + " " + get("y") + (has("hold_ms") ? " " + get("hold_ms") : "") };
        if (name == "drag")
            return { "drag " + get("x1") + " " + get("y1") + " " + get("x2") + " " + get("y2") +
                     (has("duration_ms") ? " " + get("duration_ms") : "") +
                     (has("steps") ? " " + get("steps") : "") };
        if (name == "lock")
            return { has("hold_ms") ? "lock " + get("hold_ms") : std::string { "lock" } };
        if (name == "button") {
            const auto button = get("button");
            if (button != "home" && button != "lock" && button != "volume-up" && button != "volume-down")
                throw ClientError { "button must be home, lock, volume-up or volume-down" };
            if (has("hold_ms"))
                return { "hold " + button + " " + get("hold_ms") };
            return { "button " + button + " down", "button " + button + " up" };
        }
        if (name == "screenshot") {
            const auto path = get("path");
            if (path.find('\n') != std::string::npos || path.empty() || path.front() != '/')
                throw ClientError { "screenshot path must be an absolute path" };
            return { "snapshot " + path };
        }
        if (name == "processes")
            return { has("filter") ? "ps " + get("filter") : std::string { "ps" } };
        if (name == "threads")
            return { "threads " + get("process") };
        if (name == "log")
            return { "log " + (has("count") ? get("count") : std::string { "100" }) };
        if (name == "settle")
            return { "settle" };
        throw ClientError { "operation has no command: " + name };
    }

}

struct Connection::Impl {
    int descriptor { -1 };
    std::thread reader;
    std::mutex mutex;
    std::condition_variable changed;
    std::mutex write_mutex;
    std::map<std::string, JsonValue> replies;
    std::deque<JsonValue> events;
    std::optional<JsonValue> hello;
    bool closed { false };
    std::uint64_t next_id { 1 };

    void read_loop()
    {
        std::string buffer;
        char chunk[8192];
        while (true) {
            const auto count = ::read(descriptor, chunk, sizeof(chunk));
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
            buffer.append(chunk, static_cast<std::size_t>(count));
            std::size_t newline = 0;
            while ((newline = buffer.find('\n')) != std::string::npos) {
                const auto line = buffer.substr(0, newline);
                buffer.erase(0, newline + 1U);
                dispatch(line);
            }
        }
        std::lock_guard lock { mutex };
        closed = true;
        auto closing = JsonValue::object();
        closing["type"] = "closed";
        events.push_back(closing);
        changed.notify_all();
    }

    void dispatch(const std::string& line)
    {
        const auto parsed = JsonValue::parse(line);
        if (!parsed || !parsed->is_object())
            return;
        const auto* type = parsed->find("type");
        const auto kind = type && type->as_string() ? *type->as_string() : std::string { };
        std::lock_guard lock { mutex };
        if (kind == "hello") {
            hello = *parsed;
        } else if (kind == "reply") {
            const auto* id = parsed->find("id");
            if (id)
                replies.insert_or_assign(id->dump(), *parsed);
        } else {
            if (events.size() >= maximum_events)
                events.pop_front();
            events.push_back(*parsed);
        }
        changed.notify_all();
    }
};

Connection::Connection(std::unique_ptr<Impl> impl) : impl_ { std::move(impl) } { }

Connection::~Connection()
{
    if (!impl_)
        return;
    ::shutdown(impl_->descriptor, SHUT_RDWR);
    if (impl_->reader.joinable())
        impl_->reader.join();
    ::close(impl_->descriptor);
}

std::unique_ptr<Connection> Connection::open(const std::filesystem::path& socket, std::chrono::milliseconds timeout)
{
    auto impl = std::make_unique<Impl>();
    const auto text = socket.string();
    sockaddr_un address { };
    if (text.size() >= sizeof(address.sun_path))
        throw ClientError { "socket path is too long: " + text };
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, text.c_str(), text.size() + 1U);
    impl->descriptor = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (impl->descriptor < 0)
        throw ClientError { "cannot create a socket: " + errno_text() };
    const int on = 1;
    ::setsockopt(impl->descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
    if (::connect(impl->descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        const auto reason = errno_text();
        ::close(impl->descriptor);
        throw ClientError { "cannot connect to " + text + ": " + reason };
    }
    auto* raw = impl.get();
    impl->reader = std::thread { [raw] { raw->read_loop(); } };
    auto connection = std::unique_ptr<Connection>(new Connection { std::move(impl) });
    std::unique_lock lock { connection->impl_->mutex };
    if (!connection->impl_->changed.wait_for(lock, timeout,
            [&] { return connection->impl_->hello || connection->impl_->closed; }) ||
        !connection->impl_->hello) {
        throw ClientError { "no hello from " + text };
    }
    const auto* version = connection->impl_->hello->find("protocol");
    if (!version || !version->as_number() || static_cast<int>(*version->as_number()) != protocol::protocol_version)
        throw ClientError { "the session at " + text + " speaks another protocol version" };
    return connection;
}

const JsonValue& Connection::hello() const
{
    return *impl_->hello;
}

JsonValue Connection::request(std::string_view command, std::chrono::milliseconds timeout)
{
    check_control_text("command", command);
    std::uint64_t id = 0;
    {
        std::lock_guard lock { impl_->mutex };
        if (impl_->closed)
            throw ClientError { "the connection to the session was lost" };
        id = impl_->next_id++;
    }
    auto envelope = JsonValue::object();
    envelope["id"] = id;
    envelope["command"] = std::string { command };
    auto line = envelope.dump();
    line.push_back('\n');
    {
        std::lock_guard write_lock { impl_->write_mutex };
        std::size_t sent_total = 0;
        while (sent_total < line.size()) {
            const auto sent = ::send(impl_->descriptor, line.data() + sent_total, line.size() - sent_total, 0);
            if (sent < 0 && errno == EINTR)
                continue;
            if (sent <= 0)
                throw ClientError { "cannot send to the session: " + errno_text() };
            sent_total += static_cast<std::size_t>(sent);
        }
    }
    const auto key = std::to_string(id);
    std::unique_lock lock { impl_->mutex };
    const auto ready = impl_->changed.wait_for(lock, timeout, [&] {
        return impl_->replies.contains(key) || impl_->closed;
    });
    const auto found = impl_->replies.find(key);
    if (found != impl_->replies.end()) {
        auto reply = found->second;
        impl_->replies.erase(found);
        return reply;
    }
    if (!ready)
        throw ClientError { "no reply to '" + std::string { command } + "' within " +
                            std::to_string(timeout.count()) + " ms" };
    throw ClientError { "the connection to the session was lost before it replied to '" + std::string { command } + "'" };
}

std::optional<JsonValue> Connection::next_event(std::chrono::milliseconds timeout)
{
    std::unique_lock lock { impl_->mutex };
    impl_->changed.wait_for(lock, timeout, [&] { return !impl_->events.empty(); });
    if (impl_->events.empty())
        return std::nullopt;
    auto event = impl_->events.front();
    impl_->events.pop_front();
    return event;
}

bool Connection::closed() const
{
    std::lock_guard lock { impl_->mutex };
    return impl_->closed;
}

const std::vector<std::string>& operation_names()
{
    static const auto names = [] {
        std::vector<std::string> result;
        for (const auto& operation : operation_table())
            result.push_back(operation.name);
        return result;
    }();
    return names;
}

JsonValue operation_schema()
{
    auto operations = JsonValue::array();
    for (const auto& operation : operation_table()) {
        auto entry = JsonValue::object();
        entry["name"] = operation.name;
        entry["description"] = operation.help;
        auto properties = JsonValue::object();
        auto required = JsonValue::array();
        for (const auto& argument : operation.arguments) {
            auto property = JsonValue::object();
            property["type"] = argument.kind == ArgumentKind::Text ? "string"
                : argument.kind == ArgumentKind::Integer ? "integer" : "number";
            property["description"] = argument.help;
            properties[argument.name] = property;
            if (argument.required)
                required.push_back(argument.name);
        }
        auto schema = JsonValue::object();
        schema["type"] = "object";
        schema["properties"] = properties;
        schema["required"] = required;
        entry["arguments"] = schema;
        operations.push_back(entry);
    }
    return operations;
}

JsonValue execute(Connection& connection, std::string_view operation, const JsonValue& arguments,
    std::chrono::milliseconds timeout)
{
    const auto& spec = find_operation(operation);
    const auto commands = build_commands(spec, arguments);
    if (spec.name == "settle") {
        const auto timeout_ms = arguments.find("timeout_ms") && arguments.find("timeout_ms")->as_number()
            ? std::chrono::milliseconds { static_cast<std::int64_t>(*arguments.find("timeout_ms")->as_number()) }
            : std::chrono::milliseconds { 60000 };
        const auto deadline = Clock::now() + timeout_ms;
        auto reply = connection.request("settle", timeout);
        std::string id;
        if (const auto* records = reply.find("records"); records && records->as_array()) {
            for (const auto& record : *records->as_array()) {
                const auto text = record.as_string() ? *record.as_string() : std::string { };
                if (text.starts_with("[transition] settle id="))
                    id = text.substr(std::string { "[transition] settle id=" }.size());
            }
        }
        if (id.empty())
            throw ClientError { "the session did not start a settle" };
        const auto marker = "[transition] internal-stable id=" + id;
        while (Clock::now() < deadline) {
            const auto event = connection.next_event(std::chrono::milliseconds { 100 });
            if (!event || event->find("type")->as_string() == nullptr)
                continue;
            if (*event->find("type")->as_string() == "closed")
                throw ClientError { "the connection to the session was lost while settling" };
            if (*event->find("type")->as_string() == "record" && event->find("text") && event->find("text")->as_string() &&
                *event->find("text")->as_string() == "[transition] settle-timeout id=" + id)
                throw ClientError { "the display did not settle before the session's deadline" };
            if (*event->find("type")->as_string() == "record" && event->find("text") &&
                event->find("text")->as_string() && *event->find("text")->as_string() == marker) {
                auto result = JsonValue::object();
                result["ok"] = true;
                result["settled"] = true;
                result["id"] = id;
                return result;
            }
        }
        throw ClientError { "the display did not settle within " +
                            std::to_string(timeout_ms.count()) + " ms" };
    }
    JsonValue reply;
    for (const auto& command : commands) {
        reply = connection.request(command, timeout);
        const auto* ok = reply.find("ok");
        if (!ok || ok->as_bool() != true)
            return reply;
    }
    if (spec.name == "screenshot" && reply.find("ok") && reply.find("ok")->as_bool() == true)
        reply["path"] = *arguments.find("path")->as_string();
    return reply;
}

void unlock_after_boot(const SessionRecord& record, std::chrono::milliseconds timeout)
{
    auto connection = Connection::open(record.socket, std::min(timeout, std::chrono::milliseconds { 5000 }));
    auto settle = JsonValue::object();
    settle["timeout_ms"] = static_cast<std::int64_t>(timeout.count());
    execute(*connection, "settle", settle, timeout);
    execute(*connection, "unlock", JsonValue::object(), timeout);
}

std::optional<SessionRecord> find_session(const std::filesystem::path& folder, std::string_view selector)
{
    const auto sessions = protocol::list_sessions(folder);
    std::vector<SessionRecord> matches;
    for (const auto& session : sessions) {
        if (selector.empty() || session.id == selector || session.label == selector ||
            std::to_string(session.pid) == selector)
            matches.push_back(session);
    }
    if (selector.empty() && matches.size() > 1)
        throw ClientError { "more than one session runs; name one" };
    if (matches.size() > 1)
        throw ClientError { "more than one session matches '" + std::string { selector } + "'" };
    if (matches.empty())
        return std::nullopt;
    return matches.front();
}

std::vector<std::string> boot_arguments(EmulatorDialect dialect, const std::filesystem::path& rootfs,
    const std::string& device, const std::filesystem::path& cache_folder, const std::string& graphics,
    const std::string& network, int time_dilation, const std::string& kernel_arguments);

std::size_t reap_spawned_supervisors()
{
    std::lock_guard lock { spawned_supervisors_mutex };
    std::size_t reaped_count = 0;
    for (auto found = spawned_supervisors.begin(); found != spawned_supervisors.end();) {
        int status = 0;
        const auto reaped = ::waitpid(*found, &status, WNOHANG);
        if (reaped == *found || (reaped < 0 && errno == ECHILD)) {
            found = spawned_supervisors.erase(found);
            ++reaped_count;
        } else {
            ++found;
        }
    }
    return reaped_count;
}

namespace {

    constexpr int run_lock_descriptor = 3;
    constexpr std::string_view kept_marker = "kept";

    class RunGuard {
    public:
        RunGuard(int lock, std::filesystem::path folder, std::filesystem::path lock_file)
            : lock_ { lock }, folder_ { std::move(folder) }, lock_file_ { std::move(lock_file) }
        {
        }
        ~RunGuard()
        {
            if (!keep_) {
                std::error_code ignored;
                std::filesystem::remove_all(folder_, ignored);
                ::unlink(lock_file_.c_str());
            }
            ::close(lock_);
        }
        RunGuard(const RunGuard&) = delete;
        RunGuard& operator=(const RunGuard&) = delete;

        [[nodiscard]] int lock() const { return lock_; }
        void keep() { keep_ = true; }

    private:
        int lock_;
        std::filesystem::path folder_;
        std::filesystem::path lock_file_;
        bool keep_ { false };
    };

    void reap_abandoned_runs(const std::filesystem::path& runs)
    {
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator { runs, error }) {
            const auto name = entry.path().filename().string();
            if (!name.starts_with("run-") || !name.ends_with(".lock"))
                continue;
            const auto folder = runs / (name.substr(0, name.size() - std::string_view { ".lock" }.size()) + ".noindex");
            const auto descriptor = ::open(entry.path().c_str(), O_RDONLY | O_CLOEXEC);
            if (descriptor < 0)
                continue;
            if (::flock(descriptor, LOCK_EX | LOCK_NB) == 0) {
                std::error_code ignored;
                if (!std::filesystem::exists(folder / std::string { kept_marker }, ignored)) {
                    std::filesystem::remove_all(folder, ignored);
                    ::unlink(entry.path().c_str());
                }
            }
            ::close(descriptor);
        }
    }

}

void check_socket_folder(const std::filesystem::path& sessions_folder)
{
    sockaddr_un address { };
    const auto limit = sizeof(address.sun_path) - 1U;
    const auto longest = protocol::session_socket_path(sessions_folder, "2147483647-ffffffff").string();
    if (longest.size() > limit) {
        throw ClientError { "the sessions folder " + sessions_folder.string() + " is too long: a session socket in it would be " +
            std::to_string(longest.size()) + " bytes and the limit is " + std::to_string(limit) +
            " bytes; choose a shorter --sessions-folder" };
    }
}

LaunchResult launch_session(const LaunchOptions& options)
{
    check_socket_folder(options.sessions_folder);
    reap_spawned_supervisors();
    reap_abandoned_runs(options.runs_folder);
    if (options.time_dilation < 1 || options.time_dilation > 16)
        throw ClientError { "the time dilation must be from 1 to 16, not " + std::to_string(options.time_dilation) };
    if (!std::filesystem::is_regular_file(options.supervisor_program))
        throw ClientError { "no session supervisor at " + options.supervisor_program.string() };
    if (!std::filesystem::is_regular_file(options.emulator_program))
        throw ClientError { "no emulator program at " + options.emulator_program.string() };
    if (!std::filesystem::is_directory(options.firmware_rootfs))
        throw ClientError { "no root filesystem at " + options.firmware_rootfs.string() };
    const auto devices = list_devices(options.emulator_program);
    if (std::find(devices.begin(), devices.end(), options.device) == devices.end())
        throw ClientError { "the emulator cannot start " + options.device };
    const auto token = random_token();
    const auto lock_file = options.runs_folder / ("run-" + token + ".lock");
    std::filesystem::create_directories(options.runs_folder);
    const auto lock = ::open(lock_file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0)
        throw ClientError { "cannot create " + lock_file.string() + ": " + errno_text() };
    if (::flock(lock, LOCK_EX) != 0) {
        ::close(lock);
        throw ClientError { "cannot lock " + lock_file.string() + ": " + errno_text() };
    }
    LaunchResult result;
    result.run_folder = options.runs_folder / ("run-" + token + ".noindex");
    RunGuard guard { lock, result.run_folder, lock_file };
    std::filesystem::create_directories(result.run_folder);
    if (::chmod(result.run_folder.c_str(), 0700) != 0)
        throw ClientError { "cannot restrict " + result.run_folder.string() + " to its owner: " + errno_text() };
    const auto rootfs = result.run_folder / "rootfs";
    if (::clonefile(options.firmware_rootfs.c_str(), rootfs.c_str(), 0) != 0)
        throw ClientError { "cannot clone " + options.firmware_rootfs.string() + " to " + rootfs.string() + ": " + errno_text() };
    if (const auto version = options.setup_version ? options.setup_version : setup_version_of(rootfs))
        mark_setup_done(rootfs, version);
    keep_screen_lit(rootfs);
    const auto installer = options.installer_program.empty() ? bundled_installer_program() : options.installer_program;
    if (std::filesystem::is_regular_file(installer))
        place_guest_installer(rootfs, installer);
    std::filesystem::create_directories(options.cache_folder);
    result.log_file = result.run_folder / "emulator.log";

    std::vector<std::string> arguments {
        options.supervisor_program.string(),
        "--sessions-folder", options.sessions_folder.string(),
        "--run-folder", result.run_folder.string(),
        "--emulator", options.emulator_program.string(),
        "--device", options.device, "--release", options.release,
        "--time-scale", std::to_string(options.time_dilation),
        "--network", options.network, "--graphics", options.graphics,
        "--host-cache", options.cache_folder.string(),
        "--frame-source", options.dialect == EmulatorDialect::ILEmu ? "shared" : "png",
        "--run-lock", std::to_string(run_lock_descriptor),
    };
    if (!options.label.empty()) {
        arguments.push_back("--label");
        arguments.push_back(options.label);
    }
    arguments.push_back("--");
    arguments.push_back("boot");
    const auto boot = boot_arguments(options.dialect, rootfs, options.device, options.cache_folder,
        options.graphics, options.network, options.time_dilation, options.boot_arguments);
    arguments.insert(arguments.end(), boot.begin(), boot.end());
    std::vector<char*> argv;
    for (auto& argument : arguments)
        argv.push_back(argument.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, result.log_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&actions, guard.lock(), run_lock_descriptor);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT);
    const auto program = options.supervisor_program.string();
    const auto spawned = posix_spawn(&result.pid, program.c_str(), &actions, &attributes, argv.data(), *_NSGetEnviron());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    if (spawned != 0)
        throw ClientError { "cannot start " + program + ": " + std::strerror(spawned) };
    std::lock_guard owner { spawned_supervisors_mutex };
    spawned_supervisors.insert(result.pid);
    guard.keep();
    return result;
}

namespace {

    void signal_spawned(pid_t pid, int signal_number)
    {
        std::lock_guard lock { spawned_supervisors_mutex };
        if (spawned_supervisors.contains(pid))
            ::kill(pid, signal_number);
    }

    bool reap_if_exited(pid_t pid)
    {
        std::lock_guard lock { spawned_supervisors_mutex };
        if (!spawned_supervisors.contains(pid))
            return true;
        int status = 0;
        const auto reaped = ::waitpid(pid, &status, WNOHANG);
        if (reaped == pid || (reaped < 0 && errno == ECHILD)) {
            spawned_supervisors.erase(pid);
            return true;
        }
        return false;
    }

    void terminate_launched(pid_t pid)
    {
        if (pid <= 0)
            return;
        signal_spawned(pid, SIGTERM);
        const auto deadline = Clock::now() + std::chrono::seconds { 15 };
        while (Clock::now() < deadline) {
            if (reap_if_exited(pid))
                return;
            ::usleep(20'000);
        }
        signal_spawned(pid, SIGKILL);
        while (!reap_if_exited(pid))
            ::usleep(20'000);
    }

}

StartedSession start_session(const LaunchOptions& options, std::chrono::milliseconds timeout, bool unlock)
{
    const auto launched = launch_session(options);
    try {
        auto record = wait_for_announcement(options.sessions_folder, launched.pid, timeout);
        if (unlock)
            unlock_after_boot(record, timeout);
        return StartedSession { std::move(record), launched.run_folder };
    } catch (...) {
        terminate_launched(launched.pid);
        std::error_code ignored;
        std::filesystem::remove_all(launched.run_folder, ignored);
        throw;
    }
}

EmulatorDialect dialect_from_name(std::string_view name)
{
    if (name == "revenant")
        return EmulatorDialect::Revenant;
    if (name == "ilemu")
        return EmulatorDialect::ILEmu;
    throw ClientError { "emulator dialect must be revenant or ilemu" };
}

std::string_view dialect_name(EmulatorDialect dialect)
{
    return dialect == EmulatorDialect::ILEmu ? "ilemu" : "revenant";
}

std::vector<std::string> boot_arguments(EmulatorDialect dialect, const std::filesystem::path& rootfs,
    const std::string& device, const std::filesystem::path& cache_folder, const std::string& graphics,
    const std::string& network, int time_dilation, const std::string& kernel_arguments)
{
    std::vector<std::string> arguments {
        "boot", "--rootfs", rootfs.string(),
        "--device", device, "--host-cache", cache_folder.string(),
        "--display", "headless", "--gles-backend", graphics,
        "--network", network,
    };
    if (dialect == EmulatorDialect::ILEmu) {
        arguments.insert(arguments.end(), { "--time-dilation", std::to_string(time_dilation) });
    } else {
        arguments.insert(arguments.end(), { "--time-scale", std::to_string(time_dilation) });
    }
    if (!kernel_arguments.empty())
        arguments.insert(arguments.end(), { "--boot-args", kernel_arguments });
    return arguments;
}

SessionRecord wait_for_announcement(const std::filesystem::path& sessions_folder, pid_t pid,
    std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        for (const auto& session : protocol::list_sessions(sessions_folder)) {
            if (session.pid == pid)
                return session;
        }
        if (::kill(pid, 0) != 0 && errno == ESRCH)
            throw ClientError { "the emulator exited before it announced itself" };
        std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
    }
    throw ClientError { "the emulator did not announce itself within " + std::to_string(timeout.count()) + " ms" };
}

void stop_session(const SessionRecord& record, std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    try {
        auto connection = Connection::open(record.socket, std::min(timeout, std::chrono::milliseconds { 5000 }));
        connection->request("quit", std::min(timeout, std::chrono::milliseconds { 5000 }));
    } catch (const ClientError&) {
        if (process_gone(record))
            return;
        throw;
    }
    while (Clock::now() < deadline) {
        if (process_gone(record))
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
    }
    throw ClientError { "session " + record.id + " did not exit within " + std::to_string(timeout.count()) + " ms" };
}

namespace {

    std::vector<std::string> split_on(const std::string& text, std::string_view separator)
    {
        std::vector<std::string> parts;
        std::size_t start = 0;
        while (start <= text.size() && !text.empty()) {
            const auto found = text.find(separator, start);
            parts.push_back(text.substr(start, found == std::string::npos ? std::string::npos : found - start));
            if (found == std::string::npos)
                break;
            start = found + separator.size();
        }
        return parts;
    }

    std::vector<int> version_numbers(const std::string& version)
    {
        std::vector<int> numbers;
        for (const auto& part : split_on(version, ".")) {
            numbers.push_back(part.empty() ? 0 : std::atoi(part.c_str()));
        }
        return numbers;
    }

    int compare_versions(const std::string& left, const std::string& right)
    {
        const auto a = version_numbers(left);
        const auto b = version_numbers(right);
        for (std::size_t index = 0; index < std::max(a.size(), b.size()); ++index) {
            const auto x = index < a.size() ? a[index] : 0;
            const auto y = index < b.size() ? b[index] : 0;
            if (x != y)
                return x < y ? -1 : 1;
        }
        return 0;
    }

    std::filesystem::path rootfs_of(const SessionRecord& session)
    {
        if (session.run_folder.empty())
            throw ClientError { "session " + session.id + " does not name its run folder, so it cannot take an install" };
        return std::filesystem::path { session.run_folder } / "rootfs";
    }

    std::map<std::string, std::string> result_fields(const std::string& text)
    {
        std::map<std::string, std::string> fields;
        std::istringstream lines { text };
        std::string line;
        while (std::getline(lines, line)) {
            const auto separator = line.find('=');
            if (separator != std::string::npos)
                fields[line.substr(0, separator)] = line.substr(separator + 1);
        }
        return fields;
    }

    RootFolder install_root(const SessionRecord& session)
    {
        if (session.run_folder.empty())
            throw ClientError { "session " + session.id + " does not name its run folder, so it cannot take an install" };
        RootFolder root { rootfs_of(session) };
        const auto folder = root.lstat("/" + std::string { guest_install_folder });
        if (!folder || !S_ISDIR(folder->st_mode))
            throw ClientError { "session " + session.id + " has no guest installer: " + std::string { guest_install_folder } + " is missing" };
        return root;
    }

    bool is_request_token(std::string_view token)
    {
        return token.size() == 8U && token.find_first_not_of("0123456789abcdef") == std::string_view::npos;
    }

    void remove_orphaned_answers(const RootFolder& root, const std::string& requests)
    {
        constexpr std::time_t stale_temporary_seconds = 600;
        const auto now = static_cast<std::time_t>(std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        const auto names = root.list(requests);
        const auto present = [&names](const std::string& name) {
            return std::find(names.begin(), names.end(), name) != names.end();
        };
        for (const auto& name : names) {
            const auto token = name.substr(0, name.find('.'));
            if (!is_request_token(token) || name == token)
                continue;
            const auto path = requests + "/" + name;
            if (name == token + ".request") {
                const auto text = root.read_file(path);
                const auto fields = result_fields(text.value_or(std::string { }));
                const auto deadline = fields.find("deadline");
                if (deadline == fields.end())
                    continue;
                std::time_t expires = 0;
                const auto [end, error] = std::from_chars(deadline->second.data(), deadline->second.data() + deadline->second.size(), expires);
                if (error != std::errc { } || end != deadline->second.data() + deadline->second.size() || expires >= now)
                    continue;
                root.remove(path);
                continue;
            }
            if (present(token + ".request"))
                continue;
            if (name.ends_with(".tmp")) {
                const auto status = root.lstat(path);
                if (!status || now - status->st_mtime < stale_temporary_seconds)
                    continue;
            }
            root.remove(path);
        }
    }

    GuestAnswer ask_guest(const SessionRecord& session, const std::string& body, std::chrono::milliseconds timeout,
        std::string_view output_suffix = { })
    {
        const auto root = install_root(session);
        const auto requests = "/" + std::string { guest_install_folder } + "/requests";
        remove_orphaned_answers(root, requests);
        const auto token = random_token();
        const auto request = requests + "/" + token + ".request";
        const auto results = requests + "/" + token + ".result";
        const auto temporary = requests + "/" + token + ".request.tmp";
        const auto output = requests + "/" + token + std::string { output_suffix };
        const auto expires_at = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch() + timeout).count();
        root.write_file(temporary, body + "deadline=" + std::to_string(expires_at) + "\n");
        root.rename(temporary, request);
        const auto deadline = Clock::now() + timeout;
        while (!root.lstat(results) && Clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds { 200 });
        if (!root.lstat(results)) {
            root.remove(request);
            if (!root.lstat(results)) {
                throw ClientError { "the guest installer of session " + session.id + " did not answer within " +
                    std::to_string(timeout.count()) + " ms; the request is withdrawn and no answer was written, so it is reported as not taken" };
            }
        }
        const auto fields = result_fields(root.read_file(results).value_or(std::string { }));
        const auto field = [&fields](const std::string& key) {
            const auto found = fields.find(key);
            return found == fields.end() ? std::string { } : found->second;
        };
        GuestAnswer answer;
        answer.ok = field("status") == "ok";
        answer.error = field("error");
        if (!field("detail").empty())
            answer.details = split_on(field("detail"), " | ");
        if (!output_suffix.empty() && root.lstat(output)) {
            answer.output = root.read_file(output).value_or(std::string { });
            root.remove(output);
        }
        root.remove(request);
        root.remove(results);
        return answer;
    }

    std::optional<std::filesystem::path> find_ldid()
    {
        if (const auto* variable = std::getenv("PATH")) {
            for (const auto& directory : split_on(variable, ":")) {
                const auto candidate = std::filesystem::path { directory } / "ldid";
                if (std::filesystem::is_regular_file(candidate))
                    return candidate;
            }
        }
        std::error_code error;
        for (const auto& entry : std::filesystem::recursive_directory_iterator { home_folder() / ".xmake" / "packages" / "l" / "ldid", error }) {
            if (entry.path().filename() == "ldid" && entry.path().parent_path().filename() == "bin")
                return entry.path();
        }
        return std::nullopt;
    }

    bool is_macho_file(const std::filesystem::path& path)
    {
        std::ifstream input { path, std::ios::binary };
        std::uint32_t magic = 0;
        input.read(reinterpret_cast<char*>(&magic), sizeof(magic));
        return input.gcount() == sizeof(magic) && (magic == 0xfeedfaceU || magic == 0xfeedfacfU ||
            magic == 0xcafebabeU || magic == 0xcefaedfeU || magic == 0xcffaedfeU || magic == 0xbebafecaU);
    }

    void place_tree(const RootFolder& root, const std::filesystem::path& source, const std::string& guest,
        const std::map<std::string, mode_t>& directory_modes)
    {
        std::vector<std::pair<std::string, mode_t>> created;
        for (const auto& entry : std::filesystem::recursive_directory_iterator { source }) {
            const auto relative = std::filesystem::relative(entry.path(), source).generic_string();
            const auto target = "/" + guest + (guest.empty() ? "" : "/") + relative;
            if (entry.is_symlink()) {
                root.make_symlink(target, std::filesystem::read_symlink(entry.path()).string());
            } else if (entry.is_directory()) {
                if (root.make_directory(target)) {
                    const auto found = directory_modes.find(relative);
                    created.emplace_back(target, found == directory_modes.end() ? mode_t { 0755 } : found->second);
                }
            } else if (entry.is_regular_file()) {
                root.copy_file(entry.path(), target, static_cast<mode_t>(entry.status().permissions()) & 07777);
            } else {
                throw RefusedError { relative + " is neither a folder, a link nor a regular file, so it is refused" };
            }
        }
        for (auto folder = created.rbegin(); folder != created.rend(); ++folder)
            root.set_directory_mode(folder->first, folder->second);
    }

    void copy_tree(const RootFolder& root, const std::filesystem::path& source, const std::string& guest)
    {
        root.make_directories(guest);
        for (const auto& entry : std::filesystem::recursive_directory_iterator { source }) {
            const auto relative = std::filesystem::relative(entry.path(), source).generic_string();
            const auto target = guest + "/" + relative;
            if (entry.is_symlink())
                throw RefusedError { relative + " is a symbolic link; a package with links is refused" };
            if (entry.is_directory()) {
                root.make_directories(target);
            } else if (entry.is_regular_file()) {
                root.copy_file(entry.path(), target, is_macho_file(entry.path()) ? 0755 : 0644);
            } else {
                throw RefusedError { relative + " is neither a folder nor a regular file, so it is refused" };
            }
        }
    }

    std::vector<std::string> archive_entries(const std::filesystem::path& archive);

    std::optional<std::string> normalized_inside(const std::string& base, const std::string& target)
    {
        std::vector<std::string> parts;
        auto add = [&](const std::string& text) {
            std::size_t start = 0;
            while (start <= text.size()) {
                const auto slash = text.find('/', start);
                const auto part = text.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
                if (part == "..") {
                    if (parts.empty())
                        return false;
                    parts.pop_back();
                } else if (!part.empty() && part != ".") {
                    parts.push_back(part);
                }
                if (slash == std::string::npos)
                    break;
                start = slash + 1;
            }
            return true;
        };
        if (!add(base) || !add(target))
            return std::nullopt;
        std::string joined;
        for (const auto& part : parts)
            joined += (joined.empty() ? "" : "/") + part;
        return joined;
    }

    std::optional<std::string> guest_path_inside(const std::string& folder, const std::string& guest)
    {
        if (!guest.starts_with("/"))
            return std::nullopt;
        const auto normalized = normalized_inside("", guest.substr(1));
        if (!normalized || !normalized->starts_with(folder + "/"))
            return std::nullopt;
        return "/" + *normalized;
    }

    void refuse_unsafe_deb_tree(const std::filesystem::path& folder, std::map<std::string, mode_t>& directory_modes)
    {
        constexpr std::uintmax_t maximum_bytes = 2ULL * 1024 * 1024 * 1024;
        std::uintmax_t total = 0;
        std::vector<std::filesystem::path> folders { folder };
        while (!folders.empty()) {
            const auto current = folders.back();
            folders.pop_back();
            std::error_code error;
            std::filesystem::permissions(current, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, error);
            for (const auto& entry : std::filesystem::directory_iterator { current, error }) {
                const auto relative = std::filesystem::relative(entry.path(), folder, error).generic_string();
                const auto status = entry.symlink_status(error);
                if (error)
                    throw RefusedError { "cannot read " + relative + " in the package data, so the package is refused" };
                if (std::filesystem::is_directory(status))
                    directory_modes[relative] = static_cast<mode_t>(status.permissions()) & 07777;
                if (std::filesystem::is_symlink(status)) {
                    const auto target = std::filesystem::read_symlink(entry.path(), error).string();
                    if (error || target.empty() || target.starts_with("/"))
                        throw RefusedError { "the link " + relative + " points outside the package, so it is refused" };
                    const auto parent = std::filesystem::path { relative }.parent_path().generic_string();
                    const auto resolved = normalized_inside(parent, target);
                    if (!resolved || resolved->empty())
                        throw RefusedError { "the link " + relative + " points outside the package, so it is refused" };
                    std::filesystem::path walk = folder;
                    for (const auto& part : std::filesystem::path { *resolved }) {
                        walk /= part;
                        if (std::filesystem::is_symlink(walk, error))
                            throw RefusedError { "the link " + relative + " points at another link, so it is refused" };
                    }
                } else if (std::filesystem::is_directory(status)) {
                    folders.push_back(entry.path());
                } else if (std::filesystem::is_regular_file(status)) {
                    struct stat information { };
                    if (::stat(entry.path().c_str(), &information) != 0)
                        throw RefusedError { "cannot read " + relative + ", so the package is refused" };
                    if (information.st_nlink > 1)
                        throw RefusedError { "the package data holds a hard link at " + relative + ", so it is refused" };
                    total += std::filesystem::file_size(entry.path(), error);
                    if (total > maximum_bytes)
                        throw RefusedError { "the package data declares more than 2 GiB, so it is refused" };
                } else {
                    throw RefusedError { "the package data holds " + relative + ", which is not a file, folder or link, so it is refused" };
                }
            }
        }
    }

    void refuse_escaping_names(const std::vector<std::string>& names)
    {
        for (const auto& name : names) {
            check_control_text("package path", name);
            bool escapes = name.starts_with("/");
            for (const auto& part : std::filesystem::path { name })
                escapes = escapes || part == "..";
            if (escapes)
                throw RefusedError { "the package holds the path " + name + ", which leaves the root, so it is refused" };
        }
    }

    std::filesystem::path extract_deb_data(const std::filesystem::path& archive, const std::filesystem::path& scratch,
        std::map<std::string, mode_t>& directory_modes)
    {
        refuse_escaping_names(archive_entries(archive));
        const auto data = scratch / "data";
        std::filesystem::create_directories(data);
        if (!capture_output("/usr/bin/tar", { "-xpf", archive.string(), "-C", data.string() }))
            throw RefusedError { "the data of " + archive.filename().string() + " cannot be unpacked, so it is refused" };
        refuse_unsafe_deb_tree(data, directory_modes);
        return data;
    }

    std::vector<std::string> archive_entries(const std::filesystem::path& archive)
    {
        std::vector<std::string> entries;
        const auto listing = capture_output("/usr/bin/tar", { "-tf", archive.string() });
        if (!listing)
            return entries;
        for (auto entry : split_on(*listing, "\n")) {
            while (entry.starts_with("./"))
                entry = entry.substr(2);
            if (!entry.empty())
                entries.push_back(entry);
        }
        return entries;
    }

    void write_bytes(const std::filesystem::path& path, const std::string& bytes)
    {
        protocol::write_file_checked(path, bytes);
    }

    void install_bundle(const SessionRecord& session, const std::filesystem::path& bundle, InstallResult& result,
        std::chrono::milliseconds timeout)
    {
        const auto app = application_info(bundle);
        const auto name = app.display_name;
        if (app.bundle_identifier.empty() || app.executable_name.empty())
            throw RefusedError { bundle.filename().string() + " has no CFBundleIdentifier or CFBundleExecutable, so it is not an application" };
        check_bundle_identifier(app.bundle_identifier);
        check_guest_text("application folder", bundle.filename().string());
        if (!plain_file_name(app.executable_name))
            throw RefusedError { name + " names as its executable " + app.executable_name + ", which is not one plain file name, so it is refused" };
        if (!app.slices)
            throw RefusedError { name + " has no readable Mach-O executable, so it is refused" };
        bool encrypted = false;
        bool armv7 = false;
        bool signed_all = true;
        for (const auto& slice : *app.slices) {
            encrypted = encrypted || slice.encrypted;
            armv7 = armv7 || (slice.cpu_type == 12U && (slice.cpu_subtype == 6U || slice.cpu_subtype == 9U));
            signed_all = signed_all && slice.signed_code;
        }
        if (encrypted) {
            throw RefusedError { encrypted_app_refusal(name) };
        }
        if (!armv7) {
            throw RefusedError { name + " has no ARMv6 or ARMv7 executable, and this device is an ARMv7 iPhone, so it is refused." };
        }
        if (session.release.empty()) {
            throw RefusedError { "session " + session.id + " names no iOS release, so the minimum version of " + name +
                " cannot be checked" };
        }
        if (!app.minimum_os.empty() && compare_versions(app.minimum_os, session.release) > 0) {
            throw RefusedError { name + " needs iOS " + app.minimum_os + "; this session runs iOS " + session.release +
                ", so it is refused." };
        }

        const auto root = install_root(session);
        const auto guest = "/Applications/" + bundle.filename().string();
        root.make_directories("/Applications");
        root.remove(guest);
        copy_tree(root, bundle, guest);
        if (!signed_all) {
            const auto ldid = find_ldid();
            if (!ldid)
                throw RefusedError { name + " is not signed, and no ldid was found to sign it ad hoc" };
            const auto executable = root.host_path(guest + "/" + app.executable_name).string();
            if (!capture_output(*ldid, { "-S", executable }))
                throw RefusedError { name + " could not be signed ad hoc with " + ldid->string() };
        }
        result.answer = ask_guest(session, "kind=refresh\nidentifier=" + app.bundle_identifier + "\nowned=" + guest + "\n", timeout);
        result.package.bundle_identifier = app.bundle_identifier;
        result.package.display_name = name;
        result.installed_path = guest;
    }

    void install_deb(const SessionRecord& session, const std::filesystem::path& package, const std::filesystem::path& scratch,
        InstallResult& result, std::chrono::milliseconds timeout)
    {
        const auto root = install_root(session);
        if (regular_file_at(root, "/usr/bin/dpkg")) {
            check_guest_text("package file", package.filename().string());
            const auto token = random_token();
            const auto staged = "/" + std::string { guest_install_folder } + "/staging/" + token;
            root.make_directories(staged);
            root.copy_file(package, staged + "/" + package.filename().string(), 0644);
            const auto body = "kind=deb\npath=" + staged + "/" + package.filename().string() + "\n";
            try {
                result.answer = ask_guest(session, body, timeout);
            } catch (...) {
                root.remove(staged);
                throw;
            }
            root.remove(staged);
            return;
        }
        const auto members = ar_members(package);
        std::optional<ArchiveMember> control;
        std::optional<ArchiveMember> data;
        for (const auto& member : members) {
            if (member.name.starts_with("control.tar"))
                control = member;
            else if (member.name.starts_with("data.tar"))
                data = member;
        }
        if (!control || !data)
            throw RefusedError { package.filename().string() + " has no control or data archive, so it is not a Debian package" };
        const auto control_archive = scratch / control->name;
        const auto data_archive = scratch / data->name;
        write_bytes(control_archive, control->bytes);
        write_bytes(data_archive, data->bytes);

        std::vector<std::string> scripts;
        const auto entries = archive_entries(control_archive);
        for (const auto* script : { "preinst", "postinst", "prerm", "postrm" }) {
            if (std::find(entries.begin(), entries.end(), script) != entries.end())
                scripts.push_back(script);
        }
        if (!scripts.empty()) {
            std::string names;
            for (const auto& script : scripts)
                names += (names.empty() ? "" : ", ") + script;
            throw RefusedError { package.filename().string() + " has maintainer scripts (" + names + "), which dpkg runs as root, "
                "and this root has no dpkg to run them, so the package is refused." };
        }
        std::string identifier;
        if (const auto text = capture_output("/usr/bin/tar", { "-xOf", control_archive.string(), "./control" })) {
            for (const auto& line : split_on(*text, "\n")) {
                if (line.starts_with("Package:")) {
                    auto value = line.substr(8);
                    value.erase(0, value.find_first_not_of(" \t"));
                    identifier = value;
                }
            }
        }
        std::map<std::string, mode_t> directory_modes;
        const auto staging_data = extract_deb_data(data_archive, scratch, directory_modes);
        std::vector<std::string> created;
        for (auto entry : archive_entries(data_archive)) {
            while (entry.size() > 1 && entry.back() == '/')
                entry.pop_back();
            check_guest_text("package path", entry);
            if (!root.lstat("/" + entry))
                created.push_back(entry);
        }
        place_tree(root, staging_data, "", directory_modes);
        if (identifier.empty())
            throw RefusedError { package.filename().string() + " names no Package, so it is refused" };
        check_guest_text("package name", identifier);
        std::string body = "kind=refresh\nidentifier=" + identifier + "\n";
        for (const auto& entry : created)
            body += "entry=/" + entry + "\n";
        result.answer = ask_guest(session, body, timeout);
        result.package.bundle_identifier = identifier;
        result.package.display_name = identifier;
        if (!created.empty())
            result.installed_path = "/" + created.front();
    }

}

InstallResult install_package(const SessionRecord& session, const std::filesystem::path& package,
    std::chrono::milliseconds timeout)
{
    check_control_text("package path", package.string());
    InstallResult result;
    result.package = inspect_package(package);
    if (result.package.kind == PackageKind::Unknown)
        throw RefusedError { "not an IPA, DEB or application folder: " + package.string() };
    const auto token = random_token();
    const auto scratch = protocol::default_runs_folder().parent_path() / "install" / token;
    std::filesystem::create_directories(scratch);
    try {
        if (result.package.kind == PackageKind::Deb) {
            install_deb(session, package, scratch, result, timeout);
        } else {
            std::filesystem::path bundle = package;
            if (result.package.kind == PackageKind::Ipa) {
                const auto listing = capture_output("/usr/bin/unzip", { "-Z1", package.string() });
                if (!listing)
                    throw RefusedError { "cannot list " + package.filename().string() + ", so it is refused" };
                std::vector<std::string> names;
                for (const auto& line : split_on(*listing, "\n")) {
                    if (!line.empty())
                        names.push_back(line);
                }
                refuse_escaping_names(names);
                if (!capture_output("/usr/bin/ditto", { "-x", "-k", package.string(), scratch.string() }))
                    throw RefusedError { "cannot unpack " + package.filename().string() };
                refuse_unsafe_tree(scratch);
                std::error_code error;
                for (const auto& entry : std::filesystem::directory_iterator { scratch / "Payload", error }) {
                    if (entry.path().extension() == ".app")
                        bundle = entry.path();
                }
                if (bundle == package)
                    throw RefusedError { package.filename().string() + " has no application in its Payload folder" };
            }
            if (result.package.kind == PackageKind::Application)
                refuse_unsafe_tree(bundle);
            install_bundle(session, bundle, result, timeout);
        }
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove_all(scratch, ignored);
        throw;
    }
    std::error_code ignored;
    std::filesystem::remove_all(scratch, ignored);
    return result;
}

GuestAnswer launch_application(const SessionRecord& session, std::string_view bundle_identifier,
    std::chrono::milliseconds timeout)
{
    check_bundle_identifier(bundle_identifier);
    return ask_guest(session, "kind=launch\nidentifier=" + std::string { bundle_identifier } + "\n", timeout);
}

namespace {

    void leave_front(const SessionRecord& session, std::string_view bundle_identifier, std::chrono::milliseconds timeout)
    {
        const auto state = device_state(session, timeout);
        if (!state || state->front != bundle_identifier)
            return;
        auto connection = Connection::open(std::filesystem::path { session.socket }, timeout);
        execute(*connection, "home", JsonValue::object(), timeout);
        const auto deadline = Clock::now() + std::chrono::seconds { 10 };
        while (Clock::now() < deadline) {
            const auto after = device_state(session, timeout);
            if (after && after->front != bundle_identifier)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds { 200 });
        }
        throw ClientError { std::string { bundle_identifier } + " stayed in front after the home button" };
    }

}

GuestAnswer quit_application(const SessionRecord& session, std::string_view bundle_identifier,
    std::chrono::milliseconds timeout)
{
    check_bundle_identifier(bundle_identifier);
    leave_front(session, bundle_identifier, timeout);
    return ask_guest(session, "kind=quit\nidentifier=" + std::string { bundle_identifier } + "\n", timeout);
}

GuestAnswer delete_application(const SessionRecord& session, std::string_view bundle_identifier,
    std::chrono::milliseconds timeout)
{
    check_bundle_identifier(bundle_identifier);
    leave_front(session, bundle_identifier, timeout);
    return ask_guest(session, "kind=delete\nidentifier=" + std::string { bundle_identifier } + "\n", timeout);
}

std::optional<DeviceState> device_state(const SessionRecord& session, std::chrono::milliseconds timeout)
{
    const auto answer = ask_guest(session, "kind=state\n", timeout, ".state");
    if (!answer.ok) {
        if (answer.error == "unknown request kind 'state'")
            return std::nullopt;
        throw ClientError { answer.error.empty() ? "the guest did not report the device state" : answer.error };
    }
    const auto fields = result_fields(answer.output);
    const auto field = [&fields](const std::string& key) {
        const auto found = fields.find(key);
        return found == fields.end() ? std::string { } : found->second;
    };
    DeviceState state;
    state.front = field("front");
    state.locked = field("locked") == "yes";
    state.passcode = field("passcode") == "yes";
    return state;
}

std::vector<InstalledApplication> installed_applications(const SessionRecord& session, std::string_view application_type,
    std::chrono::milliseconds timeout)
{
    const std::string type { application_type };
    const auto answer = ask_guest(session, "kind=apps\napplication-type=" + type + "\n", timeout);
    if (!answer.ok)
        throw ClientError { answer.error.empty() ? "the guest could not list the " + type + " applications" : answer.error };
    std::string output;
    for (const auto& detail : answer.details) {
        if (detail.starts_with("output=") || detail.find("; output=") != std::string::npos) {
            output = detail.substr(detail.find("output=") + 7);
            break;
        }
    }
    if (output.empty())
        throw ClientError { "the guest named no list of the " + type + " applications" };
    const auto file = guest_path_inside(std::string { guest_install_folder }, output);
    if (!file)
        throw ClientError { "the guest named " + output + " for its list, which is outside the install folder" };
    const auto root = install_root(session);
    const auto text = root.read_file(*file).value_or(std::string { });
    root.remove(*file);
    std::vector<InstalledApplication> applications;
    for (const auto& line : split_on(text, "\n")) {
        const auto columns = split_on(line, "\t");
        if (columns.size() < 3)
            continue;
        InstalledApplication application;
        application.bundle_identifier = columns[0];
        application.type = type;
        application.path = columns[1];
        application.name = columns.size() > 2 ? columns[2] : columns[0];
        application.deletable = columns.size() > 3 ? columns[3] == "yes" : type == "User";
        applications.push_back(application);
    }
    return applications;
}

std::filesystem::path application_firmware_folder(const std::optional<std::filesystem::path>& override_folder)
{
    if (override_folder)
        return *override_folder;
    return home_folder() / "Library" / "Application Support" / application_name / "Firmware";
}

std::vector<Firmware> installed_firmware(const std::optional<std::filesystem::path>& application_folder)
{
    std::vector<Firmware> result;
    std::error_code error;
    const auto own = application_firmware_folder(application_folder);
    if (std::filesystem::is_directory(own, error)) {
        for (const auto& device : std::filesystem::directory_iterator { own, error }) {
            if (!device.is_directory(error))
                continue;
            for (const auto& release : std::filesystem::directory_iterator { device.path(), error }) {
                const auto rootfs = release.path() / "rootfs";
                if (!release.is_directory(error) || !std::filesystem::is_directory(rootfs, error))
                    continue;
                const auto name = release.path().filename().string();
                const auto separator = name.find('_');
                result.push_back(Firmware {
                    device.path().filename().string(),
                    name.substr(0, separator),
                    separator == std::string::npos ? std::string { } : name.substr(separator + 1U),
                    FirmwareState::Installed, rootfs, 0, 0, true });
            }
        }
    }
    std::filesystem::path packages = std::getenv("XMAKE_GLOBALDIR") && *std::getenv("XMAKE_GLOBALDIR")
        ? std::filesystem::path { std::getenv("XMAKE_GLOBALDIR") }
        : home_folder() / ".xmake";
    packages /= "packages/i/iphoneos-firmware";
    if (std::filesystem::is_directory(packages, error)) {
        for (const auto& version : std::filesystem::directory_iterator { packages, error }) {
            if (!version.is_directory(error))
                continue;
            for (const auto& hash : std::filesystem::directory_iterator { version.path(), error }) {
                const auto rootfs = hash.path() / "rootfs";
                if (!std::filesystem::is_directory(rootfs, error))
                    continue;
                const auto name = version.path().filename().string();
                const auto plus = name.find('+');
                auto device = plus == std::string::npos ? std::string { } : name.substr(plus + 1U);
                const auto dot = device.rfind('.');
                if (dot != std::string::npos)
                    device[dot] = ',';
                result.push_back(Firmware { device, name.substr(0, plus), std::string { },
                    FirmwareState::Installed, rootfs, 0, false });
            }
        }
    }
    std::sort(result.begin(), result.end(), [](const Firmware& a, const Firmware& b) {
        return std::tie(a.device, a.release, a.build) < std::tie(b.device, b.release, b.build);
    });
    return result;
}

std::filesystem::path firmware_rootfs(const std::string& device, const std::string& release,
    const std::optional<std::filesystem::path>& application_folder)
{
    for (const auto& firmware : installed_firmware(application_folder)) {
        if (firmware.device == device && firmware.release == release)
            return firmware.rootfs;
    }
    throw ClientError { "no installed firmware for " + device + " release " + release };
}

const std::vector<DeviceName>& known_device_names()
{
    static const std::vector<DeviceName> names {
        { "iPhone1,1", "iPhone", "iPhone" },
        { "iPhone1,2", "iPhone 3G", "iPhone" },
        { "iPhone2,1", "iPhone 3GS", "iPhone" },
        { "iPhone3,1", "iPhone 4", "iPhone" },
        { "iPhone4,1", "iPhone 4S", "iPhone" },
        { "iPhone5,1", "iPhone 5", "iPhone" },
        { "iPhone6,1", "iPhone 5s", "iPhone" },
        { "iPod1,1", "iPod touch (1st generation)", "iPod touch" },
        { "iPod2,1", "iPod touch (2nd generation)", "iPod touch" },
        { "iPod4,1", "iPod touch 4", "iPod touch" },
        { "iPad1,1", "iPad", "iPad" },
        { "iPad2,1", "iPad 2", "iPad" },
    };
    return names;
}

std::string device_display_name(std::string_view identifier)
{
    for (const auto& device : known_device_names()) {
        if (device.identifier == identifier)
            return device.name;
    }
    return std::string { identifier };
}

void mark_startable(std::vector<Firmware>& firmware, const std::filesystem::path& emulator_program)
{
    const auto devices = list_devices(emulator_program);
    for (auto& item : firmware)
        item.startable = std::find(devices.begin(), devices.end(), item.device) != devices.end();
}

std::optional<std::string> capture_output(const std::filesystem::path& program,
    const std::vector<std::string>& arguments)
{
    const auto output = run_capture(program, arguments);
    if (output.status != 0)
        return std::nullopt;
    return output.text;
}

std::vector<std::string> list_devices(const std::filesystem::path& emulator_program)
{
    const auto output = run_capture(emulator_program, { "profile", "--list" });
    if (output.status != 0)
        throw ClientError { emulator_program.string() + " profile --list failed" };
    std::vector<std::string> devices;
    std::istringstream lines { output.text };
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty())
            devices.push_back(line);
    }
    return devices;
}

Settings load_settings(const std::filesystem::path& file)
{
    Settings settings;
    settings.cache_folder = protocol::default_cache_folder();
    const auto text = read_file_text(file);
    if (text.empty())
        return settings;
    const auto parsed = JsonValue::parse(text);
    if (!parsed || !parsed->is_object())
        throw ClientError { "settings file is not a JSON object: " + file.string() };
    if (const auto* value = parsed->find("emulator_dialect"); value && value->as_string())
        settings.dialect = dialect_from_name(*value->as_string());
    if (const auto* value = parsed->find("time_dilation"); value && value->as_integer())
        settings.time_dilation = static_cast<int>(*value->as_integer());
    if (const auto* value = parsed->find("network"); value && value->as_string())
        settings.network = *value->as_string();
    if (const auto* value = parsed->find("graphics"); value && value->as_string())
        settings.graphics = *value->as_string();
    if (const auto* value = parsed->find("cache_folder"); value && value->as_string())
        settings.cache_folder = *value->as_string();
    if (const auto* value = parsed->find("emulator_program"); value && value->as_string())
        settings.emulator_program = std::filesystem::path { *value->as_string() };
    return settings;
}

void save_settings(const std::filesystem::path& file, const Settings& settings)
{
    auto object = JsonValue::object();
    object["emulator_dialect"] = std::string { dialect_name(settings.dialect) };
    object["time_dilation"] = settings.time_dilation;
    object["network"] = settings.network;
    object["graphics"] = settings.graphics;
    object["cache_folder"] = settings.cache_folder.string();
    if (settings.emulator_program)
        object["emulator_program"] = settings.emulator_program->string();
    std::filesystem::create_directories(file.parent_path());
    const auto temporary = std::filesystem::path { file.string() + ".partial" };
    protocol::write_file_checked(temporary, object.dump() + "\n");
    std::filesystem::rename(temporary, file);
}

std::uintmax_t folder_bytes(const std::filesystem::path& folder)
{
    std::uintmax_t total = 0;
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error))
        return 0;
    for (auto it = std::filesystem::recursive_directory_iterator { folder, error };
         it != std::filesystem::recursive_directory_iterator { }; it.increment(error)) {
        if (error)
            break;
        if (it->is_regular_file(error))
            total += it->file_size(error);
    }
    return total;
}

std::filesystem::path default_settings_file()
{
    return protocol::default_settings_file();
}

std::filesystem::path executable_folder()
{
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0)
        throw ClientError { "cannot find the executable path" };
    path.resize(std::strlen(path.c_str()));
    return std::filesystem::canonical(path).parent_path();
}

std::filesystem::path bundled_helper_folder()
{
    const auto folder = executable_folder();
    return folder.filename() == "MacOS" ? folder.parent_path() / "Helpers" : folder;
}

std::filesystem::path bundled_emulator_program()
{
    return bundled_helper_folder() / "ilemu";
}

std::filesystem::path bundled_supervisor_program()
{
    return bundled_helper_folder() / "revenant-session";
}

std::filesystem::path bundled_installer_program()
{
    return bundled_helper_folder() / "revenant-installer";
}

void check_deb_data_archive(const std::filesystem::path& archive, const std::filesystem::path& scratch)
{
    std::map<std::string, mode_t> directory_modes;
    static_cast<void>(extract_deb_data(archive, scratch, directory_modes));
}

std::optional<std::filesystem::path> resolve_guest_path(const std::filesystem::path& root, const std::string& folder,
    const std::string& guest)
{
    const auto inside = guest_path_inside(folder, guest);
    if (!inside)
        return std::nullopt;
    return root / inside->substr(1);
}

std::vector<std::uint8_t> capture_screenshot(Connection& connection, const std::filesystem::path& folder,
    std::chrono::milliseconds timeout)
{
    std::filesystem::create_directories(folder);
    const auto path = folder / ("shot-" + random_token() + ".png");
    JsonValue arguments = JsonValue::object();
    arguments["path"] = path.string();
    std::error_code ignored;
    const auto reply = execute(connection, "screenshot", arguments, timeout);
    const auto* ok = reply.find("ok");
    if (!ok || ok->as_bool() != true) {
        std::filesystem::remove(path, ignored);
        throw ClientError { "the session did not write a screenshot" };
    }
    std::error_code status_error;
    const auto regular = std::filesystem::is_regular_file(path, status_error);
    const auto size = regular ? std::filesystem::file_size(path, status_error) : 0;
    constexpr std::uintmax_t maximum_screenshot_bytes = 32ULL * 1024 * 1024;
    if (status_error || !regular || size == 0 || size > maximum_screenshot_bytes) {
        std::filesystem::remove(path, ignored);
        throw ClientError { "the screenshot is not a regular file of up to 32 MiB" };
    }
    std::ifstream input { path, std::ios::binary };
    std::vector<std::uint8_t> bytes { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    input.close();
    std::filesystem::remove(path, ignored);
    return bytes;
}

}
