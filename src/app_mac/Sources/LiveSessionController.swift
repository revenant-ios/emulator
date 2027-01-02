// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import UniformTypeIdentifiers

enum LiveEvent {
    case frame(NSImage)
    case record(String)
    case ended(Error?)
    case interrupted(Error?)
}

final class LiveSessionController: NSWindowController, NSWindowDelegate, NSMenuItemValidation {
    let session: SessionInfo
    private let defaults: Defaults
    private let onClose: (String) -> Void
    private let frameView = FrameView()
    private let endedOverlay = NSView()
    private let endedMessage = NSTextField(labelWithString: "The session has ended")
    private let restartButton = NSButton(title: "Restart", target: nil, action: nil)
    var onRestart: ((SessionInfo) -> Void)?
    private let control = DispatchQueue(label: "revenant.live-session.control")
    private let caption = NSTextField(labelWithString: "")
    private let installing = InstallProgressView()
    private var menuHandler: SessionMenu?
    private let captionHeight: CGFloat = 34
    private var connection: Int?
    private var framesSubscribed = true
    private var hasConnected = false
    private var reconnectDelay: TimeInterval = 0
    private var screenSize = CGSize.zero
    private var reader: Thread?
    private var ended = false
    private var closing = false
    private var logController: LogController?
    private var processesController: ProcessesController?

