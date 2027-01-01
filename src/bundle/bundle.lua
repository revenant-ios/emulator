-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

import("core.project.project")

local bundle_identifier = "org.revenant.emulator"
local minimum_system = "13.0"

local function rpath_directories(file)
    local directories = {}
    local lines = os.iorunv("otool", {"-l", file})
    local in_rpath = false
    for line in lines:gmatch("[^\n]+") do
        if line:find("cmd LC_RPATH", 1, true) then
            in_rpath = true
        elseif in_rpath and line:find("path ", 1, true) then
            local value = line:match("path (.-) %(offset")
            table.insert(directories, value)
            in_rpath = false
        end
    end
    return directories
end

local function rpath_dependencies(file)
    local names = {}
    for line in os.iorunv("otool", {"-L", file}):gmatch("[^\n]+") do
        local name = line:match("^%s*@rpath/([^%s]+)")
        if name then
            table.insert(names, name)
        end
    end
    return names
end

local function copy_library(name, searched, destination, queue)
    local target = path.join(destination, name)
    if os.isfile(target) then
        return
    end
    for _, directory in ipairs(searched) do
        local source = path.join(directory, name)
        if os.isfile(source) then
            os.cp(source, target)
            os.vrunv("chmod", {"u+w", target})
            os.vrunv("install_name_tool", {"-id", "@executable_path/" .. name, target})
            table.insert(queue, target)
            return
        end
    end
    raise("the bundle cannot find " .. name .. " in the search folders of the emulator: " .. table.concat(searched, ", "))
end

local function relocate(file, searched, destination)
    local queue = { file }
    local index = 1
    while index <= #queue do
        local current = queue[index]
        index = index + 1
        for _, name in ipairs(rpath_dependencies(current)) do
            copy_library(name, searched, destination, queue)
            os.vrunv("install_name_tool", {"-change", "@rpath/" .. name, "@executable_path/" .. name, current})
        end
        for _, directory in ipairs(rpath_directories(current)) do
            os.vrunv("install_name_tool", {"-delete_rpath", directory, current})
        end
    end
end

local function check_portable(folder)
    for _, file in ipairs(os.files(path.join(folder, "*"))) do
        local text = os.iorunv("otool", {"-l", file}) .. os.iorunv("otool", {"-L", file})
        for _, forbidden in ipairs({ "/Users/", ".xmake", "homebrew", "/opt/homebrew", "/usr/local/" }) do
            if text:find(forbidden, 1, true) then
                raise("bundle file " .. file .. " refers to " .. forbidden)
            end
        end
    end
end

function assemble(target)
    local emulator_program = path.join(project.target("emulator"):targetdir(), "emulator")
    local build_folder = project.target("revenant-emulator"):targetdir()
    local application = path.join(build_folder, "RevenantEmulator.app")
    local contents = path.join(application, "Contents")
    local macos = path.join(contents, "MacOS")
    local helpers = path.join(contents, "Helpers")
    local resources = path.join(contents, "Resources")
    os.rm(application)
    os.mkdir(macos)
    os.mkdir(helpers)
    os.mkdir(resources)

    os.cp(path.join(project.target("RevenantEmulator"):targetdir(), "RevenantEmulator"), path.join(macos, "RevenantEmulator"))
    os.cp(path.join(build_folder, "revenant-session"), path.join(helpers, "revenant-session"))
    os.cp(path.join(build_folder, "revenant-emulator"), path.join(helpers, "revenant-emulator"))
    os.cp(emulator_program, path.join(helpers, "ilemu"))
    local searched = {}
    local emulator_folder = path.directory(emulator_program)
    table.insert(searched, emulator_folder)
    for _, directory in ipairs(rpath_directories(emulator_program)) do
        table.insert(searched, (directory:gsub("@executable_path", emulator_folder)))
    end
    local swiftshader = path.join(emulator_folder, "libvk_swiftshader.dylib")
    if os.isfile(swiftshader) then
        os.cp(swiftshader, path.join(helpers, "libvk_swiftshader.dylib"))
    end
    relocate(path.join(helpers, "ilemu"), searched, helpers)
    relocate(path.join(helpers, "revenant-session"), searched, helpers)
    relocate(path.join(helpers, "revenant-emulator"), searched, helpers)
    relocate(path.join(macos, "RevenantEmulator"), searched, helpers)

    local guest = target:pkg("emulator-guest-release")
    local libexec = path.join(guest:installdir(), "private", "var", "revenant", "libexec")
    for _, name in ipairs({ "revenant-installer", "revenant-sblaunch", "revenant-runner", "revenant-shot" }) do
        os.cp(path.join(libexec, name), path.join(helpers, name))
    end
    os.cp(path.join(guest:installdir(), "licenses", "LICENSE"), path.join(resources, "emulator-guest-LICENSE"))
    os.cp(path.join(path.join(target:pkg("firmware-tools"):installdir(), "bin"), "revenant-firmware"), path.join(helpers, "revenant-firmware"))

    local resource_folder = path.join(project.target("RevenantEmulator"):targetdir(), "Resources")
    for _, name in ipairs({ "Assets.car", "AppIcon.icns" }) do
        local source = path.join(resource_folder, name)
        if os.isfile(source) then
            os.cp(source, path.join(resources, name))
        end
    end

    io.writefile(path.join(contents, "Info.plist"), [[<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>CFBundleExecutable</key><string>RevenantEmulator</string>
    <key>CFBundleIconFile</key><string>AppIcon</string>
    <key>CFBundleIconName</key><string>AppIcon</string>
    <key>CFBundleIdentifier</key><string>]] .. bundle_identifier .. [[</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>CFBundleName</key><string>Revenant Emulator</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>1.0</string>
    <key>CFBundleVersion</key><string>1</string>
    <key>LSMinimumSystemVersion</key><string>]] .. minimum_system .. [[</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSPrincipalClass</key><string>NSApplication</string>
</dict>
</plist>
]])

    local entitlements = path.join(build_folder, "bundle-entitlements.plist")
    io.writefile(entitlements, [[<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>com.apple.security.cs.allow-jit</key><true/>
    <key>com.apple.security.cs.allow-unsigned-executable-memory</key><true/>
    <key>com.apple.security.cs.disable-library-validation</key><true/>
</dict>
</plist>
]])
    check_portable(helpers)
    check_portable(macos)
    local guest_helpers = { ["revenant-installer"] = true, ["revenant-sblaunch"] = true, ["revenant-runner"] = true, ["revenant-shot"] = true }
    for _, file in ipairs(os.files(path.join(helpers, "*"))) do
        if not guest_helpers[path.filename(file)] then
            os.vrunv("codesign", {"--force", "--sign", "-", "--entitlements", entitlements, file})
        end
    end
    os.vrunv("codesign", {"--force", "--sign", "-", "--entitlements", entitlements, path.join(macos, "RevenantEmulator")})
    os.vrunv("codesign", {"--force", "--sign", "-", application})
    cprint("${bright}bundle ok: %s", application)
end
