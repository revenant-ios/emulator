// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Reach guest paths under a session's copy of the root file system without leaving it: every link is resolved inside the root, as a chroot would.

#include "session_client/rootfs.hpp"

#include "session_client/client.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstring>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

namespace emulator::client {
namespace {

    constexpr int maximum_links = 40;
    constexpr std::size_t copy_chunk = 64U * 1024U;
    constexpr std::size_t maximum_read_bytes = 16U * 1024U * 1024U;

    class Descriptor {
    public:
        Descriptor() = default;
        explicit Descriptor(int descriptor) : descriptor_ { descriptor } { }
        ~Descriptor() { reset(); }

        Descriptor(Descriptor&& other) noexcept : descriptor_ { std::exchange(other.descriptor_, -1) } { }
        Descriptor& operator=(Descriptor&& other) noexcept
        {
            if (this != &other) {
                reset();
                descriptor_ = std::exchange(other.descriptor_, -1);
            }
            return *this;
        }
        Descriptor(const Descriptor&) = delete;
        Descriptor& operator=(const Descriptor&) = delete;

        [[nodiscard]] int get() const { return descriptor_; }

        int release()
        {
            return std::exchange(descriptor_, -1);
        }

    private:
        void reset()
        {
            if (descriptor_ >= 0)
                ::close(descriptor_);
            descriptor_ = -1;
        }

        int descriptor_ { -1 };
    };

    struct Location {
        Descriptor directory;
        std::string name;
        std::filesystem::path host;
    };

    std::vector<std::string> components(std::string_view text)
    {
        std::vector<std::string> parts;
        std::size_t start = 0;
        while (start <= text.size()) {
            const auto slash = text.find('/', start);
            const auto part = text.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
            if (!part.empty() && part != ".")
                parts.emplace_back(part);
            if (slash == std::string_view::npos)
                break;
            start = slash + 1U;
        }
        return parts;
    }

    Descriptor open_root(const std::filesystem::path& root)
    {
        Descriptor descriptor { ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW) };
        if (descriptor.get() < 0)
            throw ClientError { "cannot open " + root.string() + ": " + std::strerror(errno) };
        return descriptor;
    }

    [[noreturn]] void refuse_path(std::string_view guest, const std::string& component)
    {
        throw ClientError { "cannot reach " + std::string { guest } + " at " + component + ": " + std::strerror(errno) };
    }

