// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class SettingsController: NSWindowController {
    private let defaults: Defaults
    private let saveQueue = DispatchQueue(label: "revenant.settings.save")
    private var settings = AppSettings([:])
    private var loaded = false
    private let dilationField = NSTextField()
    private let dilationStepper = NSStepper()
    private let networkPopup = NSPopUpButton(frame: .zero, pullsDown: false)
    private let graphicsPopup = NSPopUpButton(frame: .zero, pullsDown: false)
    private let cacheField = NSTextField(labelWithString: "")
    private let cacheSizeLabel = NSTextField(labelWithString: "")
    private let cacheButton = NSButton(title: "Choose...", target: nil, action: nil)
    private let firmwareField = NSTextField(labelWithString: "")
    private let commandField = NSTextField(labelWithString: "")
    private let copyButton = NSButton(title: "Copy", target: nil, action: nil)

    init(defaults: Defaults) {
        self.defaults = defaults
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 640, height: 330),
                              styleMask: [.titled, .closable], backing: .buffered, defer: false)
        window.title = "Settings"
        window.isReleasedWhenClosed = false
        super.init(window: window)
        buildInterface(in: window)
    }

    required init?(coder: NSCoder) {
        fatalError("SettingsController is created in code only")
    }

    private func buildInterface(in window: NSWindow) {
        let formatter = NumberFormatter()
        formatter.minimum = 1
        formatter.maximum = 16
        formatter.allowsFloats = false
        dilationField.formatter = formatter
        dilationField.alignment = .right
        dilationField.widthAnchor.constraint(equalToConstant: 56).isActive = true
        dilationField.setAccessibilityLabel("Time dilation")
        dilationField.target = self
        dilationField.action = #selector(dilationEdited(_:))
        dilationStepper.minValue = 1
        dilationStepper.maxValue = 16
        dilationStepper.increment = 1
        dilationStepper.valueWraps = false
        dilationStepper.target = self
        dilationStepper.action = #selector(dilationStepped(_:))
        dilationStepper.setAccessibilityLabel("Time dilation stepper")
        let dilationRow = NSStackView(views: [dilationField, dilationStepper])
        dilationRow.orientation = .horizontal

        networkPopup.addItems(withTitles: ["host", "isolated", "loopback"])
        networkPopup.target = self
        networkPopup.action = #selector(networkChanged(_:))
        networkPopup.setAccessibilityLabel("Network")
        graphicsPopup.addItems(withTitles: ["software", "vulkan", "auto"])
        graphicsPopup.target = self
        graphicsPopup.action = #selector(graphicsChanged(_:))
        graphicsPopup.setAccessibilityLabel("Graphics")

        cacheField.lineBreakMode = .byTruncatingMiddle
        cacheField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        cacheButton.target = self
        cacheButton.action = #selector(chooseCacheFolder(_:))
        let cacheRow = NSStackView(views: [cacheField, cacheSizeLabel, cacheButton])
        cacheRow.orientation = .horizontal

        firmwareField.stringValue = defaults.applicationFirmwareFolder
        firmwareField.lineBreakMode = .byTruncatingMiddle
        firmwareField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        firmwareField.setAccessibilityLabel("Application firmware folder")

        commandField.stringValue = "claude mcp add revenant-emulator -- \(Shell.quoted(defaults.cli)) mcp"
        commandField.isSelectable = true
        commandField.lineBreakMode = .byTruncatingMiddle
        commandField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        commandField.setAccessibilityLabel("MCP registration command")
        copyButton.target = self
        copyButton.action = #selector(copyCommand(_:))
        let commandRow = NSStackView(views: [commandField, copyButton])
        commandRow.orientation = .horizontal

        let grid = NSGridView(views: [
            [NSTextField(labelWithString: "Time dilation:"), dilationRow],
            [NSTextField(labelWithString: "Network:"), networkPopup],
            [NSTextField(labelWithString: "Graphics:"), graphicsPopup],
            [NSTextField(labelWithString: "Cache folder:"), cacheRow],
            [NSTextField(labelWithString: "Application firmware:"), firmwareField],
            [NSTextField(labelWithString: "Agent registration:"), commandRow],
        ])
        grid.rowSpacing = 12
        grid.columnSpacing = 12
        grid.column(at: 0).xPlacement = .trailing
        grid.column(at: 1).xPlacement = .fill
        let content = NSView()
        grid.translatesAutoresizingMaskIntoConstraints = false
        content.addSubview(grid)
        NSLayoutConstraint.activate([
            grid.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 20),
            grid.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -20),
            grid.topAnchor.constraint(equalTo: content.topAnchor, constant: 20),
            grid.bottomAnchor.constraint(lessThanOrEqualTo: content.bottomAnchor, constant: -20),
        ])
        window.contentView = content
        setControlsEnabled(false)
    }

    private func setControlsEnabled(_ enabled: Bool) {
        dilationField.isEnabled = enabled
        dilationStepper.isEnabled = enabled
        networkPopup.isEnabled = enabled
        graphicsPopup.isEnabled = enabled
        cacheButton.isEnabled = enabled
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

    private func apply(_ result: Result<AppSettings, Error>) {
        switch result {
        case .success(let loaded):
            settings = loaded
            self.loaded = true
            setControlsEnabled(true)
            dilationField.integerValue = settings.timeDilation
            dilationStepper.integerValue = settings.timeDilation
            networkPopup.selectItem(withTitle: settings.network)
            graphicsPopup.selectItem(withTitle: settings.graphics)
            cacheField.stringValue = settings.cacheFolder
            updateCacheSize()
        case .failure(let error):
            window?.subtitle = error.localizedDescription
        }
    }

    private func updateCacheSize() {
        let folder = settings.cacheFolder
        guard !folder.isEmpty else {
            cacheSizeLabel.stringValue = ""
            return
        }
        cacheSizeLabel.stringValue = "Calculating..."
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.object("folder_bytes", ["path": folder]).number("bytes") }
            DispatchQueue.main.async { [weak self] in
                guard let self, folder == self.settings.cacheFolder else { return }
                switch result {
                case .success(let bytes):
                    self.cacheSizeLabel.stringValue = Format.size(UInt64(bytes ?? 0))
                case .failure(let error):
                    self.cacheSizeLabel.stringValue = "Unavailable: \(error.localizedDescription)"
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
                    self?.window?.subtitle = error.localizedDescription
                }
            }
        }
    }

    private func setDilation(_ value: Int) {
        let clamped = min(16, max(1, value))
        settings.timeDilation = clamped
        dilationField.integerValue = clamped
        dilationStepper.integerValue = clamped
        save()
    }

    @objc private func dilationEdited(_ sender: Any?) {
        setDilation(dilationField.integerValue)
    }

    @objc private func dilationStepped(_ sender: Any?) {
        setDilation(dilationStepper.integerValue)
    }

    @objc private func networkChanged(_ sender: Any?) {
        guard let title = networkPopup.titleOfSelectedItem else { return }
        settings.network = title
        save()
    }

    @objc private func graphicsChanged(_ sender: Any?) {
        guard let title = graphicsPopup.titleOfSelectedItem else { return }
        settings.graphics = title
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
            self.cacheField.stringValue = url.path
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
