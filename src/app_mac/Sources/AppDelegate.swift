// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class AppDelegate: NSObject, NSApplicationDelegate {
    private var defaults: Defaults?
    private var sessionList: SessionListController?
    private var settings: SettingsController?

    func applicationDidFinishLaunching(_ notification: Notification) {
        do {
            let defaults = try Defaults(Client.object("defaults"))
            self.defaults = defaults
            NSApp.mainMenu = buildMenu()
            let list = SessionListController(defaults: defaults)
            sessionList = list
            list.showWindow(nil)
            NSApp.activate(ignoringOtherApps: true)
        } catch {
            NSAlert(error: error).runModal()
            NSApp.terminate(nil)
        }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }

    @objc func newSession(_ sender: Any?) {
        sessionList?.newSession(sender)
    }

    @objc func openSession(_ sender: Any?) {
        sessionList?.openSelectedSession(sender)
    }

    @objc func stopSession(_ sender: Any?) {
        sessionList?.stopSelectedSession(sender)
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
        application.addItem(withTitle: "Settings...", action: #selector(showSettings(_:)), keyEquivalent: ",").target = self
        application.addItem(NSMenuItem.separator())
        application.addItem(withTitle: "Quit RevenantEmulator", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        menu.addItem(submenu: application, title: ProcessInfo.processInfo.processName)

        let file = NSMenu(title: "File")
        file.addItem(withTitle: "New Session...", action: #selector(newSession(_:)), keyEquivalent: "n").target = self
        file.addItem(withTitle: "Open Session", action: #selector(openSession(_:)), keyEquivalent: "o").target = self
        file.addItem(withTitle: "Stop Session...", action: #selector(stopSession(_:)), keyEquivalent: "").target = self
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
        device.addItem(withTitle: "Home", action: #selector(LiveSessionController.home(_:)), keyEquivalent: "h")
        device.addItem(withTitle: "Lock", action: #selector(LiveSessionController.lock(_:)), keyEquivalent: "l")
        device.addItem(withTitle: "Unlock", action: #selector(LiveSessionController.unlock(_:)), keyEquivalent: "u")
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