    init(session: SessionInfo, defaults: Defaults, onClose: @escaping (String) -> Void) {
        self.session = session
        self.defaults = defaults
        self.onClose = onClose
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 680, height: 800),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable],
                              backing: .buffered, defer: false)
        window.title = session.displayName
        window.titleVisibility = .hidden
        window.titlebarAppearsTransparent = true
        window.backgroundColor = .black
        window.isReleasedWhenClosed = false
        super.init(window: window)
        window.delegate = self

        frameView.touchSize = session.touchSize
        frameView.onTouch = { [weak self] phase, x, y in
            self?.touch(phase, x, y)
        }
        frameView.setAccessibilityLabel("Session screen")
        let handler = SessionMenu(session: session, window: window, onOpen: nil, onDetails: nil)
        handler.refreshApplications()
        menuHandler = handler
        frameView.menuProvider = { [weak self] in self?.menuHandler?.menu(grid: false) }
        NotificationCenter.default.addObserver(self, selector: #selector(activityChanged(_:)),
                                               name: SessionActivity.didChange, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(occlusionChanged(_:)),
                                               name: NSWindow.didChangeOcclusionStateNotification, object: window)
        frameView.registerForDraggedTypes(PackageDrop.pasteboardTypes)
        frameView.onDrop = { [weak self] urls in
            guard let self else { return }
            PackageDrop.handle(urls, into: self.session, in: self.window) { [weak self] text in
                self?.installing.show(text)
            }
        }
        endedOverlay.isHidden = true
        endedOverlay.wantsLayer = true
        endedOverlay.layer?.backgroundColor = NSColor.black.withAlphaComponent(0.55).cgColor
        frameView.translatesAutoresizingMaskIntoConstraints = false
        endedOverlay.translatesAutoresizingMaskIntoConstraints = false

        caption.stringValue = SessionItem.captionText(session)
        caption.alignment = .center
        caption.textColor = NSColor.white.withAlphaComponent(0.6)
        caption.lineBreakMode = .byTruncatingTail
        caption.translatesAutoresizingMaskIntoConstraints = false

        let content = NSView()
        content.addSubview(frameView)
        content.addSubview(endedOverlay)
        content.addSubview(caption)
        installing.translatesAutoresizingMaskIntoConstraints = false
        content.addSubview(installing)
        NSLayoutConstraint.activate([
            installing.leadingAnchor.constraint(equalTo: frameView.leadingAnchor, constant: 12),
            installing.trailingAnchor.constraint(lessThanOrEqualTo: frameView.trailingAnchor, constant: -12),
            installing.bottomAnchor.constraint(equalTo: frameView.bottomAnchor, constant: -12),
            installing.heightAnchor.constraint(equalToConstant: 28),
            frameView.topAnchor.constraint(equalTo: content.topAnchor),
            frameView.leadingAnchor.constraint(equalTo: content.leadingAnchor),
            frameView.trailingAnchor.constraint(equalTo: content.trailingAnchor),
            frameView.bottomAnchor.constraint(equalTo: caption.topAnchor),
            caption.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 12),
            caption.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -12),
            caption.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -8),
            caption.heightAnchor.constraint(equalToConstant: captionHeight - 8),
            endedOverlay.topAnchor.constraint(equalTo: content.topAnchor),
            endedOverlay.leadingAnchor.constraint(equalTo: content.leadingAnchor),
            endedOverlay.trailingAnchor.constraint(equalTo: content.trailingAnchor),
            endedOverlay.bottomAnchor.constraint(equalTo: caption.topAnchor),
        ])
        window.contentView = content

        connect()
    }

    required init?(coder: NSCoder) {
        fatalError("LiveSessionController is created in code only")
    }

    deinit {
        NotificationCenter.default.removeObserver(self)
    }

    private var isVisible: Bool {
        window?.occlusionState.contains(.visible) ?? false
    }

    @objc private func occlusionChanged(_ notification: Notification) {
        setFramesSubscribed(isVisible)
    }

    private func setFramesSubscribed(_ on: Bool) {
        guard connection != nil, framesSubscribed != on else { return }
        framesSubscribed = on
        request(on ? "subscribe frames 10" : "unsubscribe frames")
    }

    private func connect() {
        let id = session.id
        control.async {
            do {
                let reply = try Client.object("connect", ["session": id])
                guard let number = reply.number("connection") else {
                    throw ClientError(message: "connect returned no connection.")
                }
                let connection = Int(number)
                do {
                    _ = try Client.object("request", ["connection": connection, "command": "subscribe frames 10"])
                } catch {
                    _ = try? Client.object("close", ["connection": connection])
                    throw error
                }
                DispatchQueue.main.async {
                    self.connected(connection)
                }
            } catch {
                DispatchQueue.main.async {
                    if self.hasConnected {
                        self.lost(error)
                    } else {
                        self.end(error)
                    }
                }
            }
        }
    }

    private func lost(_ reason: Error?) {
        guard !ended, !closing else { return }
        reader?.cancel()
        reader = nil
        if let connection {
            self.connection = nil
            control.async {
                _ = try? Client.object("close", ["connection": connection])
            }
        }
        let id = session.id
        let calls = ClientCalls()
        control.async {
            let gone = SessionLink.gone(id, calls: calls)
            DispatchQueue.main.async {
                if gone {
                    self.end(reason)
                } else {
                    self.scheduleConnect()
                }
            }
        }
    }

    private func scheduleConnect() {
        reconnectDelay = min(max(reconnectDelay * 2, 1), 30)
        DispatchQueue.main.asyncAfter(deadline: .now() + reconnectDelay) { [weak self] in
            guard let self, !self.ended, !self.closing else { return }
            self.connect()
        }
    }

    private func connected(_ connection: Int) {
        guard !closing else {
            closeConnection(connection)
            return
        }
        self.connection = connection
        hasConnected = true
        reconnectDelay = 0
        framesSubscribed = true
        if !isVisible {
            setFramesSubscribed(false)
        }
        let thread = Thread { [weak self] in
            LiveSessionController.pump(connection) { event in
                DispatchQueue.main.async {
                    self?.handle(event)
                }
            }
        }
        thread.name = "revenant.live-session.events"
        reader = thread
        thread.start()
    }

    private static func pump(_ connection: Int, deliver: (LiveEvent) -> Void) {
        while !Thread.current.isCancelled {
            let reply: Any
            do {
                reply = try Client.call("next_event", ["connection": connection, "timeout_ms": 200])
            } catch {
                if !Thread.current.isCancelled {
                    deliver(.interrupted(error))
                }
                return
            }
            guard let event = reply as? [String: Any] else { continue }
            switch event.text("type") {
            case "frame":
                guard let encoded = event.text("data"), let data = Data(base64Encoded: encoded),
                      let image = NSImage(data: data) else {
                    deliver(.record("a frame could not be decoded"))
                    continue
                }
                deliver(.frame(image))
            case "record":
                if let text = event.text("text") {
                    deliver(.record(text))
                }
            case let type where SessionLink.ended(type):
                deliver(.ended(nil))
                return
            case let type where SessionLink.interrupted(type):
                deliver(.interrupted(nil))
                return
            default:
                continue
            }
        }
    }

    func handle(_ event: LiveEvent) {
        switch event {
        case .frame(let image):
            guard !ended else { return }
            frameView.image = image
            fitWindow(to: image.size)
        case .record(let text):
            logController?.append(text)
        case .ended(let reason):
            end(reason)
        case .interrupted(let reason):
            lost(reason)
        }
    }

    private func fitWindow(to size: CGSize) {
        guard let window, size.width > 0, size.height > 0, size != screenSize else { return }
        screenSize = size
        window.contentMinSize = NSSize(width: 240, height: (240 * size.height / size.width).rounded(.up) + captionHeight)
        let top = window.frame.maxY
        let width = window.contentRect(forFrameRect: window.frame).width
        window.setContentSize(NSSize(width: width, height: contentHeight(forWidth: width)))
        window.setFrameTopLeftPoint(NSPoint(x: window.frame.minX, y: top))
    }

    private func contentHeight(forWidth width: CGFloat) -> CGFloat {
        (width * screenSize.height / screenSize.width).rounded() + captionHeight
    }

    func windowWillResize(_ sender: NSWindow, to frameSize: NSSize) -> NSSize {
        guard screenSize.width > 0 else { return frameSize }
        let content = sender.contentRect(forFrameRect: NSRect(origin: .zero, size: frameSize))
        let chrome = frameSize.height - content.height
        return NSSize(width: frameSize.width, height: chrome + contentHeight(forWidth: content.width))
    }

    private func end(_ reason: Error?) {
        guard !ended else { return }
        ended = true
        reader?.cancel()
        reader = nil
        showEnded()
        if let reason {
            Problem.present(reason, in: window)
        }
        if let connection {
            self.connection = nil
            closeConnection(connection)
        }
    }

    private func showEnded() {
        endedMessage.font = .systemFont(ofSize: 15, weight: .semibold)
        endedMessage.textColor = .labelColor
        endedMessage.alignment = .center
        restartButton.bezelStyle = .rounded
        restartButton.target = self
        restartButton.action = #selector(restart(_:))
        restartButton.keyEquivalent = "\r"
        let stack = NSStackView(views: [endedMessage, restartButton])
        stack.orientation = .vertical
        stack.alignment = .centerX
        stack.spacing = 12
        stack.translatesAutoresizingMaskIntoConstraints = false
        let panel = NSView()
        panel.wantsLayer = true
        panel.layer?.backgroundColor = NSColor.windowBackgroundColor.cgColor
        panel.layer?.cornerRadius = 10
        panel.translatesAutoresizingMaskIntoConstraints = false
        panel.addSubview(stack)
        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: panel.topAnchor, constant: 20),
            stack.bottomAnchor.constraint(equalTo: panel.bottomAnchor, constant: -20),
            stack.leadingAnchor.constraint(equalTo: panel.leadingAnchor, constant: 20),
            stack.trailingAnchor.constraint(equalTo: panel.trailingAnchor, constant: -20),
        ])
        endedOverlay.addSubview(panel)
        NSLayoutConstraint.activate([
            panel.centerXAnchor.constraint(equalTo: endedOverlay.centerXAnchor),
            panel.centerYAnchor.constraint(equalTo: endedOverlay.centerYAnchor),
        ])
        endedOverlay.isHidden = false
    }

    @objc private func restart(_ sender: Any?) {
        let device = session.device
        let release = session.release
        let label = session.label
        restartButton.isEnabled = false
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { () throws -> SessionInfo in
                guard let firmware = try Client.records("firmware").first(where: {
                    $0.text("device") == device && $0.text("release") == release
                }), let rootfs = firmware.text("rootfs"), !rootfs.isEmpty else {
                    throw ClientError(message: "The firmware for this session is no longer installed.")
                }
                let reply = try Client.object("launch", ["device": device, "release": release, "rootfs": rootfs, "label": label])
                guard let info = SessionInfo(reply) else {
                    throw ClientError(message: "The session record cannot be read.")
                }
                return info
            }
            DispatchQueue.main.async {
                guard let self else { return }
                switch result {
                case .success(let info):
                    self.onRestart?(info)
                    self.window?.close()
                case .failure(let error):
                    self.restartButton.isEnabled = true
                    Problem.present(error, in: self.window)
                }
            }
        }
    }

    private func closeConnection(_ connection: Int) {
        control.async {
            do {
                _ = try Client.object("close", ["connection": connection])
            } catch {
                DispatchQueue.main.async {
                    Problem.present(error, in: self.window)
                }
            }
        }
    }

    func execute(_ operation: String, _ arguments: [String: Any] = [:], completion: @escaping (Result<[String: Any], Error>) -> Void) {
        guard let connection else {
            completion(.failure(ClientError(message: "The session is not connected.")))
            return
        }
        control.async {
            let result = Result { try Client.object("execute", ["connection": connection, "operation": operation, "arguments": arguments]) }
            DispatchQueue.main.async {
                completion(result)
            }
        }
    }

    func request(_ command: String) {
        guard let connection else { return }
        control.async {
            do {
                _ = try Client.object("request", ["connection": connection, "command": command])
            } catch {
                DispatchQueue.main.async {
                    Problem.present(error, in: self.window)
                }
            }
        }
    }

    private func run(_ operation: String) {
        execute(operation) { [weak self] result in
            guard let self else { return }
            if case .failure(let error) = result {
                Problem.present(error, in: self.window)
            }
            DeviceStateStore.shared.refresh(self.session.id)
        }
    }

    private func touch(_ phase: String, _ x: CGFloat, _ y: CGFloat) {
        request("touch \(phase) " + String(format: "%.1f %.1f", Double(x), Double(y)))
    }

    @objc func home(_ sender: Any?) { run("home") }
    @objc func toggleLock(_ sender: Any?) {
        run(isLocked ? "unlock" : "lock")
    }

    @objc func quitFrontApplication(_ sender: Any?) {
        guard let front = DeviceStateStore.shared.state(session.id)?.frontApplication else { return }
        SessionActivity.quit(front, name: quitName(front), session: session.id, window: window) { }
    }

    @objc private func activityChanged(_ notification: Notification) {
        guard (notification.userInfo?["session"] as? String) == session.id else { return }
        let text = notification.userInfo?["text"] as? String ?? ""
        installing.show(text.isEmpty ? nil : text)
    }

    private var isLocked: Bool {
        let state = DeviceStateStore.shared.state(session.id)
        return state?.supported == true && state?.locked == true
    }
    @objc func volumeUp(_ sender: Any?) { run("volume-up") }
    @objc func volumeDown(_ sender: Any?) { run("volume-down") }

    @objc func saveScreenshot(_ sender: Any?) {
        guard let connection, let window else { return }
        let folder = URL(fileURLWithPath: defaults.runsFolder, isDirectory: true)
            .appendingPathComponent("screenshots", isDirectory: true)
        let temporary = folder.appendingPathComponent(UUID().uuidString + ".png")
        control.async {
            do {
                try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
                _ = try Client.object("execute", ["connection": connection, "operation": "screenshot",
                                                  "arguments": ["path": temporary.path]])
                DispatchQueue.main.async {
                    self.chooseScreenshotDestination(temporary, in: window)
                }
            } catch {
                DispatchQueue.main.async {
                    Problem.present(error, in: self.window)
                }
            }
        }
    }

    private func chooseScreenshotDestination(_ temporary: URL, in window: NSWindow) {
        let formatter = DateFormatter()
        formatter.dateFormat = "yyyy-MM-dd HH.mm.ss"
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.png]
        panel.nameFieldStringValue = "\(session.displayName) \(formatter.string(from: Date())).png"
        panel.beginSheetModal(for: window) { [weak self] response in
            self?.finishScreenshot(temporary, destination: response == .OK ? panel.url : nil)
        }
    }

    private func finishScreenshot(_ temporary: URL, destination: URL?) {
        control.async {
            do {
                guard let destination else {
                    try FileManager.default.removeItem(at: temporary)
                    return
                }
                if FileManager.default.fileExists(atPath: destination.path) {
                    _ = try FileManager.default.replaceItemAt(destination, withItemAt: temporary)
                } else {
                    try FileManager.default.moveItem(at: temporary, to: destination)
                }
            } catch {
                DispatchQueue.main.async {
                    Problem.present(error, in: self.window)
                }
            }
        }
    }

    @objc func showProcesses(_ sender: Any?) {
        guard connection != nil, let window, processesController == nil else { return }
        let controller = ProcessesController(live: self)
        processesController = controller
        guard let sheet = controller.window else { return }
        window.beginSheet(sheet) { [weak self] _ in
            self?.processesController = nil
        }
        controller.load()
    }

    @objc func showLog(_ sender: Any?) {
        if let logController {
            logController.showWindow(nil)
            logController.window?.makeKeyAndOrderFront(nil)
            return
        }
        guard connection != nil else { return }
        let controller = LogController(live: self, title: "Log - \(session.displayName)") { [weak self] in
            self?.logController = nil
        }
        logController = controller
        controller.showWindow(nil)
        controller.load()
    }

    func validateMenuItem(_ menuItem: NSMenuItem) -> Bool {
        let state = DeviceStateStore.shared.state(session.id)
        if menuItem.action == #selector(toggleLock(_:)) {
            menuItem.title = isLocked ? "Unlock" : "Lock"
        } else if menuItem.action == #selector(quitFrontApplication(_:)) {
            let front = state?.supported == true ? state?.frontApplication : nil
            menuItem.title = "Quit \(front.map { quitName($0) } ?? "Application")"
            menuItem.isHidden = front == nil
            return front != nil && connection != nil
        }
        return connection != nil
    }

    private func quitName(_ identifier: String) -> String {
        menuHandler?.applications.first(where: { ($0["identifier"] as? String) == identifier })?["name"] as? String ?? identifier
    }

    func windowWillClose(_ notification: Notification) {
        closing = true
        reader?.cancel()
        reader = nil
        logController?.window?.close()
        if let connection {
            self.connection = nil
            closeConnection(connection)
        }
        let id = session.id
        let onClose = self.onClose
        DispatchQueue.main.async {
            onClose(id)
        }
    }
}
