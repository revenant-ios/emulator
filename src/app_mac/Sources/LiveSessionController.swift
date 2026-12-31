// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import UniformTypeIdentifiers

enum LiveEvent {
    case frame(NSImage)
    case record(String)
    case ended(String?)
}

final class LiveSessionController: NSWindowController, NSWindowDelegate, NSMenuItemValidation {
    let session: SessionInfo
    private let defaults: Defaults
    private let onClose: (String) -> Void
    private let frameView = FrameView()
    private let statusLabel = NSTextField(labelWithString: "Connecting...")
    private let control = DispatchQueue(label: "revenant.live-session.control")
    private let toolbarSource = ToolbarSource(buttons: [
        ToolbarButton(identifier: "home", label: "Home", symbol: "house.fill", action: #selector(LiveSessionController.home(_:))),
        ToolbarButton(identifier: "lock", label: "Lock", symbol: "lock.fill", action: #selector(LiveSessionController.lock(_:))),
        ToolbarButton(identifier: "unlock", label: "Unlock", symbol: "lock.open.fill", action: #selector(LiveSessionController.unlock(_:))),
        ToolbarButton(identifier: "volume-up", label: "Volume Up", symbol: "speaker.plus.fill", action: #selector(LiveSessionController.volumeUp(_:))),
        ToolbarButton(identifier: "volume-down", label: "Volume Down", symbol: "speaker.minus.fill", action: #selector(LiveSessionController.volumeDown(_:))),
        ToolbarButton(identifier: "screenshot", label: "Screenshot", symbol: "camera.fill", action: #selector(LiveSessionController.saveScreenshot(_:))),
        ToolbarButton(identifier: "processes", label: "Processes", symbol: "list.bullet", action: #selector(LiveSessionController.showProcesses(_:))),
        ToolbarButton(identifier: "log", label: "Log", symbol: "text.alignleft", action: #selector(LiveSessionController.showLog(_:))),
    ])
    private var connection: Int?
    private var reader: Thread?
    private var ended = false
    private var closing = false
    private var logController: LogController?
    private var processesController: ProcessesController?

    init(session: SessionInfo, defaults: Defaults, onClose: @escaping (String) -> Void) {
        self.session = session
        self.defaults = defaults
        self.onClose = onClose
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 420, height: 780),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable],
                              backing: .buffered, defer: false)
        window.title = session.displayName
        window.isReleasedWhenClosed = false
        window.minSize = NSSize(width: 240, height: 360)
        super.init(window: window)
        window.delegate = self

        frameView.touchSize = session.touchSize
        frameView.onTouch = { [weak self] phase, x, y in
            self?.touch(phase, x, y)
        }
        frameView.setAccessibilityLabel("Session screen")
        statusLabel.alignment = .center
        statusLabel.setAccessibilityLabel("Session status")
        frameView.translatesAutoresizingMaskIntoConstraints = false
        statusLabel.translatesAutoresizingMaskIntoConstraints = false

        let content = NSView()
        content.addSubview(frameView)
        content.addSubview(statusLabel)
        NSLayoutConstraint.activate([
            frameView.topAnchor.constraint(equalTo: content.topAnchor),
            frameView.leadingAnchor.constraint(equalTo: content.leadingAnchor),
            frameView.trailingAnchor.constraint(equalTo: content.trailingAnchor),
            frameView.bottomAnchor.constraint(equalTo: statusLabel.topAnchor, constant: -4),
            statusLabel.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 8),
            statusLabel.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -8),
            statusLabel.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -6),
        ])
        window.contentView = content

        toolbarSource.target = self
        let toolbar = NSToolbar(identifier: "live-session")
        toolbar.delegate = toolbarSource
        toolbar.allowsUserCustomization = false
        window.toolbar = toolbar
        toolbarSource.setAllEnabled(false)

        connect()
    }

    required init?(coder: NSCoder) {
        fatalError("LiveSessionController is created in code only")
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
                _ = try Client.object("request", ["connection": connection, "command": "subscribe frames 10"])
                DispatchQueue.main.async {
                    self.connected(connection)
                }
            } catch {
                DispatchQueue.main.async {
                    self.end(error.localizedDescription)
                }
            }
        }
    }

    private func connected(_ connection: Int) {
        guard !closing else {
            closeConnection(connection)
            return
        }
        self.connection = connection
        statusLabel.stringValue = "Waiting for the first frame..."
        toolbarSource.setAllEnabled(true)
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
                    deliver(.ended(error.localizedDescription))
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
            case "bye", "closed":
                deliver(.ended(nil))
                return
            default:
                continue
            }
        }
    }

    private func handle(_ event: LiveEvent) {
        switch event {
        case .frame(let image):
            guard !ended else { return }
            statusLabel.stringValue = ""
            frameView.image = image
        case .record(let text):
            logController?.append(text)
        case .ended(let reason):
            end(reason)
        }
    }

    private func end(_ reason: String?) {
        guard !ended else { return }
        ended = true
        reader?.cancel()
        reader = nil
        statusLabel.stringValue = "The session has ended"
        if let reason {
            window?.subtitle = reason
        }
        if let connection {
            self.connection = nil
            closeConnection(connection)
        }
        toolbarSource.setAllEnabled(false)
    }

    private func closeConnection(_ connection: Int) {
        control.async {
            do {
                _ = try Client.object("close", ["connection": connection])
            } catch {
                DispatchQueue.main.async {
                    self.window?.subtitle = error.localizedDescription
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
                    self.window?.subtitle = error.localizedDescription
                }
            }
        }
    }

    private func run(_ operation: String) {
        execute(operation) { [weak self] result in
            if case .failure(let error) = result {
                self?.window?.subtitle = error.localizedDescription
            }
        }
    }

    private func touch(_ phase: String, _ x: CGFloat, _ y: CGFloat) {
        request("touch \(phase) " + String(format: "%.1f %.1f", Double(x), Double(y)))
    }

    @objc func home(_ sender: Any?) { run("home") }
    @objc func lock(_ sender: Any?) { run("lock") }
    @objc func unlock(_ sender: Any?) { run("unlock") }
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
                    self.window?.subtitle = error.localizedDescription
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
                    try FileManager.default.removeItem(at: destination)
                }
                try FileManager.default.moveItem(at: temporary, to: destination)
            } catch {
                DispatchQueue.main.async {
                    self.window?.subtitle = error.localizedDescription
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
        connection != nil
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
