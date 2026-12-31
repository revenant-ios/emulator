// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Serve the live control commands of a session to any number of local clients over a unix socket.

#include "app/session_control.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "foundation/output.hpp"
#include "graphics/display.hpp"
#include "graphics/frame_file_presenter.hpp"
#include "session_protocol/base64.hpp"
#include "session_protocol/session_registry.hpp"

namespace emulator {
namespace {

    using protocol::JsonValue;

    constexpr std::size_t maximum_request_bytes = 64U * 1024U;
    constexpr std::size_t maximum_backlog_bytes = 8U * 1024U * 1024U;
    constexpr std::size_t frame_backlog_bytes = 256U * 1024U;
    constexpr std::size_t recent_record_capacity = 512U;
    constexpr std::size_t outbound_record_capacity = 4096U;
    constexpr int listen_backlog = 8;
    constexpr std::int64_t flush_timeout_ms = 200;
    constexpr std::string_view error_prefix { "[control] error: " };
    constexpr std::size_t read_chunk_bytes = 4096U;

    std::int64_t steady_nanoseconds()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    void set_nonblocking_close_on_exec(int descriptor)
    {
        const auto flags = ::fcntl(descriptor, F_GETFL, 0);
        if (flags < 0 || ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) != 0)
            throw std::runtime_error { "cannot make the session socket nonblocking" };
        if (::fcntl(descriptor, F_SETFD, FD_CLOEXEC) != 0)
            throw std::runtime_error { "cannot close the session socket on exec" };
    }

    void disable_sigpipe(int descriptor)
    {
        const int on = 1;
        static_cast<void>(::setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)));
    }

    int listen_on(const std::filesystem::path& path)
    {
        sockaddr_un address { };
        address.sun_family = AF_UNIX;
        const auto text = path.string();
        if (text.size() >= sizeof(address.sun_path)) {
            throw std::runtime_error { "session socket path is " + std::to_string(text.size()) +
                                       " bytes; the limit is " +
                                       std::to_string(sizeof(address.sun_path) - 1U) };
        }
        std::memcpy(address.sun_path, text.c_str(), text.size() + 1U);
        const auto descriptor = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (descriptor < 0)
            throw std::runtime_error { "cannot create the session socket" };
        if (::bind(descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            ::close(descriptor);
            throw std::runtime_error { "cannot bind the session socket " + text + ": " + std::strerror(errno) };
        }
        if (::chmod(text.c_str(), 0600) != 0 || ::listen(descriptor, listen_backlog) != 0) {
            ::close(descriptor);
            ::unlink(text.c_str());
            throw std::runtime_error { "cannot listen on the session socket " + text };
        }
        set_nonblocking_close_on_exec(descriptor);
        return descriptor;
    }

    JsonValue reply_envelope(const std::string& request_id, const std::string& type)
    {
        auto envelope = JsonValue::object();
        envelope["type"] = type;
        envelope["id"] = JsonValue::parse(request_id).value_or(JsonValue { });
        return envelope;
    }

}

struct SessionControl::Impl {
    struct Client {
        int descriptor { -1 };
        std::string input;
        std::string output;
        std::size_t frame_rate { 0 };
        std::int64_t next_frame_ns { 0 };
        std::uint64_t last_frame_sequence { 0 };
        bool log { false };
    };

    struct ActiveRequest {
        std::uint64_t client { 0 };
        std::string request_id;
        LiveControlCommandKind kind { LiveControlCommandKind::Error };
    };

