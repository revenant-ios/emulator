// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class ProcessesController: NSWindowController, NSTableViewDataSource, NSTableViewDelegate {
    private weak var live: LiveSessionController?
    private let filterField = NSSearchField()
    private let table = NSTableView()
    private let statusLabel = NSTextField(labelWithString: "Loading...")
    private var lines: [String] = []

    init(live: LiveSessionController) {
        self.live = live
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 560, height: 420),
                              styleMask: [.titled, .resizable], backing: .buffered, defer: false)
        window.title = "Processes"
        window.isReleasedWhenClosed = false
        super.init(window: window)

        filterField.placeholderString = "Name or pid"
        filterField.target = self
        filterField.action = #selector(filterChanged(_:))
        filterField.setAccessibilityLabel("Filter processes")

        let column = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("process"))
        column.title = "Process"
        column.width = 520
        table.addTableColumn(column)
        table.dataSource = self
        table.delegate = self
        table.headerView = nil
        table.setAccessibilityLabel("Processes")

        let scroll = NSScrollView()
        scroll.documentView = table
        scroll.hasVerticalScroller = true

        let refresh = NSButton(title: "Refresh", target: self, action: #selector(refreshPressed(_:)))
        refresh.keyEquivalent = "r"
        let done = NSButton(title: "Done", target: self, action: #selector(donePressed(_:)))
        done.keyEquivalent = "\r"
        let buttons = NSStackView(views: [statusLabel, NSView(), refresh, done])
        buttons.orientation = .horizontal

        let stack = NSStackView(views: [filterField, scroll, buttons])
        stack.orientation = .vertical
        stack.alignment = .width
        stack.spacing = 10
        stack.edgeInsets = NSEdgeInsets(top: 14, left: 14, bottom: 14, right: 14)
        window.contentView = stack
        scroll.heightAnchor.constraint(greaterThanOrEqualToConstant: 280).isActive = true
    }

    required init?(coder: NSCoder) {
        fatalError("ProcessesController is created in code only")
    }

    func load() {
        let filter = filterField.stringValue
        statusLabel.stringValue = "Loading..."
        live?.execute("processes", filter.isEmpty ? [:] : ["filter": filter]) { [weak self] result in
            guard let self else { return }
            switch result {
            case .success(let reply):
                self.lines = reply.strings("records")
                self.statusLabel.stringValue = "\(self.lines.count) processes"
            case .failure(let error):
                self.lines = []
                self.statusLabel.stringValue = error.localizedDescription
            }
            self.table.reloadData()
        }
    }

    @objc private func filterChanged(_ sender: Any?) {
        load()
    }

    @objc private func refreshPressed(_ sender: Any?) {
        load()
    }

    @objc private func donePressed(_ sender: Any?) {
        guard let window, let parent = window.sheetParent else { return }
        parent.endSheet(window)
    }

    func numberOfRows(in tableView: NSTableView) -> Int {
        lines.count
    }

    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        guard lines.indices.contains(row) else { return nil }
        let field = NSTextField(labelWithString: lines[row])
        field.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
        field.lineBreakMode = .byTruncatingTail
        return field
    }
}
