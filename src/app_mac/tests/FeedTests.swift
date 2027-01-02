import AppKit

final class Delays {
    private let lock = NSLock()
    private var values: [TimeInterval] = []

    func record(_ seconds: TimeInterval) {
        lock.lock()
        values.append(seconds)
        lock.unlock()
    }

    var all: [TimeInterval] {
        lock.lock()
        defer { lock.unlock() }
        return values
    }
}

func testThumbnailFeed() {
    let refusal = ClientError(message: "cannot connect to the session")
    let connects = Replies([refusal, refusal, refusal, refusal, refusal, refusal, ["connection": 7], ["connection": 8]])
    let events = Replies([
        ["type": "frame", "data": pngBase64()],
        ["type": "closed"],
        ["type": "frame", "data": pngBase64()],
        ["type": "bye"],
    ])
    let emulator = FakeEmulator { function, _ in
        switch function {
        case "connect": return try connects.next()
        case "request": return [String: Any]()
        case "next_event": return try events.next()
        case "close": return [String: Any]()
        default: throw ClientError(message: "unexpected \(function)")
        }
    }
    let delays = Delays()
    let feed = ThumbnailFeed(calls: emulator) { seconds, _ in
        delays.record(seconds)
    }
    var pictures: [String] = []
    feed.onImage = { id, _ in
        pictures.append(id)
    }
    feed.update(sessions: [session("s1")], visible: true)
    pump(until: { pictures.count == 2 && emulator.count("connect") >= 8 }, seconds: 20)
    pump(until: { false }, seconds: 0.3)
    expect(pictures == ["s1", "s1"], "a session that refused at first gets its pictures once it answers: \(pictures)")
    expect(delays.all == [1, 2, 4, 8, 16, 30], "the back-off doubles to 30 seconds: \(delays.all)")
    expect(emulator.count("connect") == 8, "a closed socket reconnects, and a bye does not: \(emulator.count("connect")) connects")
    feed.stopAll()
}