    Impl(bool stdin_enabled, DisplayGeometry geometry, SystemGestures gestures,
        SessionAnnouncement announcement)
        : parser { -1, geometry, gestures }
    {
        if (stdin_enabled)
            stdin_control = std::make_unique<LiveControl>(0, geometry, gestures);
        record.id = protocol::make_session_id(::getpid());
        record.pid = ::getpid();
        record.process_started_ms =
            protocol::process_start_milliseconds(::getpid()).value_or(0);
        record.started_ms = host_unix_milliseconds();
        record.socket = protocol::session_socket_path(announcement.folder, record.id).string();
        record.label = announcement.label;
        record.device = announcement.device;
        record.release = announcement.release;
        record.time_scale = announcement.time_scale;
        record.network = announcement.network;
        record.graphics = announcement.graphics;
        record.host_cache = announcement.host_cache;
        folder = announcement.folder;
        protocol::ensure_private_folder(folder);
        listener = listen_on(record.socket);
        try {
            protocol::announce_session(folder, record);
        } catch (...) {
            ::close(listener);
            ::unlink(record.socket.c_str());
            throw;
        }
    }

    ~Impl()
    {
        queue_all(JsonValue { JsonValue::Object { { "type", JsonValue { "bye" } } } });
        flush_for(flush_timeout_ms);
        for (auto& [id, client] : clients)
            ::close(client.descriptor);
        ::close(listener);
        protocol::withdraw_session(folder, record.id);
    }

    void queue(Client& client, const JsonValue& message)
    {
        client.output += message.dump();
        client.output.push_back('\n');
    }

    void queue_all(const JsonValue& message)
    {
        for (auto& [id, client] : clients)
            queue(client, message);
    }

    void drop(std::uint64_t id)
    {
        const auto found = clients.find(id);
        if (found == clients.end())
            return;
        ::close(found->second.descriptor);
        clients.erase(found);
        refresh_frame_demand();
    }

    void refresh_frame_demand()
    {
        std::size_t subscribers = 0;
        std::int64_t earliest = 0;
        for (const auto& [id, client] : clients) {
            if (client.frame_rate == 0)
                continue;
            if (subscribers == 0 || client.next_frame_ns < earliest)
                earliest = client.next_frame_ns;
            ++subscribers;
        }
        earliest_frame_due_ns.store(earliest, std::memory_order_release);
        frames_subscribed.store(subscribers != 0, std::memory_order_release);
    }

    void accept_clients()
    {
        while (true) {
            const auto descriptor = ::accept(listener, nullptr, nullptr);
            if (descriptor < 0)
                return;
            set_nonblocking_close_on_exec(descriptor);
            disable_sigpipe(descriptor);
            Client client;
            client.descriptor = descriptor;
            auto hello = JsonValue::object();
            hello["type"] = "hello";
            hello["protocol"] = protocol::protocol_version;
            hello["session"] = protocol::session_record_to_json(record);
            queue(client, hello);
            clients.emplace(next_client_id++, std::move(client));
        }
    }

    void process_line(std::uint64_t id, std::string_view line)
    {
        const auto request = JsonValue::parse(line);
        const auto* text = request && request->is_object() && request->find("command")
            ? request->find("command")->as_string()
            : nullptr;
        const auto* request_id_value = request ? request->find("id") : nullptr;
        const auto request_id = request_id_value ? request_id_value->dump() : std::string { "null" };
        if (!text) {
            auto reply = reply_envelope(request_id, "reply");
            reply["ok"] = false;
            reply["error"] = "request must be a JSON object with a command string";
            reply["records"] = JsonValue::array();
            queue(clients.at(id), reply);
            return;
        }
        auto commands = parser.parse_line(*text);
        if (commands.empty()) {
            auto reply = reply_envelope(request_id, "reply");
            reply["ok"] = true;
            reply["records"] = JsonValue::array();
            queue(clients.at(id), reply);
            return;
        }
        for (auto& command : commands) {
            command.client = id;
            command.request_id = request_id;
            pending.push_back(std::move(command));
        }
    }

