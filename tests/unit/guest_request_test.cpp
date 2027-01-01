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
    std::thread guest { [&] {
        int served = 0;
        std::set<std::string> answered;
        while (running) {
            for (const auto& entry : std::filesystem::directory_iterator { requests }) {
                if (entry.path().extension() != ".request" || answered.contains(entry.path().string()))
                    continue;
                answered.insert(entry.path().string());
                const auto body = read_text(entry.path());
                const auto result = entry.path().parent_path() / (entry.path().stem().string() + ".result");
                std::ofstream seen { root / ("seen-" + std::to_string(served++) + ".txt"), std::ios::binary };
                seen << body;
                seen.close();
                std::ofstream output { result, std::ios::binary };
                if (body.find("kind=delete") != std::string::npos)
                    output << "status=error\nerror=SpringBoard refused the deletion\n";
                else
                    output << "status=ok\n";
            }
            std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
        }
    } };

    const auto quit = emulator::client::quit_application(session, "org.example.demo", std::chrono::seconds { 10 });
    CHECK(quit.ok);
    CHECK(read_text(root / "seen-0.txt") == "kind=quit\nidentifier=org.example.demo\n");

    const auto deleted = emulator::client::delete_application(session, "org.example.demo", std::chrono::seconds { 10 });
    CHECK(!deleted.ok);
    CHECK(deleted.error == "SpringBoard refused the deletion");
    CHECK(read_text(root / "seen-1.txt") == "kind=delete\nidentifier=org.example.demo\n");

    bool refused = false;
    try {
        static_cast<void>(emulator::client::quit_application(session, "org.example\nkind=apps", std::chrono::seconds { 1 }));
    } catch (const emulator::client::ClientError&) {
        refused = true;
    }
    CHECK(refused);

    running = false;
    guest.join();
    if (failures == 0)
        std::printf("GUEST_REQUEST_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
