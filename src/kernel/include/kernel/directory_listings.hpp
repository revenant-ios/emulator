// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Keep the directory listings a guest process reads in parts, until
// the directory changes.

#pragma once

#include "foundation/file_page_cache.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace emulator {

struct DirectoryEntry {
    std::string name;
    std::uint8_t type { };
    std::uint32_t catalog_id { };
};

class DirectoryListings {
public:
    // A read that starts over takes only a listing of the directory as it is
    // now; one that goes on keeps the listing its position counts in.
    [[nodiscard]] const std::vector<DirectoryEntry>* find(
        const std::filesystem::path& directory,
        const std::optional<GuestFileGeneration>& generation,
        bool continued) const;
    const std::vector<DirectoryEntry>& store(
        const std::filesystem::path& directory,
        const std::optional<GuestFileGeneration>& generation,
        std::vector<DirectoryEntry> entries);
    void clear();
    [[nodiscard]] std::size_t size() const { return listings_.size(); }
    [[nodiscard]] bool empty() const { return listings_.empty(); }

private:
    struct Listing {
        std::optional<GuestFileGeneration> generation;
        std::vector<DirectoryEntry> entries;
    };
    std::map<std::filesystem::path, Listing> listings_;
};

}
