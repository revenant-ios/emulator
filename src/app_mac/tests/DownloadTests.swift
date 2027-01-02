import AppKit

private let device = "iPhone4,1"
private let release = "5.1.1"
private let key = "\(device)/\(release)"
private let finishedName = FirmwareDownloads.didFinish
private let failedName = FirmwareDownloads.didFail

func testDownloads() {
    progressThenFinish()
    cancelStops()
    refusalShowsReason()
    failureThenRetry()
    twoTransfersAtOnce()
    sheetShowsDownloadedMark()
}

private func downloadEmulator(start: Replies, status: Replies, cancels: Counter = Counter()) -> FakeEmulator {
    FakeEmulator { function, _ in
        switch function {
        case "firmware_download":
            return try start.next()
        case "firmware_download_status":
            return try status.next()
        case "firmware_download_cancel":
            _ = cancels.next()
            return [String: Any]()
        default:
            throw ClientError(message: "unexpected \(function)")
        }
    }
}

private func progressThenFinish() {
    let emulator = downloadEmulator(
        start: Replies([["started": true]]),
        status: Replies([
            [job(device, release, "running", done: 100, total: 700)],
            [job(device, release, "running", done: 400, total: 700)],
            [job(device, release, "installed", done: 700, total: 700)],
        ]))
    let downloads = FirmwareDownloads(calls: emulator)
    let notices = Notices([finishedName, failedName])
    var seen: [Double] = []
    downloads.start(device: device, release: release, folder: "/nonexistent/firmware", total: 700)
    expect(downloads.transfer(key) != nil, "a started download is a transfer at once")
    pump(until: {
        if let done = downloads.transfer(key)?.done, seen.last != done {
            seen.append(done)
        }
        return !notices.all(finishedName).isEmpty
    }, seconds: 20)
    expect(seen.contains(100) && seen.contains(400), "progress polls are shown as they arrive: \(seen)")
    let finished = notices.all(finishedName)
    expect(finished.count == 1 && finished.first?["status"] as? String == "installed", "a finished download says installed")
    expect(downloads.transfer(key) == nil, "a finished download is no longer a transfer")
    expect(!downloads.isRunning, "no download is left running")
}

private func cancelStops() {
    let cancels = Counter()
    let emulator = downloadEmulator(
        start: Replies([["started": true]]),
        status: Replies([
            [job(device, release, "running", done: 100, total: 700)],
            [job(device, release, "running", done: 150, total: 700)],
            [job(device, release, "cancelled", done: 150, total: 700)],
        ]), cancels: cancels)
    let downloads = FirmwareDownloads(calls: emulator)
    let notices = Notices([finishedName, failedName])
    downloads.start(device: device, release: release, folder: "/nonexistent/firmware", total: 700)
    pump(until: { (downloads.transfer(key)?.done ?? 0) >= 100 }, seconds: 10)
    downloads.cancel(key)
    expect(downloads.transfer(key)?.cancelling == true, "cancelling is shown at once")
    pump(until: { !notices.all(finishedName).isEmpty }, seconds: 20)
    expect(cancels.current == 1, "cancel calls the client once")
    let finished = notices.all(finishedName)
    expect(finished.count == 1 && finished.first?["status"] as? String == "cancelled", "a cancelled download reports cancelled")
    expect(notices.all(failedName).isEmpty, "a cancelled download is not a failure")
}

private func refusalShowsReason() {
    let emulator = FakeEmulator { function, _ in
        guard function == "firmware_download" else { throw ClientError(message: "unexpected \(function)") }
        throw ClientError(message: "iOS 5.1.1 for iPhone4,1 is already downloading")
    }
    let downloads = FirmwareDownloads(calls: emulator)
    let notices = Notices([failedName])
    downloads.start(device: device, release: release, folder: "/nonexistent/firmware", total: 700)
    pump(until: { !notices.all(failedName).isEmpty }, seconds: 10)
    let failed = notices.all(failedName)
    expect(failed.count == 1, "a refused start is reported once")
    expect(failed.first?["title"] as? String == "The download could not be started.", "a refused start has its title")
    expect(failed.first?["reason"] as? String == "iOS 5.1.1 for iPhone4,1 is already downloading", "a refused start gives the client's reason")
    expect(downloads.transfer(key) == nil, "a refused start is no transfer")
}

