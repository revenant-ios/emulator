// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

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

final class NewSessionController: NSWindowController {
    private let defaults: Defaults
    private let onStarted: (SessionInfo) -> Void
    private let scroll = NSScrollView()
    private let list = NSStackView()
    private let addButton = NSButton(title: "Add Firmware…", target: nil, action: nil)
    private let cancelButton = NSButton(title: "Cancel", target: nil, action: nil)
    private let spinner = NSProgressIndicator()
    private let statusLabel = NSTextField(labelWithString: "")
    private var rows: [FirmwareRow] = []
    private var rowViews: [String: ReleaseRow] = [:]
    private var busy = false

    init(defaults: Defaults, onStarted: @escaping (SessionInfo) -> Void) {
        self.defaults = defaults
        self.onStarted = onStarted
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 460, height: 520),
                              styleMask: [.titled, .closable], backing: .buffered, defer: false)
        window.title = "New Session"
        window.isReleasedWhenClosed = false
        window.setContentSize(NSSize(width: 460, height: 520))
        super.init(window: window)
        buildInterface(in: window)
        load()
    }

    required init?(coder: NSCoder) {
        fatalError("NewSessionController is created in code only")
    }

    private func buildInterface(in window: NSWindow) {
        list.orientation = .vertical
        list.alignment = .width
        list.spacing = 6
        list.edgeInsets = NSEdgeInsets(top: 12, left: 16, bottom: 16, right: 16)
        list.translatesAutoresizingMaskIntoConstraints = false
        let document = NSView()
        document.addSubview(list)
        NSLayoutConstraint.activate([
            list.leadingAnchor.constraint(equalTo: document.leadingAnchor),
            list.trailingAnchor.constraint(equalTo: document.trailingAnchor),
            list.topAnchor.constraint(equalTo: document.topAnchor),
            list.bottomAnchor.constraint(equalTo: document.bottomAnchor),
        ])
        scroll.documentView = document
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        document.widthAnchor.constraint(equalTo: scroll.contentView.widthAnchor).isActive = true

        addButton.bezelStyle = .rounded
        addButton.target = self
        addButton.action = #selector(addFirmware(_:))
        cancelButton.bezelStyle = .rounded
        cancelButton.target = self
        cancelButton.action = #selector(cancel(_:))
        cancelButton.keyEquivalent = "\u{1b}"

        spinner.style = .spinning
        spinner.controlSize = .small
        spinner.isDisplayedWhenStopped = false
        statusLabel.font = .systemFont(ofSize: 12)
        statusLabel.textColor = .secondaryLabelColor
        statusLabel.lineBreakMode = .byTruncatingTail
        statusLabel.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

        let footer = NSStackView(views: [spinner, statusLabel, NSView(), addButton, cancelButton])
        footer.orientation = .horizontal
        footer.alignment = .centerY
        footer.spacing = 8
        footer.frame = NSRect(x: 0, y: 16, width: 460, height: 28)
        footer.autoresizingMask = [.width]

        let content = NSView(frame: NSRect(x: 0, y: 0, width: 460, height: 520))
        content.autoresizingMask = [.width, .height]
        scroll.frame = NSRect(x: 0, y: 56, width: 460, height: 464)
        scroll.autoresizingMask = [.width, .height]
        content.addSubview(scroll)
        content.addSubview(footer)
        window.contentView = content
        updateButtons()
    }

    private func load() {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { try Client.records("firmware").map { record -> FirmwareItem in
                guard let item = FirmwareItem(record) else {
                    throw ClientError(message: "The client library reported a firmware record that cannot be read.")
                }
                return item
            } }
            DispatchQueue.main.async { [weak self] in
                self?.apply(result)
            }
        }
    }

    func apply(_ result: Result<[FirmwareItem], Error>) {
        switch result {
        case .success(let items):
            rows = items.map { FirmwareRow($0) }
            rebuild()
        case .failure(let error):
            Problem.present(error, in: window)
        }
    }

    private func rebuild() {
        list.arrangedSubviews.forEach { $0.removeFromSuperview() }
        rowViews = [:]
        let grouped = Dictionary(grouping: rows, by: { $0.item.device })
        for device in grouped.keys.sorted() {
            let heading = NSTextField(labelWithString: DeviceNames.name(for: device))
            heading.font = .systemFont(ofSize: 13, weight: .semibold)
            heading.setAccessibilityLabel("\(DeviceNames.name(for: device)), \(device)")
            heading.toolTip = device
            list.addArrangedSubview(heading)
            list.setCustomSpacing(6, after: heading)
            let members = (grouped[device] ?? []).sorted {
                $0.item.release.localizedStandardCompare($1.item.release) == .orderedAscending
            }
            for row in members {
                let view = ReleaseRow(row: row)
                view.onStart = { [weak self] row in self?.start(row) }
                rowViews[row.item.rootfs] = view
                list.addArrangedSubview(view)
                requestSize(of: row)
            }
            list.setCustomSpacing(18, after: list.arrangedSubviews.last ?? heading)
        }
        statusLabel.stringValue = rows.isEmpty ? "No firmware is added yet." : ""
        updateButtons()
    }

    private func updateButtons() {
        addButton.isEnabled = !busy
        cancelButton.isEnabled = !busy
        rowViews.values.forEach { $0.setEnabled(!busy) }
    }

    private func setBusy(_ text: String) {
        busy = true
        statusLabel.stringValue = text
        spinner.startAnimation(nil)
        updateButtons()
    }

    private func setIdle(_ text: String = "") {
        busy = false
        statusLabel.stringValue = text
        spinner.stopAnimation(nil)
        updateButtons()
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
                    row.size = .failed(Problem(error).title)
                }
                self.rowViews[row.item.rootfs]?.update(row: row)
            }
        }
    }

    private func start(_ row: FirmwareRow) {
        guard !busy, row.item.state == .installed else { return }
        setBusy("Starting \(DeviceNames.name(for: row.item.device))…")
        let arguments: [String: Any] = [
            "device": row.item.device,
            "release": row.item.release,
            "rootfs": row.item.rootfs,
        ]
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { try Client.object("launch", arguments) }
            DispatchQueue.main.async { [weak self] in
                self?.finishStart(result)
            }
        }
    }

    private func finishStart(_ result: Result<[String: Any], Error>) {
        switch result {
        case .success(let reply):
            guard let session = SessionInfo(reply), let window, let parent = window.sheetParent else {
                setIdle()
                Problem.present(ClientError(message: "The session record cannot be read."), in: window)
                return
            }
            setIdle()
            parent.endSheet(window)
            onStarted(session)
        case .failure(let error):
            setIdle()
            Problem.present(error, in: window)
        }
    }

    @objc private func cancel(_ sender: Any?) {
        guard let window, let parent = window.sheetParent else { return }
        parent.endSheet(window)
    }

    @objc private func addFirmware(_ sender: Any?) {
        guard let window else { return }
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        panel.prompt = "Add"
        panel.message = "Choose the release folder that contains rootfs, for example iPhone4,1/6.1.3_10B329."
        panel.beginSheetModal(for: window) { [weak self] response in
            guard response == .OK, let url = panel.url else { return }
            self?.add(folder: url)
        }
    }

    private func add(folder: URL) {
        setBusy("Adding firmware…")
        let applicationFolder = defaults.applicationFirmwareFolder
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { try FirmwareImport.install(from: folder, into: applicationFolder) }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                switch result {
                case .success(let installed):
                    self.setIdle("Added \(DeviceNames.name(for: installed.device)) iOS \(installed.release).")
                    self.load()
                case .failure(let error):
                    self.setIdle()
                    Problem.present(error, in: self.window)
                }
            }
        }
    }
}

