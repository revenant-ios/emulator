-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

target("RevenantEmulator")
    set_kind("binary")
    add_files("Sources/*.swift")
    add_frameworks("AppKit", "Foundation", "UniformTypeIdentifiers")
    add_deps("emulator_session_client")
    add_syslinks("c++")
    add_scflags("-swift-version", "5")
    add_scflags("-import-objc-header", path.join(os.scriptdir(), "Sources", "BridgingHeader.h"))
    after_load(function (target)
        for _, dir in ipairs(target:dep("emulator_session_client"):get("includedirs") or {}) do
            target:add("scflags", "-Xcc", "-I" .. dir)
        end
    end)
