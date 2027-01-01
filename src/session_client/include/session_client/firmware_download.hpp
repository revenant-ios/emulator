// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "session_client/client.hpp"
#include "session_client/firmware_recipe.hpp"

namespace emulator::client {

struct FirmwareDownloadProgress {
    std::uintmax_t bytes_done { 0 };
    std::uintmax_t bytes_total { 0 };
};

using FirmwareProgress = std::function<bool(const FirmwareDownloadProgress&)>;
using FirmwarePrepare = std::function<std::string(const FirmwareRecipe& recipe,
    const std::filesystem::path& archive, const std::filesystem::path& release_folder)>;
using FreeSpaceProbe = std::function<std::uintmax_t(const std::filesystem::path& folder)>;

enum class FirmwareDownloadStatus { Installed, Cancelled, Refused, Failed };

struct FirmwareDownloadResult {
    FirmwareDownloadStatus status { FirmwareDownloadStatus::Failed };
    std::string message;
    std::filesystem::path rootfs;
};

struct FirmwareDownloadOptions {
    std::vector<FirmwareRecipe> recipes { firmware_recipes() };
    std::optional<std::filesystem::path> application_folder;
    std::filesystem::path tool_program;
    FreeSpaceProbe free_bytes;
    FirmwareProgress progress;
    FirmwarePrepare prepare;
};

[[nodiscard]] std::uintmax_t available_bytes(const std::filesystem::path& folder);
[[nodiscard]] std::filesystem::path bundled_firmware_tool();
[[nodiscard]] std::vector<Firmware> firmware_catalog(const std::vector<FirmwareRecipe>& recipes,
    const std::optional<std::filesystem::path>& application_folder = std::nullopt);
void learn_download_sizes(std::vector<Firmware>& firmware, const std::vector<FirmwareRecipe>& recipes);
[[nodiscard]] std::string_view firmware_state_name(FirmwareState state);
[[nodiscard]] std::string_view download_status_name(FirmwareDownloadStatus status);
[[nodiscard]] JsonValue firmware_json(const Firmware& firmware);
[[nodiscard]] FirmwareDownloadResult download_firmware(const std::string& device, const std::string& release,
    const FirmwareDownloadOptions& options = {});

}
