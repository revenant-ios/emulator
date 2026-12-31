// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class SessionListController: NSWindowController, NSWindowDelegate, NSTableViewDataSource, NSTableViewDelegate {
    private let defaults: Defaults
    private let table = NSTableView()
    private let toolbarSource = ToolbarSource(buttons: [
        ToolbarButton(identifier: "new", label: "New Session", symbol: "plus", action: #selector(SessionListController.newSession(_:))),
        ToolbarButton(identifier: "open", label: "Open Session", symbol: "macwindow", action: #selector(SessionListController.openSelectedSession(_:))),
        ToolbarButton(identifier: "stop", label: "Stop Session", symbol: "stop.fill", action: #selector(SessionListController.stopSelectedSession(_:))),
    ])
    private var sessions: [SessionInfo] = []
    private var liveWindows: [String: LiveSessionController] = [:]
    private var newSessionController: NewSessionController?
    private var refreshing = false
    private var timer: Timer?

    private let columns: [(identifier: String, title: String, width: CGFloat)] = [
        ("device", "Device", 110),
        ("release", "Release", 90),
        ("uptime", "Uptime", 90),
        ("label", "Label", 240),
        ("id", "ID", 220),
    ]

    init(defaults: Defaults) {
        self.defaults = defaults
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 860, height: 480),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable],
                              backing: .buffered, defer: false)
        window.title = "Sessions"
        window.isReleasedWhenClosed = false
        window.setFrameAutosaveName("SessionList")
        super.init(window: window)
        window.delegate = self

        for column in columns {
            let tableColumn = NSTableColumn(identifier: NSUserInterfaceItemIdentifier(column.identifier))
            tableColumn.title = column.title
            tableColumn.width = column.width
            table.addTableColumn(tableColumn)
        }
        table.dataSource = self
        table.delegate = self
        table.usesAlternatingRowBackgroundColors = true
        table.doubleAction = #selector(openSelectedSession(_:))
        table.target = self
        table.setAccessibilityLabel("Sessions")

        let scroll = NSScrollView()
        scroll.documentView = table
        scroll.hasVerticalScroller = true
        window.contentView = scroll

        toolbarSource.target = self
        let toolbar = NSToolbar(identifier: "session-list")
        toolbar.delegate = toolbarSource
        toolbar.allowsUserCustomization = false
        window.toolbar = toolbar

        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in
            self?.refresh()
        }
    }

    required init?(coder: NSCoder) {
        fatalError("SessionListController is created in code only")
    }

    var selectedSession: SessionInfo? {
        let row = table.selectedRow
        return sessions.indices.contains(row) ? sessions[row] : nil
    }

    func refresh() {
        guard !refreshing else { return }
        refreshing = true
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.records("sessions") }
            DispatchQueue.main.async { [weak self] in
                self?.apply(result)
            }
        }
    }

    private func apply(_ result: Result<[[String: Any]], Error>) {
        refreshing = false
        switch result {
        case .success(let records):
            let selected = selectedSession?.id
            sessions = records.compactMap { SessionInfo($0) }
            table.reloadData()
            if let selected, let row = sessions.firstIndex(where: { $0.id == selected }) {
                table.selectRowIndexes(IndexSet(integer: row), byExtendingSelection: false)
            }
            window?.subtitle = sessions.isEmpty ? "No session is running" : "\(sessions.count) running"
        case .failure(let error):
            window?.subtitle = error.localizedDescription
        }
        updateToolbar()
    }

    private func updateToolbar() {
        let hasSelection = selectedSession != nil
        toolbarSource.setEnabled(hasSelection, identifier: "open")
        toolbarSource.setEnabled(hasSelection, identifier: "stop")
    }

    @objc func newSession(_ sender: Any?) {
        guard let window, newSessionController == nil else { return }
        let controller = NewSessionController(defaults: defaults) { [weak self] session in
            self?.open(session)
        }
        newSessionController = controller
        guard let sheet = controller.window else { return }
        window.beginSheet(sheet) { [weak self] _ in
            self?.newSessionController = nil
            self?.refresh()
        }
    }

    @objc func openSelectedSession(_ sender: Any?) {
        guard let session = selectedSession else { return }
        open(session)
    }

    private func open(_ session: SessionInfo) {
        if let existing = liveWindows[session.id] {
            existing.showWindow(nil)
            existing.window?.makeKeyAndOrderFront(nil)
            return
        }
        let controller = LiveSessionController(session: session, defaults: defaults) { [weak self] id in
            self?.liveWindows[id] = nil
        }
        liveWindows[session.id] = controller
        controller.showWindow(nil)
        controller.window?.makeKeyAndOrderFront(nil)
    }

    @objc func stopSelectedSession(_ sender: Any?) {
        guard let session = selectedSession, let window else { return }
        let alert = NSAlert()
        alert.messageText = "Stop the session \"\(session.displayName)\"?"
        alert.informativeText = "The emulated device stops. Its window stays open and shows that the session has ended. Other sessions are not affected."
        alert.addButton(withTitle: "Stop Session")
        alert.addButton(withTitle: "Cancel")
        alert.buttons[0].hasDestructiveAction = true
        alert.beginSheetModal(for: window) { [weak self] response in
            guard response == .alertFirstButtonReturn else { return }
            self?.stop(session)
        }
    }

    private func stop(_ session: SessionInfo) {
        window?.subtitle = "Stopping \(session.displayName)..."
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.object("stop", ["session": session.id, "timeout_ms": 60000]) }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                if case .failure(let error) = result {
                    self.window?.subtitle = error.localizedDescription
                }
                self.refresh()
            }
        }
    }

    func numberOfRows(in tableView: NSTableView) -> Int {
        sessions.count
    }

    func tableViewSelectionDidChange(_ notification: Notification) {
        updateToolbar()
    }

    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        guard let tableColumn, sessions.indices.contains(row) else { return nil }
        let session = sessions[row]
        let value: String
        switch tableColumn.identifier.rawValue {
        case "device": value = session.device
        case "release": value = session.release
        case "uptime": value = Format.uptime(since: session.startedMs)
        case "label": value = session.label
        case "id": value = session.id
        default: return nil
        }
        let identifier = NSUserInterfaceItemIdentifier("cell-" + tableColumn.identifier.rawValue)
        let field = tableView.makeView(withIdentifier: identifier, owner: self) as? NSTextField ?? NSTextField(labelWithString: "")
        field.identifier = identifier
        field.stringValue = value
        return field
    }
}