final class ReleaseRow: NSView {
    private(set) var row: FirmwareRow
    var onStart: ((FirmwareRow) -> Void)?
    private var enabledForStart = true
    private var hovering = false
    private let title = NSTextField(labelWithString: "")
    private let mark = NSImageView()
    private let state = NSTextField(labelWithString: "")
    private let size = NSTextField(labelWithString: "")

    init(row: FirmwareRow) {
        self.row = row
        super.init(frame: .zero)
        title.font = .systemFont(ofSize: 13)
        state.font = .systemFont(ofSize: 12)
        state.textColor = .secondaryLabelColor
        size.font = .systemFont(ofSize: 12)
        size.textColor = .secondaryLabelColor
        size.alignment = .right
        mark.symbolConfiguration = NSImage.SymbolConfiguration(pointSize: 12, weight: .regular)
        [title, mark, state, size].forEach { addSubview($0) }
        heightAnchor.constraint(equalToConstant: 34).isActive = true
        update(row: row)
    }

    required init?(coder: NSCoder) {
        fatalError("ReleaseRow is created in code only")
    }

    func update(row: FirmwareRow) {
        self.row = row
        let presentation = row.item.state.presentation
        title.stringValue = "iOS \(row.item.release)" + (row.item.build.isEmpty ? "" : " (\(row.item.build))")
        mark.image = NSImage(systemSymbolName: presentation.symbol, accessibilityDescription: presentation.text)
        state.stringValue = presentation.text
        switch row.size {
        case .unknown, .calculating: size.stringValue = "Calculating…"
        case .bytes(let bytes): size.stringValue = Format.size(bytes)
        case .failed(let message): size.stringValue = message
        }
        setAccessibilityElement(true)
        setAccessibilityLabel("iOS \(row.item.release), \(presentation.text), \(size.stringValue)")
        setAccessibilityRole(row.item.state == .installed ? .button : .group)
        needsLayout = true
        needsDisplay = true
    }

