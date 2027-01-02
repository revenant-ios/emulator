// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class ProgressRing: NSView {
    var fraction: Double = 0 {
        didSet { needsDisplay = true }
    }

    override func draw(_ dirtyRect: NSRect) {
        let rect = bounds.insetBy(dx: 1.5, dy: 1.5)
        let track = NSBezierPath(ovalIn: rect)
        track.lineWidth = 2
        NSColor.quaternaryLabelColor.setStroke()
        track.stroke()
        guard fraction > 0 else { return }
        let arc = NSBezierPath()
        arc.appendArc(withCenter: NSPoint(x: bounds.midX, y: bounds.midY), radius: rect.width / 2,
                      startAngle: 90, endAngle: 90 - 360 * CGFloat(min(fraction, 1)), clockwise: true)
        arc.lineWidth = 2
        arc.lineCapStyle = .round
        NSColor.controlAccentColor.setStroke()
        arc.stroke()
    }
}

final class ReleaseAction: NSButton {
    private var hovering = false {
        didSet { needsDisplay = true }
    }

    override func accessibilityRole() -> NSAccessibility.Role? {
        .button
    }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        trackingAreas.forEach { removeTrackingArea($0) }
        addTrackingArea(NSTrackingArea(rect: bounds, options: [.mouseEnteredAndExited, .activeInActiveApp, .inVisibleRect], owner: self, userInfo: nil))
    }

    override func mouseEntered(with event: NSEvent) {
        hovering = isEnabled
    }

    override func mouseExited(with event: NSEvent) {
        hovering = false
    }

    override func becomeFirstResponder() -> Bool {
        let accepted = super.becomeFirstResponder()
        needsDisplay = true
        return accepted
    }

    override func resignFirstResponder() -> Bool {
        let resigned = super.resignFirstResponder()
        needsDisplay = true
        return resigned
    }

    override func keyDown(with event: NSEvent) {
        if event.specialKey == .carriageReturn || event.specialKey == .enter || event.characters == " " {
            performClick(nil)
        } else {
            super.keyDown(with: event)
        }
    }

    override func draw(_ dirtyRect: NSRect) {
        let shape = NSBezierPath(roundedRect: bounds.insetBy(dx: 1, dy: 1), xRadius: 6, yRadius: 6)
        if hovering {
            NSColor.quaternaryLabelColor.setFill()
            shape.fill()
        }
        if window?.firstResponder === self {
            NSColor.keyboardFocusIndicatorColor.setStroke()
            shape.lineWidth = 2
            shape.stroke()
        }
    }
}

final class ReleaseRow: NSView {
    static let textLeading: CGFloat = 16
    static let rowInset: CGFloat = 8

    static func capCentreOffset(_ field: NSTextField) -> CGFloat {
        let font = field.font ?? NSFont.systemFont(ofSize: 13)
        let lineHeight = font.ascender - font.descender
        return (field.frame.height - lineHeight) / 2 - font.descender + font.capHeight / 2
    }

    static func visualCentre(_ field: NSTextField) -> CGFloat {
        field.frame.minY + capCentreOffset(field)
    }

    private(set) var row: FirmwareRow
    var onStart: ((FirmwareRow) -> Void)?
    var onDownload: ((FirmwareRow) -> Void)?
    var onCancel: ((FirmwareRow) -> Void)?
    private var enabledForStart = true
    private let button = ReleaseAction()
    private let title = NSTextField(labelWithString: "")
    private let size = NSTextField(labelWithString: "")
    private let mark = NSImageView()
    private let ring = ProgressRing()
    private let spinner = NSProgressIndicator()
    private let stopButton = NSButton()

    init(row: FirmwareRow) {
        self.row = row
        super.init(frame: .zero)
        title.font = .systemFont(ofSize: 13)
        size.font = .monospacedDigitSystemFont(ofSize: 12, weight: .regular)
        size.textColor = .secondaryLabelColor
        size.alignment = .right
        size.lineBreakMode = .byTruncatingTail
        mark.symbolConfiguration = NSImage.SymbolConfiguration(pointSize: 12, weight: .regular)
        spinner.style = .spinning
        spinner.controlSize = .small
        spinner.isDisplayedWhenStopped = false
        stopButton.image = NSImage(systemSymbolName: "stop.fill", accessibilityDescription: "Stop Download")
        stopButton.imageScaling = .scaleProportionallyDown
        stopButton.isBordered = false
        stopButton.toolTip = "Stop Download"
        stopButton.setAccessibilityLabel("Stop Download")
        stopButton.target = self
        stopButton.action = #selector(stopTapped(_:))
        button.isBordered = false
        button.title = ""
        button.target = self
        button.action = #selector(buttonTapped(_:))
        [title, size, mark, ring, spinner, button, stopButton].forEach { addSubview($0) }
        update(row: row)
    }

    required init?(coder: NSCoder) {
        fatalError("ReleaseRow is created in code only")
    }

