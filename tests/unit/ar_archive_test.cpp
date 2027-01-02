// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_client/package.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "ar_archive_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::string header(std::string name, std::string size_text, std::string terminator = "`\n")
{
    name.resize(16, ' ');
    size_text.resize(10, ' ');
    return name + std::string(12, '0') + std::string(6, '0') + std::string(6, '0') + "100644  " +
        size_text + terminator;
}

std::string member(const std::string& name, const std::string& data)
{
    auto bytes = header(name, std::to_string(data.size())) + data;
    if (data.size() % 2U != 0)
        bytes += '\n';
    return bytes;
}

std::string archive(const std::string& members)
{
    return "!<arch>\n" + members;
}

void write(const std::filesystem::path& file, const std::string& bytes)
{
    std::ofstream { file, std::ios::binary } << bytes;
}

bool refused(const std::filesystem::path& file)
{
    try {
        static_cast<void>(emulator::client::ar_members(file));
    } catch (const emulator::client::RefusedError&) {
        return true;
    }
    return false;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: ar_archive_test FOLDER\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const auto good = root / "good.deb";
    write(good, archive(
        member("debian-binary", "2.0\n") +
        member("//", "very-long-member-name.tar.gz/\n") +
        member("/0", "hi") +
        member("__.SYMDEF", "s") +
        member("#1/18", "a-long-member-name" "payload")));
    const auto members = emulator::client::ar_members(good);
    CHECK(members.size() == 3);
    CHECK(members.size() == 3 && members[0].name == "debian-binary" && members[0].bytes == "2.0\n");
    CHECK(members.size() == 3 && members[1].name == "very-long-member-name.tar.gz" && members[1].bytes == "hi");
    CHECK(members.size() == 3 && members[2].name == "a-long-member-name" && members[2].bytes == "payload");

    write(root / "negative-size.deb", archive(header("control.tar.gz", "-1") + "x"));
    CHECK(refused(root / "negative-size.deb"));
    write(root / "size-past-end.deb", archive(header("data.tar.xz", "99999") + "short"));
    CHECK(refused(root / "size-past-end.deb"));
    write(root / "size-junk.deb", archive(header("data.tar.xz", "12abc") + "short"));
    CHECK(refused(root / "size-junk.deb"));
    write(root / "size-overflow.deb", archive(header("data.tar.xz", "18446744073709551615") + "short"));
    CHECK(refused(root / "size-overflow.deb"));
    write(root / "size-newline.deb", archive(header("data.tar.xz", "1\n") + "x"));
    CHECK(refused(root / "size-newline.deb"));
    write(root / "name-length-past-member.deb", archive(header("#1/999", "4") + "abcd"));
    CHECK(refused(root / "name-length-past-member.deb"));
    write(root / "long-name-without-table.deb", archive(member("/999", "ok")));
    CHECK(refused(root / "long-name-without-table.deb"));
    write(root / "long-name-offset-past-table.deb", archive(member("//", "a/\n\n") + member("/9999", "ok")));
    CHECK(refused(root / "long-name-offset-past-table.deb"));
    write(root / "truncated-header.deb", "!<arch>\nabc");
    CHECK(refused(root / "truncated-header.deb"));
    write(root / "bad-terminator.deb", archive(header("data.tar.xz", "2", "xx") + "ok"));
    CHECK(refused(root / "bad-terminator.deb"));

    if (failures == 0)
        std::printf("AR_ARCHIVE_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
