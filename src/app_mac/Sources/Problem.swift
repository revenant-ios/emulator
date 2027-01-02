// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

struct Problem {
    let title: String
    let advice: String
    let detail: String

    init(_ error: Error) {
        let text = error.localizedDescription
        detail = text
        let rules: [(needles: [String], title: String, advice: String)] = [
            (["no session supervisor", "no emulator program", "cannot start "],
             "The emulator is not installed.", "Reinstall RevenantEmulator, then try again."),
            (["connection to the session was lost"],
             "The connection to the session was lost.", "The session may still be running. Try again."),
            (["cannot send to the session"],
             "The session has ended.", "Start a new session from the New Session button."),
            (["cannot connect to", "no hello from"],
             "The session is not responding.", "Stop the session and start it again."),
            (["no session matches", "more than one session"],
             "That session is not running.", "Choose a session from the list."),
            (["did not announce", "exited before it announced"],
             "The session did not start.", "Try again. If it keeps failing, check the firmware with Add Firmware."),
            (["did not exit within"],
             "The session did not stop in time.", "Wait a moment and try again."),
            (["launch needs device", "no firmware"],
             "The firmware is missing or incomplete.", "Add the firmware again with Add Firmware."),
            (["client library", "unexpected reply", "incomplete defaults", "cannot be read"],
             "RevenantEmulator could not read its data.", "Quit and open the app again."),
        ]
        if let rule = rules.first(where: { rule in rule.needles.contains { text.contains($0) } }) {
            title = rule.title
            advice = rule.advice
        } else {
            title = "Something went wrong."
            advice = "Try again. If it keeps happening, choose Show Details and send the text."
        }
    }

    static func present(_ error: Error, in window: NSWindow?) {
        let problem = Problem(error)
        let alert = NSAlert()
        alert.messageText = problem.title
        alert.informativeText = problem.advice
        alert.addButton(withTitle: "OK")
        alert.addButton(withTitle: "Show Details")
        let show: (NSApplication.ModalResponse) -> Void = { response in
            guard response == .alertSecondButtonReturn else { return }
            let details = NSAlert()
            details.messageText = "Details"
            details.addButton(withTitle: "OK")
            let text = NSTextView(frame: NSRect(x: 0, y: 0, width: 460, height: 140))
            text.string = problem.detail
            text.isEditable = false
            text.isSelectable = true
            text.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
            let scroll = NSScrollView(frame: text.frame)
            scroll.documentView = text
            scroll.hasVerticalScroller = true
            details.accessoryView = scroll
            if let window {
                details.beginSheetModal(for: window) { _ in }
            } else {
                details.runModal()
            }
        }
        if let window {
            alert.beginSheetModal(for: window, completionHandler: show)
        } else {
            show(alert.runModal())
        }
    }
}
