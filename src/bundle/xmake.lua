-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

option("bundle_emulator")
    set_showmenu(true)
    set_description("The emulator program the application bundle carries as ilemu, with its libraries")
option_end()

target("RevenantEmulator.app")
    set_kind("phony")
    add_deps("RevenantEmulator", "revenant-session", "revenant-emulator")
    on_build(function (target)
        import("bundle")
        bundle.assemble(target)
    end)
