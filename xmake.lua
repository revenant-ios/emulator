-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

set_project("emulator")
set_xmakever("3.1.3")

add_rules("mode.release", "mode.debug")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "build"})
set_defaultmode("release")

set_policy("package.requires_lock", true)

local toolchain = "4045ece1f87b7dabdfc3a6611419f5e8c96b160e"

add_repositories("toolchain-index https://github.com/revenant-ios/toolchain.git main")
add_addons("toolchain " .. toolchain)
add_repositories("revenant https://github.com/revenant-ios/revenant.git d4ae4c8e066decf69b584aeb2aaa4a61bc4deb6c")
includes("@addon/toolchain/toolchain")

target("emulator_firmware_recipe")
    set_kind("phony")
    on_load(function (target)
        import("tools.firmware_recipe", {rootdir = os.projectdir()}).generate(
            path.join(os.projectdir(), "build", "generated", "firmware_recipe.cpp"), toolchain)
    end)


option("emulator_vulkan")
    set_default(true)
    set_showmenu(true)
    set_description("Build the Vulkan GLES renderer (needs the Vulkan loader and glslc)")
option_end()

option("emulator_sdl")
    set_default(false)
    set_showmenu(true)
    set_description("Build the SDL2 window backend, for watching a guest on the desktop")
option_end()

option("emulator_ffmpeg")
    set_default(false)
    set_showmenu(true)
    set_description("Build the FFmpeg audio decoder, for a guest that plays compressed audio")
option_end()

option("emulator_lto")
    set_default(true)
    set_showmenu(true)
    set_description("Optimize across translation units in release builds")
option_end()

option("emulator_dynarmic_test_emit_failure")
    set_default(false)
    set_showmenu(true)
    set_description("Compile Dynarmic's portable-emit fault injection, for tests")
option_end()

local host = {plat = "macosx", arch = "arm64"}
add_requires("revenant@emulator-guest-release 1.0.3", table.join(host, {alias = "emulator-guest-release"}))
add_requires("revenant@dynarmic 6.7.0", table.join(host, {alias = "dynarmic",
             configs = {test_emit_failure = has_config("emulator_dynarmic_test_emit_failure")}}))
add_requires("revenant@boost 1.81.0", table.join(host, {alias = "boost"}))
add_requires("revenant@openssl 4.0.2", {alias = "openssl"})
add_requires("toolchain@firmware-tools 2026.12.14", {alias = "firmware-tools", host = true})
add_requireconfs("**.m4", {version = "1.4.21", system = false})
add_requires("xmake-repo@libplist 2.7.0", table.join(host, {alias = "libplist", system = false}))
add_requires("xmake-repo@libpng v1.6.59", table.join(host, {alias = "libpng", system = false}))
add_requires("xmake-repo@libjpeg-turbo 3.1.4+1", table.join(host, {alias = "libjpeg-turbo", system = false}))
if has_config("emulator_vulkan") then
    add_requires("xmake-repo@vulkan-headers 1.4.335+0", table.join(host, {alias = "vulkan-headers", system = false}))
    add_requires("xmake-repo@vulkan-loader 1.4.335+0", table.join(host, {alias = "vulkan-loader", system = false}))
    add_requires("xmake-repo@vulkan-memory-allocator v3.4.0", table.join(host, {alias = "vulkan-memory-allocator", system = false}))
    add_requireconfs("vulkan-memory-allocator.vulkan-headers", {version = "1.4.335+0", override = true, system = false})
    add_requires("revenant@glslang 1.4.335+0", table.join(host, {alias = "glslang", system = false, configs = {default_resource_limits = true, hlsl = false}}))
    add_requires("revenant@swiftshader", {alias = "swiftshader"})
end
if has_config("emulator_sdl") then
    add_requires("xmake-repo@libsdl2 2.32.10", table.join(host, {alias = "libsdl2", system = false}))
end
if has_config("emulator_ffmpeg") then
    add_requires("xmake-repo@ffmpeg 7.1", table.join(host, {alias = "ffmpeg", system = false, configs = {gpl = false}}))
end

rule("emulator.module")
    on_load(function (target)
        target:set("languages", "c++20")
        target:add("cxflags", "-Wall", "-Wextra", "-Wpedantic", "-Wconversion", "-Wshadow")
        local include = path.join(target:scriptdir(), "include")
        if os.isdir(include) then
            target:add("includedirs", include, {public = true})
        end
        if has_config("emulator_lto") and is_mode("release") then
            target:set("policy", "build.optimization.lto", true)
        end
    end)
