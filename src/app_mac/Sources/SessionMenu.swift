// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class SessionMenu: NSObject {
    let session: SessionInfo
    private weak var window: NSWindow?
    private let onOpen: (() -> Void)?
    private let onDetails: (() -> Void)?
    private(set) var applications: [[String: Any]] = []

    init(session: SessionInfo, window: NSWindow?, onOpen: (() -> Void)?, onDetails: (() -> Void)?) {
        self.session = session
        self.window = window
        self.onOpen = onOpen
        self.onDetails = onDetails
    }

    func loadApplications(completion: @escaping () -> Void) {
        let id = session.id
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let reply = try? Client.object("apps", ["session": id])
            let list = reply?["applications"] as? [[String: Any]] ?? []
            DispatchQueue.main.async {
                self?.applications = list
                completion()
            }
        }
    }

    func menu(grid: Bool) -> NSMenu {
        let menu = NSMenu(title: session.displayName)
        if grid {
            add(menu, "Open", #selector(openSession(_:)))
            menu.addItem(NSMenuItem.separator())
        }
        add(menu, "Home", #selector(home(_:)))
        add(menu, "Lock", #selector(lock(_:)))
        add(menu, "Save Screenshot…", #selector(screenshot(_:)))
        add(menu, "Install App…", #selector(install(_:)))
        menu.addItem(NSMenuItem.separator())
        menu.addItem(submenu(title: "Open App", action: #selector(openApp(_:)), includeUser: true, includeSystem: true))
        if applications.contains(where: { ($0["type"] as? String) == "User" }) {
            menu.addItem(submenu(title: "Delete App", action: #selector(deleteApp(_:)), includeUser: true, includeSystem: false))
        }
        if onDetails != nil {
            menu.addItem(NSMenuItem.separator())
            add(menu, "Details", #selector(showDetails(_:)))
        }
        menu.addItem(NSMenuItem.separator())
        add(menu, "Stop Session", #selector(stop(_:)))
        return menu
    }

    private func add(_ menu: NSMenu, _ title: String, _ action: Selector) {
        let item = NSMenuItem(title: title, action: action, keyEquivalent: "")
        item.target = self
        menu.addItem(item)
    }

    private func submenu(title: String, action: Selector, includeUser: Bool, includeSystem: Bool) -> NSMenuItem {
        let parent = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        let children = NSMenu(title: title)
        let users = applications.filter { ($0["type"] as? String) == "User" }
        let systems = applications.filter { ($0["type"] as? String) == "System" }
        if includeUser {
            for application in users.sorted(by: { name($0) < name($1) }) {
                addApplication(children, application, action)
            }
        }
        if includeUser && includeSystem && !users.isEmpty && !systems.isEmpty {
            children.addItem(NSMenuItem.separator())
        }
        if includeSystem {
            for application in systems.sorted(by: { name($0) < name($1) }) {
                addApplication(children, application, action)
            }
        }
        if children.items.isEmpty {
            let empty = NSMenuItem(title: "No Applications", action: nil, keyEquivalent: "")
            empty.isEnabled = false
            children.addItem(empty)
        }
        parent.submenu = children
        return parent
    }

    private func addApplication(_ menu: NSMenu, _ application: [String: Any], _ action: Selector) {
        let item = NSMenuItem(title: name(application), action: action, keyEquivalent: "")
        item.target = self
        item.representedObject = application["identifier"] as? String
        menu.addItem(item)
    }

    private func name(_ application: [String: Any]) -> String {
        (application["name"] as? String) ?? (application["identifier"] as? String) ?? ""
    }

    private func run(_ operation: String, _ arguments: [String: Any], failure: String) {
        var request = arguments
        request["session"] = session.id
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let reply = try? Client.object(operation, request)
            let ok = (reply?["ok"] as? Bool) ?? (reply != nil)
            DispatchQueue.main.async {
                guard let self, !ok else { return }
                let alert = NSAlert()
                alert.messageText = failure
                alert.informativeText = (reply?["error"] as? String) ?? ""
                alert.addButton(withTitle: "OK")
                if let window = self.window {
                    alert.beginSheetModal(for: window) { _ in }
                } else {
                    alert.runModal()
                }
            }
        }
    }

    @objc private func openSession(_ sender: Any?) {
        onOpen?()
    }

    @objc private func home(_ sender: Any?) {
        run("home", [:], failure: "The home button could not be pressed.")
    }

    @objc private func lock(_ sender: Any?) {
        run("lock", [:], failure: "The session could not be locked.")
    }

    @objc private func screenshot(_ sender: Any?) {
        let panel = NSSavePanel()
        panel.allowedFileTypes = ["png"]
        panel.nameFieldStringValue = "\(session.displayName).png"
        guard let window else { return }
        panel.beginSheetModal(for: window) { [weak self] response in
            guard response == .OK, let url = panel.url, let self else { return }
            self.run("screenshot", ["path": url.path], failure: "The screenshot could not be saved.")
        }
    }

    @objc private func install(_ sender: Any?) {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = true
        panel.allowedFileTypes = ["ipa", "deb", "app"]
        panel.prompt = "Install"
        guard let window else { return }
        panel.beginSheetModal(for: window) { [weak self] response in
            guard response == .OK, let self else { return }
            PackageDrop.handle(panel.urls, into: self.session, in: self.window)
        }
    }

    @objc private func openApp(_ sender: NSMenuItem) {
        guard let identifier = sender.representedObject as? String else { return }
        run("launch-app", ["identifier": identifier], failure: "The application could not be opened.")
    }

    @objc private func deleteApp(_ sender: NSMenuItem) {
        guard let identifier = sender.representedObject as? String else { return }
        let alert = NSAlert()
        alert.messageText = "Delete \(sender.title)?"
        alert.informativeText = "The application and its data are removed from this session."
        alert.addButton(withTitle: "Delete")
        alert.addButton(withTitle: "Cancel")
        alert.buttons.first?.hasDestructiveAction = true
        let proceed = { [weak self] (response: NSApplication.ModalResponse) in
            guard response == .alertFirstButtonReturn, let self else { return }
            self.run("delete-app", ["identifier": identifier], failure: "The application could not be deleted.")
        }
        if let window {
            alert.beginSheetModal(for: window, completionHandler: proceed)
        } else {
            proceed(alert.runModal())
        }
    }

    @objc private func showDetails(_ sender: Any?) {
        onDetails?()
    }

    @objc private func stop(_ sender: Any?) {
        let alert = NSAlert()
        alert.messageText = "Stop \(session.displayName)?"
        alert.informativeText = "The session and the applications in it are stopped."
        alert.addButton(withTitle: "Stop")
        alert.addButton(withTitle: "Cancel")
        alert.buttons.first?.hasDestructiveAction = true
        let id = session.id
        let proceed = { (response: NSApplication.ModalResponse) in
            guard response == .alertFirstButtonReturn else { return }
            DispatchQueue.global(qos: .userInitiated).async {
                _ = try? Client.object("stop", ["session": id])
            }
        }
        if let window {
            alert.beginSheetModal(for: window, completionHandler: proceed)
        } else {
            proceed(alert.runModal())
        }
    }
}
