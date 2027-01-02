// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

enum PackageDrop {
    static let pasteboardTypes: [NSPasteboard.PasteboardType] = [.fileURL]
    static let accepted = "Only .ipa and .deb files and .app folders can be installed in a session."

    struct Inspection {
        let kind: String
        let name: String
        let refusal: String?
    }

    struct Installed {
        let identifier: String
        let name: String
        let openable: Bool
    }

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
        guard !queue.isEmpty else {
            refuse(urls, in: window)
            return
        }
        let skipped = urls.filter { !fits($0) }
        DispatchQueue.global(qos: .userInitiated).async {
            var failures: [String] = skipped.map { "\($0.lastPathComponent): not an .ipa, .deb or .app folder" }
            var installed: [Installed] = []
            for (index, url) in queue.enumerated() {
                let label = queue.count > 1 ? "Installing \(index + 1) of \(queue.count): \(url.lastPathComponent)" : "Installing \(url.lastPathComponent)"
                DispatchQueue.main.async { progress(label) }
                let inspection = inspect(url)
                if let refusal = inspection.refusal {
                    failures.append("\(url.lastPathComponent): \(refusal)")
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
                    installed.append(Installed(identifier: identifier, name: inspection.name, openable: inspection.kind != "deb"))
                case .failure(let error):
                    failures.append("\(url.lastPathComponent): \(Problem(error).title) \(Problem(error).advice)")
                case .none:
                    failures.append("\(url.lastPathComponent): the install did not finish")
                }
            }
            DispatchQueue.main.async {
                progress(nil)
                if !installed.isEmpty {
                    SessionActivity.applicationsChanged(session.id)
                }
                if failures.isEmpty, installed.count == 1, let only = installed.first, only.openable {
                    offerOpen(only, in: session, window: window)
                } else {
                    report(failures, installed: installed.count, of: queue.count, in: window)
                }
            }
        }
    }

    private static func offerOpen(_ application: Installed, in session: SessionInfo, window: NSWindow?) {
        let alert = NSAlert()
        alert.messageText = "Open \(application.name)?"
        alert.informativeText = "It is installed in this session."
        alert.addButton(withTitle: "Open")
        alert.addButton(withTitle: "Not Now")
        present(alert, in: window) { response in
            guard response == .alertFirstButtonReturn else { return }
            DispatchQueue.global(qos: .userInitiated).async {
                let result = Result { () throws -> [String: Any] in
                    let reply = try Client.object("launch-app", ["session": session.id, "identifier": application.identifier])
                    if reply.flag("ok") == false {
                        throw ClientError(message: reply.text("error") ?? "The emulator gave no reason.")
                    }
                    return reply
                }
                DispatchQueue.main.async {
                    SessionActivity.applicationsChanged(session.id)
                    guard case .failure(let error) = result else { return }
                    let failed = NSAlert()
                    failed.messageText = "The application could not be opened."
                    failed.informativeText = error.localizedDescription
                    failed.addButton(withTitle: "OK")
                    present(failed, in: window)
                }
            }
        }
    }

    private static func report(_ failures: [String], installed: Int, of total: Int, in window: NSWindow?) {
        let alert = NSAlert()
        alert.messageText = "\(installed) of \(total) installed."
        alert.informativeText = failures.isEmpty ? "" : failures.joined(separator: "\n")
        alert.addButton(withTitle: "OK")
        present(alert, in: window)
    }

    static func refuse(_ urls: [URL], in window: NSWindow?) {
        let alert = NSAlert()
        alert.messageText = urls.count == 1 ? "\(urls[0].lastPathComponent) cannot be installed." : "These files cannot be installed."
        alert.informativeText = accepted
        alert.addButton(withTitle: "OK")
        present(alert, in: window)
    }

    private static func present(_ alert: NSAlert, in window: NSWindow?, completion: @escaping (NSApplication.ModalResponse) -> Void = { _ in }) {
        if let window {
            alert.beginSheetModal(for: window, completionHandler: completion)
        } else {
            completion(alert.runModal())
        }
    }

    static func inspect(_ url: URL) -> Inspection {
        let fallback = url.deletingPathExtension().lastPathComponent
        guard let reply = try? Client.object("inspect_package", ["path": url.path]) else {
            return Inspection(kind: "", name: fallback, refusal: accepted)
        }
        let name = reply.text("display_name").flatMap { $0.isEmpty ? nil : $0 } ?? fallback
        switch reply.text("kind") {
        case "ipa", "app":
            return Inspection(kind: reply.text("kind") ?? "", name: name, refusal: reply.text("refusal"))
        case "deb":
            return Inspection(kind: "deb", name: name, refusal: nil)
        default:
            return Inspection(kind: "", name: name, refusal: accepted)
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
