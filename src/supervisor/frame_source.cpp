// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Read the latest frame of an emulator session from the file the emulator writes, as PNG or as raw pixels.

#include "supervisor/frame_source.hpp"

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <png.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace emulator::supervisor {
namespace {

    constexpr std::size_t raw_header_bytes = 32;
    constexpr std::size_t raw_sequence_offset = 24;
    constexpr std::size_t raw_width_offset = 8;
    constexpr std::size_t raw_height_offset = 12;

    std::uint32_t read32(const std::uint8_t* at)
    {
        return static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8U) |
               (static_cast<std::uint32_t>(at[2]) << 16U) | (static_cast<std::uint32_t>(at[3]) << 24U);
    }

    std::optional<std::vector<std::uint8_t>> read_whole_file(const std::filesystem::path& path)
    {
        const auto descriptor = ::open(path.c_str(), O_RDONLY);
        if (descriptor < 0)
            return std::nullopt;
        std::vector<std::uint8_t> bytes;
        std::uint8_t chunk[65536];
        while (true) {
            const auto count = ::read(descriptor, chunk, sizeof(chunk));
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
            bytes.insert(bytes.end(), chunk, chunk + count);
        }
        ::close(descriptor);
        return bytes;
    }

    std::optional<std::pair<std::uint32_t, std::uint32_t>> png_dimensions(const std::vector<std::uint8_t>& bytes)
    {
        constexpr std::uint8_t signature[8] { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        if (bytes.size() < 24 || std::memcmp(bytes.data(), signature, sizeof(signature)) != 0)
            return std::nullopt;
        const auto big_endian = [&](std::size_t offset) {
            return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
                   (static_cast<std::uint32_t>(bytes[offset + 1]) << 16U) |
                   (static_cast<std::uint32_t>(bytes[offset + 2]) << 8U) | static_cast<std::uint32_t>(bytes[offset + 3]);
        };
        return std::make_pair(big_endian(16), big_endian(20));
    }

    struct Mapping {
        std::uint8_t* address { nullptr };
        std::size_t bytes { 0 };
        ~Mapping()
        {
            if (address)
                ::munmap(address, bytes);
        }
    };

    std::optional<std::uint64_t> raw_sequence(const std::uint8_t* header)
    {
        return __atomic_load_n(reinterpret_cast<const std::uint64_t*>(header + raw_sequence_offset), __ATOMIC_ACQUIRE);
    }

    std::vector<std::uint8_t> encode_rgb_png(std::uint32_t width, std::uint32_t height, const std::uint32_t* pixels)
    {
        std::vector<std::uint8_t> rgb;
        rgb.reserve(static_cast<std::size_t>(width) * height * 3U);
        for (std::size_t index = 0; index < static_cast<std::size_t>(width) * height; ++index) {
            const auto pixel = pixels[index];
            rgb.push_back(static_cast<std::uint8_t>((pixel >> 16U) & 0xffU));
            rgb.push_back(static_cast<std::uint8_t>((pixel >> 8U) & 0xffU));
            rgb.push_back(static_cast<std::uint8_t>(pixel & 0xffU));
        }
        png_image image { };
        image.version = PNG_IMAGE_VERSION;
        image.width = width;
        image.height = height;
        image.format = PNG_FORMAT_RGB;
        png_alloc_size_t size = 0;
        if (png_image_write_to_memory(&image, nullptr, &size, 0, rgb.data(), 0, nullptr) == 0) {
            png_image_free(&image);
            throw std::runtime_error { "could not size the PNG of a frame" };
        }
        std::vector<std::uint8_t> encoded(size);
        if (png_image_write_to_memory(&image, encoded.data(), &size, 0, rgb.data(), 0, nullptr) == 0) {
            png_image_free(&image);
            throw std::runtime_error { "could not encode a frame as PNG" };
        }
        png_image_free(&image);
        encoded.resize(size);
        return encoded;
    }

}

FrameSource::FrameSource(std::filesystem::path path, FrameFormat format)
    : path_ { std::move(path) }
    , format_ { format }
{
}

std::optional<std::uint64_t> FrameSource::identity() const
{
    if (format_ == FrameFormat::SharedRaw) {
        const auto descriptor = ::open(path_.c_str(), O_RDONLY);
        if (descriptor < 0)
            return std::nullopt;
        std::uint8_t header[raw_header_bytes];
        const auto count = ::pread(descriptor, header, sizeof(header), 0);
        ::close(descriptor);
        if (count != static_cast<ssize_t>(sizeof(header)) || std::memcmp(header, "RFRM", 4) != 0)
            return std::nullopt;
        return static_cast<std::uint64_t>(read32(header + raw_sequence_offset)) |
               (static_cast<std::uint64_t>(read32(header + raw_sequence_offset + 4)) << 32U);
    }
    struct stat status { };
    if (::stat(path_.c_str(), &status) != 0)
        return std::nullopt;
    return static_cast<std::uint64_t>(status.st_ino) * 1'000'003ULL ^
           static_cast<std::uint64_t>(status.st_mtimespec.tv_sec) * 1'000'000'007ULL ^
           static_cast<std::uint64_t>(status.st_mtimespec.tv_nsec) ^ static_cast<std::uint64_t>(status.st_size);
}

std::optional<EncodedFrame> FrameSource::encode() const
{
    if (format_ == FrameFormat::Png) {
        auto bytes = read_whole_file(path_);
        if (!bytes)
            return std::nullopt;
        const auto dimensions = png_dimensions(*bytes);
        if (!dimensions)
            return std::nullopt;
        return EncodedFrame { dimensions->first, dimensions->second, std::move(*bytes) };
    }
    const auto descriptor = ::open(path_.c_str(), O_RDONLY);
    if (descriptor < 0)
        return std::nullopt;
    struct stat status { };
    if (::fstat(descriptor, &status) != 0 || status.st_size < static_cast<off_t>(raw_header_bytes)) {
        ::close(descriptor);
        return std::nullopt;
    }
    Mapping mapping;
    mapping.bytes = static_cast<std::size_t>(status.st_size);
    void* address = ::mmap(nullptr, mapping.bytes, PROT_READ, MAP_SHARED, descriptor, 0);
    ::close(descriptor);
    if (address == MAP_FAILED)
        return std::nullopt;
    mapping.address = static_cast<std::uint8_t*>(address);
    const auto* header = mapping.address;
    if (std::memcmp(header, "RFRM", 4) != 0 || read32(header + 4) != 1 || read32(header + 16) != 1)
        return std::nullopt;
    const auto width = read32(header + raw_width_offset);
    const auto height = read32(header + raw_height_offset);
    const auto pixel_count = static_cast<std::size_t>(width) * height;
    if (width == 0 || height == 0 || raw_header_bytes + pixel_count * 4U > mapping.bytes)
        return std::nullopt;
    std::vector<std::uint32_t> pixels(pixel_count);
    constexpr int maximum_attempts = 1000;
    bool copied = false;
    for (int attempt = 0; attempt < maximum_attempts && !copied; ++attempt) {
        const auto before = raw_sequence(header);
        if (!before || (*before & 1U) != 0)
            continue;
        std::memcpy(pixels.data(), header + raw_header_bytes, pixel_count * 4U);
        const auto after = raw_sequence(header);
        copied = after && *after == *before;
    }
    if (!copied)
        return std::nullopt;
    return EncodedFrame { width, height, encode_rgb_png(width, height, pixels.data()) };
}

std::optional<FrameFormat> frame_format_from_name(const std::string& name)
{
    if (name == "png")
        return FrameFormat::Png;
    if (name == "shared")
        return FrameFormat::SharedRaw;
    return std::nullopt;
}

}