    private var startable: Bool {
        row.item.state == .installed && row.item.startable
    }

    private var downloadable: Bool {
        row.item.state == .notDownloaded && row.item.startable
    }

    private var actionable: Bool {
        startable || downloadable
    }

    private var downloading: (done: Double, total: Double)? {
        if case .downloading(let done, let total) = row.item.state { return (done, total) }
        return nil
    }

    private func sizeText() -> String {
        switch row.item.state {
        case .notDownloaded:
            guard row.item.startable else { return "Not supported yet" }
            return row.item.downloadBytes.map { Format.size(UInt64($0)) } ?? ""
        case .downloading(let done, let total):
            if row.cancelling { return "Stopping…" }
            guard done > 0 else { return "Starting…" }
            let written = Format.size(UInt64(done))
            return total > 0 ? "\(written) of \(Format.size(UInt64(total)))" : written
        case .failed(let message):
            return message
        case .installed:
            let text: String
            switch row.size {
            case .unknown, .calculating: text = ""
            case .bytes(let bytes): text = Format.size(bytes)
            case .failed(let message): text = message
            }
            guard row.item.startable else { return text.isEmpty ? "Not supported yet" : "\(text) · not supported yet" }
            return text
        }
    }

    private func accessibilityText() -> String {
        let presentation = row.item.state.presentation
        var parts = ["iOS \(row.item.release)", presentation.text]
        let text = sizeText()
        if !text.isEmpty { parts.append(text) }
        if !row.item.startable { parts.append("the emulator cannot start this device") }
        return parts.joined(separator: ", ")
    }

    func update(row: FirmwareRow) {
        self.row = row
        let presentation = row.item.state.presentation
        title.stringValue = "iOS \(row.item.release)"
        title.textColor = row.item.startable ? .labelColor : .secondaryLabelColor
        var symbol: String?
        switch row.item.state {
        case .notDownloaded:
            symbol = row.item.startable ? presentation.symbol : nil
        case .installed, .failed:
            symbol = presentation.symbol
        case .downloading:
            symbol = nil
        }
        mark.isHidden = symbol == nil
        mark.image = symbol.flatMap { NSImage(systemSymbolName: $0, accessibilityDescription: presentation.text) }
        mark.toolTip = presentation.text + (row.item.build.isEmpty ? "" : ", build \(row.item.build)")
            + (row.item.startable ? "" : ", the emulator cannot start this device")
        mark.setAccessibilityElement(true)
        mark.setAccessibilityLabel(presentation.text)
        if let state = downloading {
            let determinate = state.done > 0 && state.total > 0
            ring.isHidden = !determinate
            ring.fraction = determinate ? state.done / state.total : 0
            spinner.isHidden = determinate
            if determinate {
                spinner.stopAnimation(nil)
            } else {
                spinner.startAnimation(nil)
            }
        } else {
            ring.isHidden = true
            spinner.isHidden = true
            spinner.stopAnimation(nil)
        }
        stopButton.isHidden = downloading == nil || row.cancelling
        size.stringValue = sizeText()
        button.isHidden = !actionable
        button.isEnabled = enabledForStart
        button.setAccessibilityLabel(accessibilityText())
        title.setAccessibilityElement(!actionable)
        title.setAccessibilityLabel(accessibilityText())
        needsLayout = true
    }

    func setEnabled(_ enabled: Bool) {
        enabledForStart = enabled
        button.isEnabled = enabled
    }

    override func layout() {
        super.layout()
        button.frame = bounds
        title.sizeToFit()
        title.frame = NSRect(x: ReleaseRow.textLeading - ReleaseRow.rowInset, y: 6, width: title.frame.width, height: title.frame.height)
        let centre = ReleaseRow.visualCentre(title)
        let accessory = NSRect(x: bounds.width - 10 - 18, y: centre - 9, width: 18, height: 18)
        let glyph = mark.image?.size ?? NSSize(width: 14, height: 14)
        let alignment = mark.image?.alignmentRect ?? NSRect(origin: .zero, size: glyph)
        mark.frame = NSRect(x: accessory.midX - glyph.width / 2, y: centre - alignment.midY, width: glyph.width, height: glyph.height)
        ring.frame = accessory
        spinner.frame = accessory
        stopButton.frame = accessory.insetBy(dx: 3, dy: 3)
        size.sizeToFit()
        let width = min(size.frame.width, 220)
        size.frame = NSRect(x: accessory.minX - 8 - width, y: 0, width: width, height: size.frame.height)
        size.frame.origin.y = centre - ReleaseRow.capCentreOffset(size)
    }

    @objc private func buttonTapped(_ sender: Any?) {
        if startable {
            onStart?(row)
        } else if downloadable {
            onDownload?(row)
        }
    }

    @objc private func stopTapped(_ sender: Any?) {
        onCancel?(row)
    }
}