rule_end()

rule("emulator.glsl")
    set_extensions(".vert", ".frag")
    on_load(function (target)
        target:add("includedirs", path.join(target:autogendir(), "shaders"))
    end)
    before_build(function (target)
        local compiler = target:dep("emulator_glsl_to_spirv"):targetfile()
        local outdir = path.join(target:autogendir(), "shaders")
        os.mkdir(outdir)
        for _, sourcefile in ipairs(target:sourcefiles()) do
            local extension = path.extension(sourcefile)
            local output = path.join(outdir, path.filename(sourcefile) .. ".inc")
            if (extension == ".vert" or extension == ".frag") and
                (not os.isfile(output) or os.mtime(output) < os.mtime(sourcefile) or os.mtime(output) < os.mtime(compiler)) then
                cprint("${color.build.object}compiling.glsl %s", sourcefile)
                os.vrunv(compiler, {path.extension(sourcefile):sub(2), sourcefile, output})
            end
        end
    end)
    on_buildcmd_file(function () end)
rule_end()

set_plat("macosx")
set_arch("arm64")
add_rules("emulator.module")

includes("src/mach", "src/foundation", "src/device_state", "src/filesystem", "src/network", "src/storage",
         "src/telephony", "src/media", "src/bluetooth", "src/crypto", "src/graphics", "src/kernel", "src/debug",
         "src/host", "src/runtime", "src/app", "src/glsl", "src/session_protocol", "src/supervisor", "src/session_client", "src/cli", "src/app_mac", "src/bundle")

