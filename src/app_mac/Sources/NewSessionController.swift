// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class DeviceGroup {
    let device: String
    let rows: [FirmwareRow]

    init(device: String, rows: [FirmwareRow]) {
        self.device = device
        self.rows = rows
    }
}

enum SizeState {
    case unknown
    case calculating
    case bytes(UInt64)
    case failed(String)
}

final class FirmwareRow {
    let item: FirmwareItem
    var size = SizeState.unknown

    init(_ item: FirmwareItem) {
        self.item = item
    }
}

final class NewSessionController: NSWindowController, NSOutlineViewDataSource, NSOutlineViewDelegate {
    private let defaults: Defaults
    private let onStarted: (SessionInfo) -> Void
    private let outline = NSOutlineView()
    private let labelField = NSTextField()
    private let devicePopup = NSPopUpButton(frame: .zero, pullsDown: false)
    private let chooseButton = NSButton(title: "Choose Folder...", target: nil, action: nil)
    private let startButton = NSButton(title: "Start Session", target: nil, action: nil)
    private let cancelButton = NSButton(title: "Cancel", target: nil, action: nil)
    private let spinner = NSProgressIndicator()
    private let statusLabel = NSTextField(labelWithString: "Loading firmware...")
    private var firmwareGroups: [DeviceGroup] = []
    private var chosenGroup: DeviceGroup?
    private var starting = false

