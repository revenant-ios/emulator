// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_client/rootfs.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "rootfs_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::string text_of(const std::filesystem::path& file)
{
    std::ifstream input { file, std::ios::binary };
    return { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
}

void put(const std::filesystem::path& file, const std::string& text)
{
    std::filesystem::create_directories(file.parent_path());
    std::ofstream { file, std::ios::binary } << text;
}

bool refused(const std::function<void()>& action)
{
    try {
        action();
    } catch (const emulator::client::ClientError&) {
        return true;
    }
    return false;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: rootfs_test FOLDER\n");
        return 2;
    }
    alarm(60);
    const auto base = std::filesystem::absolute(argv[1]);
    std::filesystem::remove_all(base);
    const auto root = base / "rootfs";
    const auto outside = base / "outside";
    put(root / "private/var/mobile/file.txt", "firmware");
    put(outside / "secret", "secret");
    std::filesystem::create_directories(outside / "folder");
    std::filesystem::create_symlink("private/var", root / "var");
    std::filesystem::create_symlink("/private/var", root / "abs");
    std::filesystem::create_symlink("../outside", root / "guest-link");
    std::filesystem::create_symlink("/outside", root / "guest-absolute");
    std::filesystem::create_symlink("secret", outside / "secret-link");
    std::filesystem::create_symlink("../../outside/secret", root / "private/var/mobile/file-link");
    std::filesystem::create_symlink("loop", root / "loop");
    std::filesystem::create_symlink("/outside/folder", root / "private/var/mobile/folder-link");

    const emulator::client::RootFolder folder { root };
    CHECK(folder.read_file("/var/mobile/file.txt") == std::optional<std::string> { "firmware" });
    CHECK(folder.read_file("abs/mobile/file.txt") == std::optional<std::string> { "firmware" });
    CHECK(folder.host_path("var/mobile/file.txt") == root / "private/var/mobile/file.txt");
    CHECK(folder.host_path("guest-link/evil") == root / "outside/evil");

    folder.write_file("var/mobile/written.txt", "written");
    CHECK(text_of(root / "private/var/mobile/written.txt") == "written");

    folder.write_file("guest-link/evil", "pwn");
    CHECK(!std::filesystem::exists(outside / "evil"));
    CHECK(text_of(root / "outside/evil") == "pwn");

    folder.write_file("guest-absolute/inside", "ok");
    CHECK(!std::filesystem::exists(outside / "inside"));
    CHECK(text_of(root / "outside/inside") == "ok");

    folder.write_file("../../escape-attempt", "dotdot");
    CHECK(!std::filesystem::exists(base / "escape-attempt"));
    CHECK(text_of(root / "escape-attempt") == "dotdot");

    folder.write_file("private/var/mobile/file-link", "replaced");
    CHECK(text_of(outside / "secret") == "secret");
    CHECK(!std::filesystem::is_symlink(root / "private/var/mobile/file-link"));
    CHECK(text_of(root / "private/var/mobile/file-link") == "replaced");

    const auto source = base / "source.txt";
    put(source, "copied");
    folder.copy_file(source, "guest-link/copied", 0644);
    CHECK(!std::filesystem::exists(outside / "copied"));
    CHECK(text_of(root / "outside/copied") == "copied");

    folder.make_directories("private/var/mobile/tree/deeper");
    CHECK(std::filesystem::is_directory(root / "private/var/mobile/tree/deeper"));

    folder.make_symlink("private/var/mobile/newlink", "../../../outside");
    CHECK(std::filesystem::is_symlink(root / "private/var/mobile/newlink"));
    CHECK(std::filesystem::read_symlink(root / "private/var/mobile/newlink") == "../../../outside");

    const auto link = folder.lstat("guest-link");
    CHECK(link && S_ISLNK(link->st_mode));
    const auto target = folder.lstat("private/var/mobile/file.txt");
    CHECK(target && S_ISREG(target->st_mode));

    folder.remove("private/var/mobile/folder-link");
    CHECK(!std::filesystem::is_symlink(root / "private/var/mobile/folder-link"));
    CHECK(std::filesystem::exists(outside / "folder"));

    folder.remove("private/var/mobile/tree");
    CHECK(!std::filesystem::exists(root / "private/var/mobile/tree"));

    folder.rename("outside/evil", "outside/renamed");
    CHECK(text_of(root / "outside/renamed") == "pwn");

    const auto fifo = root / "private/var/mobile/fifo-result";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
    CHECK(refused([&] { static_cast<void>(folder.read_file("private/var/mobile/fifo-result")); }));
    CHECK(refused([&] { folder.write_file("private/var/mobile/fifo-result", "x"); }));
    CHECK(std::filesystem::is_fifo(fifo));
    CHECK(refused([&] { folder.copy_file(fifo, "private/var/mobile/fifo-copy", 0644); }));

    folder.write_file("private/var/mobile/shrink", "a much longer first text");
    folder.write_file("private/var/mobile/shrink", "short");
    CHECK(folder.read_file("private/var/mobile/shrink") == std::optional<std::string> { "short" });

    {
        std::ofstream big { root / "private/var/mobile/big", std::ios::binary };
        std::string block(1024 * 1024, 'x');
        for (int index = 0; index < 17; ++index)
            big << block;
    }
    CHECK(refused([&] { static_cast<void>(folder.read_file("private/var/mobile/big")); }));

    CHECK(refused([&] { folder.read_file("loop/anything"); }));
    CHECK(refused([&] { folder.write_file("private/var/mobile/file.txt/child", "x"); }));

    if (failures == 0)
        std::printf("ROOTFS_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