target("emulator_io_proc_timeline_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/io_proc_timeline_test.cpp")
    add_includedirs("src/media/include")
    add_tests("default")
    add_tests("negative", {runargs = {"--negative"}, expect_failure = true})
    on_test(function (target, opt)
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_image_slab_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/image_slab_test.cpp")
    add_deps("emulator_foundation")
    add_tests("image_slab")

target("emulator_load_average_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/load_average_test.cpp")
    add_deps("emulator_foundation_block_profile")
    add_tests("load_average")

target("emulator_kernel_names_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/kernel_names_test.cpp")
    add_deps("emulator_kernel")
    add_tests("kernel_names")

target("emulator_directory_listings_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/directory_listings_test.cpp")
    add_deps("emulator_kernel")
    add_tests("directory_listings")

target("emulator_interface_counters_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/interface_counters_test.cpp")
    add_deps("emulator_network")
    add_tests("interface_counters")

target("emulator_vm_overwrite_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/vm_overwrite_test.cpp")
    add_deps("emulator_kernel_mach_vm", "emulator_foundation")
    add_tests("vm_overwrite")
    on_test(function (target, opt)
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_copy_on_write_detach_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/copy_on_write_detach_test.cpp")
    add_deps("emulator_foundation")
    add_tests("copy_on_write_detach")

target("emulator_shared_file_clone_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/shared_file_clone_test.cpp")
    add_deps("emulator_foundation")
    add_tests("shared_file_clone")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("shared-file-clone")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_session_protocol_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/session_protocol_test.cpp")
    add_deps("emulator_session_protocol")
    add_tests("session_protocol")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("session-protocol")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_device_names_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/device_names_test.cpp")
    add_deps("emulator_session_client")
    add_tests("device_names")

target("emulator_deb_archive_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/deb_archive_test.cpp")
    add_deps("emulator_session_client")
    add_tests("deb_archive")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("deb-archive")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_ar_archive_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/ar_archive_test.cpp")
    add_deps("emulator_session_client")
    add_tests("ar_archive")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("ar-archive")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_hostile_package_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/hostile_package_test.cpp")
    add_deps("emulator_session_client")
    add_tests("hostile_package")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("hostile-package")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_spawn_descriptors_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/spawn_descriptors_test.cpp")
    add_deps("emulator_session_client")
    add_tests("spawn_descriptors")

target("emulator_rootfs_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/rootfs_test.cpp")
    add_deps("emulator_session_client")
    add_tests("rootfs")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("rootfs")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_rootfs_install_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/rootfs_install_test.cpp")
    add_deps("emulator_session_client")
    add_tests("rootfs_install")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("rootfs-install")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_mcp_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/mcp_test.cpp")
    add_deps("emulator_session_client", "revenant-emulator")
    add_tests("mcp")
    on_test(function (target, opt)
        local project = import("core.project.project")
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("mcp"),
                       path.absolute(project.target("revenant-emulator"):targetfile())}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_cli_numbers_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/cli_numbers_test.cpp")
    add_deps("revenant-emulator")
    add_tests("cli_numbers")
    on_test(function (target, opt)
        local project = import("core.project.project")
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("cli-numbers"),
                       path.absolute(project.target("revenant-emulator"):targetfile())}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_launch_cleanup_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/launch_cleanup_test.cpp")
    add_deps("emulator_session_client")
    add_tests("launch_cleanup")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("launch-cleanup")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_deb_modes_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/deb_modes_test.cpp")
    add_deps("emulator_session_client")
    add_tests("deb_modes")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("deb-modes")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_file_io_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/file_io_test.cpp")
    add_deps("emulator_session_client")
    add_tests("file_io")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("file-io")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_package_inspect_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/package_inspect_test.cpp")
    add_deps("emulator_session_client")
    add_tests("package_inspect")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("package-inspect")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_setup_version_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/setup_version_test.cpp")
    add_deps("emulator_session_client")
    add_tests("setup_version")
    on_test(function (target, opt)
        local packages = path.join(os.getenv("XMAKE_GLOBALDIR") or path.join(os.getenv("HOME"), ".xmake"), "packages", "i", "iphoneos-firmware", "6.1.3+iPhone4.1")
        local rootfs = os.dirs(path.join(packages, "*", "rootfs"))
        if #rootfs == 0 then
            raise("the 6.1.3 iPhone 4 firmware package is needed: no rootfs under " .. packages)
        end
        opt.runargs = {rootfs[1]}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_screenshot_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/screenshot_test.cpp")
    add_deps("emulator_session_client", "revenant-session")
    add_tests("screenshot")
    on_test(function (target, opt)
        local project = import("core.project.project")
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("screenshot"),
                       path.absolute(project.target("revenant-session"):targetfile())}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_settle_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/settle_test.cpp")
    add_deps("emulator_session_client", "revenant-session")
    add_tests("settle")
    on_test(function (target, opt)
        local project = import("core.project.project")
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("settle"),
                       path.absolute(project.target("revenant-session"):targetfile())}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_supervisor_requests_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/supervisor_requests_test.cpp")
    add_deps("emulator_session_client", "revenant-session")
    add_tests("supervisor_requests")
    on_test(function (target, opt)
        local project = import("core.project.project")
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("supervisor-requests"),
                       path.absolute(project.target("revenant-session"):targetfile())}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_guest_request_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/guest_request_test.cpp")
    add_deps("emulator_session_client")
    add_tests("guest_request")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("guest-request")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_launch_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/launch_test.cpp")
    add_deps("emulator_session_client", "revenant-session")
    add_tests("launch")
    on_test(function (target, opt)
        local project = import("core.project.project")
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("launch"),
                       path.absolute(project.target("revenant-session"):targetfile())}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_frame_identity_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/frame_identity_test.cpp")
    add_deps("emulator_frame_source")
    add_tests("frame_identity")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("frame-identity")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_client_text_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/client_text_test.cpp")
    add_deps("emulator_session_client")
    add_tests("client_text")

target("emulator_live_control_eof_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/live_control_eof_test.cpp")
    add_deps("emulator_app_control")
    add_tests("live_control_eof")

target("emulator_session_screen_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/session_screen_test.cpp")
    add_deps("emulator_session_client")
    add_tests("session_screen")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("session-screen")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_macho_encryption_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/macho_encryption_test.cpp")
    add_deps("emulator_session_client")
    add_tests("macho_encryption")

target("emulator_firmware_recipe_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/firmware_recipe_test.cpp")
    add_deps("emulator_session_client")
    add_tests("firmware_recipe")
    on_test(function (target, opt)
        opt.runargs = {(import("tools.firmware_recipe", {rootdir = os.projectdir()}).recipe_file(toolchain))}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)

target("emulator_firmware_download_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/unit/firmware_download_test.cpp")
    add_deps("emulator_session_client")
    add_tests("firmware_download")
    on_test(function (target, opt)
        opt.runargs = {import("revenant.workspace", {anonymous = true}).fresh("firmware-download"),
                       path.join(os.projectdir(), "tests", "unit", "firmware_server.py")}
        return import("revenant.host_test", {anonymous = true}).run(target, opt)
    end)
