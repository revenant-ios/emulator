// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class SessionMenu: NSObject, NSMenuDelegate {
    enum Applications {
        case loading
        case loaded
        case failed(String)
    }

    let session: SessionInfo
    private weak var window: NSWindow?
    private let onOpen: (() -> Void)?
    private let onDetails: (() -> Void)?
    private(set) var applications: [[String: Any]] = []
    private var applicationState = Applications.loading
    private var applicationsRequest = 0
    private weak var lockItem: NSMenuItem?
    private weak var quitItem: NSMenuItem?
    private weak var openItem: NSMenuItem?
    private weak var deleteItem: NSMenuItem?
    private let calls: EmulatorCalls
    private let states: DeviceStateStore
    private let injectedReport: ((String, String) -> Void)?

    init(session: SessionInfo, window: NSWindow?, onOpen: (() -> Void)?, onDetails: (() -> Void)?,
         calls: EmulatorCalls = ClientCalls(), states: DeviceStateStore = .shared,
         report: ((String, String) -> Void)? = nil) {
        self.session = session
        self.window = window
        self.onOpen = onOpen
        self.onDetails = onDetails
        self.calls = calls
        self.states = states
        injectedReport = report
        super.init()
        NotificationCenter.default.addObserver(self, selector: #selector(stateChanged(_:)),
                                               name: DeviceStateStore.didChange, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(applicationsChanged(_:)),
                                               name: SessionActivity.applicationsDidChange, object: nil)
    }

    deinit {
        NotificationCenter.default.removeObserver(self)
    }

    func refreshApplications() {
        let id = session.id
        let calls = self.calls
        applicationsRequest += 1
        let request = applicationsRequest
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try calls.object("apps", ["session": id]) }
            DispatchQueue.main.async { [weak self] in
                guard let self, request == self.applicationsRequest else { return }
                switch result {
                case .success(let reply):
                    if let list = reply["applications"] as? [[String: Any]] {
                        self.applications = list
                        self.applicationState = .loaded
                    } else {
                        self.applicationState = .failed("The client library returned no application list.")
                    }
                case .failure(let error):
                    self.applicationState = .failed(error.localizedDescription)
                }
                self.applyApplications()
                self.applyState()
            }
        }
    }

    func menuWillOpen(_ menu: NSMenu) {
        applyState()
        states.refresh(session.id)
        refreshApplications()
    }

    @objc private func stateChanged(_ notification: Notification) {
        guard (notification.userInfo?["session"] as? String) == session.id else { return }
        applyState()
    }

    @objc private func applicationsChanged(_ notification: Notification) {
        guard (notification.userInfo?["session"] as? String) == session.id else { return }
        refreshApplications()
    }

    private func applyState() {
        let state = states.state(session.id)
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

    private var hasDeletableApplications: Bool {
        guard case .loaded = applicationState else { return false }
        return applications.contains { ($0["deletable"] as? Bool) == true }
    }

    private func applyApplications() {
        openItem?.submenu = applicationsMenu(title: "Open App", action: #selector(openApp(_:))) { _ in true }
        deleteItem?.submenu = applicationsMenu(title: "Delete App", action: #selector(deleteApp(_:))) { ($0["deletable"] as? Bool) == true }
        deleteItem?.isHidden = !hasDeletableApplications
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
        openItem = addSubmenuItem(menu, "Open App")
        deleteItem = addSubmenuItem(menu, "Delete App")
        if onDetails != nil {
            menu.addItem(NSMenuItem.separator())
            add(menu, "Details", #selector(showDetails(_:)))
        }
        menu.addItem(NSMenuItem.separator())
        add(menu, "Stop Session", #selector(stop(_:)))
        applyApplications()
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

    @discardableResult
    private func addSubmenuItem(_ menu: NSMenu, _ title: String) -> NSMenuItem {
        let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        menu.addItem(item)
        return item
    }

    private func applicationsMenu(title: String, action: Selector, include: ([String: Any]) -> Bool) -> NSMenu {
        let menu = NSMenu(title: title)
        switch applicationState {
        case .loading:
            menu.addItem(disabledItem("Loading…"))
        case .failed(let reason):
            let failure = disabledItem("Applications Could Not Be Loaded")
            failure.toolTip = reason
            menu.addItem(failure)
            let retry = NSMenuItem(title: "Try Again", action: #selector(reloadApplications(_:)), keyEquivalent: "")
            retry.target = self
            menu.addItem(retry)
        case .loaded:
            let listed = applications.filter(include)
            let users = listed.filter { ($0["type"] as? String) == "User" }
            let systems = listed.filter { ($0["type"] as? String) == "System" }
            if listed.isEmpty {
                menu.addItem(disabledItem("No Applications"))
            }
            for application in users.sorted(by: { name($0) < name($1) }) {
                addApplication(menu, application, action)
            }
            if !users.isEmpty && !systems.isEmpty {
                menu.addItem(NSMenuItem.separator())
            }
            for application in systems.sorted(by: { name($0) < name($1) }) {
                addApplication(menu, application, action)
            }
        }
        return menu
    }

    private func disabledItem(_ title: String) -> NSMenuItem {
        let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        item.isEnabled = false
        return item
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

    private func run(_ operation: String, _ arguments: [String: Any], failure: String, changesApplications: Bool = false) {
        var request = arguments
        request["session"] = session.id
        let id = session.id
        let calls = self.calls
        let states = self.states
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { try calls.object(operation, request) }
            DispatchQueue.main.async {
                states.refresh(id)
                if changesApplications {
                    SessionActivity.applicationsChanged(id)
                }
                guard let self else { return }
                switch result {
                case .success(let reply):
                    guard reply.flag("ok") == false else { return }
                    self.fail(failure, reply.text("error") ?? "")
                case .failure(let error):
                    self.fail(failure, error.localizedDescription)
                }
            }
        }
    }

    private func fail(_ title: String, _ reason: String) {
        let text = reason.isEmpty ? "The emulator gave no reason." : reason
        if let injectedReport {
            injectedReport(title, text)
        } else {
            showAlert(title, text)
        }
    }

    private func showAlert(_ title: String, _ reason: String) {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = reason
        alert.addButton(withTitle: "OK")
        if let window {
            alert.beginSheetModal(for: window) { _ in }
        } else {
            alert.runModal()
        }
    }

    @objc private func openSession(_ sender: Any?) {
        onOpen?()
    }

    @objc private func home(_ sender: Any?) {
        run("home", [:], failure: "The home button could not be pressed.")
    }

    @objc private func toggleLock(_ sender: Any?) {
        let state = states.state(session.id)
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
        run("launch-app", ["identifier": identifier], failure: "The application could not be opened.", changesApplications: true)
    }

    @objc private func reloadApplications(_ sender: Any?) {
        refreshApplications()
    }

    @objc private func deleteApp(_ sender: NSMenuItem) {
        guard let identifier = sender.representedObject as? String else { return }
        let alert = NSAlert()
        alert.messageText = "Delete \(sender.title)?"
        alert.informativeText = "The application and its data are removed from this session."
        alert.addButton(withTitle: "Delete")
        alert.addButton(withTitle: "Cancel")
        alert.buttons.first?.hasDestructiveAction = true
        let proceed = { [weak self] (response: NSApplication.ModalResponse) -> Void in
            self?.deleteAnswered(response, identifier: identifier)
        }
        if let window {
            alert.beginSheetModal(for: window, completionHandler: proceed)
        } else {
            proceed(alert.runModal())
        }
    }

    func deleteAnswered(_ response: NSApplication.ModalResponse, identifier: String) {
        guard response == .alertFirstButtonReturn else { return }
        deleteApplication(identifier)
    }

    func deleteApplication(_ identifier: String) {
        run("delete-app", ["identifier": identifier], failure: "The application could not be deleted.", changesApplications: true)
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
        let calls = self.calls
        let proceed = { [weak self] (response: NSApplication.ModalResponse) in
            guard response == .alertFirstButtonReturn else { return }
            DispatchQueue.global(qos: .userInitiated).async {
                let result = Result { try calls.object("stop", ["session": id]) }
                DispatchQueue.main.async {
                    guard case .failure(let error) = result else { return }
                    self?.fail("The session could not be stopped.", error.localizedDescription)
                }
            }
        }
        if let window {
            alert.beginSheetModal(for: window, completionHandler: proceed)
        } else {
            proceed(alert.runModal())
        }
    }
}
