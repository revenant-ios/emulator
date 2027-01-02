// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Run one emulator session as a child process and serve its control commands, log and frames to local clients.

#include "supervisor/frame_source.hpp"
#include "session_protocol/base64.hpp"
#include "session_protocol/json.hpp"
#include "session_protocol/session_registry.hpp"
#include "session_protocol/settle.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace protocol = emulator::protocol;

using emulator::supervisor::EncodedFrame;
using emulator::supervisor::FrameFormat;
using emulator::supervisor::FrameSource;
using emulator::supervisor::frame_format_from_name;

namespace {

using Clock = std::chrono::steady_clock;
using protocol::JsonValue;

constexpr std::size_t maximum_request_bytes = 64U * 1024U;
constexpr std::size_t maximum_backlog_bytes = 8U * 1024U * 1024U;
constexpr std::size_t frame_backlog_bytes = 256U * 1024U;
constexpr std::size_t recent_record_capacity = 512U;
constexpr std::size_t recent_record_bytes = 4U * 1024U * 1024U;
constexpr std::size_t maximum_child_line_bytes = 1024U * 1024U;
constexpr int listen_backlog = 8;
constexpr std::int64_t quit_grace_ms = 20000;
constexpr std::int64_t settle_quiet_ms = 2000;
constexpr std::int64_t frame_check_ms = 50;
constexpr std::size_t maximum_frame_rate = 30;
constexpr std::string_view control_prefix { "[control]" };
constexpr std::string_view status_prefix { "[control] status" };
constexpr std::string_view error_prefix { "[control] error: " };

std::int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

std::int64_t wall_clock_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void close_on_exec(int descriptor)
{
    static_cast<void>(::fcntl(descriptor, F_SETFD, FD_CLOEXEC));
}

volatile sig_atomic_t terminate_signal = 0;

void on_terminate(int signal_number)
{
    terminate_signal = signal_number;
}

void nonblocking(int descriptor)
{
    const auto flags = ::fcntl(descriptor, F_GETFL, 0);
    if (flags < 0 || ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) != 0)
        throw std::runtime_error { "cannot make a descriptor nonblocking" };
}

int listen_on(const std::filesystem::path& path)
{
    sockaddr_un address { };
    address.sun_family = AF_UNIX;
    const auto text = path.string();
    if (text.size() >= sizeof(address.sun_path))
        throw std::runtime_error { "session socket path is " + std::to_string(text.size()) +
                                   " bytes; the limit is " + std::to_string(sizeof(address.sun_path) - 1U) };
    std::memcpy(address.sun_path, text.c_str(), text.size() + 1U);
    const auto descriptor = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (descriptor < 0)
        throw std::runtime_error { "cannot create the session socket" };
    if (::bind(descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        ::chmod(text.c_str(), 0600) != 0 || ::listen(descriptor, listen_backlog) != 0) {
        ::close(descriptor);
        throw std::runtime_error { "cannot listen on " + text + ": " + std::strerror(errno) };
    }
    nonblocking(descriptor);
    close_on_exec(descriptor);
    return descriptor;
}

std::optional<std::uint64_t> parse_decimal(std::string_view text)
{
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc { } || end != text.data() + text.size() || text.empty())
        return std::nullopt;
    return value;
}

bool has_control_character(std::string_view text)
{
    for (const auto character : text) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 0x20U || byte == 0x7fU)
            return true;
    }
    return false;
}

JsonValue reply_envelope(const std::string& request_id)
{
    auto envelope = JsonValue::object();
    envelope["type"] = "reply";
    envelope["id"] = JsonValue::parse(request_id).value_or(JsonValue { });
    return envelope;
}

