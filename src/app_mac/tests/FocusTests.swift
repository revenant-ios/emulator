import AppKit

private func key(_ characters: String, _ code: UInt16, in window: NSWindow) -> NSEvent {
    NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0,
                     windowNumber: window.windowNumber, context: nil, characters: characters,
                     charactersIgnoringModifiers: characters, isARepeat: false, keyCode: code)!
}

func testNewSessionKeyboard() {
    let listing: [[String: Any]] = [
        ["device": "iPhone4,1", "release": "6.1.3", "build": "10B329", "rootfs": "/nonexistent/a", "state": "downloaded", "startable": true, "download_bytes": 700e6],
        ["device": "iPhone4,1", "release": "5.1.1", "build": "9B206", "rootfs": "/nonexistent/b", "state": "not_downloaded", "startable": true, "download_bytes": 700e6],
        ["device": "iPod4,1", "release": "6.0", "build": "10A403", "rootfs": "/nonexistent/c", "state": "not_downloaded", "startable": true, "download_bytes": 500e6],
    ]
    let emulator = FakeEmulator { function, _ in
        switch function {
        case "firmware": return listing
        case "folder_bytes": return ["bytes": 0]
        default: throw ClientError(message: "unexpected \(function)")
        }
    }
    let sheet = NewSessionController(defaults: try! testDefaults(), calls: emulator, downloads: FirmwareDownloads(calls: emulator)) { _ in }
    guard let window = sheet.window, let content = window.contentView else {
        expect(false, "the sheet has a window")
        return
    }
    pump(until: { findViews(ReleaseRow.self, in: content).count == 3 }, seconds: 10)
    let rows = findViews(ReleaseRow.self, in: content)
    expect(rows.count == 3, "the sheet lists the three releases")
    var events: [String] = []
    for row in rows {
        row.onStart = { item in events.append("start \(item.item.release)") }
        row.onDownload = { item in events.append("download \(item.item.release)") }
        row.onCancel = { item in events.append("cancel \(item.item.release)") }
    }
    let buttons = findViews(ReleaseAction.self, in: content).filter { !$0.isHidden }
    expect(buttons.count == 3, "each release has one button shown: \(buttons.count)")
    let labels = buttons.map { $0.accessibilityLabel() ?? "" }
    expect(buttons.allSatisfy { $0.accessibilityRole() == .button }, "each release button is a button to accessibility")

    window.contentView?.layoutSubtreeIfNeeded()
    window.recalculateKeyViewLoop()
    var order: [String] = [labels[0]]
    var cursor: NSView? = buttons[0]
    for _ in 0..<200 {
        guard let next = cursor?.nextKeyView, next !== buttons[0] else { break }
        if let button = next as? ReleaseAction, !button.isHidden {
            order.append(button.accessibilityLabel() ?? "")
        }
        cursor = next
    }
    expect(order == labels, "Tab reaches the rows in their order: \(order)")

    _ = window.makeFirstResponder(buttons[0])
    expect(window.firstResponder === buttons[0], "a row takes keyboard focus")
    buttons[0].keyDown(with: key(" ", 49, in: window))
    buttons[2].keyDown(with: key("\r", 36, in: window))
    buttons[1].keyDown(with: key(" ", 49, in: window))
    expect(events == ["download 5.1.1", "download 6.0", "start 6.1.3"], "Space and Return activate the focused row: \(events)")
    expect(emulator.count("launch") == 0 && emulator.count("firmware_download") == 0, "activation with the test closures starts nothing")
}
