// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

enum PackageDrop {
    static let pasteboardTypes: [NSPasteboard.PasteboardType] = [.fileURL]

    static func fileURLs(_ pasteboard: NSPasteboard) -> [URL] {
        pasteboard.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true]) as? [URL] ?? []
    }

    static func fits(_ url: URL) -> Bool {
        let extensionName = url.pathExtension.lowercased()
        if extensionName == "ipa" || extensionName == "deb" {
            return true
        }
        var isDirectory: ObjCBool = false
        return extensionName == "app" && FileManager.default.fileExists(atPath: url.path, isDirectory: &isDirectory) && isDirectory.boolValue
    }

    static func fits(_ urls: [URL]) -> Bool {
        urls.contains(where: fits)
    }

    static func handle(_ urls: [URL], into session: SessionInfo, in window: NSWindow?,
                       progress: @escaping (String?) -> Void = { _ in }) {
        let queue = urls.filter(fits)
        guard !queue.isEmpty else { return }
        DispatchQueue.global(qos: .userInitiated).async {
            var failures: [String] = []
            var installed: [String] = []
            for url in queue {
                DispatchQueue.main.async { progress(url.lastPathComponent) }
                if let message = refusal(for: url) {
                    failures.append("\(url.lastPathComponent): \(message)")
                    continue
                }
                let done = DispatchSemaphore(value: 0)
                var outcome: Result<String, Error>?
                install(url, into: session) { result in
                    outcome = result
                    done.signal()
                }
                done.wait()
                switch outcome {
                case .success(let identifier):
                    installed.append(identifier)
                case .failure(let error):
                    failures.append("\(url.lastPathComponent): \(Problem(error).title) \(Problem(error).advice)")
                case .none:
                    failures.append("\(url.lastPathComponent): the install did not finish")
                }
            }
            DispatchQueue.main.async {
                progress(nil)
                if failures.isEmpty, queue.count == 1, let identifier = installed.first {
                    open(identifier, in: session)
                } else if !failures.isEmpty {
                    report(failures, installed: installed.count, of: queue.count, in: window)
                }
            }
        }
    }

    private static func open(_ identifier: String, in session: SessionInfo) {
        DispatchQueue.global(qos: .userInitiated).async {
            _ = try? Client.object("launch-app", ["session": session.id, "identifier": identifier])
        }
    }

    private static func report(_ failures: [String], installed: Int, of total: Int, in window: NSWindow?) {
        let alert = NSAlert()
        alert.messageText = "\(total - failures.count) of \(total) installed."
        alert.informativeText = failures.joined(separator: "\n")
        alert.addButton(withTitle: "OK")
        if let window {
            alert.beginSheetModal(for: window) { _ in }
        } else {
            alert.runModal()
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
