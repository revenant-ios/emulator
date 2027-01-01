// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "filesystem/hfs_metadata.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

using namespace emulator;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "line %d: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void write_text(const std::filesystem::path& path, const std::string& text)
{
    std::ofstream { path } << text;
}

std::string read_text(const std::filesystem::path& path)
{
    std::ifstream stream { path };
    return { std::istreambuf_iterator<char> { stream }, { } };
}

}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    const std::filesystem::path root { argv[1] };
    const auto first = root / "first";
    const auto second = root / "second";
    write_text(first, "old data");
    write_text(second, "the new data");
    write_text(hfs::MetadataProvider::resource_sidecar(second), "fork");
    ::chmod(first.c_str(), 0640);
    ::chmod(second.c_str(), 0600);
    const std::string owner { "501" };
    ::setxattr(first.c_str(), "hfsfuse.record.owner_id", owner.data(),
        owner.size(), 0, 0);

    const hfs::MetadataProvider provider { root };
    const auto first_before = provider.query(first, false);
    const auto second_before = provider.query(second, false);
    const auto open_first = ::open(first.c_str(), O_RDONLY);

    std::error_code error;
    provider.exchange_data(first, second, error);
    CHECK(!error);
    const auto first_after = provider.query(first, false);
    const auto second_after = provider.query(second, false);

    CHECK(read_text(first) == "the new data");
    CHECK(read_text(second) == "old data");
    CHECK(first_after->permanent_id == first_before->permanent_id);
    CHECK(second_after->permanent_id == second_before->permanent_id);
    CHECK((first_after->mode & 0777U) == 0640U);
    CHECK((second_after->mode & 0777U) == 0600U);
    CHECK(first_after->owner == 501U);
    CHECK(second_after->owner == second_before->owner);
    CHECK(first_after->resource_length == 4U);
    CHECK(second_after->resource_length == 0U);

    char held[16] { };
    CHECK(::read(open_first, held, sizeof held) == 8);
    CHECK(std::string { held } == "old data");
    ::close(open_first);

    provider.exchange_data(first, root / "missing", error);
    CHECK(error == std::errc::no_such_file_or_directory);
    CHECK(read_text(first) == "the new data");
    return failures == 0 ? 0 : 1;
}
