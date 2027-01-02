-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

target("emulator_session_client")
    set_kind("static")
    add_files("client.cpp", "c_api.cpp", "package.cpp", "rootfs.cpp", "screen.cpp", "setup_version.cpp", "firmware_download.cpp")
    add_files(path.join(os.projectdir(), "build", "generated", "firmware_recipe.cpp"))
    add_deps("emulator_firmware_recipe")
    add_frameworks("CoreFoundation", {public = true})
    add_syslinks("curl", {public = true})
    add_deps("emulator_session_protocol", {public = true})