    bool read_client(std::uint64_t id)
    {
        auto& client = clients.at(id);
        char bytes[read_chunk_bytes];
        while (true) {
            const auto received = ::read(client.descriptor, bytes, sizeof(bytes));
            if (received > 0) {
                client.input.append(bytes, static_cast<std::size_t>(received));
                if (static_cast<std::size_t>(received) < sizeof(bytes))
                    break;
                continue;
            }
            if (received == 0 || (errno != EAGAIN && errno != EINTR)) {
                drop(id);
                return false;
            }
            break;
        }
        std::size_t newline = 0;
        while ((newline = client.input.find('\n')) != std::string::npos) {
            const auto line = client.input.substr(0, newline);
            client.input.erase(0, newline + 1U);
            if (!line.empty() && line.back() == '\r')
                process_line(id, std::string_view { line }.substr(0, line.size() - 1U));
            else
                process_line(id, line);
            if (!clients.contains(id))
                return false;
        }
        if (client.input.size() > maximum_request_bytes) {
            drop(id);
            return false;
        }
        return true;
    }

    bool flush_client(std::uint64_t id)
    {
        auto& client = clients.at(id);
        while (!client.output.empty()) {
            const auto sent = ::send(client.descriptor, client.output.data(), client.output.size(), 0);
            if (sent > 0) {
                client.output.erase(0, static_cast<std::size_t>(sent));
                continue;
            }
            if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                return true;
            if (sent < 0 && errno == EINTR)
                continue;
            drop(id);
            return false;
        }
        return true;
    }

    void flush_for(std::int64_t timeout_ms)
    {
        const auto deadline = steady_nanoseconds() + timeout_ms * 1'000'000;
        while (!clients.empty() && steady_nanoseconds() < deadline) {
            std::vector<pollfd> fds;
            std::vector<std::uint64_t> ids;
            for (auto& [id, client] : clients) {
                if (client.output.empty())
                    continue;
                fds.push_back(pollfd { client.descriptor, POLLOUT, 0 });
                ids.push_back(id);
            }
            if (fds.empty())
                return;
            const auto remaining = std::max<std::int64_t>(0, (deadline - steady_nanoseconds()) / 1'000'000);
            if (::poll(fds.data(), static_cast<nfds_t>(fds.size()), static_cast<int>(remaining)) <= 0)
                return;
            for (std::size_t index = 0; index < fds.size(); ++index) {
                if (fds[index].revents != 0)
                    flush_client(ids[index]);
            }
        }
    }

    void drain_records()
    {
        std::deque<std::string> drained;
        std::size_t lost = 0;
        {
            std::lock_guard lock { mutex };
            drained.swap(outbound);
            lost = dropped_outbound;
            dropped_outbound = 0;
        }
        if (drained.empty() && lost == 0)
            return;
        for (auto& [id, client] : clients) {
            if (!client.log)
                continue;
            if (lost != 0) {
                auto overflow = JsonValue::object();
                overflow["type"] = "overflow";
                overflow["dropped"] = lost;
                queue(client, overflow);
            }
            for (const auto& text : drained) {
                auto event = JsonValue::object();
                event["type"] = "record";
                event["text"] = text;
                queue(client, event);
            }
        }
    }

    void publish_frame()
    {
        if (!frames_subscribed.load(std::memory_order_acquire))
            return;
        std::optional<DisplayFrame> frame;
        {
            std::lock_guard lock { mutex };
            frame = std::move(pending_frame);
            pending_frame.reset();
        }
        if (!frame)
            return;
        const auto now = steady_nanoseconds();
        std::vector<std::uint64_t> due;
        for (auto& [id, client] : clients) {
            if (client.frame_rate == 0 || now < client.next_frame_ns ||
                client.last_frame_sequence == frame->sequence ||
                client.output.size() >= frame_backlog_bytes)
                continue;
            due.push_back(id);
        }
        if (due.empty())
            return;
        const auto encoded = protocol::base64_encode(encode_frame_png(*frame));
        for (const auto id : due) {
            auto& client = clients.at(id);
            auto message = JsonValue::object();
            message["type"] = "frame";
            message["sequence"] = frame->sequence;
            message["width"] = frame->width;
            message["height"] = frame->height;
            message["format"] = "png";
            message["data"] = encoded;
            queue(client, message);
            client.last_frame_sequence = frame->sequence;
            client.next_frame_ns = now + 1'000'000'000LL / static_cast<std::int64_t>(client.frame_rate);
        }
        refresh_frame_demand();
    }

