import AppKit

final class Counter {
    private let lock = NSLock()
    private var value = 0

    var current: Int {
        lock.lock()
        defer { lock.unlock() }
        return value
    }

    func next() -> Int {
        lock.lock()
        defer { lock.unlock() }
        value += 1
        return value
    }
}

func testApplicationListOrder() {
    let release = DispatchSemaphore(value: 0)
    let counter = Counter()
    let emulator = FakeEmulator { function, _ in
        guard function == "apps" else { throw ClientError(message: "unexpected \(function)") }
        if counter.next() == 1 {
            release.wait()
            return ["applications": [appEntry("org.old", "Old", deletable: true)]]
        }
        return ["applications": [appEntry("org.new", "New", deletable: true)]]
    }
    let menu = SessionMenu(session: session(), window: nil, onOpen: nil, onDetails: nil, calls: emulator)
    func names() -> [String] {
        menu.applications.compactMap { $0["name"] as? String }
    }
    menu.refreshApplications()
    pump(until: { counter.current == 1 }, seconds: 10)
    expect(counter.current == 1, "the older request has reached the emulator")
    menu.refreshApplications()
    pump(until: { names() == ["New"] }, seconds: 10)
    expect(names() == ["New"], "the reply to the newer request is applied")
    release.signal()
    pump(until: { false }, seconds: 1)
    expect(names() == ["New"], "a reply to an older request that arrives late does not replace the newer list")
}