struct Options {
    std::filesystem::path sessions_folder;
    std::filesystem::path run_folder;
    std::int64_t settle_timeout_ms { 120'000 };
    std::string label;
    std::string device;
    std::string release;
    double time_scale { 1.0 };
    std::string network;
    std::string graphics;
    std::string host_cache;
    std::string frame_source { "png" };
    int run_lock { -1 };
    std::filesystem::path emulator;
    std::vector<std::string> emulator_arguments;
};

Options parse_options(int argc, char** argv)
{
    Options options;
    std::map<std::string, std::string> values;
    int index = 1;
    for (; index < argc; ++index) {
        const std::string item = argv[index];
        if (item == "--") {
            ++index;
            break;
        }
        if (!item.starts_with("--") || index + 1 >= argc)
            throw std::runtime_error { "usage: revenant-session --sessions-folder DIR --run-folder DIR --emulator PATH [options] -- EMULATOR-ARGUMENTS" };
        values[item] = argv[++index];
    }
    for (; index < argc; ++index)
        options.emulator_arguments.emplace_back(argv[index]);
    const auto need = [&](const char* name) {
        const auto found = values.find(name);
        if (found == values.end())
            throw std::runtime_error { std::string { "missing " } + name };
        return found->second;
    };
    const auto optional = [&](const char* name) { return values.contains(name) ? values[name] : std::string { }; };
    options.sessions_folder = need("--sessions-folder");
    options.run_folder = need("--run-folder");
    options.emulator = need("--emulator");
    options.label = optional("--label");
    options.device = optional("--device");
    options.release = optional("--release");
    options.settle_timeout_ms = values.contains("--settle-timeout-ms") ? std::stoll(values["--settle-timeout-ms"]) : options.settle_timeout_ms;
    options.time_scale = values.contains("--time-scale") ? std::stod(values["--time-scale"]) : 1.0;
    options.network = optional("--network");
    options.graphics = optional("--graphics");
    options.host_cache = optional("--host-cache");
    options.run_lock = values.contains("--run-lock") ? std::stoi(values["--run-lock"]) : -1;
    if (values.contains("--frame-source")) {
        if (!frame_format_from_name(values["--frame-source"]))
            throw std::runtime_error { "--frame-source must be png or shared" };
        options.frame_source = values["--frame-source"];
    }
    return options;
}

class Supervisor {
public:
    explicit Supervisor(Options options) : options_ { std::move(options) }
    {
        std::filesystem::create_directories(options_.run_folder);
        protocol::ensure_private_folder(options_.sessions_folder);
        const auto format = *frame_format_from_name(options_.frame_source);
        frame_path_ = options_.run_folder / (format == FrameFormat::Png ? "frame.png" : "frame.raw");
        frames_ = std::make_unique<FrameSource>(frame_path_, format);
        log_.open(options_.run_folder / "session.log", std::ios::app);
        record_.id = protocol::make_session_id(::getpid());
        record_.pid = ::getpid();
        record_.process_started_ms = protocol::process_start_milliseconds(::getpid()).value_or(0);
        record_.started_ms = static_cast<std::uint64_t>(wall_clock_ms());
        record_.socket = protocol::session_socket_path(options_.sessions_folder, record_.id).string();
        record_.label = options_.label;
        record_.device = options_.device;
        record_.release = options_.release;
        record_.time_scale = options_.time_scale;
        record_.network = options_.network;
        record_.graphics = options_.graphics;
        record_.host_cache = options_.host_cache;
        record_.run_folder = options_.run_folder.string();
        listener_ = listen_on(record_.socket);
    }

    ~Supervisor()
    {
        for (auto& [id, client] : clients_)
            ::close(client.descriptor);
        if (child_in_ >= 0)
            ::close(child_in_);
        if (child_out_ >= 0)
            ::close(child_out_);
        ::close(listener_);
        protocol::withdraw_session(options_.sessions_folder, record_.id);
    }

    int run()
    {
        start_child();
        while (!finished_) {
            service(frame_check_ms);
            if (child_exited_)
                break;
        }
        wait_child();
        finish_pending("the session has ended");
        for (auto& [id, client] : clients_) {
            queue(client, bye_message());
            flush_client(client);
        }
        if (exit_status_ == 0) {
            std::error_code ignored;
            std::filesystem::remove_all(options_.run_folder, ignored);
        } else {
            log_line("[session] the emulator did not exit cleanly; the run folder is kept");
            std::ofstream { options_.run_folder / "kept" };
        }
        return exit_status_;
    }

private:
    struct Client {
        int descriptor { -1 };
        std::string input;
        std::string output;
        std::size_t frame_rate { 0 };
        Clock::time_point next_frame { };
        std::optional<std::uint64_t> last_frame;
        bool log { false };
    };

