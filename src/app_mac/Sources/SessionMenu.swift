// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class SessionMenu: NSObject, NSMenuDelegate {
    let session: SessionInfo
    private weak var window: NSWindow?
    private let onOpen: (() -> Void)?
    private let onDetails: (() -> Void)?
    private(set) var applications: [[String: Any]] = []
    private weak var lockItem: NSMenuItem?
    private weak var quitItem: NSMenuItem?

    init(session: SessionInfo, window: NSWindow?, onOpen: (() -> Void)?, onDetails: (() -> Void)?) {
        self.session = session
        self.window = window
        self.onOpen = onOpen
        self.onDetails = onDetails
        super.init()
        NotificationCenter.default.addObserver(self, selector: #selector(stateChanged(_:)),
                                               name: DeviceStateStore.didChange, object: nil)
    }

    deinit {
        NotificationCenter.default.removeObserver(self)
    }

    func loadApplications(completion: @escaping () -> Void) {
        let id = session.id
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let reply = try? Client.object("apps", ["session": id])
            let list = reply?["applications"] as? [[String: Any]] ?? []
            DispatchQueue.main.async {
                self?.applications = list
                self?.applyState()
                completion()
            }
        }
    }

    func menuWillOpen(_ menu: NSMenu) {
        applyState()
        DeviceStateStore.shared.refresh(session.id)
    }

    @objc private func stateChanged(_ notification: Notification) {
        guard (notification.userInfo?["session"] as? String) == session.id else { return }
        applyState()
    }

    private func applyState() {
        let state = DeviceStateStore.shared.state(session.id)
        let locked = state?.supported == true && state?.locked == true
        lockItem?.title = locked ? "Unlock" : "Lock"
        let front = state?.supported == true ? state?.frontApplication : nil
        if let front {
            quitItem?.title = "Quit \(applicationName(front))"
            quitItem?.representedObject = front
            quitItem?.isHidden = false
        } else {
            quitItem?.representedObject = nil
            quitItem?.isHidden = true
        }
    }

    private func applicationName(_ identifier: String) -> String {
        applications.first(where: { ($0["identifier"] as? String) == identifier }).map { name($0) } ?? identifier
    }

    func menu(grid: Bool) -> NSMenu {
        let menu = NSMenu(title: session.displayName)
        menu.delegate = self
        if grid {
            add(menu, "Open", #selector(openSession(_:)))
            menu.addItem(NSMenuItem.separator())
        }
        add(menu, "Home", #selector(home(_:)))
        lockItem = add(menu, "Lock", #selector(toggleLock(_:)))
        quitItem = add(menu, "Quit", #selector(quitFront(_:)))
        quitItem?.isHidden = true
        add(menu, "Save Screenshot…", #selector(screenshot(_:)))
        add(menu, "Install App…", #selector(install(_:)))
        menu.addItem(NSMenuItem.separator())
        menu.addItem(submenu(title: "Open App", action: #selector(openApp(_:)), includeUser: true, includeSystem: true))
        if applications.contains(where: { ($0["deletable"] as? Bool) == true }) {
            menu.addItem(deleteSubmenu())
        }
        if onDetails != nil {
            menu.addItem(NSMenuItem.separator())
            add(menu, "Details", #selector(showDetails(_:)))
        }
        menu.addItem(NSMenuItem.separator())
        add(menu, "Stop Session", #selector(stop(_:)))
        applyState()
        return menu
    }

    @discardableResult
    private func add(_ menu: NSMenu, _ title: String, _ action: Selector) -> NSMenuItem {
        let item = NSMenuItem(title: title, action: action, keyEquivalent: "")
        item.target = self
        menu.addItem(item)
        return item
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

    private func deleteSubmenu() -> NSMenuItem {
        let parent = NSMenuItem(title: "Delete App", action: nil, keyEquivalent: "")
        let children = NSMenu(title: "Delete App")
        let deletable = applications.filter { ($0["deletable"] as? Bool) == true }
        for application in deletable.sorted(by: { name($0) < name($1) }) {
            addApplication(children, application, #selector(deleteApp(_:)))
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
                guard let self else { return }
                DeviceStateStore.shared.refresh(self.session.id)
                guard !ok else { return }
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

    @objc private func toggleLock(_ sender: Any?) {
        let state = DeviceStateStore.shared.state(session.id)
        if state?.supported == true && state?.locked == true {
            run("unlock", [:], failure: "The session could not be unlocked.")
        } else {
            run("lock", [:], failure: "The session could not be locked.")
        }
    }

    @objc private func quitFront(_ sender: NSMenuItem) {
        guard let identifier = sender.representedObject as? String else { return }
        SessionActivity.quit(identifier, name: applicationName(identifier), session: session.id, window: window) { }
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