    void service(std::int64_t timeout_ms)
    {
        std::vector<pollfd> fds;
        fds.push_back(pollfd { listener, POLLIN, 0 });
        const bool watch_stdin = stdin_control && !stdin_control->closed();
        if (watch_stdin)
            fds.push_back(pollfd { 0, POLLIN, 0 });
        std::vector<std::uint64_t> ids;
        for (auto& [id, client] : clients) {
            short events = POLLIN;
            if (!client.output.empty())
                events |= POLLOUT;
            fds.push_back(pollfd { client.descriptor, events, 0 });
            ids.push_back(id);
        }
        const auto ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()),
            static_cast<int>(std::min<std::int64_t>(timeout_ms, INT_MAX)));
        if (ready < 0 && errno != EINTR)
            throw std::runtime_error { "polling the session socket failed" };
        if (ready > 0) {
            if ((fds[0].revents & POLLIN) != 0)
                accept_clients();
            const auto first_client = fds.size() - ids.size();
            for (std::size_t index = 0; index < ids.size(); ++index) {
                const auto revents = fds[first_client + index].revents;
                const auto id = ids[index];
                if (!clients.contains(id))
                    continue;
                if ((revents & POLLNVAL) != 0) {
                    drop(id);
                    continue;
                }
                if ((revents & (POLLIN | POLLHUP | POLLERR)) != 0)
                    read_client(id);
            }
        }
        drain_records();
        publish_frame();
        std::vector<std::uint64_t> ids_to_flush;
        for (const auto& [id, client] : clients)
            ids_to_flush.push_back(id);
        for (const auto id : ids_to_flush) {
            if (!clients.contains(id) || !flush_client(id))
                continue;
            if (clients.at(id).output.size() > maximum_backlog_bytes)
                drop(id);
        }
    }

    LiveControl parser;
    std::unique_ptr<LiveControl> stdin_control;
    protocol::SessionRecord record;
    std::filesystem::path folder;
    int listener { -1 };
    std::map<std::uint64_t, Client> clients;
    std::uint64_t next_client_id { 1 };
    std::vector<LiveControlCommand> pending;
    std::optional<ActiveRequest> active;

    std::mutex mutex;
    std::deque<std::string> recent;
    std::deque<std::string> outbound;
    std::size_t dropped_outbound { 0 };
    std::vector<std::string> captured;
    bool capturing { false };
    std::optional<DisplayFrame> pending_frame;

    std::atomic<bool> frames_subscribed { false };
    std::atomic<std::int64_t> earliest_frame_due_ns { 0 };
};

SessionControl::SessionControl(bool stdin_enabled, DisplayGeometry geometry,
    SystemGestures gestures, SessionAnnouncement announcement)
    : impl_ { std::make_unique<Impl>(stdin_enabled, geometry, gestures, std::move(announcement)) }
{
}

SessionControl::~SessionControl() = default;

std::vector<LiveControlCommand> SessionControl::poll()
{
    std::vector<LiveControlCommand> commands;
    if (impl_->stdin_control && !impl_->stdin_control->closed())
        commands = impl_->stdin_control->poll();
    impl_->service(0);
    commands.insert(commands.end(), std::make_move_iterator(impl_->pending.begin()),
        std::make_move_iterator(impl_->pending.end()));
    impl_->pending.clear();
    return commands;
}

void SessionControl::wait_for(std::chrono::nanoseconds timeout)
{
    if (timeout <= std::chrono::nanoseconds::zero()) {
        impl_->service(0);
        return;
    }
    const auto nanoseconds = timeout.count();
    const auto milliseconds = nanoseconds / 1'000'000 + (nanoseconds % 1'000'000 != 0 ? 1 : 0);
    impl_->service(milliseconds);
}

