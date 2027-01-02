-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

import("core.base.global")

local recipe_path = "packages/i/iphoneos-firmware/xmake.lua"
local fields = {"url", "sha256", "rootfs", "rootfs_key", "kernelcache", "kernelcache_key", "kernelcache_iv"}

function recipe_file(toolchain)
    local addon = path.join(global.directory(), "addons", "toolchain", toolchain:sub(1, 8))
    return path.join(addon, recipe_path), addon
end

local function table_literal(text, file)
    local start, opening = text:find("local%s+firmwares%s*=%s*{")
    if not start then
        raise("firmware recipe: %s holds no `local firmwares = {` table", file)
    end
    local depth = 0
    local quote
    local index = opening
    while index <= #text do
        local character = text:sub(index, index)
        if quote then
            if character == "\\" then
                index = index + 1
            elseif character == quote then
                quote = nil
            end
        elseif character == "\"" or character == "'" then
            quote = character
        elseif character == "{" then
            depth = depth + 1
        elseif character == "}" then
            depth = depth - 1
            if depth == 0 then
                return text:sub(opening, index)
            end
        end
        index = index + 1
    end
    raise("firmware recipe: the `local firmwares` table of %s never closes", file)
end

local function device_of(part)
    local device = part:gsub("%.(%d+)$", ",%1")
    if not device:match("^%a+%d+,%d+$") then
        return nil
    end
    return device
end

local function c_string(text)
    return "\"" .. text:gsub("[\\\"]", "\\%0") .. "\""
end

function entries(toolchain)
    local file, addon = recipe_file(toolchain)
    if not os.isfile(file) then
        raise("firmware recipe: %s is missing; the pinned toolchain addon is not installed in %s, run `xmake f -P . -c` to install it", file, addon)
    end
    local literal = table_literal(io.readfile(file), file)
    local table_value = literal:deserialize()
    if type(table_value) ~= "table" then
        raise("firmware recipe: the table of %s does not evaluate", file)
    end
    local keys = {}
    for key in pairs(table_value) do
        table.insert(keys, key)
    end
    table.sort(keys)
    local result = {}
    for _, key in ipairs(keys) do
        local release, part = key:match("^([^+]+)%+(.+)$")
        local device = part and device_of(part)
        if not release or not device then
            raise("firmware recipe: the key %s names no release and device, as in 6.1.3+iPhone4.1", key)
        end
        local value = table_value[key]
        local entry = { release = release, device = device }
        for _, field in ipairs(fields) do
            if type(value[field]) ~= "string" or value[field] == "" then
                raise("firmware recipe: %s has no %s", key, field)
            end
            entry[field] = value[field]
        end
        table.insert(result, entry)
    end
    return result, file
end

function generate(output, toolchain)
    local recipes, file = entries(toolchain)
    local lines = {
        "#include \"session_client/firmware_recipe.hpp\"",
        "",
        "namespace emulator::client {",
        "",
        "const std::vector<FirmwareRecipe>& firmware_recipes()",
        "{",
        "    static const std::vector<FirmwareRecipe> recipes {",
    }
    for _, entry in ipairs(recipes) do
        table.insert(lines, "        FirmwareRecipe {")
        table.insert(lines, "            .device = " .. c_string(entry.device) .. ",")
        table.insert(lines, "            .release = " .. c_string(entry.release) .. ",")
        for _, field in ipairs(fields) do
            table.insert(lines, "            ." .. field .. " = " .. c_string(entry[field]) .. ",")
        end
        table.insert(lines, "        },")
    end
    for _, text in ipairs({
        "    };",
        "    return recipes;",
        "}",
        "",
        "}",
        "",
    }) do
        table.insert(lines, text)
    end
    local text = table.concat(lines, "\n")
    os.mkdir(path.directory(output))
    if not os.isfile(output) or io.readfile(output) ~= text then
        io.writefile(output, text)
    end
    return output, #recipes, file
end
