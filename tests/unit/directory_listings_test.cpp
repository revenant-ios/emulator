// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
#include "kernel/directory_listings.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <unistd.h>

int main()
{
    namespace fs = std::filesystem;
    std::string pattern { (fs::current_path() / "directory-listings.XXXXXX").string() };
    if (!mkdtemp(pattern.data()))
        return 1;
    const fs::path directory { pattern };
    emulator::GuestFileGenerationRegistry files;
    emulator::DirectoryListings listings;
    int failures = 0;
    const auto expect = [&failures](bool holds, const char* what) {
        if (holds)
            return;
        std::fprintf(stderr, "%s\n", what);
        ++failures;
    };
    const auto now = [&] { return files.observe(directory).generation; };

    expect(!listings.find(directory, now(), false), "an unread directory has no listing");
    listings.store(directory, now(), { { "one", 4, 1 } });
    expect(listings.find(directory, now(), false), "an unchanged directory keeps its listing");
    fs::create_directory(directory / "two");
    expect(!listings.find(directory, now(), false), "a changed directory is listed again");
    const auto* continued = listings.find(directory, now(), true);
    expect(continued && continued->size() == 1U && continued->front().name == "one",
        "a read that goes on keeps the listing it began with");
    listings.store(directory, now(), { { "one", 4, 1 }, { "two", 4, 2 } });
    const auto* renewed = listings.find(directory, now(), false);
    expect(renewed && renewed->size() == 2U, "the new listing replaces the old one");
    listings.clear();
    expect(!listings.find(directory, now(), true), "a cleared listing is gone");
    fs::remove_all(directory);
    return failures == 0 ? 0 : 1;
}
