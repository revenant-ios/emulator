// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace emulator::protocol {

inline void write_file_checked(const std::filesystem::path& path, std::string_view bytes)
{
    std::ofstream output { path, std::ios::binary | std::ios::trunc };
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.flush();
    output.close();
    if (!output)
        throw std::runtime_error { "cannot write " + path.string() };
}

}
