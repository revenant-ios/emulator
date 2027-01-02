// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuItemValidation {
    private var defaults: Defaults?
    private var sessionList: SessionListController?
    private var settings: SettingsController?
    private var instanceLock: Int32 = -1

    func applicationDidFinishLaunching(_ notification: Notification) {
        do {
            let defaults = try Defaults(Client.object("defaults"))
            guard try acquireInstanceLock(defaults) else {
                forwardActivation()
                NSApp.terminate(nil)
                return
            }
            try DeviceNames.load()
            self.defaults = defaults
            NSApp.mainMenu = buildMenu()
            DistributedNotificationCenter.default().addObserver(forName: AppDelegate.activationNotice, object: nil, queue: .main) { [weak self] _ in
                self?.bringForward()
            }
            let list = SessionListController(defaults: defaults)
            sessionList = list
            list.showWindow(nil)
            NSApp.activate(ignoringOtherApps: true)
        } catch {
            NSAlert(error: error).runModal()
            NSApp.terminate(nil)
        }
    }

    private static let activationNotice = Notification.Name(bundleIdentifier + ".activate")

    private static var bundleIdentifier: String {
        Bundle.main.bundleIdentifier ?? "RevenantEmulator"
    }

    private func acquireInstanceLock(_ defaults: Defaults) throws -> Bool {
        let folder = URL(fileURLWithPath: defaults.applicationFirmwareFolder).deletingLastPathComponent()
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let descriptor = open(folder.appendingPathComponent("instance.lock").path, O_CREAT | O_RDWR | O_CLOEXEC, 0o600)
        guard descriptor >= 0 else {
            throw ClientError(message: "The app could not open its instance lock.")
        }
        if flock(descriptor, LOCK_EX | LOCK_NB) != 0 {
            let reason = errno
            close(descriptor)
            guard reason == EWOULDBLOCK else {
                throw ClientError(message: "The app could not take its instance lock.")
            }
            return false
        }
        instanceLock = descriptor
        return true
    }

    private func forwardActivation() {
        let others = NSRunningApplication.runningApplications(withBundleIdentifier: Bundle.main.bundleIdentifier ?? "")
            .filter { $0 != NSRunningApplication.current }
        others.forEach { $0.activate(options: [.activateAllWindows]) }
        DistributedNotificationCenter.default().postNotificationName(AppDelegate.activationNotice, object: nil, userInfo: nil, deliverImmediately: true)
    }

    private func bringForward() {
        NSApp.activate(ignoringOtherApps: true)
        sessionList?.window?.makeKeyAndOrderFront(nil)
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        false
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        if !flag {
            sessionList?.showWindow(nil)
        }
        return true
    }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard FirmwareDownloads.shared.isRunning else { return .terminateNow }
        let alert = NSAlert()
        alert.messageText = "Quit while a firmware download is running?"
        alert.informativeText = "The download stops."
        alert.addButton(withTitle: "Quit")
        alert.addButton(withTitle: "Cancel")
        alert.buttons.first?.hasDestructiveAction = true
        if let window = sessionList?.window {
            alert.beginSheetModal(for: window) { response in
                NSApp.reply(toApplicationShouldTerminate: response == .alertFirstButtonReturn)
            }
            return .terminateLater
        }
        return alert.runModal() == .alertFirstButtonReturn ? .terminateNow : .terminateCancel
    }

    @objc func newSession(_ sender: Any?) {
        sessionList?.newSession(sender)
    }

    @objc func openSession(_ sender: Any?) {
        sessionList?.openSelectedSession(sender)
    }

    @objc func showSessionDetails(_ sender: Any?) {
        sessionList?.showSelectedDetails(sender)
    }

    @objc func stopSession(_ sender: Any?) {
        sessionList?.stopSelectedSession(sender)
    }

    func validateMenuItem(_ menuItem: NSMenuItem) -> Bool {
        switch menuItem.action {
        case #selector(openSession(_:)), #selector(showSessionDetails(_:)), #selector(stopSession(_:)):
            return sessionList?.selectedSession != nil
        default:
            return true
        }
    }

    @objc func showSettings(_ sender: Any?) {
        guard let defaults else { return }
        if settings == nil {
            settings = SettingsController(defaults: defaults)
        }
        settings?.show()
    }

    private func buildMenu() -> NSMenu {
        let menu = NSMenu()

        let application = NSMenu()
        application.addItem(withTitle: "About RevenantEmulator", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
        application.addItem(NSMenuItem.separator())
        application.addItem(withTitle: "Settings...", action: #selector(showSettings(_:)), keyEquivalent: ",").target = self
        application.addItem(NSMenuItem.separator())
        let services = NSMenu(title: "Services")
        application.addItem(submenu: services, title: "Services")
        NSApp.servicesMenu = services
        application.addItem(NSMenuItem.separator())
        application.addItem(withTitle: "Hide RevenantEmulator", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        let hideOthers = application.addItem(withTitle: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h")
        hideOthers.keyEquivalentModifierMask = [.command, .option]
        application.addItem(withTitle: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
        application.addItem(NSMenuItem.separator())
        application.addItem(withTitle: "Quit RevenantEmulator", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        menu.addItem(submenu: application, title: ProcessInfo.processInfo.processName)

        let file = NSMenu(title: "File")
        file.addItem(withTitle: "New Session...", action: #selector(newSession(_:)), keyEquivalent: "n").target = self
        file.addItem(withTitle: "Open Session", action: #selector(openSession(_:)), keyEquivalent: "o").target = self
        file.addItem(withTitle: "Session Details", action: #selector(showSessionDetails(_:)), keyEquivalent: "i").target = self
        file.addItem(withTitle: "Stop Session…", action: #selector(stopSession(_:)), keyEquivalent: "").target = self
        file.addItem(NSMenuItem.separator())
        file.addItem(withTitle: "Close Window", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
        menu.addItem(submenu: file, title: "File")

        let edit = NSMenu(title: "Edit")
        edit.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        edit.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        edit.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        edit.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        menu.addItem(submenu: edit, title: "Edit")

        let device = NSMenu(title: "Device")
        let home = device.addItem(withTitle: "Home", action: #selector(LiveSessionController.home(_:)), keyEquivalent: "h")
        home.keyEquivalentModifierMask = [.command, .shift]
        device.addItem(withTitle: "Lock", action: #selector(LiveSessionController.toggleLock(_:)), keyEquivalent: "l")
        device.addItem(withTitle: "Quit Application", action: #selector(LiveSessionController.quitFrontApplication(_:)), keyEquivalent: "")
        device.addItem(NSMenuItem.separator())
        device.addItem(withTitle: "Volume Up", action: #selector(LiveSessionController.volumeUp(_:)), keyEquivalent: "+")
        device.addItem(withTitle: "Volume Down", action: #selector(LiveSessionController.volumeDown(_:)), keyEquivalent: "-")
        device.addItem(NSMenuItem.separator())
        device.addItem(withTitle: "Save Screenshot...", action: #selector(LiveSessionController.saveScreenshot(_:)), keyEquivalent: "s")
        device.addItem(withTitle: "Processes...", action: #selector(LiveSessionController.showProcesses(_:)), keyEquivalent: "")
        device.addItem(withTitle: "Log", action: #selector(LiveSessionController.showLog(_:)), keyEquivalent: "")
        menu.addItem(submenu: device, title: "Device")

        let window = NSMenu(title: "Window")
        window.addItem(withTitle: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
        window.addItem(withTitle: "Zoom", action: #selector(NSWindow.performZoom(_:)), keyEquivalent: "")
        menu.addItem(submenu: window, title: "Window")
        NSApp.windowsMenu = window

        return menu
    }
}

extension NSMenu {
    func addItem(submenu: NSMenu, title: String) {
        let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        item.submenu = submenu
        addItem(item)
    }
}
