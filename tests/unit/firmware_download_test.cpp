// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/firmware_download.hpp"

#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern char** environ;

namespace {

namespace fs = std::filesystem;
using emulator::client::FirmwareDownloadStatus;
using emulator::client::FirmwareRecipe;

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "firmware_download_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

constexpr std::size_t archive_size = 384U * 1024U;
const std::string device = "Test1,1";
const std::string release = "6.1.3";
const std::string build = "TEST1";

std::vector<unsigned char> make_archive()
{
    std::vector<unsigned char> data(archive_size);
    std::uint32_t state = 12345;
    for (auto& byte : data) {
        state = state * 1664525U + 1013904223U;
        byte = static_cast<unsigned char>(state >> 24);
    }
    return data;
}

std::string sha256_hex(const std::vector<unsigned char>& data)
{
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.data(), static_cast<CC_LONG>(data.size()), digest);
    std::string text;
    char pair[3];
    for (const auto byte : digest) {
        std::snprintf(pair, sizeof pair, "%02x", static_cast<unsigned>(byte));
        text += pair;
    }
    return text;
}

std::string read_text(const fs::path& file)
{
    std::ifstream input { file, std::ios::binary };
    return { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
}

std::uintmax_t size_of(const fs::path& file)
{
    std::error_code error;
    const auto size = fs::file_size(file, error);
    return error ? 0 : size;
}

std::size_t requests(const fs::path& log, const std::string& method)
{
    std::istringstream lines { read_text(log) };
    std::size_t count = 0;
    std::string line;
    while (std::getline(lines, line)) {
        if (line.starts_with(method + " "))
            ++count;
    }
    return count;
}

std::size_t release_folders(const fs::path& device_folder)
{
    std::size_t count = 0;
    std::error_code error;
    if (!fs::is_directory(device_folder, error))
        return 0;
    for (const auto& item : fs::directory_iterator { device_folder, error }) {
        if (item.path().filename().string().starts_with(release + "_"))
            ++count;
    }
    return count;
}

fs::path staging_of(const fs::path& application)
{
    return application / device / (".downloading-" + release);
}

class Server {
public:
    Server(const fs::path& script, const fs::path& served, const fs::path& log, const std::vector<std::string>& options)
        : port_file_ { log.string() + ".port" }
    {
        fs::remove(port_file_);
        std::vector<std::string> arguments { "python3", "-I", script.string(), "--root", served.string(),
            "--port-file", port_file_.string(), "--log", log.string() };
        arguments.insert(arguments.end(), options.begin(), options.end());
        std::vector<char*> argv;
        for (auto& item : arguments)
            argv.push_back(item.data());
        argv.push_back(nullptr);
        const auto errors = (log.string() + ".err");
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, errors.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&actions, STDERR_FILENO, STDOUT_FILENO);
        const int spawned = posix_spawnp(&pid_, "python3", &actions, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        if (spawned != 0)
            throw std::runtime_error { "cannot start the test server" };
        for (int attempt = 0; attempt < 400; ++attempt) {
            std::ifstream input { port_file_ };
            if (input >> port_ && port_ > 0)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds { 25 });
        }
        stop();
        throw std::runtime_error { "the test server did not report its port" };
    }
    ~Server()
    {
        stop();
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    [[nodiscard]] std::string url() const
    {
        return "http://127.0.0.1:" + std::to_string(port_) + "/fake.ipsw";
    }

    [[nodiscard]] int port() const
    {
        return port_;
    }

private:
    void stop()
    {
        if (pid_ <= 0)
            return;
        ::kill(pid_, SIGTERM);
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
        pid_ = -1;
    }

    fs::path port_file_;
    pid_t pid_ { -1 };
    int port_ { 0 };
};

emulator::client::FirmwareDownloadOptions options_for(const fs::path& application, const std::string& url,
    const std::string& sha256, int& prepared)
{
    FirmwareRecipe recipe;
    recipe.device = device;
    recipe.release = release;
    recipe.url = url;
    recipe.sha256 = sha256;
    recipe.rootfs = "rootfs.dmg";
    recipe.kernelcache = "kernelcache";
    emulator::client::FirmwareDownloadOptions options;
    options.recipes = { recipe };
    options.application_folder = application;
    options.free_bytes = [](const fs::path&) { return std::uintmax_t { 1ULL << 50 }; };
    options.prepare = [&prepared](const FirmwareRecipe&, const fs::path&, const fs::path& release_folder) {
        ++prepared;
        fs::create_directories(release_folder / "rootfs");
        return build;
    };
    return options;
}

void interrupted_then_resumed(const fs::path& script, const fs::path& served, const std::string& expected, const fs::path& base)
{
    const auto application = base / "firmware";
    const auto half = archive_size / 2;
    const auto partial = staging_of(application) / "download.ipsw";
    int prepared = 0;
    {
        Server server(script, served, base / "first.log", { "--cut-after", std::to_string(half) });
        const auto result = emulator::client::download_firmware(device, release,
            options_for(application, server.url(), expected, prepared));
        CHECK(result.status == FirmwareDownloadStatus::Failed);
        CHECK(size_of(partial) == half);
    }
    {
        Server server(script, served, base / "second.log", {});
        const auto result = emulator::client::download_firmware(device, release,
            options_for(application, server.url(), expected, prepared));
        CHECK(result.status == FirmwareDownloadStatus::Installed);
        CHECK(result.rootfs == application / device / (release + "_" + build) / "rootfs");
    }
    const auto log = read_text(base / "second.log");
    CHECK(log.find("GET /fake.ipsw range=bytes=" + std::to_string(half) + "- status=206") != std::string::npos);
    CHECK(fs::is_directory(application / device / (release + "_" + build) / "rootfs"));
    CHECK(!fs::exists(staging_of(application)));
    CHECK(prepared == 1);
}

void resume_refused_restarts(const fs::path& script, const fs::path& served, const std::string& expected, const fs::path& base)
{
    const auto application = base / "firmware";
    const auto half = archive_size / 2;
    int prepared = 0;
    {
        Server server(script, served, base / "first.log", { "--cut-after", std::to_string(half) });
        const auto result = emulator::client::download_firmware(device, release,
            options_for(application, server.url(), expected, prepared));
        CHECK(result.status == FirmwareDownloadStatus::Failed);
        CHECK(size_of(staging_of(application) / "download.ipsw") == half);
    }
    {
        Server server(script, served, base / "second.log", { "--ignore-range" });
        const auto result = emulator::client::download_firmware(device, release,
            options_for(application, server.url(), expected, prepared));
        CHECK(result.status == FirmwareDownloadStatus::Installed);
    }
    const auto log = read_text(base / "second.log");
    CHECK(log.find("range=bytes=" + std::to_string(half) + "- status=200") != std::string::npos);
    CHECK(fs::is_directory(application / device / (release + "_" + build) / "rootfs"));
    CHECK(prepared == 1);
}

void wrong_checksum(const fs::path& script, const fs::path& served, const fs::path& base)
{
    const auto application = base / "firmware";
    int prepared = 0;
    Server server(script, served, base / "log.txt", {});
    const auto result = emulator::client::download_firmware(device, release,
        options_for(application, server.url(), std::string(64, '0'), prepared));
    CHECK(result.status == FirmwareDownloadStatus::Refused);
    CHECK(result.message.find("checksum did not match") != std::string::npos);
    CHECK(!fs::exists(staging_of(application) / "download.ipsw"));
    CHECK(!fs::exists(staging_of(application)));
    CHECK(release_folders(application / device) == 0);
    CHECK(prepared == 0);
}

void failed_size_is_remembered(const fs::path& script, const fs::path& served, const fs::path& base)
{
    fs::create_directories(served);
    Server server(script, served, base / "sizes.log", {});
    FirmwareRecipe recipe;
    recipe.device = "iPhone9,9";
    recipe.release = "9.9";
    recipe.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/missing-size.ipsw";
    std::vector<emulator::client::Firmware> items(1);
    items[0].device = recipe.device;
    items[0].release = recipe.release;
    const std::vector<FirmwareRecipe> recipes { recipe };
    emulator::client::learn_download_sizes(items, recipes);
    emulator::client::learn_download_sizes(items, recipes);
    CHECK(items[0].download_bytes == 0);
    std::ifstream log { base / "sizes.log" };
    std::string line;
    int requests = 0;
    while (std::getline(log, line)) {
        if (line.find("missing-size.ipsw") != std::string::npos)
            ++requests;
    }
    CHECK(requests == 1);
}

void disk_full(const fs::path& script, const fs::path& served, const fs::path& base)
{
    const auto application = base / "firmware";
    int prepared = 0;
    Server server(script, served, base / "log.txt", {});
    auto options = options_for(application, server.url(), std::string(64, '0'), prepared);
    options.free_bytes = [](const fs::path&) { return std::uintmax_t { 1024 }; };
    const auto result = emulator::client::download_firmware(device, release, options);
    CHECK(result.status == FirmwareDownloadStatus::Refused);
    CHECK(result.message.find("not enough free space") != std::string::npos);
    CHECK(requests(base / "log.txt", "GET") == 0);
    CHECK(requests(base / "log.txt", "HEAD") == 1);
    CHECK(!fs::exists(staging_of(application) / "download.ipsw"));
    CHECK(prepared == 0);
}

void cancelled(const fs::path& script, const fs::path& served, const fs::path& base)
{
    const auto application = base / "firmware";
    int prepared = 0;
    Server server(script, served, base / "log.txt", { "--delay-ms", "20", "--chunk", "32768" });
    int calls = 0;
    auto options = options_for(application, server.url(), std::string(64, '0'), prepared);
    options.progress = [&calls](const emulator::client::FirmwareDownloadProgress&) {
        ++calls;
        return true;
    };
    const auto result = emulator::client::download_firmware(device, release, options);
    CHECK(result.status == FirmwareDownloadStatus::Cancelled);
    CHECK(calls == 1);
    CHECK(size_of(staging_of(application) / "download.ipsw") > 0);
    CHECK(release_folders(application / device) == 0);
    CHECK(prepared == 0);
}

void states(const fs::path& script, const fs::path& served, const fs::path& base)
{
    const auto application = base / "firmware";
    const std::string installed_device = "Test1,1";
    const std::string downloading_device = "Test2,1";
    const std::string absent_device = "Test3,1";
    auto recipe_for = [](const std::string& name, const std::string& url) {
        FirmwareRecipe recipe;
        recipe.device = name;
        recipe.release = release;
        recipe.url = url;
        recipe.sha256 = std::string(64, '0');
        recipe.rootfs = "rootfs.dmg";
        recipe.kernelcache = "kernelcache";
        return recipe;
    };
    fs::create_directories(application / installed_device / (release + "_10B329") / "rootfs");
    const auto staging = application / downloading_device / (".downloading-" + release);
    fs::create_directories(staging);
    std::ofstream(staging / "download.ipsw") << std::string(1000, 'x');
    const int lock = ::open((staging / "lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    CHECK(lock >= 0);
    CHECK(::flock(lock, LOCK_EX | LOCK_NB) == 0);

    Server server(script, served, base / "log.txt", {});
    const std::vector<FirmwareRecipe> recipes {
        recipe_for(installed_device, server.url()),
        recipe_for(downloading_device, server.url()),
        recipe_for(absent_device, server.url()),
    };
    auto find = [](const std::vector<emulator::client::Firmware>& catalog, const std::string& name) {
        for (const auto& item : catalog) {
            if (item.device == name)
                return item;
        }
        return emulator::client::Firmware { };
    };
    auto catalog = emulator::client::firmware_catalog(recipes, application);
    CHECK(find(catalog, installed_device).state == emulator::client::FirmwareState::Installed);
    CHECK(find(catalog, installed_device).build == "10B329");
    CHECK(find(catalog, downloading_device).state == emulator::client::FirmwareState::Downloading);
    CHECK(find(catalog, downloading_device).bytes == 1000);
    CHECK(find(catalog, absent_device).state == emulator::client::FirmwareState::NotDownloaded);

    int prepared = 0;
    emulator::client::FirmwareDownloadOptions busy;
    busy.recipes = { recipe_for(downloading_device, server.url()) };
    busy.application_folder = application;
    busy.free_bytes = [](const fs::path&) { return std::uintmax_t { 1ULL << 50 }; };
    busy.prepare = [&prepared](const FirmwareRecipe&, const fs::path&, const fs::path&) {
        ++prepared;
        return build;
    };
    const auto refused = emulator::client::download_firmware(downloading_device, release, busy);
    CHECK(refused.status == FirmwareDownloadStatus::Refused);
    CHECK(refused.message.find("already downloading") != std::string::npos);
    CHECK(prepared == 0);

    ::close(lock);
    catalog = emulator::client::firmware_catalog(recipes, application);
    CHECK(find(catalog, downloading_device).state == emulator::client::FirmwareState::NotDownloaded);

    busy.recipes = { recipe_for(installed_device, server.url()) };
    const auto already = emulator::client::download_firmware(installed_device, release, busy);
    CHECK(already.status == FirmwareDownloadStatus::Refused);
    CHECK(already.message.find("already downloaded") != std::string::npos);
    CHECK(prepared == 0);
}

}

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: firmware_download_test FOLDER SERVER_SCRIPT\n");
        return 2;
    }
    const fs::path root = argv[1];
    const fs::path script = argv[2];
    fs::remove_all(root);
    const auto served = root / "served";
    fs::create_directories(served);
    const auto archive = make_archive();
    {
        std::ofstream output { served / "fake.ipsw", std::ios::binary };
        output.write(reinterpret_cast<const char*>(archive.data()), static_cast<std::streamsize>(archive.size()));
    }
    const auto expected = sha256_hex(archive);

    const std::vector<std::pair<std::string, std::function<void(const fs::path&)>>> cases {
        { "interrupted-resumed", [&](const fs::path& base) { interrupted_then_resumed(script, served, expected, base); } },
        { "resume-refused-restarts", [&](const fs::path& base) { resume_refused_restarts(script, served, expected, base); } },
        { "wrong-checksum", [&](const fs::path& base) { wrong_checksum(script, served, base); } },
        { "disk-full", [&](const fs::path& base) { disk_full(script, served, base); } },
        { "cancelled", [&](const fs::path& base) { cancelled(script, served, base); } },
        { "states", [&](const fs::path& base) { states(script, served, base); } },
        { "failed-size-remembered", [&](const fs::path& base) { failed_size_is_remembered(script, served, base); } },
    };
    for (const auto& [name, run] : cases) {
        const auto base = root / name;
        fs::create_directories(base);
        try {
            run(base);
        } catch (const std::exception& error) {
            ++failures;
            std::fprintf(stderr, "firmware_download_test: %s: %s\n", name.c_str(), error.what());
        }
    }
    if (failures == 0)
        std::printf("firmware_download: interrupted, checksum, disk full, cancel and state checks pass\n");
    return failures == 0 ? 0 : 1;
}
