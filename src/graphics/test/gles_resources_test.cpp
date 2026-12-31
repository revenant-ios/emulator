// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "graphics/gles_resources.hpp"

#include "foundation/address_space.hpp"
#include "graphics/gles_abi.hpp"
#include "graphics/gles_renderer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using emulator::AddressSpace;
using emulator::GlesResourceStore;
using emulator::MemoryPermission;
using emulator::PerfCpuMapReason;
namespace gles_abi = emulator::gles_abi;

int failures = 0;

void expect(bool condition, const std::string& what)
{
    if (condition)
        return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

void a_partial_upload_reaches_what_was_drawn()
{
    constexpr std::uint32_t pixels = 0x20000U;
    constexpr std::uint32_t red = 0xffff0000U;
    constexpr std::uint32_t uploaded = 0xff102030U;
    constexpr std::array bytes { std::byte { 0x10 }, std::byte { 0x20 },
        std::byte { 0x30 }, std::byte { 0xff } };
    AddressSpace memory;
    expect(memory.map(pixels, 0x1000,
               MemoryPermission::Read | MemoryPermission::Write),
        "map the pixels");
    expect(memory.copy_in(pixels, bytes), "write the pixels");

    const auto graphics = emulator::shared_gles_renderer();
    GlesResourceStore store;
    const auto name = store.generate_texture();
    store.ensure_texture(name);
    expect(store.allocate_texture_2d(name, 0U, gles_abi::rgba, 2U, 2U) ==
               gles_abi::no_error,
        "allocate the texture");
    const auto surface =
        store.ensure_texture_render_target(name, 0U, *graphics, 1U, 1U);
    expect(surface != nullptr, "the texture becomes a render target");
    const std::vector<std::uint32_t> drawn(4U, red);
    expect(store.commit_texture_render_target(name, 0U, drawn),
        "draw into the texture");

    expect(store.update_texture_2d(memory, name, 0U, 1U, 1U, 1U, 1U,
               gles_abi::rgba, gles_abi::unsigned_byte, pixels,
               { }) == gles_abi::no_error,
        "upload one pixel");

    const std::vector<std::uint32_t> expected { red, red, red, uploaded };
    auto mapping =
        surface->map_cpu(false, PerfCpuMapReason::SoftwareFallback);
    expect(mapping.frame().pixels == expected,
        "the render target holds the uploaded pixel and what was drawn");
    expect(store.texture(name)->levels.at(0U).argb == expected,
        "the texture holds the same pixels as its render target");
}

}

int main()
{
    a_partial_upload_reaches_what_was_drawn();
    if (failures != 0) {
        std::cerr << failures << " texture store checks failed\n";
        return 1;
    }
    std::cout << "texture store checks passed\n";
    return 0;
}
