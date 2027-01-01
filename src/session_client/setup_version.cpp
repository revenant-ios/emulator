// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Read the SetupVersion that the firmware's Setup.app stores: its code sets it with [defaults setObject:@N forKey:@"SetupVersion"].

#include "session_client/client.hpp"

#include <stdexcept>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace emulator::client {
namespace {

    constexpr std::uint32_t arm_cpu_type = 12U;
    constexpr std::uint32_t armv7_subtype = 9U;
    constexpr std::uint32_t armv7s_subtype = 11U;
    constexpr std::uint32_t macho_magic = 0xfeedfaceU;
    constexpr std::uint32_t fat_magic = 0xcafebabeU;
    constexpr std::uint32_t load_segment = 1U;

    struct Section {
        std::string name;
        std::uint32_t addr { 0 };
        std::uint32_t size { 0 };
    };

    struct Segment {
        std::uint32_t vmaddr { 0 };
        std::uint32_t vmsize { 0 };
        std::uint32_t fileoff { 0 };
    };

    struct Image {
        std::size_t base { 0 };
        std::vector<Segment> segments;
        std::vector<Section> sections;
    };

    struct Register {
        std::optional<std::uint32_t> immediate;
        std::optional<std::uint32_t> address;
        std::optional<std::string> selector;
        std::optional<std::string> sent;
        std::shared_ptr<Register> argument;
    };

    using Registers = std::map<int, std::shared_ptr<Register>>;

    void require(const std::vector<std::uint8_t>& data, std::size_t offset, std::size_t size)
    {
        if (offset > data.size() || size > data.size() - offset)
            throw std::out_of_range { "setup binary ends before offset " + std::to_string(offset + size) };
    }

