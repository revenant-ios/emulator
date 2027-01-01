-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

target("RevenantEmulator.app")
    set_kind("phony")
    add_deps("emulator", "RevenantEmulator", "revenant-session", "revenant-emulator")
    add_packages("emulator-guest-release")
    on_build(function (target)
        import("bundle")
        bundle.assemble(target)
    end)