    struct Pending {
        std::uint64_t client { 0 };
        std::string request_id;
        std::string command;
        bool sentinel { false };
    };

    struct Settle {
        std::string id;
        std::uint64_t client { 0 };
        std::optional<std::uint64_t> identity;
        std::int64_t last_change_ms { 0 };
        std::int64_t started_ms { 0 };
    };

    JsonValue bye_message() const
    {
        auto bye = JsonValue::object();
        bye["type"] = "bye";
        bye["reason"] = "the session has ended";
        return bye;
    }

    void log_line(const std::string& text)
    {
        if (log_)
            log_ << text << '\n' << std::flush;
    }

    void start_child()
    {
        int to_child[2];
        int from_child[2];
        if (::pipe(to_child) != 0 || ::pipe(from_child) != 0)
            throw std::runtime_error { "cannot create the emulator pipes" };
        for (const auto descriptor : { to_child[0], to_child[1], from_child[0], from_child[1] })
            close_on_exec(descriptor);
        std::vector<std::string> arguments { options_.emulator.string() };
        arguments.insert(arguments.end(), options_.emulator_arguments.begin(), options_.emulator_arguments.end());
        arguments.push_back("--control-stdin");
        arguments.push_back(options_.frame_source == "png" ? "--frame-output" : "--frame-shared");
        arguments.push_back(frame_path_.string());
        std::vector<char*> argv;
        for (auto& argument : arguments)
            argv.push_back(argument.data());
        argv.push_back(nullptr);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, to_child[0], 0);
        posix_spawn_file_actions_adddup2(&actions, from_child[1], 1);
        posix_spawn_file_actions_adddup2(&actions, from_child[1], 2);
        if (options_.run_lock >= 0)
            posix_spawn_file_actions_adddup2(&actions, options_.run_lock, options_.run_lock);
        const auto program = options_.emulator.string();
        posix_spawnattr_t attributes;
        posix_spawnattr_init(&attributes);
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
        const auto spawned = posix_spawn(&child_, program.c_str(), &actions, &attributes, argv.data(), environ);
        posix_spawnattr_destroy(&attributes);
        posix_spawn_file_actions_destroy(&actions);
        ::close(to_child[0]);
        ::close(from_child[1]);
        if (spawned != 0) {
            ::close(to_child[1]);
            ::close(from_child[0]);
            throw std::runtime_error { "cannot start " + program + ": " + std::strerror(spawned) };
        }
        child_in_ = to_child[1];
        child_out_ = from_child[0];
        nonblocking(child_in_);
        nonblocking(child_out_);
        close_on_exec(child_in_);
        close_on_exec(child_out_);
        log_line("[session] emulator pid=" + std::to_string(child_));
    }

