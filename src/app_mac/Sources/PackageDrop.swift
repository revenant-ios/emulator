// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

enum PackageDrop {
    static let pasteboardTypes: [NSPasteboard.PasteboardType] = [.fileURL]

    static func fileURLs(_ pasteboard: NSPasteboard) -> [URL] {
        pasteboard.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true]) as? [URL] ?? []
    }

    static func handle(_ urls: [URL], into session: SessionInfo, in window: NSWindow?) {
        guard let url = urls.first else { return }
        DispatchQueue.global(qos: .userInitiated).async {
            let message = refusal(for: url)
            DispatchQueue.main.async {
                if let message {
                    let alert = NSAlert()
                    alert.messageText = message
                    alert.addButton(withTitle: "OK")
                    if let window {
                        alert.beginSheetModal(for: window) { _ in }
                    } else {
                        alert.runModal()
                    }
                    return
                }
                install(url, into: session) { result in
                    if case .failure(let error) = result {
                        Problem.present(error, in: window)
                    }
                }
            }
        }
    }

    static func refusal(for url: URL) -> String? {
        let inspected: [String: Any]
        do {
            inspected = try Client.object("inspect_package", ["path": url.path])
        } catch {
            return "This file is not an app this session can install."
        }
        switch inspected.text("kind") {
        case "ipa", "app":
            if let refusal = inspected.text("refusal") {
                return refusal
            }
            return nil
        case "deb":
            return nil
        default:
            return "This file is not an app this session can install."
        }
    }

    static func install(_ url: URL, into session: SessionInfo, completion: @escaping (Result<String, Error>) -> Void) {
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { () throws -> String in
                let reply = try Client.object("install", ["session": session.id, "package": url.path, "timeout_ms": 600000])
                return reply.text("bundle_identifier") ?? url.lastPathComponent
            }
            DispatchQueue.main.async {
                completion(result)
            }
        }
    }
}
