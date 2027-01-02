// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

struct Defaults {
    let sessionsFolder: String
    let runsFolder: String
    let settingsFile: String
    let applicationFirmwareFolder: String
    let cli: String

    init(_ json: [String: Any]) throws {
        guard let sessions = json.text("sessions_folder"),
              let runs = json.text("runs_folder"),
              let settings = json.text("settings_file"),
              let firmware = json.text("application_firmware_folder"),
              let cli = json.text("cli") else {
            throw ClientError(message: "The client library reported incomplete defaults.")
        }
        sessionsFolder = sessions
        runsFolder = runs
        settingsFile = settings
        applicationFirmwareFolder = firmware
        self.cli = cli
    }
}

struct SessionInfo: Equatable {
    let id: String
    let pid: Int
    let label: String
    let device: String
    let release: String
    let startedMs: Double

    init?(_ json: [String: Any]) {
        guard let id = json.text("id"), let device = json.text("device") else { return nil }
        self.id = id
        self.device = device
        pid = Int(json.number("pid") ?? 0)
        label = json.text("label") ?? ""
        release = json.text("release") ?? ""
        startedMs = json.number("started_ms") ?? 0
    }

    var displayName: String {
        label.isEmpty ? "\(DeviceNames.name(for: device)), iOS \(release)" : label
    }

    var touchSize: CGSize {
        device.hasPrefix("iPad") ? CGSize(width: 768, height: 1024) : CGSize(width: 320, height: 480)
    }
}

enum FirmwareState: Equatable {
    case notDownloaded
    case downloading(done: Double, total: Double)
    case installed
    case failed(message: String)

    var presentation: (symbol: String, text: String) {
        switch self {
        case .notDownloaded:
            return ("arrow.down.circle", "Not downloaded")
        case .downloading:
            return ("arrow.down.circle", "Downloading")
        case .installed:
            return ("checkmark.circle.fill", "Installed")
        case .failed(let message):
            return ("exclamationmark.triangle.fill", "Failed: \(message)")
        }
    }
}

struct FirmwareItem {
    let device: String
    let release: String
    let build: String
    let rootfs: String
    let state: FirmwareState
    let ownedByApplication: Bool
    let startable: Bool
    let bytes: Double?
    let downloadBytes: Double?

    init(device: String, release: String, build: String, rootfs: String, state: FirmwareState, ownedByApplication: Bool, startable: Bool, bytes: Double?, downloadBytes: Double?) {
        self.device = device
        self.release = release
        self.build = build
        self.rootfs = rootfs
        self.state = state
        self.ownedByApplication = ownedByApplication
        self.startable = startable
        self.bytes = bytes
        self.downloadBytes = downloadBytes
    }

    init?(_ json: [String: Any]) {
        guard let device = json.text("device"), let release = json.text("release") else {
            return nil
        }
        let downloadBytes = json.number("download_bytes")
        let state: FirmwareState
        switch json.text("state") {
        case "downloaded": state = .installed
        case "downloading": state = .downloading(done: json.number("bytes") ?? 0, total: downloadBytes ?? 0)
        case "not_downloaded": state = .notDownloaded
        default: state = .failed(message: "unknown state")
        }
        self.init(device: device, release: release, build: json.text("build") ?? "", rootfs: json.text("rootfs") ?? "",
                  state: state, ownedByApplication: json.flag("owned_by_application") ?? false,
                  startable: json.flag("startable") ?? false, bytes: json.number("bytes"), downloadBytes: downloadBytes)
    }

    func with(state: FirmwareState) -> FirmwareItem {
        FirmwareItem(device: device, release: release, build: build, rootfs: rootfs, state: state,
                     ownedByApplication: ownedByApplication, startable: startable, bytes: bytes, downloadBytes: downloadBytes)
    }
}

struct AppSettings {
    var timeDilation: Int
    var network: String
    var graphics: String
    var cacheFolder: String

    init(_ json: [String: Any]) {
        timeDilation = Int(json.number("time_dilation") ?? 1)
        network = json.text("network") ?? "host"
        graphics = json.text("graphics") ?? "software"
        cacheFolder = json.text("cache_folder") ?? ""
    }

    var payload: [String: Any] {
        ["time_dilation": timeDilation, "network": network, "graphics": graphics, "cache_folder": cacheFolder]
    }
}

enum Format {
    static func uptime(since startedMs: Double) -> String {
        let now = Date().timeIntervalSince1970 * 1000
        let seconds = max(0, Int((now - startedMs) / 1000))
        return String(format: "%ld:%02ld:%02ld", seconds / 3600, (seconds / 60) % 60, seconds % 60)
    }

    static func size(_ bytes: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes), countStyle: .file)
    }
}
