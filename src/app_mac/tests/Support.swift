import AppKit

enum Checks {
    static var count = 0
    static var failures: [String] = []
}

func expect(_ condition: @autoclosure () -> Bool, _ message: String, file: String = #fileID, line: Int = #line) {
    Checks.count += 1
    if !condition() {
        Checks.failures.append("\(file):\(line): \(message)")
    }
}

func pump(until condition: () -> Bool, seconds: Double) {
    let end = Date().addingTimeInterval(seconds)
    while !condition() && Date() < end {
        RunLoop.current.run(until: Date().addingTimeInterval(0.01))
    }
}

func session(_ id: String = "s1") -> SessionInfo {
    SessionInfo(["id": id, "device": "iPhone4,1", "release": "6.1.3", "label": "Test", "pid": 1])!
}

func testDefaults() throws -> Defaults {
    try Defaults([
        "sessions_folder": "/nonexistent/sessions",
        "runs_folder": "/nonexistent/runs",
        "settings_file": "/nonexistent/settings.json",
        "application_firmware_folder": "/nonexistent/firmware",
        "cli": "/nonexistent/cli",
    ])
}

final class FakeEmulator: EmulatorCalls {
    typealias Handler = (String, [String: Any]) throws -> Any

    private let lock = NSLock()
    private let handler: Handler
    private var history: [String] = []

    init(_ handler: @escaping Handler) {
        self.handler = handler
    }

    func call(_ function: String, _ arguments: [String: Any]) throws -> Any {
        lock.lock()
        history.append(function)
        lock.unlock()
        return try handler(function, arguments)
    }

    func count(_ function: String) -> Int {
        lock.lock()
        defer { lock.unlock() }
        return history.filter { $0 == function }.count
    }

    var total: Int {
        lock.lock()
        defer { lock.unlock() }
        return history.count
    }
}

final class Replies {
    private let lock = NSLock()
    private var queue: [Any]

    init(_ queue: [Any]) {
        self.queue = queue
    }

    func next() throws -> Any {
        lock.lock()
        defer { lock.unlock() }
        let item = queue.count > 1 ? queue.removeFirst() : queue[0]
        if let error = item as? Error {
            throw error
        }
        return item
    }
}

final class Notices {
    private let lock = NSLock()
    private var items: [(name: Notification.Name, info: [AnyHashable: Any])] = []
    private var tokens: [NSObjectProtocol] = []

    init(_ names: [Notification.Name]) {
        for name in names {
            let token = NotificationCenter.default.addObserver(forName: name, object: nil, queue: nil) { [weak self] note in
                self?.record(note.name, note.userInfo ?? [:])
            }
            tokens.append(token)
        }
    }

    deinit {
        tokens.forEach { NotificationCenter.default.removeObserver($0) }
    }

    private func record(_ name: Notification.Name, _ info: [AnyHashable: Any]) {
        lock.lock()
        items.append((name, info))
        lock.unlock()
    }

    func all(_ name: Notification.Name) -> [[AnyHashable: Any]] {
        lock.lock()
        defer { lock.unlock() }
        return items.filter { $0.name == name }.map { $0.info }
    }
}

func appEntry(_ identifier: String, _ name: String, deletable: Bool) -> [String: Any] {
    ["identifier": identifier, "name": name, "type": "User", "deletable": deletable]
}

func job(_ device: String, _ release: String, _ status: String, done: Double = 0, total: Double = 0, message: String = "") -> [String: Any] {
    ["device": device, "release": release, "status": status, "bytes_done": done, "bytes_total": total, "message": message]
}

func pngBase64() -> String {
    let representation = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 8, pixelsHigh: 8, bitsPerSample: 8,
                                          samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                                          colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    return representation.representation(using: .png, properties: [:])!.base64EncodedString()
}

func findViews<T: NSView>(_ type: T.Type, in view: NSView) -> [T] {
    var found: [T] = []
    if let match = view as? T {
        found.append(match)
    }
    for child in view.subviews {
        found += findViews(type, in: child)
    }
    return found
}