    init(defaults: Defaults, onStarted: @escaping (SessionInfo) -> Void) {
        self.defaults = defaults
        self.onStarted = onStarted
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 600, height: 470),
                              styleMask: [.titled, .resizable], backing: .buffered, defer: false)
        window.title = "New Session"
        window.isReleasedWhenClosed = false
        super.init(window: window)
        buildInterface(in: window)
        load()
    }

    required init?(coder: NSCoder) {
        fatalError("NewSessionController is created in code only")
    }

    private func buildInterface(in window: NSWindow) {
        let firmwareColumn = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("firmware"))
        firmwareColumn.title = "Firmware"
        firmwareColumn.width = 330
        let sizeColumn = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("size"))
        sizeColumn.title = "Size on Disk"
        sizeColumn.width = 130
        outline.addTableColumn(firmwareColumn)
        outline.addTableColumn(sizeColumn)
        outline.outlineTableColumn = firmwareColumn
        outline.dataSource = self
        outline.delegate = self
        outline.style = .plain
        outline.usesAutomaticRowHeights = false
        outline.rowHeight = 24
        outline.target = self
        outline.doubleAction = #selector(startPressed(_:))
        outline.setAccessibilityLabel("Installed firmware by device")

        let outlineScroll = NSScrollView()
        outlineScroll.documentView = outline
        outlineScroll.hasVerticalScroller = true
        outlineScroll.heightAnchor.constraint(equalToConstant: 270).isActive = true

        labelField.placeholderString = "Optional label"
        labelField.setAccessibilityLabel("Session label")
        let labelRow = NSStackView(views: [NSTextField(labelWithString: "Label:"), labelField])
        labelRow.orientation = .horizontal

        devicePopup.setAccessibilityLabel("Device for a chosen folder")
        chooseButton.target = self
        chooseButton.action = #selector(chooseFolder(_:))
        let deviceRow = NSStackView(views: [NSTextField(labelWithString: "Device for a chosen folder:"), devicePopup, chooseButton])
        deviceRow.orientation = .horizontal

        spinner.style = .spinning
        spinner.controlSize = .small
        spinner.isDisplayedWhenStopped = false
        statusLabel.lineBreakMode = .byWordWrapping
        statusLabel.maximumNumberOfLines = 3
        statusLabel.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        let statusRow = NSStackView(views: [spinner, statusLabel])
        statusRow.orientation = .horizontal

        startButton.target = self
        startButton.action = #selector(startPressed(_:))
        startButton.keyEquivalent = "\r"
        cancelButton.target = self
        cancelButton.action = #selector(cancelPressed(_:))
        cancelButton.keyEquivalent = "\u{1b}"
        let buttonRow = NSStackView(views: [NSView(), cancelButton, startButton])
        buttonRow.orientation = .horizontal

        let stack = NSStackView(views: [labelRow, outlineScroll, deviceRow, statusRow, buttonRow])
        stack.orientation = .vertical
        stack.alignment = .width
        stack.spacing = 12
        stack.edgeInsets = NSEdgeInsets(top: 16, left: 16, bottom: 16, right: 16)
        window.contentView = stack
        updateButtons()
    }

    private func load() {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let firmware = Result { try Client.records("firmware").map { record -> FirmwareItem in
                guard let item = FirmwareItem(record) else {
                    throw ClientError(message: "The client library reported a firmware record that cannot be read.")
                }
                return item
            } }
            let devices = Result { try Client.strings("devices") }
            DispatchQueue.main.async { [weak self] in
                self?.apply(firmware: firmware, devices: devices)
            }
        }
    }

    private func apply(firmware: Result<[FirmwareItem], Error>, devices: Result<[String], Error>) {
        switch firmware {
        case .success(let items):
            let grouped = Dictionary(grouping: items, by: { $0.device })
            firmwareGroups = grouped.keys.sorted().map { device in
                let rows = (grouped[device] ?? [])
                    .sorted { $0.release.localizedStandardCompare($1.release) == .orderedAscending }
                    .map { FirmwareRow($0) }
                return DeviceGroup(device: device, rows: rows)
            }
            outline.reloadData()
            outline.expandItem(nil, expandChildren: true)
            statusLabel.stringValue = items.isEmpty ? "No firmware is installed. Choose a folder with a root filesystem." : ""
        case .failure(let error):
            statusLabel.stringValue = error.localizedDescription
        }
        switch devices {
        case .success(let names):
            devicePopup.removeAllItems()
            devicePopup.addItems(withTitles: names.sorted())
        case .failure(let error):
            statusLabel.stringValue = error.localizedDescription
        }
        updateButtons()
    }

    private var displayedGroups: [DeviceGroup] {
        firmwareGroups + (chosenGroup.map { [$0] } ?? [])
    }

    private var selectedRow: FirmwareRow? {
        outline.item(atRow: outline.selectedRow) as? FirmwareRow
    }

    private func updateButtons() {
        startButton.isEnabled = !starting && selectedRow?.item.state == .installed
        chooseButton.isEnabled = !starting && devicePopup.selectedItem != nil
        cancelButton.isEnabled = !starting
    }

    private func setStatus(_ text: String, busy: Bool) {
        statusLabel.stringValue = text
        busy ? spinner.startAnimation(nil) : spinner.stopAnimation(nil)
    }

    @objc private func chooseFolder(_ sender: Any?) {
        guard let window, let device = devicePopup.titleOfSelectedItem else { return }
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        panel.prompt = "Choose"
        panel.message = "Choose a folder that contains a root filesystem for \(device)."
        panel.beginSheetModal(for: window) { [weak self] response in
            guard response == .OK, let url = panel.url else { return }
            self?.addChosenFolder(url, device: device)
        }
    }

    private func addChosenFolder(_ url: URL, device: String) {
        let item = FirmwareItem(device: device, release: url.lastPathComponent, build: "", rootfs: url.path,
                                state: .installed, ownedByApplication: false)
        chosenGroup = DeviceGroup(device: "Chosen folder", rows: [FirmwareRow(item)])
        outline.reloadData()
        outline.expandItem(nil, expandChildren: true)
        updateButtons()
    }

    @objc private func startPressed(_ sender: Any?) {
        guard let row = selectedRow, row.item.state == .installed, !starting else { return }
        starting = true
        setStatus("Starting...", busy: true)
        updateButtons()
        let arguments: [String: Any] = [
            "device": row.item.device,
            "release": row.item.release,
            "rootfs": row.item.rootfs,
            "label": labelField.stringValue,
        ]
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { try Client.object("launch", arguments) }
            DispatchQueue.main.async { [weak self] in
                self?.finishStart(result)
            }
        }
    }

    private func finishStart(_ result: Result<[String: Any], Error>) {
        starting = false
        switch result {
        case .success(let reply):
            guard let session = SessionInfo(reply), let window, let parent = window.sheetParent else {
                setStatus("The session started, but its record cannot be read.", busy: false)
                updateButtons()
                return
            }
            parent.endSheet(window)
            onStarted(session)
        case .failure(let error):
            setStatus("Failed: \(error.localizedDescription)", busy: false)
            updateButtons()
        }
    }

    @objc private func cancelPressed(_ sender: Any?) {
        guard let window, let parent = window.sheetParent else { return }
        parent.endSheet(window)
    }

    private func requestSize(of row: FirmwareRow) {
        guard case .unknown = row.size else { return }
        row.size = .calculating
        let path = row.item.rootfs
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.object("folder_bytes", ["path": path]).number("bytes") }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                switch result {
                case .success(let bytes):
                    row.size = .bytes(UInt64(bytes ?? 0))
                case .failure(let error):
                    row.size = .failed(error.localizedDescription)
                }
                let index = self.outline.row(forItem: row)
                if index >= 0 {
                    self.outline.reloadData(forRowIndexes: IndexSet(integer: index), columnIndexes: IndexSet(integersIn: 0..<2))
                }
            }
        }
    }

    private func sizeText(_ row: FirmwareRow) -> String {
        switch row.size {
        case .unknown: return ""
        case .calculating: return "Calculating..."
        case .bytes(let bytes): return Format.size(bytes)
        case .failed(let message): return "Unavailable: \(message)"
        }
    }

    func outlineView(_ outlineView: NSOutlineView, numberOfChildrenOfItem item: Any?) -> Int {
        if let group = item as? DeviceGroup { return group.rows.count }
        return item == nil ? displayedGroups.count : 0
    }

    func outlineView(_ outlineView: NSOutlineView, child index: Int, ofItem item: Any?) -> Any {
        if let group = item as? DeviceGroup { return group.rows[index] }
        return displayedGroups[index]
    }

    func outlineView(_ outlineView: NSOutlineView, isItemExpandable item: Any) -> Bool {
        item is DeviceGroup
    }

    func outlineView(_ outlineView: NSOutlineView, isGroupItem item: Any) -> Bool {
        item is DeviceGroup
    }

    func outlineView(_ outlineView: NSOutlineView, shouldSelectItem item: Any) -> Bool {
        item is FirmwareRow
    }

    func outlineViewSelectionDidChange(_ notification: Notification) {
        updateButtons()
    }

    func outlineView(_ outlineView: NSOutlineView, heightOfRowByItem item: Any) -> CGFloat {
        item is DeviceGroup ? 26 : 22
    }

    func outlineView(_ outlineView: NSOutlineView, viewFor tableColumn: NSTableColumn?, item: Any) -> NSView? {
        if let group = item as? DeviceGroup {
            guard tableColumn == nil || tableColumn?.identifier.rawValue == "firmware" else { return nil }
            return groupCell(for: group)
        }
        guard let tableColumn else { return nil }
        guard let row = item as? FirmwareRow else { return nil }
        if tableColumn.identifier.rawValue == "size" {
            requestSize(of: row)
            let cell = NSTableCellView()
            let label = NSTextField(labelWithString: sizeText(row))
            label.translatesAutoresizingMaskIntoConstraints = false
            label.setAccessibilityLabel("Size on disk, \(sizeText(row))")
            cell.addSubview(label)
            cell.textField = label
            NSLayoutConstraint.activate([
                label.leadingAnchor.constraint(equalTo: cell.leadingAnchor, constant: 2),
                label.centerYAnchor.constraint(equalTo: cell.centerYAnchor),
            ])
            return cell
        }
        return firmwareCell(for: row)
    }

    private func groupCell(for group: DeviceGroup) -> NSView {
        let cell = NSTableCellView()
        let text = NSTextField(labelWithString: group.device)
        text.font = .boldSystemFont(ofSize: NSFont.systemFontSize)
        text.translatesAutoresizingMaskIntoConstraints = false
        cell.addSubview(text)
        cell.textField = text
        cell.setAccessibilityLabel("Device \(group.device)")
        NSLayoutConstraint.activate([
            text.leadingAnchor.constraint(equalTo: cell.leadingAnchor, constant: 2),
            text.centerYAnchor.constraint(equalTo: cell.centerYAnchor),
            text.trailingAnchor.constraint(lessThanOrEqualTo: cell.trailingAnchor),
        ])
        return cell
    }

    private func firmwareCell(for row: FirmwareRow) -> NSView {
        let presentation = row.item.state.presentation
        let cell = NSTableCellView()
        let image = NSImageView()
        image.image = NSImage(systemSymbolName: presentation.symbol, accessibilityDescription: presentation.text)
        image.setAccessibilityLabel(presentation.text)
        let text = NSTextField(labelWithString: row.item.build.isEmpty ? row.item.release : "\(row.item.release) (\(row.item.build))")
        let stack = NSStackView(views: [image, text])
        stack.orientation = .horizontal
        stack.spacing = 6
        stack.translatesAutoresizingMaskIntoConstraints = false
        cell.addSubview(stack)
        cell.imageView = image
        cell.textField = text
        cell.toolTip = presentation.text
        cell.setAccessibilityLabel("\(row.item.release), \(presentation.text)")
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: cell.leadingAnchor, constant: 2),
            stack.centerYAnchor.constraint(equalTo: cell.centerYAnchor),
            stack.trailingAnchor.constraint(lessThanOrEqualTo: cell.trailingAnchor),
        ])
        return cell
    }
}
