// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class ClipFollower {
    private var observers: [NSObjectProtocol] = []

    init(view: NSView, clipView: NSClipView) {
        clipView.postsFrameChangedNotifications = true
        clipView.postsBoundsChangedNotifications = true
        for name in [NSView.frameDidChangeNotification, NSView.boundsDidChangeNotification] {
            let observer = NotificationCenter.default.addObserver(forName: name, object: clipView, queue: .main) { [weak view, weak clipView] _ in
                guard let view, let clipView else { return }
                view.setFrameSize(NSSize(width: clipView.bounds.width, height: view.frame.height))
            }
            observers.append(observer)
        }
        view.setFrameSize(NSSize(width: clipView.bounds.width, height: view.frame.height))
    }

    deinit {
        observers.forEach { NotificationCenter.default.removeObserver($0) }
    }
}
