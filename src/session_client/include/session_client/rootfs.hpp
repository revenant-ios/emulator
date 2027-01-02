// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Reach guest paths under a session's copy of the root file system without leaving it: every link is resolved inside the root, as a chroot would.

#pragma once

#include <sys/stat.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace emulator::client {

class RootFolder {
public:
    explicit RootFolder(const std::filesystem::path& root);

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
    [[nodiscard]] std::filesystem::path host_path(std::string_view guest) const;
    [[nodiscard]] std::optional<struct stat> lstat(std::string_view guest) const;
    [[nodiscard]] std::optional<std::string> read_file(std::string_view guest) const;
    [[nodiscard]] std::vector<std::string> list(std::string_view guest) const;
    void make_directories(std::string_view guest) const;
    bool make_directory(std::string_view guest) const;
    void set_directory_mode(std::string_view guest, mode_t mode) const;
    void write_file(std::string_view guest, std::string_view bytes, mode_t mode = 0644) const;
    void copy_file(const std::filesystem::path& source, std::string_view guest, mode_t mode) const;
    void make_symlink(std::string_view guest, const std::string& target) const;
    void rename(std::string_view from, std::string_view to) const;
    void remove(std::string_view guest) const;

private:
    std::filesystem::path path_;
};

}
