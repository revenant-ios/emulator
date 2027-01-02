// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class FirmwareDownloads {
    struct Transfer {
        let device: String
        let release: String
        var done: Double
        var total: Double
        var cancelling: Bool
    }

    static let shared = FirmwareDownloads(calls: ClientCalls())
    static let didChange = Notification.Name("revenant.firmware-downloads.changed")
    static let didFinish = Notification.Name("revenant.firmware-downloads.finished")
    static let didFail = Notification.Name("revenant.firmware-downloads.failed")

    private(set) var transfers: [String: Transfer] = [:]
    private var timer: Timer?
    private var polling = false
    private let calls: EmulatorCalls

    init(calls: EmulatorCalls) {
        self.calls = calls
    }

    static func key(device: String, release: String) -> String {
        "\(device)/\(release)"
    }

    var isRunning: Bool {
        !transfers.isEmpty
    }

    func transfer(_ key: String) -> Transfer? {
        transfers[key]
    }

    func start(device: String, release: String, folder: String, total: Double) {
        let key = Self.key(device: device, release: release)
        guard transfers[key] == nil else { return }
        transfers[key] = Transfer(device: device, release: release, done: 0, total: total, cancelling: false)
        changed()
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { try self.calls.object("firmware_download", ["device": device, "release": release, "application_folder": folder]) }
            DispatchQueue.main.async {
                switch result {
                case .success:
                    self.startPolling()
                case .failure(let error):
                    self.transfers[key] = nil
                    self.changed()
                    Self.report(title: "The download could not be started.", reason: error.localizedDescription)
                }
            }
        }
    }

    func cancel(_ key: String) {
        guard var transfer = transfers[key], !transfer.cancelling else { return }
        transfer.cancelling = true
        transfers[key] = transfer
        changed()
        let device = transfer.device
        let release = transfer.release
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { try self.calls.object("firmware_download_cancel", ["device": device, "release": release]) }
            DispatchQueue.main.async {
                guard case .failure(let error) = result else { return }
                self.transfers[key]?.cancelling = false
                self.changed()
                Self.report(title: "The download could not be stopped.", reason: error.localizedDescription)
            }
        }
    }

    static func present(_ notification: Notification, in window: NSWindow?) {
        let alert = NSAlert()
        alert.messageText = notification.userInfo?["title"] as? String ?? ""
        alert.informativeText = notification.userInfo?["reason"] as? String ?? ""
        alert.addButton(withTitle: "OK")
        if let window {
            alert.beginSheetModal(for: window) { _ in }
        } else {
            alert.runModal()
        }
    }

    private func startPolling() {
        guard timer == nil else { return }
        timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            self?.poll()
        }
    }

    private func stopPolling() {
        timer?.invalidate()
        timer = nil
    }

    private func poll() {
        guard !polling else { return }
        polling = true
        DispatchQueue.global(qos: .utility).async {
            let result = Result { try self.calls.records("firmware_download_status") }
            DispatchQueue.main.async {
                self.apply(result)
            }
        }
    }

    private func apply(_ result: Result<[[String: Any]], Error>) {
        polling = false
        let jobs: [[String: Any]]
        switch result {
        case .success(let reply):
            jobs = reply
        case .failure(let error):
            transfers = [:]
            stopPolling()
            changed()
            Self.report(title: "The download status could not be read.", reason: error.localizedDescription)
            return
        }
        var finished: [(device: String, release: String, status: String, message: String)] = []
        for job in jobs {
            guard let device = job.text("device"), let release = job.text("release") else { continue }
            let key = Self.key(device: device, release: release)
            guard var transfer = transfers[key] else { continue }
            let status = job.text("status") ?? ""
            if status == "running" {
                transfer.done = job.number("bytes_done") ?? transfer.done
                transfer.total = job.number("bytes_total") ?? transfer.total
                transfers[key] = transfer
            } else {
                transfers[key] = nil
                finished.append((device, release, status, job.text("message") ?? ""))
            }
        }
        for item in finished {
            switch item.status {
            case "installed", "cancelled":
                NotificationCenter.default.post(name: Self.didFinish, object: nil,
                                                userInfo: ["device": item.device, "release": item.release, "status": item.status])
            default:
                Self.report(title: "iOS \(item.release) for \(DeviceNames.name(for: item.device)) could not be downloaded.",
                            reason: item.message.isEmpty ? "The download stopped without a reason." : item.message)
            }
        }
        if transfers.isEmpty {
            stopPolling()
        }
        changed()
    }

    private func changed() {
        NotificationCenter.default.post(name: Self.didChange, object: nil)
    }

    private static func report(title: String, reason: String) {
        NotificationCenter.default.post(name: didFail, object: nil, userInfo: ["title": title, "reason": reason])
    }
}
