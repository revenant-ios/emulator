// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "session_client/screen.hpp"

#include "session_client/client.hpp"
#include "session_protocol/file_io.hpp"

#include <CoreFoundation/CoreFoundation.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

namespace emulator::client {
namespace {

    constexpr std::string_view springboard_preferences = "private/var/mobile/Library/Preferences/com.apple.springboard.plist";

    class Owned {
    public:
        explicit Owned(CFTypeRef object)
            : object_ { object }
        {
        }
        Owned(const Owned&) = delete;
        Owned& operator=(const Owned&) = delete;
        ~Owned()
        {
            if (object_)
                CFRelease(object_);
        }
        CFTypeRef get() const { return object_; }
        CFTypeRef release()
        {
            auto object = object_;
            object_ = nullptr;
            return object;
        }

    private:
        CFTypeRef object_;
    };

    Owned read_preferences(const std::filesystem::path& file)
    {
        if (!std::filesystem::is_regular_file(file))
            return Owned { CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks) };
        std::ifstream input { file, std::ios::binary };
        const std::vector<std::uint8_t> bytes { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
        Owned data { CFDataCreate(kCFAllocatorDefault, bytes.data(), static_cast<CFIndex>(bytes.size())) };
        Owned list { CFPropertyListCreateWithData(kCFAllocatorDefault, static_cast<CFDataRef>(data.get()),
            kCFPropertyListMutableContainers, nullptr, nullptr) };
        if (!list.get() || CFGetTypeID(list.get()) != CFDictionaryGetTypeID())
            throw ClientError { file.string() + " is not a property list dictionary" };
        return Owned { list.release() };
    }

}

void keep_screen_lit(const std::filesystem::path& rootfs)
{
    const auto file = rootfs / std::string { springboard_preferences };
    std::filesystem::create_directories(file.parent_path());
    auto preferences = read_preferences(file);

    const std::int32_t never = -1;
    Owned auto_lock { CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &never) };
    const auto dictionary = const_cast<CFMutableDictionaryRef>(static_cast<CFDictionaryRef>(preferences.get()));
    CFDictionarySetValue(dictionary, CFSTR("autoLockTime"), auto_lock.get());
    CFDictionarySetValue(dictionary, CFSTR("SBDisableAutoDim"), kCFBooleanTrue);

    Owned encoded { CFPropertyListCreateData(kCFAllocatorDefault, preferences.get(),
        kCFPropertyListBinaryFormat_v1_0, 0, nullptr) };
    if (!encoded.get())
        throw ClientError { "cannot encode " + file.string() };
    const std::string_view bytes { reinterpret_cast<const char*>(CFDataGetBytePtr(static_cast<CFDataRef>(encoded.get()))),
        static_cast<std::size_t>(CFDataGetLength(static_cast<CFDataRef>(encoded.get()))) };
    try {
        emulator::protocol::write_file_checked(file, bytes);
    } catch (const std::runtime_error&) {
        throw ClientError { "cannot write " + file.string() };
    }
}

}