    std::optional<Location> locate(const std::filesystem::path& root, std::string_view guest, bool create, bool directory)
    {
        Descriptor current = open_root(root);
        std::vector<Descriptor> ancestors;
        std::vector<std::string> names;
        std::deque<std::string> pending;
        for (auto& part : components(guest))
            pending.push_back(std::move(part));
        int links = 0;
        while (!pending.empty()) {
            if (!directory && pending.size() == 1U && pending.front() != "..")
                break;
            const auto component = pending.front();
            pending.pop_front();
            if (component == "..") {
                if (!ancestors.empty()) {
                    current = std::move(ancestors.back());
                    ancestors.pop_back();
                    names.pop_back();
                }
                continue;
            }
            struct stat status { };
            if (::fstatat(current.get(), component.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0) {
                if (errno == ENOENT && !create)
                    return std::nullopt;
                if (errno != ENOENT)
                    refuse_path(guest, component);
                if (::mkdirat(current.get(), component.c_str(), 0755) != 0 && errno != EEXIST)
                    refuse_path(guest, component);
                if (::fstatat(current.get(), component.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0)
                    refuse_path(guest, component);
            }
            if (S_ISLNK(status.st_mode)) {
                if (++links > maximum_links)
                    throw ClientError { "too many links while reaching " + std::string { guest } };
                char buffer[PATH_MAX];
                const auto length = ::readlinkat(current.get(), component.c_str(), buffer, sizeof(buffer));
                if (length < 0)
                    refuse_path(guest, component);
                const std::string target { buffer, static_cast<std::size_t>(length) };
                if (target.starts_with("/")) {
                    current = open_root(root);
                    ancestors.clear();
                    names.clear();
                }
                const auto parts = components(target);
                pending.insert(pending.begin(), parts.begin(), parts.end());
                continue;
            }
            if (!S_ISDIR(status.st_mode))
                throw ClientError { std::string { guest } + ": " + component + " is not a folder" };
            Descriptor next { ::openat(current.get(), component.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW) };
            if (next.get() < 0)
                refuse_path(guest, component);
            ancestors.push_back(std::move(current));
            names.push_back(component);
            current = std::move(next);
        }
        Location location;
        location.name = pending.empty() ? std::string { } : pending.front();
        location.host = root;
        for (const auto& name : names)
            location.host /= name;
        if (!location.name.empty())
            location.host /= location.name;
        location.directory = std::move(current);
        return location;
    }

    std::optional<struct stat> status_at(const Location& location)
    {
        struct stat status { };
        if (location.name.empty()) {
            if (::fstat(location.directory.get(), &status) != 0)
                throw ClientError { "cannot read " + location.host.string() + ": " + std::strerror(errno) };
            return status;
        }
        if (::fstatat(location.directory.get(), location.name.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT)
                return std::nullopt;
            throw ClientError { "cannot read " + location.host.string() + ": " + std::strerror(errno) };
        }
        return status;
    }

    void write_all(int descriptor, const char* bytes, std::size_t count, const std::filesystem::path& host)
    {
        std::size_t written = 0;
        while (written < count) {
            const auto sent = ::write(descriptor, bytes + written, count - written);
            if (sent < 0 && errno == EINTR)
                continue;
            if (sent <= 0)
                throw ClientError { "cannot write " + host.string() + ": " + std::strerror(errno) };
            written += static_cast<std::size_t>(sent);
        }
    }

    Descriptor create_file(const Location& location, mode_t mode)
    {
        if (location.name.empty())
            throw ClientError { "cannot write " + location.host.string() + ": it is a folder" };
        const auto existing = status_at(location);
        if (existing && S_ISLNK(existing->st_mode) && ::unlinkat(location.directory.get(), location.name.c_str(), 0) != 0)
            throw ClientError { "cannot replace the link " + location.host.string() + ": " + std::strerror(errno) };
        Descriptor file { ::openat(location.directory.get(), location.name.c_str(),
            O_WRONLY | O_CREAT | O_NONBLOCK | O_NOFOLLOW, 0600) };
        if (file.get() < 0)
            throw ClientError { "cannot write " + location.host.string() + ": " + std::strerror(errno) };
        struct stat status { };
        if (::fstat(file.get(), &status) != 0 || !S_ISREG(status.st_mode))
            throw ClientError { "cannot write " + location.host.string() + ": it is not a regular file" };
        if (::ftruncate(file.get(), 0) != 0)
            throw ClientError { "cannot truncate " + location.host.string() + ": " + std::strerror(errno) };
        if (::fchmod(file.get(), mode) != 0)
            throw ClientError { "cannot set the mode of " + location.host.string() + ": " + std::strerror(errno) };
        return file;
    }

    void remove_children(int directory, const std::filesystem::path& host)
    {
        const auto copy = ::dup(directory);
        if (copy < 0)
            throw ClientError { "cannot read " + host.string() + ": " + std::strerror(errno) };
        DIR* stream = ::fdopendir(copy);
        if (!stream) {
            ::close(copy);
            throw ClientError { "cannot read " + host.string() + ": " + std::strerror(errno) };
        }
        std::vector<std::string> names;
        while (const auto* entry = ::readdir(stream)) {
            const std::string name { entry->d_name };
            if (name != "." && name != "..")
                names.push_back(name);
        }
        ::closedir(stream);
        for (const auto& name : names) {
            struct stat status { };
            if (::fstatat(directory, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0)
                throw ClientError { "cannot read " + (host / name).string() + ": " + std::strerror(errno) };
            if (S_ISDIR(status.st_mode)) {
                Descriptor child { ::openat(directory, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW) };
                if (child.get() < 0)
                    throw ClientError { "cannot read " + (host / name).string() + ": " + std::strerror(errno) };
                remove_children(child.get(), host / name);
                if (::unlinkat(directory, name.c_str(), AT_REMOVEDIR) != 0)
                    throw ClientError { "cannot remove " + (host / name).string() + ": " + std::strerror(errno) };
            } else if (::unlinkat(directory, name.c_str(), 0) != 0) {
                throw ClientError { "cannot remove " + (host / name).string() + ": " + std::strerror(errno) };
            }
        }
    }

}

RootFolder::RootFolder(const std::filesystem::path& root) : path_ { root }
{
    struct stat status { };
    if (::lstat(root.c_str(), &status) != 0 || !S_ISDIR(status.st_mode))
        throw ClientError { "the root file system " + root.string() + " is not a folder" };
}

std::filesystem::path RootFolder::host_path(std::string_view guest) const
{
    return locate(path_, guest, true, false)->host;
}

std::optional<struct stat> RootFolder::lstat(std::string_view guest) const
{
    const auto location = locate(path_, guest, false, false);
    if (!location)
        return std::nullopt;
    return status_at(*location);
}

std::optional<std::string> RootFolder::read_file(std::string_view guest) const
{
    const auto found = locate(path_, guest, false, false);
    if (!found)
        return std::nullopt;
    const auto& location = *found;
    if (location.name.empty())
        throw ClientError { "cannot read " + location.host.string() + ": it is a folder" };
    Descriptor file { ::openat(location.directory.get(), location.name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW) };
    if (file.get() < 0) {
        if (errno == ENOENT)
            return std::nullopt;
        throw ClientError { "cannot read " + location.host.string() + ": " + std::strerror(errno) };
    }
    struct stat status { };
    if (::fstat(file.get(), &status) != 0 || !S_ISREG(status.st_mode))
        throw ClientError { location.host.string() + " is not a regular file" };
    std::string text;
    char buffer[copy_chunk];
    while (true) {
        const auto count = ::read(file.get(), buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            throw ClientError { "cannot read " + location.host.string() + ": " + std::strerror(errno) };
        if (count == 0)
            break;
        if (text.size() + static_cast<std::size_t>(count) > maximum_read_bytes)
            throw ClientError { location.host.string() + " is longer than 16 MiB, so it is refused" };
        text.append(buffer, static_cast<std::size_t>(count));
    }
    return text;
}

std::vector<std::string> RootFolder::list(std::string_view guest) const
{
    const auto location = locate(path_, guest, false, true);
    if (!location)
        return { };
    const auto copy = ::dup(location->directory.get());
    if (copy < 0)
        throw ClientError { "cannot read " + location->host.string() + ": " + std::strerror(errno) };
    DIR* stream = ::fdopendir(copy);
    if (!stream) {
        ::close(copy);
        throw ClientError { "cannot read " + location->host.string() + ": " + std::strerror(errno) };
    }
    std::vector<std::string> names;
    while (const auto* entry = ::readdir(stream)) {
        const std::string name { entry->d_name };
        if (name != "." && name != "..")
            names.push_back(name);
    }
    ::closedir(stream);
    return names;
}

void RootFolder::make_directories(std::string_view guest) const
{
    static_cast<void>(locate(path_, guest, true, true));
}

bool RootFolder::make_directory(std::string_view guest) const
{
    const auto location = *locate(path_, guest, true, false);
    if (location.name.empty())
        throw ClientError { "cannot make " + location.host.string() + ": it is the root" };
    if (const auto existing = status_at(location)) {
        if (S_ISDIR(existing->st_mode))
            return false;
        if (S_ISLNK(existing->st_mode)) {
            static_cast<void>(locate(path_, guest, true, true));
            return false;
        }
        throw ClientError { location.host.string() + " is not a folder" };
    }
    if (::mkdirat(location.directory.get(), location.name.c_str(), 0700) != 0)
        throw ClientError { "cannot make " + location.host.string() + ": " + std::strerror(errno) };
    return true;
}

void RootFolder::set_directory_mode(std::string_view guest, mode_t mode) const
{
    const auto found = locate(path_, guest, false, false);
    if (!found)
        throw ClientError { "cannot set the mode of " + std::string { guest } + ": it does not exist" };
    if (found->name.empty()) {
        if (::fchmod(found->directory.get(), mode) != 0)
            throw ClientError { "cannot set the mode of " + found->host.string() + ": " + std::strerror(errno) };
        return;
    }
    Descriptor folder { ::openat(found->directory.get(), found->name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW) };
    if (folder.get() < 0 || ::fchmod(folder.get(), mode) != 0)
        throw ClientError { "cannot set the mode of " + found->host.string() + ": " + std::strerror(errno) };
}

void RootFolder::write_file(std::string_view guest, std::string_view bytes, mode_t mode) const
{
    const auto location = *locate(path_, guest, true, false);
    const auto file = create_file(location, mode);
    write_all(file.get(), bytes.data(), bytes.size(), location.host);
}

void RootFolder::copy_file(const std::filesystem::path& source, std::string_view guest, mode_t mode) const
{
    Descriptor input { ::open(source.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW) };
    if (input.get() < 0)
        throw ClientError { "cannot read " + source.string() + ": " + std::strerror(errno) };
    struct stat status { };
    if (::fstat(input.get(), &status) != 0 || !S_ISREG(status.st_mode))
        throw ClientError { source.string() + " is not a regular file" };
    const auto location = *locate(path_, guest, true, false);
    const auto output = create_file(location, mode);
    char buffer[copy_chunk];
    while (true) {
        const auto count = ::read(input.get(), buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            throw ClientError { "cannot read " + source.string() + ": " + std::strerror(errno) };
        if (count == 0)
            break;
        write_all(output.get(), buffer, static_cast<std::size_t>(count), location.host);
    }
}

void RootFolder::make_symlink(std::string_view guest, const std::string& target) const
{
    const auto location = *locate(path_, guest, true, false);
    if (location.name.empty())
        throw ClientError { "cannot make a link at " + location.host.string() + ": it is a folder" };
    if (const auto existing = status_at(location)) {
        if (S_ISDIR(existing->st_mode))
            throw ClientError { "cannot make a link at " + location.host.string() + ": it is a folder" };
        if (::unlinkat(location.directory.get(), location.name.c_str(), 0) != 0)
            throw ClientError { "cannot replace " + location.host.string() + ": " + std::strerror(errno) };
    }
    if (::symlinkat(target.c_str(), location.directory.get(), location.name.c_str()) != 0)
        throw ClientError { "cannot make the link " + location.host.string() + ": " + std::strerror(errno) };
}

void RootFolder::rename(std::string_view from, std::string_view to) const
{
    const auto source = locate(path_, from, false, false);
    const auto target = locate(path_, to, true, false);
    if (!source)
        throw ClientError { "cannot rename " + std::string { from } + ": it does not exist" };
    if (source->name.empty() || target->name.empty())
        throw ClientError { "cannot rename " + source->host.string() + ": it is a folder" };
    if (::renameat(source->directory.get(), source->name.c_str(), target->directory.get(), target->name.c_str()) != 0)
        throw ClientError { "cannot rename " + source->host.string() + ": " + std::strerror(errno) };
}

void RootFolder::remove(std::string_view guest) const
{
    const auto found = locate(path_, guest, false, false);
    if (!found)
        return;
    const auto& location = *found;
    if (location.name.empty())
        throw ClientError { "cannot remove the root file system" };
    const auto status = status_at(location);
    if (!status)
        return;
    if (S_ISDIR(status->st_mode)) {
        Descriptor folder { ::openat(location.directory.get(), location.name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW) };
        if (folder.get() < 0)
            throw ClientError { "cannot read " + location.host.string() + ": " + std::strerror(errno) };
        remove_children(folder.get(), location.host);
        if (::unlinkat(location.directory.get(), location.name.c_str(), AT_REMOVEDIR) != 0)
            throw ClientError { "cannot remove " + location.host.string() + ": " + std::strerror(errno) };
        return;
    }
    if (::unlinkat(location.directory.get(), location.name.c_str(), 0) != 0)
        throw ClientError { "cannot remove " + location.host.string() + ": " + std::strerror(errno) };
}

}
