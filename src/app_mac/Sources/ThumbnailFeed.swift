// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import ImageIO

final class ThumbnailFeed {
    var onImage: ((String, NSImage) -> Void)?
    private var feeds: [String: Thumbnailer] = [:]
    private let calls: EmulatorCalls
    private let pause: (TimeInterval, Thread) -> Void

    init(calls: EmulatorCalls = ClientCalls(), pause: @escaping (TimeInterval, Thread) -> Void = ThumbnailFeed.wait) {
        self.calls = calls
        self.pause = pause
    }

    func update(sessions: [SessionInfo], visible: Bool) {
        let wanted = visible ? Set(sessions.map { $0.id }) : []
        for (id, feed) in feeds where !wanted.contains(id) {
            feed.cancel()
            feeds[id] = nil
        }
        guard visible else { return }
        for session in sessions where feeds[session.id] == nil {
            let feed = Thumbnailer(id: session.id, calls: calls, pause: pause) { [weak self] id, image in
                DispatchQueue.main.async {
                    self?.onImage?(id, image)
                }
            }
            feeds[session.id] = feed
            feed.start()
        }
    }

    func stopAll() {
        feeds.values.forEach { $0.cancel() }
        feeds = [:]
    }

    static func wait(_ seconds: TimeInterval, _ thread: Thread) {
        var remaining = seconds
        while remaining > 0 && !thread.isCancelled {
            let step = min(remaining, 0.25)
            Thread.sleep(forTimeInterval: step)
            remaining -= step
        }
    }
}

private final class Thumbnailer {
    private static let maximumRetryDelay: TimeInterval = 30

    private enum Outcome {
        case ended
        case interrupted(delivered: Bool)
    }

    private let id: String
    private let calls: EmulatorCalls
    private let pause: (TimeInterval, Thread) -> Void
    private let deliver: (String, NSImage) -> Void
    private var thread: Thread?

    init(id: String, calls: EmulatorCalls, pause: @escaping (TimeInterval, Thread) -> Void, deliver: @escaping (String, NSImage) -> Void) {
        self.id = id
        self.calls = calls
        self.pause = pause
        self.deliver = deliver
    }

    func start() {
        let thread = Thread { [self] in
            self.run()
        }
        thread.name = "revenant.thumbnail"
        self.thread = thread
        thread.start()
    }

    func cancel() {
        thread?.cancel()
        thread = nil
    }

    private func run() {
        let current = Thread.current
        var delay: TimeInterval = 0
        while !current.isCancelled {
            switch stream(current) {
            case .ended:
                return
            case .interrupted(let delivered):
                if delivered {
                    delay = 0
                } else {
                    delay = min(max(delay * 2, 1), Self.maximumRetryDelay)
                    pause(delay, current)
                }
            }
        }
    }

    private func stream(_ current: Thread) -> Outcome {
        guard let reply = try? calls.object("connect", ["session": id]),
              let number = reply.number("connection") else { return .interrupted(delivered: false) }
        let connection = Int(number)
        defer {
            _ = try? calls.call("close", ["connection": connection])
        }
        guard (try? calls.object("request", ["connection": connection, "command": "subscribe frames 1"])) != nil else {
            return .interrupted(delivered: false)
        }
        var delivered = false
        while !current.isCancelled {
            guard let reply = try? calls.call("next_event", ["connection": connection, "timeout_ms": 500]) else {
                return .interrupted(delivered: delivered)
            }
            guard let event = reply as? [String: Any] else { continue }
            switch event.text("type") {
            case "frame":
                guard let encoded = event.text("data"), let data = Data(base64Encoded: encoded),
                      let image = Self.thumbnail(data) else { continue }
                deliver(id, image)
                delivered = true
            case "bye":
                return .ended
            case "closed":
                return .interrupted(delivered: delivered)
            default:
                continue
            }
        }
        return .interrupted(delivered: delivered)
    }

    private static func thumbnail(_ data: Data) -> NSImage? {
        guard let source = CGImageSourceCreateWithData(data as CFData, nil) else { return nil }
        let options: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageAlways: true,
            kCGImageSourceThumbnailMaxPixelSize: 480,
        ]
        guard let cgImage = CGImageSourceCreateThumbnailAtIndex(source, 0, options as CFDictionary) else { return nil }
        return NSImage(cgImage: cgImage, size: NSSize(width: cgImage.width, height: cgImage.height))
    }
}
