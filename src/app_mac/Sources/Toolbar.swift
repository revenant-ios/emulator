// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

struct ToolbarButton {
    let identifier: String
    let label: String
    let symbol: String
    let action: Selector
}

final class ToolbarSource: NSObject, NSToolbarDelegate {
    private let buttons: [ToolbarButton]
    private var items: [String: NSToolbarItem] = [:]
    weak var target: AnyObject?

    init(buttons: [ToolbarButton]) {
        self.buttons = buttons
    }

    func setEnabled(_ enabled: Bool, identifier: String) {
        items[identifier]?.isEnabled = enabled
    }

    func setAllEnabled(_ enabled: Bool) {
        for item in items.values {
            item.isEnabled = enabled
        }
    }

    func toolbarAllowedItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        buttons.map { NSToolbarItem.Identifier($0.identifier) }
    }

    func toolbarDefaultItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        buttons.map { NSToolbarItem.Identifier($0.identifier) }
    }

    func toolbar(_ toolbar: NSToolbar, itemForItemIdentifier itemIdentifier: NSToolbarItem.Identifier,
                 willBeInsertedIntoToolbar flag: Bool) -> NSToolbarItem? {
        guard let button = buttons.first(where: { $0.identifier == itemIdentifier.rawValue }) else { return nil }
        let item = NSToolbarItem(itemIdentifier: itemIdentifier)
        item.label = button.label
        item.paletteLabel = button.label
        item.toolTip = button.label
        item.image = NSImage(systemSymbolName: button.symbol, accessibilityDescription: button.label)
        item.target = target
        item.action = button.action
        items[button.identifier] = item
        return item
    }
}
