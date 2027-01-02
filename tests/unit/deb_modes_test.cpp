// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_protocol/session_registry.hpp"

#include <sys/stat.h>
#include <unistd.h>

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
    std::fprintf(stderr, "deb_modes_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

const char* generator = R"PY(
import io, os, sys, tarfile
root = sys.argv[1]
def tar_bytes(build):
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w:gz") as archive:
        build(archive)
    return buffer.getvalue()
def directory(archive, name, mode):
    info = tarfile.TarInfo(name)
    info.type = tarfile.DIRTYPE
    info.mode = mode
    archive.addfile(info)
def regular(archive, name, data, mode=0o644):
    info = tarfile.TarInfo(name)
    info.size = len(data)
    info.mode = mode
    archive.addfile(info, io.BytesIO(data))
def control(archive):
    regular(archive, "./control", b"Package: org.example.modes\nVersion: 1.0\n")
def data(archive):
    directory(archive, "./tree", 0o755)
    directory(archive, "./tree/fresh", 0o700)
    directory(archive, "./tree/fresh/inner", 0o750)
    regular(archive, "./tree/fresh/inner/file", b"inner")
    directory(archive, "./tree/sticky", 0o1777)
    directory(archive, "./tree/existing", 0o755)
    regular(archive, "./tree/existing/file", b"kept")
def member(name, payload):
    header = name.ljust(16)[:16] + "0".ljust(12) + "0".ljust(6) + "0".ljust(6) + "100644".ljust(8) + str(len(payload)).ljust(10) + "`\n"
    return header.encode() + payload + (b"\n" if len(payload) % 2 else b"")
with open(os.path.join(root, "modes.deb"), "wb") as deb:
    deb.write(b"!<arch>\n")
    deb.write(member("debian-binary", b"2.0\n"))
    deb.write(member("control.tar.gz", tar_bytes(control)))
    deb.write(member("data.tar.gz", tar_bytes(data)))
)PY";

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: deb_modes_test FOLDER\n");
        return 2;
    }
    alarm(120);
    const auto root = std::filesystem::absolute(argv[1]);
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto script = root / "generate.py";
    std::ofstream { script } << generator;
    const auto command = "/usr/bin/python3 -I '" + script.string() + "' '" + root.string() + "'";
    if (std::system(command.c_str()) != 0) {
        std::fprintf(stderr, "deb_modes_test: cannot write the package\n");
        return 1;
    }

    const auto run = root / "run";
    const auto rootfs = run / "rootfs";
    std::filesystem::create_directories(rootfs / "private/var/revenant/install/requests");
    std::filesystem::create_directories(rootfs / "tree/existing");
    std::filesystem::permissions(rootfs / "tree/existing", std::filesystem::perms::owner_all |
        std::filesystem::perms::group_read | std::filesystem::perms::group_exec, std::filesystem::perm_options::replace);

    emulator::protocol::SessionRecord session;
    session.id = "deb-modes";
    session.release = "6.1.3";
    session.run_folder = run.string();
    std::string message;
    try {
        static_cast<void>(emulator::client::install_package(session, root / "modes.deb", std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError& error) {
        message = error.what();
    }
    CHECK(message.find("did not answer") != std::string::npos);

    auto mode_of = [](const std::filesystem::path& file) {
        struct stat status { };
        return ::stat(file.c_str(), &status) == 0 ? status.st_mode & 07777 : mode_t { 0 };
    };
    CHECK(mode_of(rootfs / "tree/fresh") == 0700);
    CHECK(mode_of(rootfs / "tree/fresh/inner") == 0750);
    CHECK(mode_of(rootfs / "tree/sticky") == 01777);
    CHECK(mode_of(rootfs / "tree/existing") == 0750);
    CHECK(std::filesystem::is_regular_file(rootfs / "tree/existing/file"));
    CHECK(std::filesystem::is_regular_file(rootfs / "tree/fresh/inner/file"));

    if (failures == 0)
        std::printf("DEB_MODES_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
