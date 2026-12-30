// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Keep the directory listings a guest process reads in parts, until
// the directory changes.

#include "kernel/directory_listings.hpp"

#include <utility>

namespace emulator {

const std::vector<DirectoryEntry>* DirectoryListings::find(
    const std::filesystem::path& directory,
    const std::optional<GuestFileGeneration>& generation, bool continued) const
{
    const auto found = listings_.find(directory);
    if (found == listings_.end())
        return nullptr;
    if (!continued && found->second.generation != generation)
        return nullptr;
    return &found->second.entries;
}

const std::vector<DirectoryEntry>& DirectoryListings::store(
    const std::filesystem::path& directory,
    const std::optional<GuestFileGeneration>& generation,
    std::vector<DirectoryEntry> entries)
{
    auto& listing = listings_[directory];
    listing = Listing { generation, std::move(entries) };
    return listing.entries;
}

void DirectoryListings::clear()
{
    listings_.clear();
}

}
