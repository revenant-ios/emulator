// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

struct DeviceState {
    let supported: Bool
    let front: String
    let locked: Bool
    let passcode: Bool

    init?(_ reply: [String: Any]) {
        guard let supported = reply.flag("supported") else { return nil }
        self.supported = supported
        front = reply.text("front") ?? ""
        locked = reply.flag("locked") ?? false
        passcode = reply.flag("passcode") ?? false
    }

    var frontApplication: String? {
        front.isEmpty || front == DeviceStateStore.springBoard ? nil : front
    }
}

enum SessionActivity {
    static let didChange = Notification.Name("revenant.session-activity.changed")

    static let applicationsDidChange = Notification.Name("revenant.session-applications.changed")

    static func post(_ session: String, _ text: String?) {
        NotificationCenter.default.post(name: didChange, object: nil, userInfo: ["session": session, "text": text ?? ""])
    }

    static func applicationsChanged(_ session: String) {
        NotificationCenter.default.post(name: applicationsDidChange, object: nil, userInfo: ["session": session])
    }

    static func quit(_ identifier: String, name: String, session: String, window: NSWindow?, completion: @escaping () -> Void) {
        post(session, "Quitting \(name)…")
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { try Client.object("quit-app", ["session": session, "identifier": identifier]) }
            DispatchQueue.main.async {
                post(session, nil)
                DeviceStateStore.shared.refresh(session)
                completion()
                let failure: String?
                switch result {
                case .success(let reply): failure = reply.flag("ok") == true ? nil : (reply.text("error") ?? "")
                case .failure(let error): failure = error.localizedDescription
                }
                guard let failure else { return }
                let alert = NSAlert()
                alert.messageText = "The application could not be quit."
                alert.informativeText = failure
                alert.addButton(withTitle: "OK")
                if let window {
                    alert.beginSheetModal(for: window) { _ in }
                } else {
                    alert.runModal()
                }
            }
        }
    }
}

final class DeviceStateStore {
    static let shared = DeviceStateStore(calls: ClientCalls())
    static let didChange = Notification.Name("revenant.device-state.changed")
    static let springBoard = "com.apple.springboard"

    private var states: [String: DeviceState] = [:]
    private var pending: Set<String> = []

    private let calls: EmulatorCalls

    init(calls: EmulatorCalls) {
        self.calls = calls
    }

    func state(_ session: String) -> DeviceState? {
        states[session]
    }

    func refresh(_ session: String) {
        guard pending.insert(session).inserted else { return }
        DispatchQueue.global(qos: .utility).async {
            let result = Result { try self.calls.object("device_state", ["session": session]) }
            DispatchQueue.main.async {
                self.pending.remove(session)
                self.states[session] = (try? result.get()).flatMap { DeviceState($0) }
                NotificationCenter.default.post(name: DeviceStateStore.didChange, object: nil, userInfo: ["session": session])
            }
        }
    }
}
