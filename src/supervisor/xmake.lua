-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

target("revenant-session")
    set_kind("binary")
    add_files("supervisor.cpp", "frame_source.cpp")
    add_includedirs("include", {public = false})
    add_deps("emulator_session_protocol")
    add_packages("libpng")
