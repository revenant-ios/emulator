// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_client/package.hpp"
#include "session_protocol/session_registry.hpp"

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
    std::fprintf(stderr, "hostile_package_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

const char* generator = R"PY(
import os, plistlib, sys, zipfile
root = sys.argv[1]
def folder(name, identifier):
    path = os.path.join(root, "folders", name)
    os.makedirs(path)
    with open(os.path.join(path, "Info.plist"), "wb") as output:
        plistlib.dump({"CFBundleIdentifier": identifier, "CFBundleExecutable": "Demo",
            "CFBundleDisplayName": "Hostile"}, output)
folder("newline.app", "org.example\nkind=launch")
folder("separator.app", "org.example\u2028kind=launch")
folder("slash.app", "org.example/../kind")
folder("name\u2028separator.app", "org.example.folder")
def plist(identifier, executable):
    return ("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>CFBundleIdentifier</key><string>" + identifier + "</string>\n"
        "<key>CFBundleExecutable</key><string>" + executable + "</string>\n"
        "<key>CFBundleDisplayName</key><string>Hostile</string>\n"
        "</dict></plist>\n").encode()
def archive(name, entries):
    with zipfile.ZipFile(os.path.join(root, name), "w") as zip_file:
        for member, data in entries:
            zip_file.writestr(member, data)
archive("escape.ipa", [
    ("Payload/Demo.app/Info.plist", plist("org.example.hostile", "../../../../../escaped-by-ipa")),
    ("Payload/Demo.app/../../../../../escaped-by-ipa", b"payload"),
])
archive("wildcard.ipa", [
    ("Payload/Demo.app/Info.plist", plist("org.example.wildcard", "Dem*")),
    ("Payload/Demo.app/Demo", b"real"),
    ("Payload/Demo.app/Dem*", b"star"),
])
)PY";

bool found_under(const std::filesystem::path& folder, const std::string& name)
{
    std::error_code error;
    for (auto it = std::filesystem::recursive_directory_iterator { folder, error };
         it != std::filesystem::recursive_directory_iterator { }; it.increment(error)) {
        if (error)
            break;
        if (it->path().filename() == name)
            return true;
    }
    return false;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: hostile_package_test FOLDER\n");
        return 2;
    }
    const std::filesystem::path root = std::filesystem::absolute(argv[1]);
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "home");
    std::filesystem::create_directories(root / "sessions");
    const auto script = root / "generate.py";
    std::ofstream { script } << generator;
    const auto command = "/usr/bin/python3 -I '" + script.string() + "' '" + root.string() + "'";
    if (std::system(command.c_str()) != 0) {
        std::fprintf(stderr, "hostile_package_test: cannot write the packages\n");
        return 1;
    }
    setenv("HOME", (root / "home").c_str(), 1);

    const auto escape = root / "escape.ipa";
    const auto info = emulator::client::inspect_package(escape);
    CHECK(info.kind == emulator::client::PackageKind::Ipa);
    CHECK(info.bundle_identifier == "org.example.hostile");
    CHECK(!found_under(root / "home", "escaped-by-ipa"));

    emulator::protocol::SessionRecord session;
    session.id = "hostile-1";
    session.release = "6.1.3";
    session.run_folder = (root / "run").string();
    bool refused = false;
    try {
        static_cast<void>(emulator::client::install_package(session, escape, std::chrono::seconds { 1 }));
    } catch (const emulator::client::RefusedError& error) {
        refused = std::string { error.what() }.find("leaves the root") != std::string::npos;
    }
    CHECK(refused);
    CHECK(!found_under(root / "home", "escaped-by-ipa"));
    CHECK(!found_under(root, "escaped-by-ipa"));

    const auto wildcard = emulator::client::inspect_package(root / "wildcard.ipa");
    CHECK(wildcard.kind == emulator::client::PackageKind::Ipa);
    CHECK(wildcard.bundle_identifier == "org.example.wildcard");
    CHECK(!wildcard.encrypted.has_value());
    CHECK(!emulator::client::plain_file_name("../escape"));
    CHECK(!emulator::client::plain_file_name("a/b"));
    CHECK(!emulator::client::plain_file_name("Dem*"));
    CHECK(!emulator::client::plain_file_name("Dem[o]"));
    CHECK(!emulator::client::plain_file_name("line\nbreak"));
    CHECK(!emulator::client::plain_file_name(".."));
    CHECK(!emulator::client::plain_file_name(""));
    CHECK(emulator::client::plain_file_name("Demo"));

    for (const auto* name : { "newline.app", "separator.app", "slash.app", "name\u2028separator.app" }) {
        bool folder_refused = false;
        try {
            static_cast<void>(emulator::client::install_package(session, root / "folders" / name, std::chrono::seconds { 1 }));
        } catch (const emulator::client::RefusedError&) {
            folder_refused = true;
        }
        CHECK(folder_refused);
    }
    CHECK(!std::filesystem::exists(root / "run" / "rootfs" / "Applications"));

    bool identifier_refused = false;
    try {
        static_cast<void>(emulator::client::launch_application(session, "org.example\nkind=apps", std::chrono::seconds { 1 }));
    } catch (const emulator::client::RefusedError&) {
        identifier_refused = true;
    }
    CHECK(identifier_refused);

    if (failures == 0)
        std::printf("HOSTILE_PACKAGE_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
