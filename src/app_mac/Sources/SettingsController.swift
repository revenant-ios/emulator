// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class SettingsController: NSWindowController, NSToolbarDelegate {
    private static let networkChoices: [(value: String, title: String, help: String)] = [
        ("host", "Shared with this Mac", "The device uses this Mac's network connection."),
        ("isolated", "Isolated", "The device has no network access."),
        ("loopback", "Loopback only", "The device can reach only itself."),
    ]
    private static let graphicsChoices: [(value: String, title: String, help: String)] = [
        ("software", "Software", "Draws on the processor. Works on every Mac."),
        ("vulkan", "Vulkan", "Draws on the graphics card, when it is available."),
        ("auto", "Automatic", "Chooses the best option for this Mac."),
    ]

    private let defaults: Defaults
    private let saveQueue = DispatchQueue(label: "revenant.settings.save")
    private var settings = AppSettings([:])
    private var loaded = false
    private let dilationPopup = NSPopUpButton(frame: .zero, pullsDown: false)
    private let networkPopup = NSPopUpButton(frame: .zero, pullsDown: false)
    private let graphicsPopup = NSPopUpButton(frame: .zero, pullsDown: false)
    private let cacheField = NSTextField(labelWithString: "")
    private let cacheSizeLabel = NSTextField(labelWithString: "")
    private let cacheButton = NSButton(title: "Choose…", target: nil, action: nil)
    private let firmwareField = NSTextField(labelWithString: "")
    private let commandField = NSTextField(labelWithString: "")
    private let copyButton = NSButton(title: "Copy", target: nil, action: nil)
    private let networkHelp = NSTextField(wrappingLabelWithString: "")
    private let graphicsHelp = NSTextField(wrappingLabelWithString: "")

    init(defaults: Defaults) {
        self.defaults = defaults
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 560, height: 300),
                              styleMask: [.titled, .closable], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        super.init(window: window)
        buildInterface(in: window)
    }

    required init?(coder: NSCoder) {
        fatalError("SettingsController is created in code only")
    }

    private static func shortened(_ path: String) -> String {
        (path as NSString).abbreviatingWithTildeInPath
    }

    private func buildInterface(in window: NSWindow) {
        for index in 1...16 {
            dilationPopup.addItem(withTitle: index == 1 ? "1x (real time)" : "\(index)x")
        }
        dilationPopup.target = self
        dilationPopup.action = #selector(dilationChanged(_:))
        dilationPopup.setAccessibilityLabel("Time dilation")

        for choice in Self.networkChoices {
            networkPopup.addItem(withTitle: choice.title)
        }
        networkPopup.target = self
        networkPopup.action = #selector(networkChanged(_:))
        networkPopup.setAccessibilityLabel("Network")

        for choice in Self.graphicsChoices {
            graphicsPopup.addItem(withTitle: choice.title)
        }
        graphicsPopup.target = self
        graphicsPopup.action = #selector(graphicsChanged(_:))
        graphicsPopup.setAccessibilityLabel("Graphics")

        cacheField.lineBreakMode = .byTruncatingMiddle
        cacheField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        cacheSizeLabel.textColor = .secondaryLabelColor
        cacheButton.target = self
        cacheButton.action = #selector(chooseCacheFolder(_:))
        let cacheRow = NSStackView(views: [cacheField, cacheSizeLabel, cacheButton])
        cacheRow.orientation = .horizontal
        cacheRow.spacing = 8

        firmwareField.stringValue = Self.shortened(defaults.applicationFirmwareFolder)
        firmwareField.lineBreakMode = .byTruncatingMiddle
        firmwareField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        firmwareField.setAccessibilityLabel("Firmware folder")

        commandField.stringValue = "claude mcp add revenant-emulator -- \(Shell.quoted(defaults.cli)) mcp"
        commandField.isSelectable = true
        commandField.lineBreakMode = .byTruncatingMiddle
        commandField.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
        commandField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        commandField.setAccessibilityLabel("Command for agents")
        copyButton.target = self
        copyButton.action = #selector(copyCommand(_:))
        let commandRow = NSStackView(views: [commandField, copyButton])
        commandRow.orientation = .horizontal
        commandRow.spacing = 8

        networkHelp.font = .systemFont(ofSize: 11)
        networkHelp.textColor = .secondaryLabelColor
        graphicsHelp.font = .systemFont(ofSize: 11)
        graphicsHelp.textColor = .secondaryLabelColor
        networkHelp.preferredMaxLayoutWidth = 300
        graphicsHelp.preferredMaxLayoutWidth = 300

        let timeHelp = helpLabel("The device clock runs at 1/N of this Mac's clock. Higher values give apps more time to respond.")
        let cacheHelp = helpLabel("Data the emulator reuses between sessions so that they start faster.")
        let firmwareHelp = helpLabel("Release folders you add are kept here.")
        let agentHelp = helpLabel("Run this once in a terminal to let Claude Code and other agents control sessions.")

        let general = section("General", rows: [
            row("Time dilation:", dilationPopup, help: timeHelp),
            row("Network:", networkPopup, help: networkHelp),
            row("Graphics:", graphicsPopup, help: graphicsHelp),
            row("Cache folder:", cacheRow, help: cacheHelp),
        ])
        let firmware = section("Firmware", rows: [
            row("Folder:", firmwareField, help: firmwareHelp),
        ])
        let agents = section("Agents", rows: [
            row("Command:", commandRow, help: agentHelp),
        ])

        panes = [
            "general": pane(general),
            "firmware": pane(firmware),
            "agents": pane(agents),
        ]
        let toolbar = NSToolbar(identifier: "settings")
        toolbar.delegate = self
        toolbar.allowsUserCustomization = false
        toolbar.displayMode = .iconAndLabel
        window.toolbar = toolbar
        window.toolbarStyle = .preference
        selectPane(UserDefaults.standard.string(forKey: Self.paneKey) ?? "general")
        setControlsEnabled(false)
    }

    private static let paneKey = "settingsPane"
    private static let paneChoices: [(id: String, title: String, symbol: String)] = [
        ("general", "General", "gearshape"),
        ("firmware", "Firmware", "shippingbox"),
        ("agents", "Agents", "terminal"),
    ]
    private var panes: [String: NSView] = [:]

    private func pane(_ block: NSView) -> NSView {
        let view = NSView()
        block.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(block)
        NSLayoutConstraint.activate([
            block.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 28),
            block.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -28),
            block.topAnchor.constraint(equalTo: view.topAnchor, constant: 24),
            block.bottomAnchor.constraint(equalTo: view.bottomAnchor, constant: -24),
        ])
        return view
    }

    private func selectPane(_ id: String) {
        guard let view = panes[id], let window, let choice = Self.paneChoices.first(where: { $0.id == id }) else { return }
        window.contentView = view
        window.title = choice.title
        let height = view.fittingSize.height
        window.setContentSize(NSSize(width: 560, height: height))
        window.toolbar?.selectedItemIdentifier = NSToolbarItem.Identifier(id)
        UserDefaults.standard.set(id, forKey: Self.paneKey)
    }

    @objc private func paneChosen(_ sender: NSToolbarItem) {
        selectPane(sender.itemIdentifier.rawValue)
    }

    private func helpLabel(_ text: String) -> NSTextField {
        let label = NSTextField(wrappingLabelWithString: text)
        label.font = .systemFont(ofSize: 11)
        label.textColor = .secondaryLabelColor
        label.preferredMaxLayoutWidth = 300
        return label
    }

    private func section(_ title: String, rows: [NSView]) -> NSStackView {
        let heading = NSTextField(labelWithString: title)
        heading.font = .systemFont(ofSize: 13, weight: .semibold)
        let body = NSStackView(views: rows)
        body.orientation = .vertical
        body.alignment = .leading
        body.spacing = 12
        let block = NSStackView(views: [heading, body])
        block.orientation = .vertical
        block.alignment = .leading
        block.spacing = 8
        return block
    }

    private func row(_ title: String, _ control: NSView, help: NSView) -> NSStackView {
        let label = NSTextField(labelWithString: title)
        label.alignment = .right
        label.setContentHuggingPriority(.required, for: .horizontal)
        label.widthAnchor.constraint(equalToConstant: 120).isActive = true
        let controlColumn = NSStackView(views: [control, help])
        controlColumn.orientation = .vertical
        controlColumn.alignment = .leading
        controlColumn.spacing = 4
        let line = NSStackView(views: [label, controlColumn])
        line.orientation = .horizontal
        line.alignment = .firstBaseline
        line.spacing = 12
        return line
    }

    private func setControlsEnabled(_ enabled: Bool) {
        dilationPopup.isEnabled = enabled
        networkPopup.isEnabled = enabled
        graphicsPopup.isEnabled = enabled
        cacheButton.isEnabled = enabled
    }

    func toolbarAllowedItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        Self.paneChoices.map { NSToolbarItem.Identifier($0.id) }
    }

    func toolbarDefaultItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        Self.paneChoices.map { NSToolbarItem.Identifier($0.id) }
    }

    func toolbarSelectableItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        Self.paneChoices.map { NSToolbarItem.Identifier($0.id) }
    }

    func toolbar(_ toolbar: NSToolbar, itemForItemIdentifier itemIdentifier: NSToolbarItem.Identifier,
                 willBeInsertedIntoToolbar flag: Bool) -> NSToolbarItem? {
        guard let choice = Self.paneChoices.first(where: { $0.id == itemIdentifier.rawValue }) else { return nil }
        let item = NSToolbarItem(itemIdentifier: itemIdentifier)
        item.label = choice.title
        item.image = NSImage(systemSymbolName: choice.symbol, accessibilityDescription: choice.title)
        item.target = self
        item.action = #selector(paneChosen(_:))
        return item
    }

    func show() {
        showWindow(nil)
        window?.makeKeyAndOrderFront(nil)
        load()
    }

    private func load() {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Result { AppSettings(try Client.object("settings.load")) }
            DispatchQueue.main.async { [weak self] in
                self?.apply(result)
            }
        }
    }

    func apply(_ result: Result<AppSettings, Error>) {
        switch result {
        case .success(let loaded):
            settings = loaded
            self.loaded = true
            setControlsEnabled(true)
            dilationPopup.selectItem(at: min(max(settings.timeDilation, 1), 16) - 1)
            let networkIndex = Self.networkChoices.firstIndex { $0.value == settings.network } ?? 0
            networkPopup.selectItem(at: networkIndex)
            networkHelp.stringValue = Self.networkChoices[networkIndex].help
            let graphicsIndex = Self.graphicsChoices.firstIndex { $0.value == settings.graphics } ?? 0
            graphicsPopup.selectItem(at: graphicsIndex)
            graphicsHelp.stringValue = Self.graphicsChoices[graphicsIndex].help
            cacheField.stringValue = Self.shortened(settings.cacheFolder)
            updateCacheSize()
        case .failure(let error):
            Problem.present(error, in: window)
        }
    }

    private func updateCacheSize() {
        let folder = settings.cacheFolder
        guard !folder.isEmpty else {
            cacheSizeLabel.stringValue = ""
            return
        }
        cacheSizeLabel.stringValue = "Calculating…"
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.object("folder_bytes", ["path": folder]).number("bytes") }
            DispatchQueue.main.async { [weak self] in
                guard let self, folder == self.settings.cacheFolder else { return }
                switch result {
                case .success(let bytes):
                    self.cacheSizeLabel.stringValue = Format.size(UInt64(bytes ?? 0))
                case .failure(let error):
                    self.cacheSizeLabel.stringValue = Problem(error).title
                }
            }
        }
    }

    private func save() {
        guard loaded else { return }
        let payload = settings.payload
        saveQueue.async { [weak self] in
            let result = Result { try Client.object("settings.save", payload) }
            DispatchQueue.main.async { [weak self] in
                if case .failure(let error) = result {
                    Problem.present(error, in: self?.window)
                }
            }
        }
    }

    @objc private func dilationChanged(_ sender: Any?) {
        settings.timeDilation = dilationPopup.indexOfSelectedItem + 1
        save()
    }

    @objc private func networkChanged(_ sender: Any?) {
        let choice = Self.networkChoices[networkPopup.indexOfSelectedItem]
        settings.network = choice.value
        networkHelp.stringValue = choice.help
        save()
    }

    @objc private func graphicsChanged(_ sender: Any?) {
        let choice = Self.graphicsChoices[graphicsPopup.indexOfSelectedItem]
        settings.graphics = choice.value
        graphicsHelp.stringValue = choice.help
        save()
    }

    @objc private func chooseCacheFolder(_ sender: Any?) {
        guard let window else { return }
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.allowsMultipleSelection = false
        panel.prompt = "Choose"
        panel.beginSheetModal(for: window) { [weak self] response in
            guard let self, response == .OK, let url = panel.url else { return }
            self.settings.cacheFolder = url.path
            self.cacheField.stringValue = Self.shortened(url.path)
            self.save()
            self.updateCacheSize()
        }
    }

    @objc private func copyCommand(_ sender: Any?) {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(commandField.stringValue, forType: .string)
    }
}

enum Shell {
    static func quoted(_ path: String) -> String {
        let safe = CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "/._-+:"))
        if !path.isEmpty && path.unicodeScalars.allSatisfy({ safe.contains($0) }) {
            return path
        }
        return "'" + path.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }
}
