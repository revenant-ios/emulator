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

enum FirmwareSizes {
    private static let lock = NSLock()
    private static var known: [String: UInt64] = [:]

    static func cached(_ path: String) -> UInt64? {
        lock.lock()
        defer { lock.unlock() }
        return known[path]
    }

    static func measure(_ path: String, calls: EmulatorCalls) throws -> UInt64 {
        if let bytes = cached(path) {
            return bytes
        }
        let bytes = UInt64(try calls.object("folder_bytes", ["path": path]).number("bytes") ?? 0)
        lock.lock()
        known[path] = bytes
        lock.unlock()
        return bytes
    }
}

final class FirmwareRow {
    private(set) var item: FirmwareItem
    private let listed: FirmwareItem
    var size = SizeState.unknown
    var cancelling = false

    init(_ item: FirmwareItem) {
        self.item = item
        self.listed = item
    }

    var key: String {
        "\(item.device)/\(item.release)"
    }

    func overlay(_ transfer: FirmwareDownloads.Transfer?) {
        guard let transfer else {
            item = listed
            cancelling = false
            return
        }
        item = listed.with(state: .downloading(done: transfer.done, total: transfer.total))
        cancelling = transfer.cancelling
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
            section.heading.frame = NSRect(x: ReleaseRow.textLeading, y: y, width: bounds.width - 2 * ReleaseRow.textLeading, height: headingHeight)
            y += headingHeight + 2
            for row in section.rows {
                row.frame = NSRect(x: ReleaseRow.rowInset, y: y, width: bounds.width - 2 * ReleaseRow.rowInset, height: rowHeight)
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
    private let calls: EmulatorCalls
    private let downloads: FirmwareDownloads
    private let onStarted: (SessionInfo) -> Void
    private let scroll = NSScrollView()
    private let list = ReleaseList()
    private var clipFollower: ClipFollower?
    private let addButton = NSButton(title: "Add Firmware…", target: nil, action: nil)
    private let cancelButton = NSButton(title: "Cancel", target: nil, action: nil)
    private let spinner = NSProgressIndicator()
    private let statusLabel = NSTextField(labelWithString: "")
    private let failureLabel = NSTextField(wrappingLabelWithString: "")
    private var rows: [FirmwareRow] = []
    private var rowViews: [String: ReleaseRow] = [:]
    private var overlaid: Set<String> = []
    private var busy = false

    init(defaults: Defaults, calls: EmulatorCalls = ClientCalls(), downloads: FirmwareDownloads = .shared,
         onStarted: @escaping (SessionInfo) -> Void) {
        self.defaults = defaults
        self.calls = calls
        self.downloads = downloads
        self.onStarted = onStarted
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: Self.width, height: 300),
                              styleMask: [.titled, .closable], backing: .buffered, defer: false)
        window.title = "New Session"
        window.isReleasedWhenClosed = false
        super.init(window: window)
        let center = NotificationCenter.default
        center.addObserver(self, selector: #selector(downloadsChanged(_:)), name: FirmwareDownloads.didChange, object: nil)
        center.addObserver(self, selector: #selector(downloadFinished(_:)), name: FirmwareDownloads.didFinish, object: nil)
        center.addObserver(self, selector: #selector(downloadFailed(_:)), name: FirmwareDownloads.didFail, object: nil)
        buildInterface(in: window)
        load()
    }

    required init?(coder: NSCoder) {
        fatalError("NewSessionController is created in code only")
    }

    deinit {
        NotificationCenter.default.removeObserver(self)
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
        clipFollower = ClipFollower(view: list, clipView: scroll.contentView)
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

        failureLabel.font = .systemFont(ofSize: 12)
        failureLabel.textColor = .systemRed
        failureLabel.isHidden = true
        content.addSubview(scroll)
        content.addSubview(failureLabel)
        content.addSubview(footer)
        window.contentView = content
        updateButtons()
    }

    private func load() {
        let calls = self.calls
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let folder = self?.defaults.applicationFirmwareFolder ?? ""
            let result = Result { try calls.records("firmware", ["application_folder": folder]).map { record -> FirmwareItem in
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
            rows = items.filter { $0.startable }.map { FirmwareRow($0) }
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
        window?.recalculateKeyViewLoop()
        if rows.isEmpty {
            statusLabel.stringValue = "No firmware is added yet."
        }
        resizeToContent()
        applyDownloads()
        updateButtons()
    }

    private var bannerHeight: CGFloat {
        guard !failureLabel.isHidden, let cell = failureLabel.cell else { return 0 }
        return cell.cellSize(forBounds: NSRect(x: 0, y: 0, width: Self.width - 32, height: .greatestFiniteMagnitude)).height + 12
    }

    private func layoutContent() {
        guard let content = window?.contentView else { return }
        let banner = bannerHeight
        let bodyHeight = content.bounds.height
        scroll.frame = NSRect(x: 0, y: Self.footerHeight + banner, width: Self.width, height: max(bodyHeight - Self.footerHeight - banner, 0))
        failureLabel.frame = NSRect(x: 16, y: Self.footerHeight + 6, width: Self.width - 32, height: max(banner - 12, 0))
    }

    private func showFailure(_ text: String?) {
        failureLabel.stringValue = text ?? ""
        failureLabel.isHidden = text == nil
        resizeToContent()
    }

    private func resizeToContent() {
        let height = min(max(list.contentHeight + Self.footerHeight + bannerHeight, Self.minimumHeight), Self.maximumHeight)
        window?.setContentSize(NSSize(width: Self.width, height: height))
        layoutContent()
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
        if let bytes = FirmwareSizes.cached(row.item.rootfs) {
            row.size = .bytes(bytes)
            return
        }
        row.size = .calculating
        let path = row.item.rootfs
        let calls = self.calls
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try FirmwareSizes.measure(path, calls: calls) }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                switch result {
                case .success(let bytes):
                    row.size = .bytes(bytes)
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
        let calls = self.calls
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { try calls.object("launch", arguments) }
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
        guard !busy, row.item.state == .notDownloaded, row.item.startable else { return }
        showFailure(nil)
        downloads.start(device: row.item.device, release: row.item.release,
                                       folder: defaults.applicationFirmwareFolder, total: row.item.downloadBytes ?? 0)
        applyDownloads()
    }

    private func cancelDownload(_ row: FirmwareRow) {
        downloads.cancel(row.key)
        statusLabel.stringValue = "Stopping the download of iOS \(row.item.release)…"
        applyDownloads()
    }

    private func applyDownloads() {
        var ended = false
        for row in rows {
            let transfer = downloads.transfer(row.key)
            if transfer != nil {
                overlaid.insert(row.key)
            } else if overlaid.remove(row.key) != nil {
                ended = true
            }
            row.overlay(transfer)
            rowViews[row.key]?.update(row: row)
        }
        if ended {
            load()
        }
    }

    @objc private func downloadsChanged(_ notification: Notification) {
        applyDownloads()
    }

    @objc private func downloadFinished(_ notification: Notification) {
        let name = "\(DeviceNames.name(for: notification.userInfo?["device"] as? String ?? "")) iOS \(notification.userInfo?["release"] as? String ?? "")"
        if notification.userInfo?["status"] as? String == "installed" {
            statusLabel.stringValue = "Downloaded \(name)."
        } else {
            statusLabel.stringValue = "The download of \(name) was cancelled. The partial file is kept."
        }
    }

    @objc private func downloadFailed(_ notification: Notification) {
        let title = notification.userInfo?["title"] as? String ?? ""
        let reason = notification.userInfo?["reason"] as? String ?? ""
        showFailure("\(title) \(reason)")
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