    std::uint32_t le32(const std::vector<std::uint8_t>& data, std::size_t offset)
    {
        require(data, offset, 4);
        return static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
               (static_cast<std::uint32_t>(data[offset + 2]) << 16U) | (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
    }

    std::uint32_t be32(const std::vector<std::uint8_t>& data, std::size_t offset)
    {
        require(data, offset, 4);
        return (static_cast<std::uint32_t>(data[offset]) << 24U) | (static_cast<std::uint32_t>(data[offset + 1]) << 16U) |
               (static_cast<std::uint32_t>(data[offset + 2]) << 8U) | static_cast<std::uint32_t>(data[offset + 3]);
    }

    std::uint16_t le16(const std::vector<std::uint8_t>& data, std::size_t offset)
    {
        require(data, offset, 2);
        return static_cast<std::uint16_t>(data[offset] | (data[offset + 1] << 8U));
    }

    std::optional<std::size_t> armv7_base(const std::vector<std::uint8_t>& data)
    {
        if (data.size() < 8)
            return std::nullopt;
        if (be32(data, 0) == fat_magic) {
            const auto count = be32(data, 4);
            for (std::uint32_t index = 0; index < count; ++index) {
                const auto entry = 8 + static_cast<std::size_t>(index) * 20;
                if (entry + 20 > data.size())
                    return std::nullopt;
                const auto subtype = be32(data, entry + 4) & 0xffU;
                if (be32(data, entry) == arm_cpu_type && (subtype == armv7_subtype || subtype == armv7s_subtype))
                    return be32(data, entry + 8);
            }
            return std::nullopt;
        }
        if (le32(data, 0) == macho_magic && le32(data, 4) == arm_cpu_type && le32(data, 8) == armv7_subtype)
            return 0;
        return std::nullopt;
    }

    std::optional<Image> armv7_image(const std::vector<std::uint8_t>& data)
    {
        const auto base = armv7_base(data);
        if (!base || *base + 28 > data.size())
            return std::nullopt;
        Image image;
        image.base = *base;
        const auto commands = le32(data, *base + 16);
        std::size_t offset = *base + 28;
        for (std::uint32_t index = 0; index < commands; ++index) {
            if (offset + 8 > data.size())
                return std::nullopt;
            const auto command = le32(data, offset);
            const auto size = le32(data, offset + 4);
            if (size < 8 || offset + size > data.size())
                return std::nullopt;
            if (command == load_segment) {
                Segment segment;
                segment.vmaddr = le32(data, offset + 24);
                segment.vmsize = le32(data, offset + 28);
                segment.fileoff = le32(data, offset + 32);
                image.segments.push_back(segment);
                const auto count = le32(data, offset + 48);
                for (std::uint32_t section = 0; section < count; ++section) {
                    const auto at = offset + 56 + static_cast<std::size_t>(section) * 68;
                    if (at + 68 > data.size())
                        return std::nullopt;
                    Section entry;
                    entry.name = std::string { reinterpret_cast<const char*>(&data[at]), strnlen(reinterpret_cast<const char*>(&data[at]), 16) };
                    entry.addr = le32(data, at + 32);
                    entry.size = le32(data, at + 36);
                    image.sections.push_back(entry);
                }
            }
            offset += size;
        }
        return image;
    }

    struct Reader {
        const std::vector<std::uint8_t>& data;
        const Image& image;

        std::optional<std::size_t> offset(std::uint32_t address) const
        {
            for (const auto& segment : image.segments) {
                if (address >= segment.vmaddr && address < segment.vmaddr + segment.vmsize)
                    return image.base + segment.fileoff + (address - segment.vmaddr);
            }
            return std::nullopt;
        }

        std::optional<std::uint32_t> word(std::uint32_t address) const
        {
            const auto at = offset(address);
            if (!at || *at + 4 > data.size())
                return std::nullopt;
            return le32(data, *at);
        }

        std::optional<std::string> text(std::uint32_t address) const
        {
            const auto at = offset(address);
            if (!at || *at >= data.size())
                return std::nullopt;
            std::string value;
            for (std::size_t index = *at; index < data.size() && data[index] != 0; ++index)
                value.push_back(static_cast<char>(data[index]));
            return value;
        }

        bool inside(const std::string& name, std::uint32_t address) const
        {
            for (const auto& section : image.sections) {
                if (section.name == name)
                    return address >= section.addr && address < section.addr + section.size;
            }
            return false;
        }

        const Section* section(const std::string& name) const
        {
            for (const auto& entry : image.sections) {
                if (entry.name == name)
                    return &entry;
            }
            return nullptr;
        }
    };

    std::shared_ptr<Register> register_of(const Registers& registers, int index)
    {
        const auto found = registers.find(index);
        return found == registers.end() ? nullptr : found->second;
    }

    std::shared_ptr<Register> make(Register value)
    {
        return std::make_shared<Register>(std::move(value));
    }

    struct Stored {
        std::vector<std::uint32_t> numbers;
        std::size_t unfollowed { 0 };
    };

    Stored stored_numbers(const std::vector<std::uint8_t>& data, const Image& image, const std::string& key)
    {
        const Reader reader { data, image };
        Stored stored;
        const auto* code = reader.section("__text");
        if (!code)
            return stored;
        Registers registers;
        std::uint32_t address = code->addr;
        const auto finish = code->addr + code->size;
        while (address < finish) {
            const auto at = reader.offset(address);
            if (!at || *at + 2 > data.size())
                break;
            const auto first = le16(data, *at);
            if ((first >> 11U) >= 0x1dU) {
                if (*at + 4 > data.size())
                    break;
                const auto second = le16(data, *at + 2);
                const auto kind = first & 0xfbf0U;
                if ((kind == 0xf240U || kind == 0xf2c0U) && (second & 0x8000U) == 0) {
                    const auto immediate = static_cast<std::uint32_t>(((first & 0xfU) << 12U) | (((first >> 10U) & 1U) << 11U) |
                                                                     (((second >> 12U) & 7U) << 8U) | (second & 0xffU));
                    const auto destination = static_cast<int>((second >> 8U) & 0xfU);
                    const auto known = register_of(registers, destination);
                    if (kind == 0xf240U) {
                        Register value;
                        value.immediate = immediate;
                        registers[destination] = make(value);
                    } else if (known && known->immediate) {
                        Register value;
                        value.immediate = *known->immediate | (immediate << 16U);
                        registers[destination] = make(value);
                    } else {
                        registers.erase(destination);
                    }
                } else if ((first & 0xf800U) == 0xf000U && (second & 0xc000U) == 0xc000U) {
                    const auto selector = register_of(registers, 1);
                    const auto value = register_of(registers, 2);
                    const auto stored_value = register_of(registers, 3);
                    if (selector && selector->selector && *selector->selector == "setObject:forKey:" && stored_value &&
                        stored_value->address && reader.inside("__cfstring", *stored_value->address)) {
                        const auto name = reader.word(*stored_value->address + 8);
                        if (name && reader.text(*name) == key) {
                            if (value && value->sent && (*value->sent == "numberWithInt:" || *value->sent == "numberWithInteger:") &&
                                value->argument && value->argument->immediate) {
                                stored.numbers.push_back(*value->argument->immediate);
                            } else {
                                ++stored.unfollowed;
                            }
                        }
                    }
                    Registers kept;
                    for (const int preserved : { 4, 5, 6, 8, 10, 11 }) {
                        if (const auto saved = register_of(registers, preserved))
                            kept[preserved] = saved;
                    }
                    Register result;
                    if (selector && selector->selector)
                        result.sent = selector->selector;
                    result.argument = value;
                    kept[0] = make(result);
                    registers = kept;
                } else if ((first & 0xfff0U) == 0xf8d0U) {
                    registers.erase(static_cast<int>((second >> 12U) & 0xfU));
                } else {
                    registers.clear();
                }
                address += 4;
            } else {
                if ((first & 0xff78U) == 0x4478U) {
                    const auto destination = static_cast<int>((first & 7U) | ((first >> 4U) & 8U));
                    const auto known = register_of(registers, destination);
                    if (known && known->immediate) {
                        Register value;
                        value.address = (*known->immediate + address + 4U) & 0xffffffffU;
                        registers[destination] = make(value);
                    } else {
                        registers.erase(destination);
                    }
                } else if ((first & 0xffc0U) == 0x6800U) {
                    const auto known = register_of(registers, (first >> 3U) & 7);
                    const auto target = static_cast<int>(first & 7U);
                    if (known && known->address && reader.inside("__objc_selrefs", *known->address)) {
                        const auto pointer = reader.word(*known->address);
                        const auto name = pointer ? reader.text(*pointer) : std::nullopt;
                        if (name) {
                            Register value;
                            value.selector = name;
                            registers[target] = make(value);
                        } else {
                            registers.erase(target);
                        }
                    } else {
                        registers.erase(target);
                    }
                } else if ((first & 0xf800U) == 0x2000U) {
                    Register value;
                    value.immediate = first & 0xffU;
                    registers[static_cast<int>((first >> 8U) & 7U)] = make(value);
                } else if ((first & 0xff00U) == 0x4600U) {
                    const auto source = register_of(registers, static_cast<int>((first >> 3U) & 0xfU));
                    const auto destination = static_cast<int>((first & 7U) | ((first >> 4U) & 8U));
                    if (source)
                        registers[destination] = source;
                    else
                        registers.erase(destination);
                } else {
                    registers.clear();
                }
                address += 2;
            }
        }
        return stored;
    }

}

std::optional<int> setup_version_from(const std::vector<std::uint8_t>& data)
{
    const std::string needle { "\0SetupVersion\0", 14 };
    if (std::search(data.begin(), data.end(), needle.begin(), needle.end()) == data.end())
        return std::nullopt;
    const auto image = armv7_image(data);
    if (!image)
        return std::nullopt;
    const auto stored = stored_numbers(data, *image, "SetupVersion");
    if (stored.numbers.empty() || stored.unfollowed != 0)
        return std::nullopt;
    for (const auto number : stored.numbers) {
        if (number != stored.numbers.front())
            return std::nullopt;
    }
    return static_cast<int>(stored.numbers.front());
}

std::optional<int> setup_version_in(const std::vector<std::uint8_t>& data)
{
    try {
        return setup_version_from(data);
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
}

std::optional<int> setup_version_of(const std::filesystem::path& rootfs)
{
    const auto executable = rootfs / "Applications" / "Setup.app" / "Setup";
    std::error_code error;
    const auto resolved = std::filesystem::canonical(executable, error);
    if (error)
        return std::nullopt;
    std::ifstream input { resolved, std::ios::binary };
    if (!input)
        return std::nullopt;
    const std::vector<std::uint8_t> data { std::istreambuf_iterator<char> { input }, std::istreambuf_iterator<char> { } };
    return setup_version_in(data);
}

}
