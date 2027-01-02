// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import ImageIO

final class ThumbnailFeed {
    var onImage: ((String, NSImage) -> Void)?
    private var feeds: [String: Thumbnailer] = [:]

    func update(sessions: [SessionInfo], visible: Bool) {
        let wanted = visible ? Set(sessions.map { $0.id }) : []
        for (id, feed) in feeds where !wanted.contains(id) {
            feed.cancel()
            feeds[id] = nil
        }
        guard visible else { return }
        for session in sessions where feeds[session.id] == nil {
            let feed = Thumbnailer(id: session.id) { [weak self] id, image in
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
}

private final class Thumbnailer {
    private let id: String
    private let deliver: (String, NSImage) -> Void
    private var thread: Thread?

    init(id: String, deliver: @escaping (String, NSImage) -> Void) {
        self.id = id
        self.deliver = deliver
    }

    func start() {
        let id = self.id
        let deliver = self.deliver
        let thread = Thread {
            Thumbnailer.run(id: id, deliver: deliver)
        }
        thread.name = "revenant.thumbnail"
        self.thread = thread
        thread.start()
    }

    func cancel() {
        thread?.cancel()
        thread = nil
    }

    private static let maximumRetryDelay: TimeInterval = 30

    private static func run(id: String, deliver: (String, NSImage) -> Void) {
        var delay: TimeInterval = 0
        while !Thread.current.isCancelled {
            if stream(id: id, deliver: deliver) {
                delay = 0
            } else {
                delay = min(max(delay * 2, 1), maximumRetryDelay)
                pause(delay)
            }
        }
    }

    private static func pause(_ seconds: TimeInterval) {
        var remaining = seconds
        while remaining > 0 && !Thread.current.isCancelled {
            let step = min(remaining, 0.25)
            Thread.sleep(forTimeInterval: step)
            remaining -= step
        }
    }

    private static func stream(id: String, deliver: (String, NSImage) -> Void) -> Bool {
        guard let reply = try? Client.object("connect", ["session": id]),
              let number = reply.number("connection") else { return false }
        let connection = Int(number)
        defer {
            _ = try? Client.call("close", ["connection": connection])
        }
        guard (try? Client.object("request", ["connection": connection, "command": "subscribe frames 1"])) != nil else { return false }
        var delivered = false
        while !Thread.current.isCancelled {
            guard let reply = try? Client.call("next_event", ["connection": connection, "timeout_ms": 500]) else { return delivered }
            guard let event = reply as? [String: Any] else { continue }
            switch event.text("type") {
            case "frame":
                guard let encoded = event.text("data"), let data = Data(base64Encoded: encoded),
                      let image = thumbnail(data) else { continue }
                deliver(id, image)
                delivered = true
            case "bye", "closed":
                return delivered
            default:
                continue
            }
        }
        return delivered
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
