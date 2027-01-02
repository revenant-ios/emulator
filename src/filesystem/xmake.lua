-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

target("emulator_filesystem")
    set_kind("static")
    add_files("hfs_metadata.cpp", "hfs_volume_layout.cpp")
    add_deps("emulator_foundation", {public = true})

target("emulator_filesystem_guest_id_table_test")
    set_kind("binary")
    set_default(false)
    add_files("test/guest_id_table_test.cpp")
    add_deps("emulator_filesystem")
    add_tests("filesystem.guest_id_table")

target("emulator_filesystem_metadata_cache_test")
    set_kind("binary")
    set_default(false)
    add_files("test/metadata_cache_test.cpp")
    add_deps("emulator_filesystem")
    add_tests("filesystem.metadata_cache")

target("emulator_filesystem_exchange_data_test")
    set_kind("binary")
    set_default(false)
    add_files("test/exchange_data_test.cpp")
    add_deps("emulator_filesystem")
    add_tests("filesystem.exchange_data")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("exchange-data")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_filesystem_file_id_test")
    set_kind("binary")
    set_default(false)
    add_files("test/file_id_test.cpp")
    add_deps("emulator_filesystem")
    add_tests("filesystem.file_id")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("file-id")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_filesystem_volume_protection_test")
    set_kind("binary")
    set_default(false)
    add_files("test/volume_protection_test.cpp")
    add_deps("emulator_filesystem")
    add_tests("filesystem.volume_protection")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("volume-protection")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)
