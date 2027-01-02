// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <thread>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "guest_request_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::string read_text(const std::filesystem::path& file)
{
    std::ifstream input { file, std::ios::binary };
    return { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
}

std::string without_deadline(std::string text)
{
    const auto start = text.find("deadline=");
    if (start != std::string::npos)
        text.erase(start, text.find('\n', start) - start + 1U);
    return text;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: guest_request_test FOLDER\n");
        return 2;
    }
    const auto root = std::filesystem::absolute(argv[1]);
    std::filesystem::remove_all(root);
    const auto run = root / "run";
    const auto requests = run / "rootfs" / "private" / "var" / "revenant" / "install" / "requests";
    std::filesystem::create_directories(requests);

    emulator::protocol::SessionRecord session;
    session.id = "test-1";
    session.run_folder = run.string();

    std::atomic<bool> running { true };
    std::atomic<bool> older_guest { false };
    std::thread guest { [&] {
        int served = 0;
        std::set<std::string> answered;
        while (running) {
            for (const auto& entry : std::filesystem::directory_iterator { requests }) {
                if (entry.path().extension() != ".request" || answered.contains(entry.path().string()))
                    continue;
                answered.insert(entry.path().string());
                const auto body = read_text(entry.path());
                if (body.find("identifier=org.example.silent") != std::string::npos || body.find("kind=deb") != std::string::npos)
                    continue;
                const auto base = entry.path().parent_path() / entry.path().stem();
                std::ofstream seen { root / ("seen-" + std::to_string(served++) + ".txt"), std::ios::binary };
                seen << body;
                seen.close();
                std::string answer = "status=ok\n";
                if (body.find("kind=delete") != std::string::npos) {
                    answer = "status=error\nerror=SpringBoard refused the deletion\n";
                } else if (body.find("kind=apps") != std::string::npos) {
                    const auto listing = body.find("application-type=System") != std::string::npos
                        ? std::string { "com.apple.mobilesafari\t/Applications/MobileSafari.app\tSafari\tno\n"
                                        "org.example.installed\t/Applications/Installed.app\tInstalled\tyes\n"
                                        "org.example.old\t/Applications/Old.app\tOld\n" }
                        : std::string { "org.example.user\t/Applications/User.app\tUser\tyes\n" };
                    std::ofstream apps { base.string() + ".apps", std::ios::binary };
                    apps << listing;
                    apps.close();
                    answer = "status=ok\ndetail=2 applications; output=/private/var/revenant/install/requests/" +
                        entry.path().stem().string() + ".apps\n";
                } else if (body.find("kind=state") != std::string::npos && older_guest) {
                    answer = "status=failed\nerror=unknown request kind 'state'\n";
                } else if (body.find("kind=state") != std::string::npos) {
                    std::ofstream state { base.string() + ".state", std::ios::binary };
                    state << "front=com.apple.mobilesafari\nlocked=yes\npasscode=no\n";
                    state.close();
                    answer = "status=ok\ndetail=state output=" + base.string() + ".state\n";
                }
                const auto temporary = base.string() + ".result.tmp";
                std::ofstream output { temporary, std::ios::binary };
                output << answer;
                output.close();
                std::filesystem::rename(temporary, base.string() + ".result");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
        }
    } };

    const auto quit = emulator::client::quit_application(session, "org.example.demo", std::chrono::seconds { 10 });
    CHECK(quit.ok);
    CHECK(without_deadline(read_text(root / "seen-0.txt")) == "kind=state\n");
    CHECK(without_deadline(read_text(root / "seen-1.txt")) == "kind=quit\nidentifier=org.example.demo\n");

    const auto deleted = emulator::client::delete_application(session, "org.example.demo", std::chrono::seconds { 10 });
    CHECK(!deleted.ok);
    CHECK(deleted.error == "SpringBoard refused the deletion");
    CHECK(without_deadline(read_text(root / "seen-3.txt")) == "kind=delete\nidentifier=org.example.demo\n");

    bool refused = false;
    try {
        static_cast<void>(emulator::client::quit_application(session, "org.example\nkind=apps", std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError&) {
        refused = true;
    }
    CHECK(refused);

    const auto state = emulator::client::device_state(session, std::chrono::seconds { 10 });
    CHECK(state.has_value());
    CHECK(state && state->front == "com.apple.mobilesafari");
    CHECK(state && state->locked);
    CHECK(state && !state->passcode);
    CHECK(without_deadline(read_text(root / "seen-4.txt")) == "kind=state\n");
    CHECK(std::distance(std::filesystem::directory_iterator { requests }, std::filesystem::directory_iterator { }) == 0);

    older_guest = true;
    const auto unsupported = emulator::client::device_state(session, std::chrono::seconds { 10 });
    CHECK(!unsupported.has_value());

    const auto system = emulator::client::installed_applications(session, "System", std::chrono::seconds { 10 });
    CHECK(system.size() == 3);
    CHECK(system.size() == 3 && system[0].bundle_identifier == "com.apple.mobilesafari" && !system[0].deletable);
    CHECK(system.size() == 3 && system[1].bundle_identifier == "org.example.installed" && system[1].deletable);
    CHECK(system.size() == 3 && system[2].bundle_identifier == "org.example.old" && !system[2].deletable);
    const auto user = emulator::client::installed_applications(session, "User", std::chrono::seconds { 10 });
    CHECK(user.size() == 1 && user[0].deletable);
    CHECK(std::distance(std::filesystem::directory_iterator { requests }, std::filesystem::directory_iterator { }) == 0);

    bool withdrawn = false;
    try {
        static_cast<void>(emulator::client::quit_application(session, "org.example.silent", std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError& error) {
        withdrawn = std::string { error.what() }.find("withdrawn") != std::string::npos;
    }
    CHECK(withdrawn);
    CHECK(std::distance(std::filesystem::directory_iterator { requests }, std::filesystem::directory_iterator { }) == 0);

    const auto run_deb = root / "run-deb";
    const auto rootfs_deb = run_deb / "rootfs";
    std::filesystem::create_directories(rootfs_deb / "private" / "var" / "revenant" / "install" / "requests");
    std::filesystem::create_directories(rootfs_deb / "usr" / "bin");
    std::ofstream { rootfs_deb / "usr" / "bin" / "dpkg" } << "dpkg";
    std::ofstream { root / "silent.deb" } << "!<arch>\n";
    emulator::protocol::SessionRecord deb_session;
    deb_session.id = "test-2";
    deb_session.release = "6.1.3";
    deb_session.run_folder = run_deb.string();
    bool deb_timed_out = false;
    try {
        static_cast<void>(emulator::client::install_package(deb_session, root / "silent.deb", std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError&) {
        deb_timed_out = true;
    }
    CHECK(deb_timed_out);
    CHECK(std::distance(std::filesystem::directory_iterator { rootfs_deb / "private" / "var" / "revenant" / "install" / "staging" },
        std::filesystem::directory_iterator { }) == 0);

    const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    { std::ofstream { requests / "deadf00d.result" } << "status=ok\n"; }
    { std::ofstream { requests / "deadf00d.apps" } << "x\n"; }
    { std::ofstream { requests / "deadbee1.request" } << "kind=quit\nidentifier=org.example.silent\ndeadline=1\n"; }
    { std::ofstream { requests / "feedface.request" } << "kind=quit\nidentifier=org.example.silent\ndeadline=" + std::to_string(now + 3600) + "\n"; }
    { std::ofstream { requests / "cafe0001.request.tmp" } << "kind=quit\n"; }
    const auto swept = emulator::client::installed_applications(session, "System", std::chrono::seconds { 10 });
    CHECK(swept.size() == 3);
    CHECK(!std::filesystem::exists(requests / "deadf00d.result"));
    CHECK(!std::filesystem::exists(requests / "deadf00d.apps"));
    CHECK(!std::filesystem::exists(requests / "deadbee1.request"));
    CHECK(std::filesystem::exists(requests / "feedface.request"));
    CHECK(std::filesystem::exists(requests / "cafe0001.request.tmp"));
    std::filesystem::remove(requests / "feedface.request");
    std::filesystem::remove(requests / "cafe0001.request.tmp");

    running = false;
    guest.join();
    if (failures == 0)
        std::printf("GUEST_REQUEST_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
