// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

extension NSView {
    func followWidth(of clipView: NSClipView, relayout: @escaping () -> Void) {
        clipView.postsFrameChangedNotifications = true
        clipView.postsBoundsChangedNotifications = true
        for name in [NSView.frameDidChangeNotification, NSView.boundsDidChangeNotification] {
            NotificationCenter.default.addObserver(forName: name, object: clipView, queue: .main) { [weak self] _ in
                guard let self else { return }
                self.setFrameSize(NSSize(width: clipView.bounds.width, height: self.frame.height))
                relayout()
            }
        }
        setFrameSize(NSSize(width: clipView.bounds.width, height: frame.height))
    }
}