    void wait_child()
    {
        if (child_ <= 0)
            return;
        int status = 0;
        const auto deadline = now_ms() + 10'000;
        while (true) {
            const auto reaped = ::waitpid(child_, &status, WNOHANG);
            if (reaped == child_ || (reaped < 0 && errno != EINTR))
                break;
            if (now_ms() >= deadline) {
                log_line("[session] the emulator did not exit within 10 seconds; killing it");
                ::kill(child_, SIGKILL);
                while (::waitpid(child_, &status, 0) < 0 && errno == EINTR) { }
                break;
            }
            ::usleep(10'000);
        }
        child_ = 0;
        exit_status_ = WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
        const auto description = WIFEXITED(status)
            ? "status=" + std::to_string(WEXITSTATUS(status))
            : "signal=" + std::to_string(WTERMSIG(status));
        log_line("[session] emulator exited " + description);
    }

    void write_child(const std::string& text)
    {
        child_queue_ += text;
    }

    void flush_child()
    {
        while (!child_queue_.empty() && child_in_ >= 0) {
            const auto sent = ::write(child_in_, child_queue_.data(), child_queue_.size());
            if (sent > 0) {
                child_queue_.erase(0, static_cast<std::size_t>(sent));
                continue;
            }
            if (sent < 0 && errno == EINTR)
                continue;
            break;
        }
    }

    void queue(Client& client, const JsonValue& message)
    {
        client.output += message.dump();
        client.output.push_back('\n');
    }

    void flush_client(Client& client)
    {
        while (!client.output.empty()) {
            const auto sent = ::send(client.descriptor, client.output.data(), client.output.size(), MSG_NOSIGNAL);
            if (sent > 0) {
                client.output.erase(0, static_cast<std::size_t>(sent));
                continue;
            }
            if (sent < 0 && errno == EINTR)
                continue;
            return;
        }
    }

    void drop(std::uint64_t id)
    {
        const auto found = clients_.find(id);
        if (found == clients_.end())
            return;
        if (settle_ && settle_->client == id) {
            log_line("[session] the client of settle " + settle_->id + " is gone; the settle is cancelled");
            settle_.reset();
        }
        ::close(found->second.descriptor);
        clients_.erase(found);
    }

    void send_reply(std::uint64_t client_id, const std::string& request_id, bool ok, const std::string& error,
        const std::vector<std::string>& records)
    {
        const auto found = clients_.find(client_id);
        if (found == clients_.end())
            return;
        auto reply = reply_envelope(request_id);
        reply["ok"] = ok;
        if (!ok)
            reply["error"] = error;
        auto lines = JsonValue::array();
        for (const auto& record : records)
            lines.push_back(record);
        reply["records"] = std::move(lines);
        queue(found->second, reply);
        flush_client(found->second);
    }

    void broadcast_record(const std::string& text, std::optional<std::uint64_t> also)
    {
        recent_.push_back(text);
        recent_bytes_ += text.size();
        while (recent_.size() > recent_record_capacity || recent_bytes_ > recent_record_bytes) {
            recent_bytes_ -= recent_.front().size();
            recent_.pop_front();
        }
        auto event = JsonValue::object();
        event["type"] = "record";
        event["text"] = text;
        for (auto& [id, client] : clients_) {
            if (client.log || (also && *also == id))
                queue(client, event);
        }
    }

    void finish_pending(const std::string& reason)
    {
        for (auto& pending : pending_)
            send_reply(pending.client, pending.request_id, false, reason, {});
        pending_.clear();
        child_partial_lines_.clear();
    }

    void handle_child_line(const std::string& line)
    {
        log_line(line);
        if (line.starts_with(protocol::springboard_started_line))
            springboard_started_ = true;
        if (!announced_ && line.starts_with("[control] ready")) {
            protocol::announce_session(options_.sessions_folder, record_);
            announced_ = true;
        }
        const auto is_status = line.starts_with(status_prefix);
        if (is_status && !pending_.empty()) {
            const auto pending = pending_.front();
            pending_.pop_front();
            std::vector<std::string> records = child_partial_lines_;
            if (!pending.sentinel)
                records.push_back(line);
            child_partial_lines_.clear();
            bool ok = true;
            std::string error;
            for (const auto& record : records) {
                if (record.starts_with(error_prefix)) {
                    ok = false;
                    error = record.substr(error_prefix.size());
                    break;
                }
            }
            if (pending.sentinel)
                broadcast_record(line, std::nullopt);
            send_reply(pending.client, pending.request_id, ok, error, records);
            return;
        }
        broadcast_record(line, std::nullopt);
        if (!pending_.empty() && line.starts_with(control_prefix) && !line.starts_with("[control] ready"))
            child_partial_lines_.push_back(line);
    }

    void read_child()
    {
        char chunk[8192];
        while (true) {
            const auto count = ::read(child_out_, chunk, sizeof(chunk));
            if (count < 0 && errno == EINTR)
                continue;
            if (count < 0 && errno == EAGAIN)
                return;
            if (count <= 0) {
                child_exited_ = true;
                if (!partial_.empty()) {
                    handle_child_line(partial_);
                    partial_.clear();
                }
                ::close(child_out_);
                child_out_ = -1;
                return;
            }
            partial_.append(chunk, static_cast<std::size_t>(count));
            std::size_t newline = 0;
            while ((newline = partial_.find('\n')) != std::string::npos) {
                auto line = partial_.substr(0, newline);
                partial_.erase(0, newline + 1U);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                handle_child_line(line);
            }
            if (partial_.size() > maximum_child_line_bytes)
                partial_.clear();
        }
    }

    void accept_clients()
    {
        while (true) {
            const auto descriptor = ::accept(listener_, nullptr, nullptr);
            if (descriptor < 0)
                return;
            nonblocking(descriptor);
            close_on_exec(descriptor);
            const int on = 1;
            ::setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
            Client client;
            client.descriptor = descriptor;
            auto hello = JsonValue::object();
            hello["type"] = "hello";
            hello["protocol"] = protocol::protocol_version;
            hello["session"] = protocol::session_record_to_json(record_);
            queue(client, hello);
            clients_.emplace(next_client_id_++, std::move(client));
        }
    }

    static std::string request_id_of(const std::string& line)
    {
        const auto request = JsonValue::parse(line);
        return request && request->find("id") ? request->find("id")->dump() : std::string { "null" };
    }

    void process_request(std::uint64_t id, const std::string& line)
    {
        auto request = JsonValue::parse(line);
        const auto* text = request && request->is_object() && request->find("command") ? request->find("command")->as_string() : nullptr;
        const auto request_id = request && request->find("id") ? request->find("id")->dump() : std::string { "null" };
        if (!text) {
            send_reply(id, request_id, false, "request must be a JSON object with a command string", {});
            return;
        }
        if (has_control_character(*text)) {
            send_reply(id, request_id, false, "the command holds a control character, so it is refused", {});
            return;
        }
        std::istringstream words { *text };
        std::string verb;
        std::string topic;
        words >> verb >> topic;
        if (verb == "subscribe" || verb == "unsubscribe") {
            subscribe(id, request_id, verb == "subscribe", topic, *text);
            return;
        }
        if (verb == "log") {
            std::size_t count = 100;
            if (!topic.empty()) {
                const auto requested = parse_decimal(topic);
                if (!requested) {
                    send_reply(id, request_id, false, "log takes a record count from 0 to 512", {});
                    return;
                }
                count = static_cast<std::size_t>(std::min<std::uint64_t>(*requested, recent_record_capacity));
            }
            std::vector<std::string> records;
            const auto take = std::min(count, recent_.size());
            records.assign(recent_.end() - static_cast<std::ptrdiff_t>(take), recent_.end());
            send_reply(id, request_id, true, {}, records);
            return;
        }
        if (verb == "settle") {
            start_settle(id, request_id);
            return;
        }
        if (verb.empty()) {
            send_reply(id, request_id, true, {}, {});
            return;
        }
        if (child_exited_ || child_in_ < 0) {
            send_reply(id, request_id, false, "the session has ended", {});
            return;
        }
        if (verb == "quit") {
            quit_requested_ms_ = now_ms();
            write_child(*text + "\n");
            flush_child();
            send_reply(id, request_id, true, {}, { "[control] quit requested" });
            return;
        }
        const auto sentinel = verb != "status";
        pending_.push_back(Pending { id, request_id, *text, sentinel });
        write_child(*text + "\n");
        if (sentinel)
            write_child("status\n");
        flush_child();
    }

    void subscribe(std::uint64_t id, const std::string& request_id, bool on, const std::string& topic, const std::string& text)
    {
        auto& client = clients_.at(id);
        if (topic == "log") {
            client.log = on;
            send_reply(id, request_id, true, {}, { std::string { on ? "[control] subscribed log" : "[control] unsubscribed log" } });
            return;
        }
        if (topic == "frames") {
            std::istringstream words { text };
            std::string verb;
            std::string name;
            std::string rate_text;
            words >> verb >> name >> rate_text;
            std::size_t rate = 5;
            if (!rate_text.empty()) {
                const auto requested = parse_decimal(rate_text);
                if (!requested || *requested == 0 || *requested > maximum_frame_rate) {
                    send_reply(id, request_id, false, "frame rate must be between 1 and 30 per second", {});
                    return;
                }
                rate = static_cast<std::size_t>(*requested);
            }
            client.frame_rate = on ? rate : 0;
            client.next_frame = Clock::now();
            send_reply(id, request_id, true, {}, { std::string { on ? "[control] subscribed frames fps=" + std::to_string(rate)
                                                                    : "[control] unsubscribed frames" } });
            return;
        }
        send_reply(id, request_id, false, "subscribe frames [FPS] or subscribe log; unsubscribe frames or unsubscribe log", {});
    }

    void start_settle(std::uint64_t id, const std::string& request_id)
    {
        if (settle_) {
            send_reply(id, request_id, false, "a settle is already running", {});
            return;
        }
        settle_ = Settle { std::to_string(++settle_count_), id, frames_->identity(), now_ms(), now_ms() };
        send_reply(id, request_id, true, {}, { "[transition] settle id=" + settle_->id });
    }

    void check_settle()
    {
        if (!settle_)
            return;
        if (!springboard_started_)
            settle_->started_ms = now_ms();
        if (now_ms() - settle_->started_ms > options_.settle_timeout_ms) {
            const auto marker = "[transition] settle-timeout id=" + settle_->id;
            broadcast_record(marker, settle_->client);
            settle_.reset();
            return;
        }
        const auto identity = frames_->identity();
        if (identity && identity != settle_->identity) {
            settle_->identity = identity;
            settle_->last_change_ms = now_ms();
        }
        if (protocol::settle_is_stable(springboard_started_, settle_->identity.has_value(), now_ms() - settle_->last_change_ms, settle_quiet_ms)) {
            const auto marker = "[transition] internal-stable id=" + settle_->id;
            broadcast_record(marker, settle_->client);
            settle_.reset();
        }
    }

    void publish_frames()
    {
        const auto now = Clock::now();
        bool due = false;
        for (const auto& [id, client] : clients_) {
            if (client.frame_rate > 0 && now >= client.next_frame)
                due = true;
        }
        if (!due)
            return;
        const auto identity = frames_->identity();
        if (!identity)
            return;
        std::optional<EncodedFrame> frame;
        std::optional<std::string> encoded;
        for (auto& [id, client] : clients_) {
            if (client.frame_rate == 0 || now < client.next_frame || client.last_frame == identity ||
                client.output.size() >= frame_backlog_bytes)
                continue;
            if (!frame) {
                frame = frames_->encode();
                if (!frame)
                    return;
                encoded = protocol::base64_encode(frame->png);
                frame_dimensions_ = { frame->width, frame->height };
            }
            auto message = JsonValue::object();
            message["type"] = "frame";
            message["sequence"] = ++frame_sequence_;
            message["width"] = frame_dimensions_.first;
            message["height"] = frame_dimensions_.second;
            message["format"] = "png";
            message["data"] = *encoded;
            queue(client, message);
            client.last_frame = identity;
            client.next_frame = now + std::chrono::nanoseconds { 1'000'000'000LL / static_cast<std::int64_t>(client.frame_rate) };
        }
    }

    void service(std::int64_t timeout)
    {
        if (terminate_signal != 0 && child_ > 0 && quit_requested_ms_ == 0) {
            log_line("[session] signal " + std::to_string(static_cast<int>(terminate_signal)) + ": asking the emulator to quit");
            quit_requested_ms_ = now_ms();
            write_child("quit\n");
            flush_child();
        }
        std::vector<pollfd> fds;
        fds.push_back(pollfd { listener_, POLLIN, 0 });
        const auto child_index = fds.size();
        fds.push_back(pollfd { child_out_ >= 0 ? child_out_ : -1, POLLIN, 0 });
        std::vector<std::uint64_t> ids;
        for (auto& [id, client] : clients_) {
            fds.push_back(pollfd { client.descriptor, static_cast<short>(POLLIN | (client.output.empty() ? 0 : POLLOUT)), 0 });
            ids.push_back(id);
        }
        const auto ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), static_cast<int>(timeout));
        if (ready < 0 && errno != EINTR)
            throw std::runtime_error { "polling failed" };
        if (ready > 0) {
            if ((fds[0].revents & POLLIN) != 0)
                accept_clients();
            if (child_out_ >= 0 && (fds[child_index].revents & (POLLIN | POLLHUP)) != 0)
                read_child();
            const auto first_client = fds.size() - ids.size();
            for (std::size_t index = 0; index < ids.size(); ++index) {
                const auto revents = fds[first_client + index].revents;
                const auto id = ids[index];
                if (!clients_.contains(id))
                    continue;
                if ((revents & (POLLHUP | POLLERR | POLLNVAL)) != 0 && (revents & POLLIN) == 0) {
                    drop(id);
                    continue;
                }
                if ((revents & POLLIN) != 0)
                    read_client(id);
            }
        }
        if (child_exited_)
            return;
        if (quit_requested_ms_ && child_ > 0 && now_ms() - quit_requested_ms_ > quit_grace_ms) {
            log_line("[session] emulator did not quit; killing it");
            ::kill(child_, SIGKILL);
            quit_requested_ms_ = 0;
        }
        flush_child();
        check_settle();
        publish_frames();
        std::vector<std::uint64_t> ids_to_flush;
        for (const auto& [id, client] : clients_)
            ids_to_flush.push_back(id);
        for (const auto id : ids_to_flush) {
            if (!clients_.contains(id))
                continue;
            auto& client = clients_.at(id);
            flush_client(client);
            if (client.output.size() > maximum_backlog_bytes)
                drop(id);
        }
    }

