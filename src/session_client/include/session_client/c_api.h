// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Call the session client library from other languages with JSON in and JSON out.

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

char* rc_call(const char* function, const char* arguments_json);
void rc_free(char* text);

#ifdef __cplusplus
}
#endif