private func failureThenRetry() {
    let emulator = downloadEmulator(
        start: Replies([["started": true]]),
        status: Replies([
            [job(device, release, "failed", message: "The server refused the connection.")],
            [job(device, release, "installed", done: 700, total: 700)],
        ]))
    let downloads = FirmwareDownloads(calls: emulator)
    let notices = Notices([finishedName, failedName])
    downloads.start(device: device, release: release, folder: "/nonexistent/firmware", total: 700)
    pump(until: { !notices.all(failedName).isEmpty }, seconds: 10)
    let failed = notices.all(failedName)
    expect(failed.count == 1 && failed.first?["reason"] as? String == "The server refused the connection.", "a failed download gives its reason")
    expect(downloads.transfer(key) == nil, "a failed download is no transfer, so it can be retried")
    downloads.start(device: device, release: release, folder: "/nonexistent/firmware", total: 700)
    pump(until: { !notices.all(finishedName).isEmpty }, seconds: 10)
    let finished = notices.all(finishedName)
    expect(finished.count == 1 && finished.first?["status"] as? String == "installed", "a retried download finishes")
}

private func twoTransfersAtOnce() {
    let other = "6.0"
    let otherKey = "\(device)/\(other)"
    let emulator = downloadEmulator(
        start: Replies([["started": true]]),
        status: Replies([
            [job(device, release, "running", done: 100, total: 700), job(device, other, "running", done: 50, total: 500)],
            [job(device, release, "installed", done: 700, total: 700), job(device, other, "installed", done: 500, total: 500)],
        ]))
    let downloads = FirmwareDownloads(calls: emulator)
    let notices = Notices([finishedName, failedName])
    downloads.start(device: device, release: release, folder: "/nonexistent/firmware", total: 700)
    downloads.start(device: device, release: other, folder: "/nonexistent/firmware", total: 500)
    var bothRunning = false
    pump(until: {
        bothRunning = bothRunning || (downloads.transfer(key) != nil && downloads.transfer(otherKey) != nil && downloads.transfers.count == 2)
        return notices.all(finishedName).count == 2
    }, seconds: 20)
    expect(bothRunning, "two downloads are transfers at once")
    let finished = notices.all(finishedName).compactMap { $0["release"] as? String }.sorted()
    expect(finished == [release, other], "each of the two downloads finishes: \(finished)")
    expect(!downloads.isRunning, "both downloads are done")
}

private func sheetShowsDownloadedMark() {
    let listings = Replies([
        [
            ["device": "iPhone4,1", "release": "6.1.3", "build": "10B329", "rootfs": "/nonexistent/a", "state": "downloaded", "startable": true, "download_bytes": 700e6],
            ["device": "iPhone4,1", "release": release, "build": "9B206", "rootfs": "/nonexistent/b", "state": "not_downloaded", "startable": true, "download_bytes": 700e6],
        ],
        [
            ["device": "iPhone4,1", "release": "6.1.3", "build": "10B329", "rootfs": "/nonexistent/a", "state": "downloaded", "startable": true, "download_bytes": 700e6],
            ["device": "iPhone4,1", "release": release, "build": "9B206", "rootfs": "/nonexistent/b", "state": "downloaded", "startable": true, "download_bytes": 700e6],
        ],
    ])
    let status = Replies([
        [job(device, release, "running", done: 100, total: 700)],
        [job(device, release, "installed", done: 700, total: 700)],
    ])
    let emulator = FakeEmulator { function, _ in
        switch function {
        case "firmware": return try listings.next()
        case "firmware_download": return ["started": true]
        case "firmware_download_status": return try status.next()
        case "folder_bytes": return ["bytes": 0]
        default: throw ClientError(message: "unexpected \(function)")
        }
    }
    let downloads = FirmwareDownloads(calls: emulator)
    let sheet = NewSessionController(defaults: try! testDefaults(), calls: emulator, downloads: downloads) { _ in }
    guard let content = sheet.window?.contentView else {
        expect(false, "the sheet has a content view")
        return
    }
    pump(until: { findViews(ReleaseRow.self, in: content).count == 2 }, seconds: 10)
    guard let row = findViews(ReleaseRow.self, in: content).first(where: { $0.row.item.release == release }) else {
        expect(false, "the sheet lists the 5.1.1 row")
        return
    }
    row.onDownload?(row.row)
    expect(downloads.transfer(key) != nil, "a click starts the download through the owner")
    pump(until: { (downloads.transfer(key)?.done ?? 0) >= 100 }, seconds: 10)
    expect((downloads.transfer(key)?.done ?? 0) >= 100, "the running transfer has its progress")
    pump(until: {
        findViews(ReleaseAction.self, in: content).contains { $0.accessibilityLabel()?.hasPrefix("iOS 5.1.1, Installed") == true }
    }, seconds: 20)
    let rows = findViews(ReleaseRow.self, in: content).filter { $0.row.item.release == release }
    let marked = rows.flatMap { findViews(NSImageView.self, in: $0) }.contains {
        !$0.isHidden && $0.accessibilityLabel() == "Installed"
    }
    expect(marked, "a finished download turns the row into the downloaded mark")
    expect(!downloads.isRunning, "the owner has no transfer left after the download")
}
