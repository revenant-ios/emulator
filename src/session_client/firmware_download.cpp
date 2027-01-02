// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/firmware_download.hpp"

#include <CommonCrypto/CommonDigest.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <chrono>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>

extern char** environ;

namespace emulator::client {

namespace {

constexpr std::uintmax_t reserved_bytes = 1024ULL * 1024ULL * 1024ULL;
constexpr std::size_t hash_chunk_bytes = 1024U * 1024U;
constexpr const char* archive_name = "download.ipsw";
constexpr const char* lock_name = "lock";
constexpr const char* release_name = "release";

std::string errno_text()
{
    return std::strerror(errno);
}

std::string lowercase(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return text;
}

std::string trimmed(std::string text)
{
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.pop_back();
    std::size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start])))
        ++start;
    return text.substr(start);
}

std::string gibibytes(std::uintmax_t bytes)
{
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%.1f GiB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    return buffer;
}

std::uintmax_t file_bytes(const std::filesystem::path& file)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    return error ? 0 : size;
}

std::filesystem::path staging_folder(const std::filesystem::path& device_folder, const std::string& release)
{
    return device_folder / (".downloading-" + release);
}

class FileLock {
public:
    explicit FileLock(int descriptor)
        : descriptor_ { descriptor }
    {
    }
    ~FileLock()
    {
        if (descriptor_ >= 0)
            ::close(descriptor_);
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    FileLock(FileLock&& other) noexcept
        : descriptor_ { std::exchange(other.descriptor_, -1) }
    {
    }
    FileLock& operator=(FileLock&& other) noexcept
    {
        if (this != &other) {
            if (descriptor_ >= 0)
                ::close(descriptor_);
            descriptor_ = std::exchange(other.descriptor_, -1);
        }
        return *this;
    }

private:
    int descriptor_;
};

std::optional<FileLock> acquire_lock(const std::filesystem::path& staging)
{
    const auto file = (staging / lock_name).string();
    const int descriptor = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (descriptor < 0)
        throw ClientError { "cannot open " + file + ": " + errno_text() };
    if (::flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
        const bool busy = errno == EWOULDBLOCK;
        const auto reason = errno_text();
        ::close(descriptor);
        if (busy)
            return std::nullopt;
        throw ClientError { "cannot lock " + file + ": " + reason };
    }
    return FileLock { descriptor };
}

bool download_is_live(const std::filesystem::path& staging)
{
    const auto file = (staging / lock_name).string();
    const int descriptor = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor < 0)
        return false;
    const bool busy = ::flock(descriptor, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(descriptor);
    return busy;
}

struct ToolOutput {
    int status { -1 };
    std::string text;
};

ToolOutput run_tool(const std::filesystem::path& program, const std::vector<std::string>& arguments)
{
    int pipes[2];
    if (::pipe(pipes) != 0)
        throw ClientError { "cannot create a pipe: " + errno_text() };
    for (const auto descriptor : pipes)
        ::fcntl(descriptor, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipes[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, pipes[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, pipes[0]);
    posix_spawn_file_actions_addclose(&actions, pipes[1]);
    std::vector<std::string> owned { program.string() };
    owned.insert(owned.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& item : owned)
        argv.push_back(item.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
    const int spawned = ::posix_spawn(&pid, owned.front().c_str(), &actions, &attributes, argv.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    ::close(pipes[1]);
    if (spawned != 0) {
        ::close(pipes[0]);
        throw ClientError { "cannot start " + owned.front() + ": " + std::strerror(spawned) };
    }
    ToolOutput output;
    char buffer[4096];
    for (;;) {
        const auto count = ::read(pipes[0], buffer, sizeof buffer);
        if (count > 0) {
            output.text.append(buffer, static_cast<std::size_t>(count));
        } else if (count < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    ::close(pipes[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    output.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return output;
}

std::string run_checked(const std::filesystem::path& program, const std::vector<std::string>& arguments,
    const std::string& what)
{
    const auto output = run_tool(program, arguments);
    if (output.status != 0)
        throw ClientError { what + " failed with status " + std::to_string(output.status) + ": " + trimmed(output.text) };
    return output.text;
}

std::string plist_value(const std::filesystem::path& plist, const std::string& key)
{
    return trimmed(run_checked("/usr/bin/plutil", { "-extract", key, "raw", "-o", "-", plist.string() },
        "reading " + key + " of " + plist.string()));
}

std::string prepare_release(const FirmwareRecipe& recipe, const std::filesystem::path& archive,
    const std::filesystem::path& release, const std::filesystem::path& tool)
{
    std::filesystem::create_directories(release);
    run_checked("/usr/bin/unzip", { "-o", "-q", archive.string(), "BuildManifest.plist", recipe.rootfs,
        recipe.kernelcache, "-d", release.string() }, "extracting " + archive.string());
    const auto manifest = release / "BuildManifest.plist";
    const auto rootfs_name = plist_value(manifest, "BuildIdentities.0.Manifest.OS.Info.Path");
    if (rootfs_name != recipe.rootfs)
        throw ClientError { recipe.url + " names " + rootfs_name + " as its root filesystem, and the recipe holds the key of " + recipe.rootfs };
    const auto kernelcache_name = plist_value(manifest, "BuildIdentities.0.Manifest.KernelCache.Info.Path");
    if (kernelcache_name != recipe.kernelcache)
        throw ClientError { recipe.url + " names " + kernelcache_name + " as its kernelcache, and the recipe holds the key of " + recipe.kernelcache };
    const auto build = plist_value(manifest, "ProductBuildVersion");
    if (build.empty() || build.find_first_of("/_") != std::string::npos)
        throw ClientError { recipe.url + " names no usable build" };

    run_checked(tool, { "kernelcache", (release / recipe.kernelcache).string(), recipe.kernelcache_key,
        recipe.kernelcache_iv, (release / "kernelcache").string() }, "decrypting the kernelcache");
    const auto image = release / "rootfs.dmg";
    run_checked(tool, { "filevault", (release / recipe.rootfs).string(), recipe.rootfs_key, image.string() },
        "decrypting the root filesystem");
    std::filesystem::remove(release / recipe.rootfs);

    const auto mount = release / "rootfs.mount";
    const auto shadow = image.string() + ".shadow";
    std::filesystem::create_directories(mount);
    run_checked("/usr/bin/hdiutil", { "attach", "-nobrowse", "-noverify", "-noautoopen", "-owners", "off",
        "-shadow", shadow, "-mountpoint", mount.string(), image.string() }, "attaching the root filesystem");
    std::exception_ptr failure;
    try {
        run_checked("/bin/chmod", { "-R", "u+rwX", mount.string() }, "making the root filesystem writable");
        run_checked("/usr/bin/ditto", { mount.string(), (release / "rootfs").string() }, "copying the root filesystem");
    } catch (...) {
        failure = std::current_exception();
    }
    const auto detached = run_tool("/usr/bin/hdiutil", { "detach", mount.string() });
    if (failure)
        std::rethrow_exception(failure);
    if (detached.status != 0)
        throw ClientError { "detaching the root filesystem failed: " + trimmed(detached.text) };

    std::error_code ignored;
    std::filesystem::remove_all(mount, ignored);
    std::filesystem::remove(image, ignored);
    std::filesystem::remove(shadow, ignored);
    std::filesystem::remove(manifest, ignored);
    std::filesystem::remove(release / recipe.kernelcache, ignored);
    return build;
}

std::string sha256_of(const std::filesystem::path& file)
{
    std::FILE* handle = std::fopen(file.c_str(), "rb");
    if (!handle)
        throw ClientError { "cannot read " + file.string() + ": " + errno_text() };
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
    std::vector<unsigned char> buffer(hash_chunk_bytes);
    std::size_t count = 0;
    while ((count = std::fread(buffer.data(), 1, buffer.size(), handle)) > 0)
        CC_SHA256_Update(&context, buffer.data(), static_cast<CC_LONG>(count));
    const bool failed = std::ferror(handle) != 0;
    std::fclose(handle);
    if (failed)
        throw ClientError { "cannot read " + file.string() + ": " + errno_text() };
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(digest, &context);
    std::string text;
    char pair[3];
    for (const auto byte : digest) {
        std::snprintf(pair, sizeof pair, "%02x", static_cast<unsigned>(byte));
        text += pair;
    }
    return text;
}

CURLcode curl_ready()
{
    static const CURLcode status = curl_global_init(CURL_GLOBAL_DEFAULT);
    return status;
}

class CurlHandle {
public:
    CurlHandle()
        : handle_ { curl_easy_init() }
    {
        if (!handle_)
            throw ClientError { "cannot start the transfer library" };
    }
    ~CurlHandle()
    {
        curl_easy_cleanup(handle_);
    }
    CurlHandle(const CurlHandle&) = delete;
    CurlHandle& operator=(const CurlHandle&) = delete;
    [[nodiscard]] CURL* get() const
    {
        return handle_;
    }

private:
    CURL* handle_;
};

void curl_common(CURL* handle, const std::string& url)
{
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, 120L);
}

std::uintmax_t remote_size(const std::string& url)
{
    if (curl_ready() != CURLE_OK)
        throw ClientError { "cannot start the transfer library" };
    CurlHandle curl;
    curl_common(curl.get(), url);
    curl_easy_setopt(curl.get(), CURLOPT_NOBODY, 1L);
    const auto code = curl_easy_perform(curl.get());
    if (code != CURLE_OK)
        throw ClientError { "cannot reach the server: " + std::string { curl_easy_strerror(code) } };
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status != 200)
        throw ClientError { "the server answered " + std::to_string(status) + " to a request for the size" };
    curl_off_t length = -1;
    curl_easy_getinfo(curl.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
    if (length <= 0)
        throw ClientError { "the server named no size for the file" };
    return static_cast<std::uintmax_t>(length);
}

struct Fetch {
    CURL* handle { nullptr };
    std::FILE* file { nullptr };
    std::uintmax_t base { 0 };
    std::uintmax_t reported { 0 };
    std::uintmax_t total { 0 };
    const FirmwareProgress* progress { nullptr };
    bool checked { false };
    bool restart { false };
    bool cancelled { false };
    bool write_failed { false };
    long refused_status { 0 };
};

std::size_t receive(char* data, std::size_t size, std::size_t count, void* context)
{
    auto& fetch = *static_cast<Fetch*>(context);
    const auto bytes = size * count;
    if (!fetch.checked) {
        fetch.checked = true;
        long status = 0;
        curl_easy_getinfo(fetch.handle, CURLINFO_RESPONSE_CODE, &status);
        if (fetch.base > 0 && status != 206) {
            fetch.restart = true;
            return 0;
        }
        if (status != 200 && status != 206) {
            fetch.refused_status = status;
            return 0;
        }
    }
    if (std::fwrite(data, 1, bytes, fetch.file) != bytes) {
        fetch.write_failed = true;
        return 0;
    }
    return bytes;
}

int advance(void* context, curl_off_t, curl_off_t received, curl_off_t, curl_off_t)
{
    auto& fetch = *static_cast<Fetch*>(context);
    if (received < 0)
        return 0;
    const auto done = fetch.base + static_cast<std::uintmax_t>(received);
    if (done == fetch.reported || !fetch.progress || !*fetch.progress)
        return 0;
    fetch.reported = done;
    std::fflush(fetch.file);
    if ((*fetch.progress)(FirmwareDownloadProgress { done, fetch.total })) {
        fetch.cancelled = true;
        return 1;
    }
    return 0;
}

bool fetch_archive(const std::string& url, const std::filesystem::path& archive, std::uintmax_t total,
    const FirmwareProgress& progress)
{
    if (curl_ready() != CURLE_OK)
        throw ClientError { "cannot start the transfer library" };
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto base = file_bytes(archive);
        if (base > total) {
            std::filesystem::remove(archive);
            base = 0;
        }
        if (base == total && base > 0)
            return true;
        CurlHandle curl;
        std::FILE* file = std::fopen(archive.c_str(), base > 0 ? "ab" : "wb");
        if (!file)
            throw ClientError { "cannot write " + archive.string() + ": " + errno_text() };
        Fetch fetch;
        fetch.file = file;
        fetch.base = base;
        fetch.reported = base;
        fetch.total = total;
        fetch.progress = progress ? &progress : nullptr;
        fetch.handle = curl.get();
        curl_common(curl.get(), url);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, receive);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &fetch);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, advance);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &fetch);
        const auto range = std::to_string(base) + "-";
        if (base > 0)
            curl_easy_setopt(curl.get(), CURLOPT_RANGE, range.c_str());
        const auto code = curl_easy_perform(curl.get());
        const bool closed = std::fclose(file) == 0;
        if (fetch.cancelled)
            return false;
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        if (base > 0 && (fetch.restart || status == 200 || status == 416)) {
            std::filesystem::remove(archive);
            continue;
        }
        if (fetch.refused_status != 0 || (status != 0 && status != 200 && status != 206))
            throw ClientError { "the server answered " + std::to_string(status) };
        if (fetch.write_failed || !closed)
            throw ClientError { "cannot write " + archive.string() + ": " + errno_text() };
        if (code != CURLE_OK)
            throw ClientError { "the transfer stopped (" + std::string { curl_easy_strerror(code) } + ") at " +
                std::to_string(file_bytes(archive)) + " of " + std::to_string(total) + " bytes" };
        if (file_bytes(archive) != total)
            throw ClientError { "the transfer ended at " + std::to_string(file_bytes(archive)) + " of " +
                std::to_string(total) + " bytes" };
        return true;
    }
    throw ClientError { "the server does not honour the request to resume the download" };
}

std::filesystem::path existing_ancestor(std::filesystem::path folder)
{
    while (!folder.empty() && !std::filesystem::exists(folder))
        folder = folder.parent_path();
    return folder.empty() ? std::filesystem::path { "/" } : folder;
}

FirmwareDownloadResult outcome(FirmwareDownloadStatus status, std::string message, std::filesystem::path rootfs = { })
{
    FirmwareDownloadResult result;
    result.status = status;
    result.message = std::move(message);
    result.rootfs = std::move(rootfs);
    return result;
}

}

std::string_view firmware_state_name(FirmwareState state)
{
    switch (state) {
    case FirmwareState::Installed:
        return "downloaded";
    case FirmwareState::Downloading:
        return "downloading";
    case FirmwareState::NotDownloaded:
        return "not_downloaded";
    }
    return "not_downloaded";
}

std::string_view download_status_name(FirmwareDownloadStatus status)
{
    switch (status) {
    case FirmwareDownloadStatus::Installed:
        return "installed";
    case FirmwareDownloadStatus::Cancelled:
        return "cancelled";
    case FirmwareDownloadStatus::Refused:
        return "refused";
    case FirmwareDownloadStatus::Failed:
        return "failed";
    }
    return "failed";
}

JsonValue firmware_json(const Firmware& firmware)
{
    auto entry = JsonValue::object();
    entry["device"] = firmware.device;
    entry["device_name"] = device_display_name(firmware.device);
    entry["release"] = firmware.release;
    entry["build"] = firmware.build;
    entry["state"] = std::string { firmware_state_name(firmware.state) };
    entry["rootfs"] = firmware.rootfs.string();
    entry["owned_by_application"] = firmware.owned_by_application;
    entry["startable"] = firmware.startable;
    if (firmware.state == FirmwareState::NotDownloaded)
        entry["bytes"] = nullptr;
    else
        entry["bytes"] = static_cast<std::int64_t>(firmware.bytes);
    if (firmware.download_bytes > 0)
        entry["download_bytes"] = static_cast<std::int64_t>(firmware.download_bytes);
    else
        entry["download_bytes"] = nullptr;
    return entry;
}

std::uintmax_t available_bytes(const std::filesystem::path& folder)
{
    struct statvfs status { };
    if (::statvfs(folder.c_str(), &status) != 0)
        throw ClientError { "cannot read the free space of " + folder.string() + ": " + errno_text() };
    return static_cast<std::uintmax_t>(status.f_bavail) * static_cast<std::uintmax_t>(status.f_frsize);
}

std::filesystem::path bundled_firmware_tool()
{
    return bundled_helper_folder() / "revenant-firmware";
}

std::vector<Firmware> firmware_catalog(const std::vector<FirmwareRecipe>& recipes,
    const std::optional<std::filesystem::path>& application_folder)
{
    auto installed = installed_firmware(application_folder);
    std::stable_partition(installed.begin(), installed.end(), [](const Firmware& item) {
        return item.owned_by_application;
    });
    const auto folder = application_firmware_folder(application_folder);
    const auto same_release = [](const Firmware& a, const Firmware& b) {
        return a.device == b.device && a.release == b.release;
    };
    std::vector<Firmware> result;
    for (const auto& recipe : recipes) {
        Firmware item;
        item.device = recipe.device;
        item.release = recipe.release;
        item.state = FirmwareState::NotDownloaded;
        item.owned_by_application = true;
        const auto match = std::find_if(installed.begin(), installed.end(), [&](const Firmware& firmware) {
            return firmware.device == recipe.device && firmware.release == recipe.release;
        });
        if (match != installed.end()) {
            item = *match;
            installed.erase(std::remove_if(installed.begin(), installed.end(), [&](const Firmware& firmware) {
                return same_release(firmware, *match);
            }), installed.end());
        } else {
            const auto staging = staging_folder(folder / recipe.device, recipe.release);
            if (download_is_live(staging)) {
                item.state = FirmwareState::Downloading;
                item.bytes = file_bytes(staging / archive_name);
            }
        }
        result.push_back(item);
    }
    for (const auto& item : installed) {
        const auto listed = std::find_if(result.begin(), result.end(), [&](const Firmware& other) {
            return same_release(other, item);
        });
        if (listed == result.end())
            result.push_back(item);
    }
    std::sort(result.begin(), result.end(), [](const Firmware& a, const Firmware& b) {
        return std::tie(a.device, a.release, a.build) < std::tie(b.device, b.release, b.build);
    });
    return result;
}

void learn_download_sizes(std::vector<Firmware>& firmware, const std::vector<FirmwareRecipe>& recipes)
{
    constexpr auto failure_retry = std::chrono::seconds { 60 };
    struct Known {
        std::uintmax_t bytes { 0 };
        bool found { false };
        std::chrono::steady_clock::time_point retry_at { };
    };
    static std::mutex guard;
    static std::map<std::string, Known> known;
    for (auto& item : firmware) {
        const auto recipe = std::find_if(recipes.begin(), recipes.end(), [&](const FirmwareRecipe& candidate) {
            return candidate.device == item.device && candidate.release == item.release;
        });
        if (recipe == recipes.end())
            continue;
        {
            std::lock_guard<std::mutex> lock { guard };
            const auto cached = known.find(recipe->url);
            if (cached != known.end()) {
                if (cached->second.found) {
                    item.download_bytes = cached->second.bytes;
                    continue;
                }
                if (std::chrono::steady_clock::now() < cached->second.retry_at)
                    continue;
            }
        }
        Known learned;
        try {
            learned.bytes = remote_size(recipe->url);
            learned.found = true;
        } catch (const std::exception&) {
            learned.retry_at = std::chrono::steady_clock::now() + failure_retry;
        }
        {
            std::lock_guard<std::mutex> lock { guard };
            known[recipe->url] = learned;
        }
        if (learned.found)
            item.download_bytes = learned.bytes;
    }
}

FirmwareDownloadResult download_firmware(const std::string& device, const std::string& release,
    const FirmwareDownloadOptions& options)
{
    const auto recipe = std::find_if(options.recipes.begin(), options.recipes.end(), [&](const FirmwareRecipe& item) {
        return item.device == device && item.release == release;
    });
    if (recipe == options.recipes.end())
        return outcome(FirmwareDownloadStatus::Refused, "no firmware is listed for " + device + " release " + release);

    for (const auto& item : installed_firmware(options.application_folder)) {
        if (item.owned_by_application && item.device == device && item.release == release)
            return outcome(FirmwareDownloadStatus::Refused,
                "iOS " + release + " for " + device + " is already downloaded", item.rootfs);
    }

    const auto tool = options.tool_program.empty() ? bundled_firmware_tool() : options.tool_program;
    if (!options.prepare && !std::filesystem::is_regular_file(tool))
        return outcome(FirmwareDownloadStatus::Failed, "the firmware tool " + tool.string() + " is missing");

    std::uintmax_t total = 0;
    try {
        total = remote_size(recipe->url);
    } catch (const std::exception& error) {
        return outcome(FirmwareDownloadStatus::Failed, std::string { "cannot download iOS " } + release + " for " +
            device + ": " + error.what());
    }

    const auto application = application_firmware_folder(options.application_folder);
    const auto device_folder = application / device;
    const auto staging = staging_folder(device_folder, release);
    const auto archive = staging / archive_name;
    std::optional<FileLock> lock;
    try {
        const auto probe = existing_ancestor(application);
        const auto available = options.free_bytes ? options.free_bytes(probe) : available_bytes(probe);
        if (available < total + reserved_bytes)
            return outcome(FirmwareDownloadStatus::Refused, "There is not enough free space for iOS " + release + " of " +
                device + ": the download needs " + gibibytes(total) + " and 1.0 GiB stays free, but only " +
                gibibytes(available) + " is free.");
        std::filesystem::create_directories(staging);
        lock = acquire_lock(staging);
    } catch (const std::exception& error) {
        return outcome(FirmwareDownloadStatus::Failed, std::string { "cannot prepare " } + staging.string() + ": " + error.what());
    }
    if (!lock)
        return outcome(FirmwareDownloadStatus::Refused, "iOS " + release + " for " + device + " is already downloading");

    try {
        if (!fetch_archive(recipe->url, archive, total, options.progress))
            return outcome(FirmwareDownloadStatus::Cancelled,
                "The download was cancelled. The partial file is kept, and the next download resumes it.");
    } catch (const std::exception& error) {
        return outcome(FirmwareDownloadStatus::Failed, std::string { "The download stopped: " } + error.what() +
            ". The partial file is kept, and the next download resumes it.");
    }

    try {
        if (lowercase(sha256_of(archive)) != lowercase(recipe->sha256)) {
            std::filesystem::remove_all(staging);
            return outcome(FirmwareDownloadStatus::Refused, "The checksum did not match the recipe for iOS " + release +
                " of " + device + ", so the downloaded file was deleted and nothing was installed.");
        }
    } catch (const std::exception& error) {
        std::filesystem::remove_all(staging);
        return outcome(FirmwareDownloadStatus::Failed, std::string { "cannot verify the download: " } + error.what());
    }

    const auto release_folder = staging / release_name;
    std::string build;
    try {
        build = options.prepare ? options.prepare(*recipe, archive, release_folder)
                                : prepare_release(*recipe, archive, release_folder, tool);
    } catch (const std::exception& error) {
        std::filesystem::remove_all(staging);
        return outcome(FirmwareDownloadStatus::Failed, std::string { "The release could not be prepared: " } +
            error.what() + ". The staging folder was removed.");
    }

    const auto destination = device_folder / (release + "_" + build);
    try {
        if (std::filesystem::exists(destination)) {
            std::filesystem::remove_all(staging);
            return outcome(FirmwareDownloadStatus::Failed, destination.string() + " already exists");
        }
        std::filesystem::rename(release_folder, destination);
    } catch (const std::exception& error) {
        std::filesystem::remove_all(staging);
        return outcome(FirmwareDownloadStatus::Failed, std::string { "cannot place the release: " } + error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(staging, ignored);
    return outcome(FirmwareDownloadStatus::Installed, "iOS " + release + " (" + build + ") for " + device +
        " is downloaded and prepared", destination / "rootfs");
}

}
