// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Foundation

enum DeviceNames {
    private static var entries: [String: (name: String, family: String)] = [:]

    static func load() throws {
        let records = try Client.records("device_names")
        entries = Dictionary(records.compactMap { record -> (String, (name: String, family: String))? in
            guard let identifier = record.text("identifier"), let name = record.text("name") else { return nil }
            return (identifier, (name, record.text("family") ?? ""))
        }, uniquingKeysWith: { first, _ in first })
    }

    static func name(for identifier: String) -> String {
        entries[identifier]?.name ?? identifier
    }

    static func isTablet(_ identifier: String) -> Bool {
        if let entry = entries[identifier] {
            return entry.family == "iPad"
        }
        return identifier.hasPrefix("iPad")
    }
}
