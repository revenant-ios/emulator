// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class FrameView: NSView {
    var image: NSImage? {
        didSet { needsDisplay = true }
    }
    var touchSize = CGSize(width: 320, height: 480)
    var onTouch: ((String, CGFloat, CGFloat) -> Void)?
    var onDrop: (([URL]) -> Void)?
    var menuProvider: (() -> NSMenu?)?

    override func menu(for event: NSEvent) -> NSMenu? {
        menuProvider?()
    }
    private var dropHighlight = false {
        didSet { needsDisplay = true }
    }
    private var dragging = false
    private var lastPoint = CGPoint.zero

    override var acceptsFirstResponder: Bool { true }

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    private var imageRect: NSRect {
        guard let size = image?.size, size.width > 0, size.height > 0 else { return .zero }
        let scale = min(bounds.width / size.width, bounds.height / size.height)
        let width = size.width * scale
        let height = size.height * scale
        return NSRect(x: bounds.midX - width / 2, y: bounds.midY - height / 2, width: width, height: height)
    }

    override func draw(_ dirtyRect: NSRect) {
        NSColor.black.setFill()
        bounds.fill()
        image?.draw(in: imageRect)
        if dropHighlight {
            let ring = NSBezierPath(rect: bounds.insetBy(dx: 2, dy: 2))
            NSColor.controlAccentColor.setStroke()
            ring.lineWidth = 4
            ring.stroke()
        }
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        dropHighlight = PackageDrop.fits(PackageDrop.fileURLs(sender.draggingPasteboard))
        return dropHighlight ? .copy : []
    }

    override func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
        draggingEntered(sender)
    }

    override func draggingExited(_ sender: NSDraggingInfo?) {
        dropHighlight = false
    }

    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        dropHighlight = false
        let urls = PackageDrop.fileURLs(sender.draggingPasteboard).filter(PackageDrop.fits)
        guard !urls.isEmpty else { return false }
        onDrop?(urls)
        return true
    }

    private func touchPoint(for event: NSEvent, clamped: Bool) -> CGPoint? {
        let rect = imageRect
        guard rect.width > 0, rect.height > 0 else { return nil }
        let point = convert(event.locationInWindow, from: nil)
        var fx = (point.x - rect.minX) / rect.width
        var fy = (point.y - rect.minY) / rect.height
        if !clamped && (fx < 0 || fx > 1 || fy < 0 || fy > 1) { return nil }
        fx = min(max(fx, 0), 1)
        fy = min(max(fy, 0), 1)
        return CGPoint(x: fx * touchSize.width, y: (1 - fy) * touchSize.height)
    }

    override func mouseDown(with event: NSEvent) {
        guard let point = touchPoint(for: event, clamped: false) else { return }
        dragging = true
        lastPoint = point
        onTouch?("down", point.x, point.y)
    }

    override func mouseDragged(with event: NSEvent) {
        guard dragging, let point = touchPoint(for: event, clamped: true) else { return }
        lastPoint = point
        onTouch?("move", point.x, point.y)
    }

    override func mouseUp(with event: NSEvent) {
        guard dragging else { return }
        dragging = false
        let point = touchPoint(for: event, clamped: true) ?? lastPoint
        onTouch?("up", point.x, point.y)
    }
}
