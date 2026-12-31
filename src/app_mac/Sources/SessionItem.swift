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
        if selected {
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
}

final class SessionItem: NSCollectionViewItem {
    static let identifier = NSUserInterfaceItemIdentifier("SessionItem")
    static let captionHeight: CGFloat = 28
    private let screen = ScreenView()
    private let caption = NSTextField(labelWithString: "")
    private var session: SessionInfo?
    private var image: NSImage?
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
        let height = view.bounds.height - Self.captionHeight
        screen.frame = NSRect(x: 0, y: Self.captionHeight, width: width, height: height)
        caption.frame = NSRect(x: 2, y: 4, width: width - 4, height: 18)
    }

    func configure(session: SessionInfo, image: NSImage?) {
        self.session = session
        self.image = image
        screen.image = image
        caption.stringValue = Self.captionText(session)
        view.setAccessibilityLabel(Self.captionText(session))
        view.toolTip = "Session \(session.id)"
    }

    func setImage(_ image: NSImage?) {
        self.image = image
        screen.image = image
    }

    static func captionText(_ session: SessionInfo) -> String {
        if !session.label.isEmpty {
            return session.label
        }
        return "\(DeviceNames.name(for: session.device)), iOS \(session.release)"
    }

    static func aspect(for session: SessionInfo) -> CGFloat {
        DeviceNames.isTablet(session.device) ? 4.0 / 3.0 : 3.0 / 2.0
    }

    override var isSelected: Bool {
        didSet { screen.selected = isSelected }
    }

    override func mouseDown(with event: NSEvent) {
        super.mouseDown(with: event)
        if event.clickCount == 2 {
            onOpen?()
        }
    }
}
