import AppKit

func testSessionLink() {
    expect(SessionLink.ended("bye"), "bye ends a session")
    expect(!SessionLink.ended("closed"), "a closed socket does not end a session")
    expect(SessionLink.interrupted("closed"), "a closed socket is an interruption")
    expect(!SessionLink.interrupted("bye"), "bye is not an interruption")
    expect(!SessionLink.ended("frame") && !SessionLink.interrupted("frame"), "a frame is neither")

    func record(_ id: String, pid: Int) -> [String: Any] {
        ["id": id, "pid": pid, "device": "iPhone4,1", "release": "6.1.3"]
    }
    let listing = [record("live", pid: 101), record("dead", pid: 202), record("nopid", pid: 0)]
    let emulator = FakeEmulator { function, _ in
        guard function == "sessions" else { throw ClientError(message: "unexpected \(function)") }
        return listing
    }
    let alive: (pid_t) -> Bool = { $0 == 101 }
    expect(!SessionLink.gone("live", calls: emulator, processAlive: alive), "a session whose process is alive is not gone")
    expect(SessionLink.gone("dead", calls: emulator, processAlive: alive), "a session whose process is dead is gone")
    expect(SessionLink.gone("missing", calls: emulator, processAlive: alive), "a session with no record is gone")
    expect(SessionLink.gone("nopid", calls: emulator, processAlive: alive), "a record without a pid is gone")

    let failing = FakeEmulator { _, _ in
        throw ClientError(message: "the sessions folder cannot be read")
    }
    expect(!SessionLink.gone("live", calls: failing, processAlive: alive), "a failed query is not proof that the session is gone")
    expect(SessionLink.processAlive(getpid()), "this process is alive")
}
