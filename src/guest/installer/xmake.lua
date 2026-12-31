-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.
set_project("revenantinstaller")
set_version("0.1")
local REVENANT = os.getenv("REVENANT_REPO")
if not REVENANT then
    raise("REVENANT_REPO must name a revenant checkout")
end
REVENANT = path.absolute(REVENANT)
set_config("apple_minimum", "6.1.3")
includes(path.join(REVENANT, "pin.lua"))
set_allowedplats("iphoneos")
set_allowedarchs("iphoneos|armv7")
set_defaultplat("iphoneos")
set_defaultarchs("iphoneos|armv7")

target("revenant-installer")
    add_rules("revenant::daemon")
    add_files("main.m")
    add_frameworks("CoreFoundation", "Foundation")
    set_values("revenant.entitlements", "revenant-installer.entitlements")
