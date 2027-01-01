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

    override func menu(for event: NSEvent) -> NSMenu? {
        menuProvider?(event)
    }

    var targetChanged: ((IndexPath?) -> Void)?
    var performDrop: ((IndexPath, [URL]) -> Void)?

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
        let urls = PackageDrop.fileURLs(sender.draggingPasteboard)
        guard !urls.isEmpty, let index = target(sender) else { return false }
        performDrop?(index, urls)
        return true
    }

    private func update(_ sender: NSDraggingInfo) -> NSDragOperation {
        let index = target(sender)
        targetChanged?(index)
        return index == nil ? [] : .copy
    }

    private func target(_ sender: NSDraggingInfo) -> IndexPath? {
        guard !PackageDrop.fileURLs(sender.draggingPasteboard).isEmpty else { return nil }
        return indexPathForItem(at: convert(sender.draggingLocation, from: nil))
    }
}

final class SessionItem: NSCollectionViewItem {
    static let identifier = NSUserInterfaceItemIdentifier("SessionItem")
    static let captionHeight: CGFloat = 26
    private let screen = ScreenView()
    private let caption = NSTextField(labelWithString: "")
    private var aspect: CGFloat = 1.5
    var onOpen: (() -> Void)?

    override func loadView() {
        let container = NSView()
        container.addSubview(screen)
        caption.font = .systemFont(ofSize: 12)
        caption.textColor = .secondaryLabelColor
        caption.lineBreakMode = .byTruncatingTail
        container.addSubview(caption)
        view = container
    }

    override func viewDidLayout() {
        super.viewDidLayout()
        let width = view.bounds.width
        let screenHeight = (width * aspect).rounded()
        screen.frame = NSRect(x: 0, y: view.bounds.height - screenHeight, width: width, height: screenHeight)
        caption.frame = NSRect(x: -2, y: view.bounds.height - screenHeight - 22, width: width + 2, height: 18)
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
