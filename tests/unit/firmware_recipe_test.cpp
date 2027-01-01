// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/firmware_recipe.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "firmware_recipe_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

const emulator::client::FirmwareRecipe* find(const std::string& device, const std::string& release)
{
    for (const auto& recipe : emulator::client::firmware_recipes()) {
        if (recipe.device == device && recipe.release == release)
            return &recipe;
    }
    return nullptr;
}

std::size_t occurrences(const std::string& text, const std::string& needle)
{
    std::size_t count = 0;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size()))
        ++count;
    return count;
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: firmware_recipe_test RECIPE_XMAKE_LUA\n");
        return 2;
    }
    const std::string recipe_text = [&] {
        std::ifstream input { argv[1], std::ios::binary };
        return std::string { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    }();

    const auto& recipes = emulator::client::firmware_recipes();
    CHECK(recipes.size() == 4);
    CHECK(occurrences(recipe_text, "sha256 = \"") == recipes.size());
    for (const auto& recipe : recipes) {
        CHECK(recipe_text.find(recipe.sha256) != std::string::npos);
        CHECK(recipe_text.find(recipe.url) != std::string::npos);
        CHECK(recipe.device.find(',') != std::string::npos);
        CHECK(recipe.release.find('+') == std::string::npos);
        CHECK(!recipe.kernelcache_iv.empty());
    }

    const auto* iphone = find("iPhone4,1", "6.1.3");
    CHECK(iphone != nullptr);
    if (iphone) {
        CHECK(iphone->sha256 == "601d51123257da0e678816e95d50a21f74b53864d2ed6d310b765eb3e8aa56d2");
        CHECK(iphone->rootfs == "048-2613-005.dmg");
        CHECK(iphone->url.find("iPhone4,1_6.1.3_10B329_Restore.ipsw") != std::string::npos);
    }
    const auto* ipod = find("iPod4,1", "6.0");
    CHECK(ipod != nullptr);
    if (ipod)
        CHECK(ipod->sha256 == "e7d79e03bcc8dd2d9c8836d555ff7ecb7739392ea754e138d572d94fb751ced6");

    if (failures == 0)
        std::printf("firmware_recipe: %zu entries, checksums match the recipe\n", recipes.size());
    return failures == 0 ? 0 : 1;
}
