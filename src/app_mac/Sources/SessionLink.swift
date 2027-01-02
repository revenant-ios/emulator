// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Foundation

enum SessionLink {
    static func ended(_ type: String?) -> Bool {
        type == "bye"
    }

    static func interrupted(_ type: String?) -> Bool {
        type == "closed"
    }

    static func gone(_ id: String, calls: EmulatorCalls, processAlive: (pid_t) -> Bool = SessionLink.processAlive) -> Bool {
        let records: [[String: Any]]
        do {
            records = try calls.records("sessions")
        } catch {
            return false
        }
        guard let record = records.first(where: { $0.text("id") == id }) else { return true }
        guard let number = record.number("pid"), number >= 1 else { return true }
        return !processAlive(pid_t(number))
    }

    static func processAlive(_ pid: pid_t) -> Bool {
        kill(pid, 0) == 0 || errno == EPERM
    }
}
