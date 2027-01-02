// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/client.hpp"
#include "session_client/screen.hpp"

#include <CoreFoundation/CoreFoundation.h>

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "session_screen_test.cpp:%d: check failed: %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

const std::string preferences = "private/var/mobile/Library/Preferences/com.apple.springboard.plist";

CFDictionaryRef load(const std::filesystem::path& file)
{
    std::ifstream input { file, std::ios::binary };
    const std::vector<std::uint8_t> bytes { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, bytes.data(), static_cast<CFIndex>(bytes.size()));
    CFPropertyListRef list = CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, nullptr, nullptr);
    CFRelease(data);
    return static_cast<CFDictionaryRef>(list);
}

long long integer(CFDictionaryRef dictionary, CFStringRef key)
{
    if (!dictionary)
        return std::numeric_limits<long long>::min();
    const auto value = static_cast<CFNumberRef>(CFDictionaryGetValue(dictionary, key));
    long long result = std::numeric_limits<long long>::min();
    if (value)
        CFNumberGetValue(value, kCFNumberLongLongType, &result);
    return result;
}

bool is_true(CFDictionaryRef dictionary, CFStringRef key)
{
    return dictionary && CFDictionaryGetValue(dictionary, key) == kCFBooleanTrue;
}

bool is_string(CFDictionaryRef dictionary, CFStringRef key, const char* expected)
{
    if (!dictionary)
        return false;
    const auto value = static_cast<CFStringRef>(CFDictionaryGetValue(dictionary, key));
    return value && CFStringCompare(value, CFStringCreateWithCString(kCFAllocatorDefault, expected, kCFStringEncodingUTF8), 0) == kCFCompareEqualTo;
}

void write_existing(const std::filesystem::path& file, CFPropertyListRef list)
{
    std::filesystem::create_directories(file.parent_path());
    CFDataRef data = CFPropertyListCreateData(kCFAllocatorDefault, list, kCFPropertyListBinaryFormat_v1_0, 0, nullptr);
    std::ofstream output { file, std::ios::binary | std::ios::trunc };
    output.write(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), CFDataGetLength(data));
    CFRelease(data);
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: session_screen_test FOLDER\n");
        return 2;
    }
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const auto fresh = root / "fresh";
    std::filesystem::create_directories(fresh);
    emulator::client::keep_screen_lit(fresh);
    const auto created = load(fresh / preferences);
    CHECK(integer(created, CFSTR("autoLockTime")) == -1);
    CHECK(is_true(created, CFSTR("SBDisableAutoDim")));
    if (created)
        CFRelease(created);

    const auto merged = root / "merged";
    CFMutableDictionaryRef existing = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const int cached = 42;
    CFNumberRef cached_number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &cached);
    CFDictionarySetValue(existing, CFSTR("CachedVCCaps"), cached_number);
    CFDictionarySetValue(existing, CFSTR("SBLastSystemVersion"), CFSTR("10B329"));
    const int sixty = 60;
    CFNumberRef sixty_number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &sixty);
    CFDictionarySetValue(existing, CFSTR("autoLockTime"), sixty_number);
    write_existing(merged / preferences, existing);
    CFRelease(cached_number);
    CFRelease(sixty_number);
    CFRelease(existing);

    emulator::client::keep_screen_lit(merged);
    for (int pass = 0; pass < 2; ++pass) {
        const auto result = load(merged / preferences);
        CHECK(integer(result, CFSTR("autoLockTime")) == -1);
        CHECK(is_true(result, CFSTR("SBDisableAutoDim")));
        CHECK(integer(result, CFSTR("CachedVCCaps")) == 42);
        CHECK(is_string(result, CFSTR("SBLastSystemVersion"), "10B329"));
        if (result)
            CFRelease(result);
        emulator::client::keep_screen_lit(merged);
    }

    const auto refused = root / "refused";
    CFArrayRef array = CFArrayCreate(kCFAllocatorDefault, nullptr, 0, &kCFTypeArrayCallBacks);
    write_existing(refused / preferences, array);
    CFRelease(array);
    bool threw = false;
    try {
        emulator::client::keep_screen_lit(refused);
    } catch (const emulator::client::ClientError&) {
        threw = true;
    }
    CHECK(threw);

    if (failures == 0)
        std::printf("SESSION_SCREEN_TEST passed\n");
    return failures == 0 ? 0 : 1;
}