    void read_client(std::uint64_t id)
    {
        auto& client = clients_.at(id);
        char bytes[4096];
        const auto received = ::read(client.descriptor, bytes, sizeof(bytes));
        if (received < 0 && (errno == EAGAIN || errno == EINTR))
            return;
        if (received <= 0) {
            drop(id);
            return;
        }
        client.input.append(bytes, static_cast<std::size_t>(received));
        std::size_t newline = 0;
        while ((newline = clients_.at(id).input.find('\n')) != std::string::npos) {
            auto line = clients_.at(id).input.substr(0, newline);
            clients_.at(id).input.erase(0, newline + 1U);
            try {
                process_request(id, line);
            } catch (const std::exception& error) {
                send_reply(id, request_id_of(line), false, error.what(), {});
            }
            if (!clients_.contains(id))
                return;
        }
        if (clients_.at(id).input.size() > maximum_request_bytes)
            drop(id);
    }

    Options options_;
    std::ofstream log_;
    protocol::SessionRecord record_;
    std::filesystem::path frame_path_;
    std::unique_ptr<FrameSource> frames_;
    int listener_ { -1 };
    pid_t child_ { 0 };
    int child_in_ { -1 };
    int child_out_ { -1 };
    bool child_exited_ { false };
    bool announced_ { false };
    bool finished_ { false };
    int exit_status_ { 1 };
    std::string partial_;
    std::string child_queue_;
    std::vector<std::string> child_partial_lines_;
    std::map<std::uint64_t, Client> clients_;
    std::uint64_t next_client_id_ { 1 };
    std::deque<Pending> pending_;
    std::deque<std::string> recent_;
    std::size_t recent_bytes_ { 0 };
    std::optional<Settle> settle_;
    std::uint64_t settle_count_ { 0 };
    bool springboard_started_ { false };
    std::int64_t quit_requested_ms_ { 0 };
    std::uint64_t frame_sequence_ { 0 };
    std::pair<std::uint32_t, std::uint32_t> frame_dimensions_ { 0, 0 };
};

}

int main(int argc, char** argv)
{
    umask(077);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_terminate);
    signal(SIGINT, on_terminate);
    signal(SIGHUP, on_terminate);
    try {
        Supervisor supervisor { parse_options(argc, argv) };
        return supervisor.run();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "revenant-session: %s\n", error.what());
        return 1;
    }
}
