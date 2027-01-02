import AppKit

private let installed = "org.revenant.installproof"

func testDeleteApp() {
    confirmedDeleteCallsOnceAndRefreshes()
    cancelCallsNothing()
    refusalShowsItsReason()
}

private func listing(_ emulator: FakeEmulator) -> [String: Any] {
    let deleted = emulator.count("delete-app") > 0
    var applications = [appEntry("com.apple.Maps", "Maps", deletable: false)]
    if !deleted {
        applications.append(appEntry(installed, "Install Proof", deletable: true))
    }
    return ["applications": applications]
}

private func confirmedDeleteCallsOnceAndRefreshes() {
    var emulator: FakeEmulator!
    emulator = FakeEmulator { function, _ in
        switch function {
        case "apps": return listing(emulator)
        case "delete-app": return ["ok": true, "error": ""]
        case "device_state": return ["supported": false]
        default: throw ClientError(message: "unexpected \(function)")
        }
    }
    var reports: [(String, String)] = []
    let menu = SessionMenu(session: session(), window: nil, onOpen: nil, onDetails: nil, calls: emulator,
                           states: DeviceStateStore(calls: emulator)) { title, reason in
        reports.append((title, reason))
    }
    menu.refreshApplications()
    pump(until: { menu.applications.count == 2 }, seconds: 10)
    expect(menu.applications.count == 2, "the deletable application is listed before the delete")
    menu.deleteAnswered(.alertFirstButtonReturn, identifier: installed)
    pump(until: { emulator.count("apps") >= 2 && menu.applications.count == 1 }, seconds: 10)
    expect(emulator.count("delete-app") == 1, "a confirmed delete calls the client once: \(emulator.count("delete-app"))")
    expect(menu.applications.compactMap { $0["identifier"] as? String } == ["com.apple.Maps"], "the list is read again after the delete")
    expect(reports.isEmpty, "a delete that worked reports nothing")
    pump(until: { emulator.count("device_state") >= 1 }, seconds: 10)
    expect(emulator.count("device_state") >= 1, "the state is read through the menu's store after a delete")
}

private func cancelCallsNothing() {
    let emulator = FakeEmulator { function, _ in
        throw ClientError(message: "cancel must not call \(function)")
    }
    let menu = SessionMenu(session: session(), window: nil, onOpen: nil, onDetails: nil, calls: emulator) { _, _ in }
    menu.deleteAnswered(.alertSecondButtonReturn, identifier: installed)
    pump(until: { false }, seconds: 0.3)
    expect(emulator.total == 0, "cancelling the confirmation calls nothing: \(emulator.total) calls")
}

private func refusalShowsItsReason() {
    let emulator = FakeEmulator { function, _ in
        switch function {
        case "delete-app": return ["ok": false, "error": "installd refused the request"]
        case "apps": return ["applications": []]
        case "device_state": return ["supported": false]
        default: throw ClientError(message: "unexpected \(function)")
        }
    }
    var reports: [(String, String)] = []
    let menu = SessionMenu(session: session(), window: nil, onOpen: nil, onDetails: nil, calls: emulator,
                           states: DeviceStateStore(calls: emulator)) { title, reason in
        reports.append((title, reason))
    }
    menu.deleteAnswered(.alertFirstButtonReturn, identifier: installed)
    pump(until: { !reports.isEmpty }, seconds: 10)
    expect(reports.count == 1, "a refused delete is reported once")
    expect(reports.first?.0 == "The application could not be deleted.", "a refused delete has its title")
    expect(reports.first?.1 == "installd refused the request", "a refused delete gives the emulator's reason: \(reports)")
}