bool SessionControl::closed() const
{
    return false;
}

void SessionControl::record(std::string_view line)
{
    std::lock_guard lock { impl_->mutex };
    impl_->recent.emplace_back(line);
    if (impl_->recent.size() > recent_record_capacity)
        impl_->recent.pop_front();
    if (impl_->capturing)
        impl_->captured.emplace_back(line);
    if (impl_->outbound.size() >= outbound_record_capacity) {
        impl_->outbound.pop_front();
        ++impl_->dropped_outbound;
    }
    impl_->outbound.emplace_back(line);
}

void SessionControl::begin_command(const LiveControlCommand& command)
{
    if (command.client == 0)
        return;
    std::lock_guard lock { impl_->mutex };
    impl_->captured.clear();
    impl_->capturing = true;
    impl_->active = Impl::ActiveRequest { command.client, command.request_id, command.kind };
    if (command.kind == LiveControlCommandKind::Log) {
        const auto count = std::min(command.count, impl_->recent.size());
        impl_->captured.assign(impl_->recent.end() - static_cast<std::ptrdiff_t>(count), impl_->recent.end());
    }
}

void SessionControl::finish_command()
{
    std::optional<Impl::ActiveRequest> request;
    std::vector<std::string> records;
    {
        std::lock_guard lock { impl_->mutex };
        request = std::move(impl_->active);
        impl_->active.reset();
        records = std::move(impl_->captured);
        impl_->captured.clear();
        impl_->capturing = false;
    }
    if (!request || !impl_->clients.contains(request->client))
        return;
    auto reply = reply_envelope(request->request_id, "reply");
    bool ok = true;
    std::string error;
    auto lines = JsonValue::array();
    for (const auto& text : records) {
        lines.push_back(text);
        if (text.starts_with(error_prefix)) {
            if (ok)
                error = text.substr(error_prefix.size());
            ok = false;
        }
    }
    reply["ok"] = ok;
    if (!ok)
        reply["error"] = error;
    reply["records"] = std::move(lines);
    impl_->queue(impl_->clients.at(request->client), reply);
}

void SessionControl::set_subscription(const LiveControlCommand& command, bool on)
{
    const auto found = impl_->clients.find(command.client);
    if (found == impl_->clients.end())
        return;
    auto& client = found->second;
    if (command.message == "frames") {
        client.frame_rate = on ? command.rate : 0;
        client.next_frame_ns = steady_nanoseconds();
    } else if (command.message == "log") {
        client.log = on;
    }
    impl_->refresh_frame_demand();
}

std::vector<std::string> SessionControl::recent_records(std::size_t count) const
{
    std::lock_guard lock { impl_->mutex };
    const auto take = std::min(count, impl_->recent.size());
    return std::vector<std::string>(impl_->recent.end() - static_cast<std::ptrdiff_t>(take), impl_->recent.end());
}

bool SessionControl::frames_wanted() const
{
    return impl_->frames_subscribed.load(std::memory_order_acquire);
}

void SessionControl::offer_frame(const DisplayFrame& frame)
{
    if (!impl_->frames_subscribed.load(std::memory_order_acquire))
        return;
    if (steady_nanoseconds() < impl_->earliest_frame_due_ns.load(std::memory_order_acquire))
        return;
    const auto expected = static_cast<std::size_t>(frame.width) * frame.height;
    if (frame.width == 0 || frame.height == 0)
        return;
    auto pixels = frame.pixels.size() == expected || !frame.read_pixels
        ? frame.pixels
        : frame.read_pixels();
    if (pixels.size() != expected)
        return;
    DisplayFrame copy { frame.width, frame.height, frame.sequence, std::move(pixels) };
    std::lock_guard lock { impl_->mutex };
    impl_->pending_frame = std::move(copy);
}

}
