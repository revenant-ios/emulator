// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Foundation

enum DeviceNames {
    private static let names: [String: String] = [
        "iPhone1,1": "iPhone 2G",
        "iPhone1,2": "iPhone 3G",
        "iPhone2,1": "iPhone 3GS",
        "iPhone3,1": "iPhone 4",
        "iPhone3,2": "iPhone 4",
        "iPhone3,3": "iPhone 4",
        "iPhone4,1": "iPhone 4S",
        "iPhone5,1": "iPhone 5",
        "iPhone5,2": "iPhone 5",
        "iPhone5,3": "iPhone 5c",
        "iPhone5,4": "iPhone 5c",
        "iPhone6,1": "iPhone 5s",
        "iPhone6,2": "iPhone 5s",
        "iPod1,1": "iPod touch",
        "iPod2,1": "iPod touch 2",
        "iPod3,1": "iPod touch 3",
        "iPod4,1": "iPod touch 4",
        "iPad1,1": "iPad",
        "iPad2,1": "iPad 2",
        "iPad2,2": "iPad 2",
        "iPad2,3": "iPad 2",
        "iPad2,4": "iPad 2",
    ]

    static func name(for identifier: String) -> String {
        names[identifier] ?? identifier
    }

    static func isTablet(_ identifier: String) -> Bool {
        identifier.hasPrefix("iPad")
    }
}
