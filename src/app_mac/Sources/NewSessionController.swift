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
    private(set) var item: FirmwareItem
    var size = SizeState.unknown

    init(_ item: FirmwareItem) {
        self.item = item
    }

    var key: String {
        "\(item.device)/\(item.release)"
    }

    func update(_ item: FirmwareItem) {
        self.item = item
    }
}

final class ReleaseList: NSView {
    override var isFlipped: Bool { true }
    private(set) var contentHeight: CGFloat = 0
    private var sections: [(heading: NSTextField, rows: [ReleaseRow])] = []
    private let headingHeight: CGFloat = 18
    private let rowHeight: CGFloat = 30
    private let sectionGap: CGFloat = 12

    func setSections(_ groups: [(title: String, rows: [ReleaseRow])]) {
        subviews.forEach { $0.removeFromSuperview() }
        sections = groups.map { group in
            let heading = NSTextField(labelWithString: group.title)
            heading.font = .systemFont(ofSize: 13, weight: .semibold)
            addSubview(heading)
            group.rows.forEach { addSubview($0) }
            return (heading, group.rows)
        }
        relayout()
    }

    override func setFrameSize(_ newSize: NSSize) {
        super.setFrameSize(newSize)
        relayout()
    }

    private func relayout() {
        var y: CGFloat = 12
        for section in sections {
            section.heading.frame = NSRect(x: 16, y: y, width: bounds.width - 32, height: headingHeight)
            y += headingHeight + 2
            for row in section.rows {
                row.frame = NSRect(x: 8, y: y, width: bounds.width - 16, height: rowHeight)
                y += rowHeight
            }
            y += sectionGap
        }
        contentHeight = y + 4
        if abs(frame.height - contentHeight) > 0.5 {
            frame.size.height = contentHeight
        }
    }
}

final class NewSessionController: NSWindowController {
    private static let footerHeight: CGFloat = 56
    private static let width: CGFloat = 460
    private static let minimumHeight: CGFloat = 160
    private static let maximumHeight: CGFloat = 560

    private let defaults: Defaults
    private let onStarted: (SessionInfo) -> Void
    private let scroll = NSScrollView()
    private let list = ReleaseList()
    private let addButton = NSButton(title: "Add Firmware…", target: nil, action: nil)
    private let cancelButton = NSButton(title: "Cancel", target: nil, action: nil)
    private let spinner = NSProgressIndicator()
    private let statusLabel = NSTextField(labelWithString: "")
    private var rows: [FirmwareRow] = []
    private var rowViews: [String: ReleaseRow] = [:]
    private var watched: Set<String> = []
    private var pollTimer: Timer?
    private var busy = false

