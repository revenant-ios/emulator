// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class ScreenView: NSView {
    var image: NSImage? {
        didSet { needsDisplay = true }
    }
    var selected = false {
        didSet { needsDisplay = true }
    }
    var dropTarget = false {
        didSet { needsDisplay = true }
    }

    override func draw(_ dirtyRect: NSRect) {
        let path = NSBezierPath(roundedRect: bounds, xRadius: 10, yRadius: 10)
        NSColor.black.setFill()
        path.fill()
        if let image {
            NSGraphicsContext.saveGraphicsState()
            path.addClip()
            image.draw(in: bounds)
            NSGraphicsContext.restoreGraphicsState()
        }
        if selected || dropTarget {
            let ring = NSBezierPath(roundedRect: bounds.insetBy(dx: 1.5, dy: 1.5), xRadius: 10, yRadius: 10)
            NSColor.controlAccentColor.setStroke()
            ring.lineWidth = 3
            ring.stroke()
        }
    }
}

final class SessionCollectionView: NSCollectionView {
    var menuProvider: ((NSEvent) -> NSMenu?)?
    var openSelected: (() -> Void)?

    override var acceptsFirstResponder: Bool { true }

    override func menu(for event: NSEvent) -> NSMenu? {
        menuProvider?(event)
    }

    override func keyDown(with event: NSEvent) {
        if event.specialKey == .carriageReturn || event.specialKey == .enter || event.characters == " " {
            openSelected?()
        } else {
            super.keyDown(with: event)
        }
    }

    var targetChanged: ((IndexPath?) -> Void)?
    var performDrop: ((IndexPath, [URL]) -> Void)?
    var dropOnEmptyArea: (([URL]) -> Void)?

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        update(sender)
    }

    override func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
        update(sender)
    }

    override func draggingExited(_ sender: NSDraggingInfo?) {
        targetChanged?(nil)
    }

    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        targetChanged?(nil)
        let urls = PackageDrop.fileURLs(sender.draggingPasteboard).filter(PackageDrop.fits)
        guard !urls.isEmpty else { return false }
        if let index = indexPathForItem(at: convert(sender.draggingLocation, from: nil)) {
            performDrop?(index, urls)
        } else {
            dropOnEmptyArea?(urls)
        }
        return true
    }

    private func update(_ sender: NSDraggingInfo) -> NSDragOperation {
        let index = target(sender)
        targetChanged?(index)
        return index == nil ? [] : .copy
    }

    private func target(_ sender: NSDraggingInfo) -> IndexPath? {
        guard PackageDrop.fits(PackageDrop.fileURLs(sender.draggingPasteboard)) else { return nil }
        return indexPathForItem(at: convert(sender.draggingLocation, from: nil))
    }
}

final class SessionItem: NSCollectionViewItem {
    static let identifier = NSUserInterfaceItemIdentifier("SessionItem")
    static let captionHeight: CGFloat = 26
    private let screen = ScreenView()
    private let caption = NSTextField(labelWithString: "")
    private var aspect: CGFloat = 1.5
    private let installing = InstallProgressView()
    var onOpen: (() -> Void)?

    func setInstalling(_ name: String?) {
        installing.show(name)
    }

    override func loadView() {
        let container = NSView()
        container.addSubview(screen)
        caption.font = .systemFont(ofSize: 12)
        caption.textColor = .secondaryLabelColor
        caption.lineBreakMode = .byTruncatingTail
        container.addSubview(caption)
        container.addSubview(installing)
        view = container
    }

    override func viewDidLayout() {
        super.viewDidLayout()
        let width = view.bounds.width
        let screenHeight = (width * aspect).rounded()
        screen.frame = NSRect(x: 0, y: view.bounds.height - screenHeight, width: width, height: screenHeight)
        caption.frame = NSRect(x: -2, y: view.bounds.height - screenHeight - 22, width: width + 2, height: 18)
        installing.frame = screen.frame
    }

    func configure(session: SessionInfo, image: NSImage?) {
        aspect = Self.aspect(for: session, image: image)
        screen.image = image
        caption.stringValue = Self.captionText(session)
        view.setAccessibilityLabel(Self.captionText(session))
        view.toolTip = "Session \(session.id)"
        view.needsLayout = true
    }

    func setImage(_ image: NSImage?, session: SessionInfo) {
        aspect = Self.aspect(for: session, image: image)
        screen.image = image
        view.needsLayout = true
    }

    static func captionText(_ session: SessionInfo) -> String {
        if !session.label.isEmpty {
            return session.label
        }
        return "\(DeviceNames.name(for: session.device)), iOS \(session.release)"
    }

    static func aspect(for session: SessionInfo, image: NSImage?) -> CGFloat {
        if let size = image?.size, size.width > 0, size.height > 0 {
            return size.height / size.width
        }
        return DeviceNames.isTablet(session.device) ? 4.0 / 3.0 : 3.0 / 2.0
    }

    override var isSelected: Bool {
        didSet { screen.selected = isSelected }
    }

    func setDropTarget(_ on: Bool) {
        screen.dropTarget = on
    }

    override func mouseDown(with event: NSEvent) {
        super.mouseDown(with: event)
        if event.clickCount == 1 && !event.modifierFlags.contains(.control) {
            onOpen?()
        }
    }
}

final class InstallProgressView: NSView {
    private let spinner = NSProgressIndicator()
    private let label = NSTextField(labelWithString: "")

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.backgroundColor = NSColor.black.withAlphaComponent(0.5).cgColor
        layer?.cornerRadius = 8
        spinner.style = .spinning
        spinner.controlSize = .small
        spinner.isIndeterminate = true
        label.textColor = .white
        label.font = .systemFont(ofSize: 11)
        label.lineBreakMode = .byTruncatingMiddle
        addSubview(spinner)
        addSubview(label)
        isHidden = true
    }

    required init?(coder: NSCoder) {
        fatalError("InstallProgressView is created in code only")
    }

    func show(_ name: String?) {
        guard let name else {
            isHidden = true
            spinner.stopAnimation(nil)
            return
        }
        label.stringValue = "Installing \(name)"
        isHidden = false
        spinner.startAnimation(nil)
        needsLayout = true
    }

    override func layout() {
        super.layout()
        let height: CGFloat = 20
        let y = (bounds.height - height) / 2
        spinner.frame = NSRect(x: 12, y: y + 2, width: 16, height: 16)
        label.frame = NSRect(x: 34, y: y, width: max(0, bounds.width - 46), height: height)
    }
}
