// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class LogController: NSWindowController, NSWindowDelegate {
    private weak var live: LiveSessionController?
    private let onClose: () -> Void
    private let scroll: NSScrollView
    private let textView: NSTextView
    private let font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)

    init(live: LiveSessionController, title: String, onClose: @escaping () -> Void) {
        self.live = live
        self.onClose = onClose
        scroll = NSTextView.scrollableTextView()
        textView = scroll.documentView as! NSTextView
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 680, height: 420),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable],
                              backing: .buffered, defer: false)
        window.title = title
        window.isReleasedWhenClosed = false
        super.init(window: window)
        window.delegate = self
        textView.isEditable = false
        textView.isSelectable = true
        textView.font = font
        textView.setAccessibilityLabel("Session log")
        window.contentView = scroll
    }

    required init?(coder: NSCoder) {
        fatalError("LogController is created in code only")
    }

    func load() {
        live?.request("subscribe log")
        live?.execute("log", ["count": 200]) { [weak self] result in
            switch result {
            case .success(let reply):
                reply.strings("records").forEach { self?.append($0) }
            case .failure(let error):
                self?.append("Could not read the log: \(Problem(error).title)")
            }
        }
    }

    func append(_ line: String) {
        let text = NSAttributedString(string: line + "\n", attributes: [.font: font, .foregroundColor: NSColor.textColor])
        textView.textStorage?.append(text)
        textView.scrollToEndOfDocument(nil)
    }

    func windowWillClose(_ notification: Notification) {
        live?.request("unsubscribe log")
        let onClose = self.onClose
        DispatchQueue.main.async {
            onClose()
        }
    }
}