    init(defaults: Defaults, onStarted: @escaping (SessionInfo) -> Void) {
        self.defaults = defaults
        self.onStarted = onStarted
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: Self.width, height: 300),
                              styleMask: [.titled, .closable], backing: .buffered, defer: false)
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
        let content = NSView(frame: NSRect(x: 0, y: 0, width: Self.width, height: 300))
        content.autoresizingMask = [.width, .height]

        scroll.frame = NSRect(x: 0, y: Self.footerHeight, width: Self.width, height: 300 - Self.footerHeight)
        scroll.autoresizingMask = [.width, .height]
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        scroll.documentView = list
        list.frame = NSRect(x: 0, y: 0, width: Self.width, height: 0)
        list.followWidth(of: scroll.contentView) {}
        scroll.setAccessibilityLabel("Firmware by device")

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

        let footer = NSView(frame: NSRect(x: 16, y: 16, width: Self.width - 32, height: 28))
        footer.autoresizingMask = [.width]
        addButton.sizeToFit()
        cancelButton.sizeToFit()
        addButton.frame.origin = NSPoint(x: 0, y: 2)
        addButton.autoresizingMask = [.maxXMargin]
        cancelButton.frame.origin = NSPoint(x: footer.bounds.width - cancelButton.frame.width, y: 2)
        cancelButton.autoresizingMask = [.minXMargin]
        spinner.frame = NSRect(x: addButton.frame.maxX + 12, y: 6, width: 16, height: 16)
        statusLabel.frame = NSRect(x: spinner.frame.maxX + 6, y: 5, width: cancelButton.frame.minX - spinner.frame.maxX - 18, height: 18)
        statusLabel.autoresizingMask = [.width]
        [addButton, spinner, statusLabel, cancelButton].forEach { footer.addSubview($0) }

        content.addSubview(scroll)
        content.addSubview(footer)
        window.contentView = content
        updateButtons()
    }

    private func load() {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let folder = self?.defaults.applicationFirmwareFolder ?? ""
            let result = Result { try Client.records("firmware", ["application_folder": folder]).map { record -> FirmwareItem in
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
        rowViews = [:]
        let grouped = Dictionary(grouping: rows, by: { $0.item.device })
        var sections: [(title: String, rows: [ReleaseRow])] = []
        for device in grouped.keys.sorted() {
            let members = (grouped[device] ?? []).sorted {
                $0.item.release.localizedStandardCompare($1.item.release) == .orderedAscending
            }
            let views: [ReleaseRow] = members.map { row in
                let view = ReleaseRow(row: row)
                view.onStart = { [weak self] row in self?.start(row) }
                view.onDownload = { [weak self] row in self?.download(row) }
                view.onCancel = { [weak self] row in self?.cancelDownload(row) }
                rowViews[row.key] = view
                if case .installed = row.item.state {
                    requestSize(of: row)
                }
                return view
            }
            sections.append((DeviceNames.name(for: device), views))
        }
        list.setSections(sections)
        statusLabel.stringValue = rows.isEmpty ? "No firmware is added yet." : ""
        resizeToContent()
        updateButtons()
    }

    private func resizeToContent() {
        let height = min(max(list.contentHeight + Self.footerHeight, Self.minimumHeight), Self.maximumHeight)
        window?.setContentSize(NSSize(width: Self.width, height: height))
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
                self.rowViews[row.key]?.update(row: row)
            }
        }
    }

    private func start(_ row: FirmwareRow) {
        guard !busy, row.item.state == .installed, row.item.startable else { return }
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

    private func download(_ row: FirmwareRow) {
        guard !busy, row.item.state == .notDownloaded else { return }
        let key = row.key
        watched.insert(key)
        row.update(row.item.with(state: .downloading(progress: 0)))
        rowViews[key]?.update(row: row)
        let arguments: [String: Any] = [
            "device": row.item.device,
            "release": row.item.release,
            "application_folder": defaults.applicationFirmwareFolder,
        ]
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { try Client.object("firmware_download", arguments) }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                switch result {
                case .success:
                    self.startPolling()
                case .failure(let error):
                    self.watched.remove(key)
                    self.load()
                    Problem.present(error, in: self.window)
                }
            }
        }
    }

    private func cancelDownload(_ row: FirmwareRow) {
        let arguments: [String: Any] = ["device": row.item.device, "release": row.item.release]
        DispatchQueue.global(qos: .userInitiated).async {
            _ = Result { try Client.object("firmware_download_cancel", arguments) }
        }
    }

    private func startPolling() {
        guard pollTimer == nil else { return }
        pollTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            self?.pollDownloads()
        }
    }

    private func stopPolling() {
        pollTimer?.invalidate()
        pollTimer = nil
    }

    private func pollDownloads() {
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.records("firmware_download_status") }
            DispatchQueue.main.async { [weak self] in
                self?.applyDownloads(result)
            }
        }
    }

    private func applyDownloads(_ result: Result<[[String: Any]], Error>) {
        let jobs: [[String: Any]]
        switch result {
        case .success(let reply):
            jobs = reply
        case .failure(let error):
            watched.removeAll()
            stopPolling()
            Problem.present(error, in: window)
            return
        }
        var finished: [(key: String, status: String, message: String)] = []
        for job in jobs {
            guard let device = job.text("device"), let release = job.text("release"), let status = job.text("status") else {
                continue
            }
            let key = "\(device)/\(release)"
            guard watched.contains(key) else { continue }
            if status == "running" {
                let total = job.number("bytes_total") ?? 0
                let done = job.number("bytes_done") ?? 0
                if let row = rows.first(where: { $0.key == key }) {
                    row.update(row.item.with(state: .downloading(progress: total > 0 ? min(done / total, 1) : 0)))
                    rowViews[key]?.update(row: row)
                }
            } else {
                finished.append((key, status, job.text("message") ?? ""))
            }
        }
        for item in finished {
            watched.remove(item.key)
            switch item.status {
            case "installed":
                setIdle("Downloaded \(item.key.replacingOccurrences(of: "/", with: " iOS ")).")
            case "cancelled":
                setIdle("The download was cancelled. The partial file is kept.")
            default:
                setIdle()
                Problem.present(ClientError(message: item.message), in: window)
            }
        }
        if !finished.isEmpty {
            load()
        }
        if watched.isEmpty {
            stopPolling()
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
    var onDownload: ((FirmwareRow) -> Void)?
    var onCancel: ((FirmwareRow) -> Void)?
    private var enabledForStart = true
    private var hovering = false
    private let title = NSTextField(labelWithString: "")
    private let mark = NSImageView()
    private let size = NSTextField(labelWithString: "")
    private let cancelButton = NSButton(title: "Cancel", target: nil, action: nil)

    init(row: FirmwareRow) {
        self.row = row
        super.init(frame: .zero)
        title.font = .systemFont(ofSize: 13)
        size.font = .systemFont(ofSize: 12)
        size.textColor = .secondaryLabelColor
        size.alignment = .right
        mark.symbolConfiguration = NSImage.SymbolConfiguration(pointSize: 12, weight: .regular)
        cancelButton.bezelStyle = .rounded
        cancelButton.controlSize = .small
        cancelButton.target = self
        cancelButton.action = #selector(cancelTapped(_:))
        cancelButton.isHidden = true
        [title, mark, size, cancelButton].forEach { addSubview($0) }
        update(row: row)
    }

    required init?(coder: NSCoder) {
        fatalError("ReleaseRow is created in code only")
    }

    private var startable: Bool {
        row.item.state == .installed && row.item.startable
    }

    private var downloadable: Bool {
        row.item.state == .notDownloaded
    }

    private var isDownloading: Bool {
        if case .downloading = row.item.state { return true }
        return false
    }

    private func sizeText() -> String {
        switch row.item.state {
        case .notDownloaded:
            return "Not downloaded"
        case .downloading(let progress):
            return "Downloading, \(Int(progress * 100)) percent"
        case .failed(let message):
            return message
        case .installed:
            let size: String
            switch row.size {
            case .unknown, .calculating: size = ""
            case .bytes(let bytes): size = Format.size(bytes)
            case .failed(let message): size = message
            }
            guard row.item.startable else { return size.isEmpty ? "Not supported yet" : "\(size) · not supported yet" }
            return size
        }
    }

    func update(row: FirmwareRow) {
        self.row = row
        let presentation = row.item.state.presentation
        title.stringValue = "iOS \(row.item.release)"
        title.textColor = row.item.startable ? .labelColor : .secondaryLabelColor
        mark.image = NSImage(systemSymbolName: presentation.symbol, accessibilityDescription: presentation.text)
        mark.toolTip = presentation.text + (row.item.build.isEmpty ? "" : ", build \(row.item.build)")
            + (row.item.startable ? "" : ", the emulator cannot start this device")
        size.stringValue = sizeText()
        cancelButton.isHidden = !isDownloading
        setAccessibilityElement(true)
        setAccessibilityLabel("iOS \(row.item.release), \(presentation.text), \(size.stringValue)"
            + (row.item.startable ? "" : ", the emulator cannot start this device"))
        setAccessibilityRole(startable || downloadable ? .button : .group)
        needsLayout = true
        needsDisplay = true
    }

    func setEnabled(_ enabled: Bool) {
        enabledForStart = enabled
    }

    override func layout() {
        super.layout()
        title.frame = NSRect(x: 10, y: 6, width: 130, height: 18)
        var right = bounds.width - 10
        if !cancelButton.isHidden {
            cancelButton.sizeToFit()
            cancelButton.frame = NSRect(x: right - cancelButton.frame.width, y: 3, width: cancelButton.frame.width, height: 24)
            right = cancelButton.frame.minX - 8
        }
        size.sizeToFit()
        let sizeWidth = min(size.frame.width, 160)
        let sizeX = right - sizeWidth
        size.frame = NSRect(x: sizeX, y: 6, width: sizeWidth, height: 18)
        mark.frame = NSRect(x: sizeX - 10 - 14, y: 8, width: 14, height: 14)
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
        guard hovering, startable || downloadable else { return }
        NSColor.quaternaryLabelColor.setFill()
        NSBezierPath(roundedRect: bounds, xRadius: 6, yRadius: 6).fill()
    }

    override func mouseDown(with event: NSEvent) {
        guard enabledForStart else { return }
        if startable {
            onStart?(row)
        } else if downloadable {
            onDownload?(row)
        }
    }

    @objc private func cancelTapped(_ sender: Any?) {
        onCancel?(row)
    }
}

enum FirmwareImport {
    static func install(from folder: URL, into applicationFolder: String) throws -> (device: String, release: String) {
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
        let staging = destination.deletingLastPathComponent()
            .appendingPathComponent(".importing-\(name)-\(UUID().uuidString)", isDirectory: true)
        do {
            try fileManager.copyItem(at: folder, to: staging)
            try fileManager.moveItem(at: staging, to: destination)
        } catch {
            try? fileManager.removeItem(at: staging)
            throw error
        }
        return (device, release)
    }
}
