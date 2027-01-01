// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <cstdio>
#include <cstdlib>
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
    std::fprintf(stderr, "deb_archive_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

const char* generator = R"PY(
import io, os, sys, tarfile
root = sys.argv[1]
def write(name, build):
    with tarfile.open(os.path.join(root, name), "w", format=tarfile.USTAR_FORMAT) as archive:
        build(archive)
def regular(archive, name, data=b"ok"):
    info = tarfile.TarInfo(name)
    info.size = len(data)
    archive.addfile(info, io.BytesIO(data))
def safe(archive):
    directory = tarfile.TarInfo("usr/share")
    directory.type = tarfile.DIRTYPE
    archive.addfile(directory)
    regular(archive, "usr/share/revenant-test")
def dotdot(archive):
    regular(archive, "../escape")
def absolute(archive):
    regular(archive, "/private/var/revenant-escape")
def link_then_file(archive):
    link = tarfile.TarInfo("lnk")
    link.type = tarfile.SYMTYPE
    link.linkname = "/etc"
    archive.addfile(link)
    regular(archive, "lnk/passwd")
write("safe.tar", safe)
write("dotdot.tar", dotdot)
write("absolute.tar", absolute)
write("link.tar", link_then_file)
write("huge.tar", lambda archive: regular(archive, "big"))
raw = bytearray(open(os.path.join(root, "huge.tar"), "rb").read())
raw[124:136] = b"30000000000\0"
raw[148:156] = b"        "
checksum = sum(raw[:512])
raw[148:156] = ("%06o\0 " % checksum).encode()
open(os.path.join(root, "huge.tar"), "wb").write(raw)
)PY";

bool refused(const std::filesystem::path& archive)
{
    try {
        emulator::client::check_deb_data_archive(archive);
    } catch (const emulator::client::ClientError&) {
        return true;
    }
    return false;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: deb_archive_test FOLDER\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto script = root / "generate.py";
    std::ofstream { script } << generator;
    const auto command = "/usr/bin/python3 -I '" + script.string() + "' '" + root.string() + "'";
    if (std::system(command.c_str()) != 0) {
        std::fprintf(stderr, "deb_archive_test: cannot write the archives\n");
        return 1;
    }
    CHECK(!refused(root / "safe.tar"));
    CHECK(refused(root / "dotdot.tar"));
    CHECK(refused(root / "absolute.tar"));
    CHECK(refused(root / "link.tar"));
    CHECK(refused(root / "huge.tar"));
    if (failures == 0)
        std::printf("DEB_ARCHIVE_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