    func setEnabled(_ enabled: Bool) {
        enabledForStart = enabled
    }

    override func layout() {
        super.layout()
        title.frame = NSRect(x: 10, y: 8, width: 180, height: 18)
        mark.frame = NSRect(x: 196, y: 10, width: 14, height: 14)
        state.frame = NSRect(x: 216, y: 8, width: 140, height: 18)
        size.frame = NSRect(x: bounds.width - 170, y: 8, width: 160, height: 18)
    }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        trackingAreas.forEach { removeTrackingArea($0) }
        addTrackingArea(NSTrackingArea(rect: bounds, options: [.mouseEnteredAndExited, .activeInActiveApp, .inVisibleRect], owner: self, userInfo: nil))
    }

    override func mouseEntered(with event: NSEvent) {
        hovering = true
        needsDisplay = true
    }

    override func mouseExited(with event: NSEvent) {
        hovering = false
        needsDisplay = true
    }

    override func draw(_ dirtyRect: NSRect) {
        guard hovering, row.item.state == .installed else { return }
        NSColor.quaternaryLabelColor.setFill()
        NSBezierPath(roundedRect: bounds, xRadius: 6, yRadius: 6).fill()
    }

    override func mouseDown(with event: NSEvent) {
        guard enabledForStart, row.item.state == .installed else { return }
        onStart?(row)
    }
}

enum FirmwareImport {
    static func install(from folder: URL, into applicationFolder: String) throws -> FirmwareItem {
        let fileManager = FileManager.default
        let rootfs = folder.appendingPathComponent("rootfs", isDirectory: true)
        var isDirectory: ObjCBool = false
        guard fileManager.fileExists(atPath: rootfs.path, isDirectory: &isDirectory), isDirectory.boolValue else {
            throw ClientError(message: "That folder has no rootfs folder inside.")
        }
        let device = folder.deletingLastPathComponent().lastPathComponent
        guard device.range(of: #"^(iPhone|iPad|iPod)\d+,\d+$"#, options: .regularExpression) != nil else {
            throw ClientError(message: "The folder is not inside a device folder such as iPhone4,1.")
        }
        let name = folder.lastPathComponent
        let parts = name.split(separator: "_", maxSplits: 1).map(String.init)
        guard let release = parts.first, !release.isEmpty else {
            throw ClientError(message: "The folder name does not start with a release version.")
        }
        let versionPlist = rootfs.appendingPathComponent("System/Library/CoreServices/SystemVersion.plist")
        guard let plist = NSDictionary(contentsOf: versionPlist),
              let product = plist["ProductVersion"] as? String, product == release else {
            throw ClientError(message: "SystemVersion.plist does not match the release in the folder name.")
        }
        let destination = URL(fileURLWithPath: applicationFolder, isDirectory: true)
            .appendingPathComponent(device, isDirectory: true)
            .appendingPathComponent(name, isDirectory: true)
        if fileManager.fileExists(atPath: destination.path) {
            throw ClientError(message: "This firmware is already added.")
        }
        try fileManager.createDirectory(at: destination.deletingLastPathComponent(), withIntermediateDirectories: true)
        try fileManager.copyItem(at: folder, to: destination)
        return FirmwareItem(device: device, release: release, build: parts.count > 1 ? parts[1] : "",
                            rootfs: destination.appendingPathComponent("rootfs").path,
                            state: .installed, ownedByApplication: true)
    }
}
