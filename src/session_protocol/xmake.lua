-- This Source Code Form is subject to the terms of the Mozilla Public
-- License, v. 2.0. If a copy of the MPL was not distributed with this
-- file, You can obtain one at https://mozilla.org/MPL/2.0/.

target("emulator_session_protocol")
    set_kind("static")
    add_files("json.cpp", "base64.cpp", "session_record.cpp", "session_registry.cpp")
