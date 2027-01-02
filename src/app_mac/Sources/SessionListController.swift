// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

final class SessionListController: NSWindowController, NSWindowDelegate, NSCollectionViewDataSource, NSCollectionViewDelegateFlowLayout {
    private let defaults: Defaults
    private let scroll = NSScrollView()
    private let collection = SessionCollectionView()
    private let flow = NSCollectionViewFlowLayout()
    private let emptyView = NSStackView()
    private let feed = ThumbnailFeed()
    private let toolbarSource = ToolbarSource(buttons: [
        ToolbarButton(identifier: "new", label: "New Session", symbol: "plus", action: #selector(SessionListController.newSession(_:))),
    ])
    var thumbnails: [String: NSImage] = [:]
    private var menus: [String: SessionMenu] = [:]
    private var sessions: [SessionInfo] = []
    private var installing: [String: String] = [:]
    private var liveWindows: [String: LiveSessionController] = [:]
    private var newSessionController: NewSessionController?
    private var refreshing = false
    private var timer: Timer?

    private let spacing: CGFloat = 16
    private let targetItemWidth: CGFloat = 200
    private let maximumItemWidth: CGFloat = 320

    init(defaults: Defaults) {
        self.defaults = defaults
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 900, height: 600),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                              backing: .buffered, defer: false)
        window.title = "Sessions"
        window.isReleasedWhenClosed = false
        window.minSize = NSSize(width: 360, height: 300)
        window.setFrameAutosaveName("SessionList")
        super.init(window: window)
        window.delegate = self

        flow.minimumInteritemSpacing = spacing
        flow.minimumLineSpacing = spacing
        flow.sectionInset = NSEdgeInsets(top: spacing, left: spacing, bottom: spacing, right: spacing)
        collection.collectionViewLayout = flow
        collection.dataSource = self
        collection.delegate = self
        collection.isSelectable = true
        collection.allowsMultipleSelection = false
        collection.backgroundColors = [.clear]
        collection.register(SessionItem.self, forItemWithIdentifier: SessionItem.identifier)
        collection.menuProvider = { [weak self] event in self?.contextMenu(for: event) }
        collection.registerForDraggedTypes(PackageDrop.pasteboardTypes)
        collection.targetChanged = { [weak self] index in self?.highlightDropTarget(index) }
        collection.performDrop = { [weak self] index, urls in self?.dropPackages(urls, at: index) }
        collection.dropOnEmptyArea = { [weak self] _ in self?.explainSessionNeeded() }
        collection.setAccessibilityLabel("Sessions")
        collection.openSelected = { [weak self] in self?.openSelectedSession(nil) }
        NotificationCenter.default.addObserver(self, selector: #selector(activityChanged(_:)),
                                               name: SessionActivity.didChange, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(downloadFailed(_:)),
                                               name: FirmwareDownloads.didFail, object: nil)
        window.initialFirstResponder = collection

        scroll.documentView = collection
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        collection.autoresizingMask = [.width]
        collection.frame = scroll.contentView.bounds

        let content = NSView()
        scroll.frame = content.bounds
        scroll.autoresizingMask = [.width, .height]
        content.addSubview(scroll)

        let button = NSButton(title: "New Session", target: self, action: #selector(newSession(_:)))
        button.bezelStyle = .rounded
        button.keyEquivalent = "\r"
        emptyView.setViews([button], in: .center)
        emptyView.orientation = .vertical
        emptyView.alignment = .centerX
        emptyView.spacing = 12
        emptyView.translatesAutoresizingMaskIntoConstraints = false
        content.addSubview(emptyView)
        NSLayoutConstraint.activate([
            emptyView.centerXAnchor.constraint(equalTo: content.centerXAnchor),
            emptyView.centerYAnchor.constraint(equalTo: content.centerYAnchor),
        ])
        window.contentView = content

        feed.onImage = { [weak self] id, image in
            guard let self else { return }
            self.thumbnails[id] = image
            if let index = self.sessions.firstIndex(where: { $0.id == id }),
               let item = self.collection.item(at: IndexPath(item: index, section: 0)) as? SessionItem {
                item.setImage(image, session: self.sessions[index])
            }
        }

        toolbarSource.target = self
        let toolbar = NSToolbar(identifier: "session-list")
        toolbar.delegate = toolbarSource
        toolbar.allowsUserCustomization = false
        toolbar.displayMode = .iconOnly
        window.toolbar = toolbar
        window.toolbarStyle = .unified

        NotificationCenter.default.addObserver(self, selector: #selector(occlusionChanged(_:)),
                                               name: NSWindow.didChangeOcclusionStateNotification, object: window)
        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in
            guard let self, self.isVisible else { return }
            self.refresh()
        }
    }

    required init?(coder: NSCoder) {
        fatalError("SessionListController is created in code only")
    }

    @objc private func activityChanged(_ notification: Notification) {
        guard let id = notification.userInfo?["session"] as? String else { return }
        let text = notification.userInfo?["text"] as? String ?? ""
        setInstalling(id, text.isEmpty ? nil : text)
    }

    private func setInstalling(_ id: String, _ text: String?) {
        installing[id] = text
        guard let index = sessions.firstIndex(where: { $0.id == id }) else { return }
        (collection.item(at: IndexPath(item: index, section: 0)) as? SessionItem)?.setInstalling(text)
    }

    deinit {
        NotificationCenter.default.removeObserver(self)
    }

    @objc private func downloadFailed(_ notification: Notification) {
        guard newSessionController == nil else { return }
        FirmwareDownloads.present(notification, in: window)
    }

    @objc private func occlusionChanged(_ notification: Notification) {
        if isVisible {
            refresh()
        }
        feed.update(sessions: sessions, visible: isVisible)
    }

    private var isVisible: Bool {
        window?.occlusionState.contains(.visible) ?? false
    }

    func refresh() {
        guard !refreshing else { return }
        refreshing = true
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.records("sessions") }
            DispatchQueue.main.async { [weak self] in
                self?.apply(result)
            }
        }
    }

    func apply(_ result: Result<[[String: Any]], Error>) {
        refreshing = false
        switch result {
        case .success(let records):
            let selected = selectedSession?.id
            let listed = records.compactMap { SessionInfo($0) }
            let changed = listed != sessions
            sessions = listed
            for session in sessions where DeviceStateStore.shared.state(session.id) == nil {
                DeviceStateStore.shared.refresh(session.id)
            }
            for session in sessions where menus[session.id] == nil {
                let handler = SessionMenu(session: session, window: window,
                    onOpen: { [weak self] in self?.open(session) },
                    onDetails: { [weak self] in self?.showSelectedDetails(nil) })
                menus[session.id] = handler
                handler.refreshApplications()
            }
            if changed {
                collection.reloadData()
                if let selected, let index = sessions.firstIndex(where: { $0.id == selected }) {
                    collection.selectItems(at: [IndexPath(item: index, section: 0)], scrollPosition: [])
                }
            }
        case .failure(let error):
            Problem.present(error, in: window)
        }
        emptyView.isHidden = !sessions.isEmpty
        scroll.isHidden = sessions.isEmpty
        feed.update(sessions: sessions, visible: isVisible)
    }

    var selectedSession: SessionInfo? {
        guard let index = collection.selectionIndexPaths.first?.item, sessions.indices.contains(index) else { return nil }
        return sessions[index]
    }

    func numberOfSections(in collectionView: NSCollectionView) -> Int { 1 }

    func collectionView(_ collectionView: NSCollectionView, numberOfItemsInSection section: Int) -> Int {
        sessions.count
    }

    func collectionView(_ collectionView: NSCollectionView, itemForRepresentedObjectAt indexPath: IndexPath) -> NSCollectionViewItem {
        let item = collectionView.makeItem(withIdentifier: SessionItem.identifier, for: indexPath)
        if let cell = item as? SessionItem, sessions.indices.contains(indexPath.item) {
            let session = sessions[indexPath.item]
            cell.configure(session: session, image: thumbnails[session.id])
            cell.setInstalling(installing[session.id])
            cell.onOpen = { [weak self] in self?.open(session) }
        }
        return item
    }

    func collectionView(_ collectionView: NSCollectionView, layout collectionViewLayout: NSCollectionViewLayout,
                        sizeForItemAt indexPath: IndexPath) -> NSSize {
        let usable = max(collectionView.bounds.width - 2 * spacing, 1)
        let columns = max(1, min(sessions.count, Int((usable + spacing) / (targetItemWidth + spacing))))
        let width = min(floor((usable - CGFloat(columns - 1) * spacing) / CGFloat(columns)), maximumItemWidth)
        let rowStart = (indexPath.item / columns) * columns
        let rowSessions = sessions[rowStart..<min(rowStart + columns, sessions.count)]
        let tallestScreen = rowSessions.map { (width * SessionItem.aspect(for: $0)).rounded() }.max() ?? (width * 1.5).rounded()
        return NSSize(width: width, height: tallestScreen + SessionItem.captionHeight)
    }

    @objc func newSession(_ sender: Any?) {
        guard let window, newSessionController == nil else { return }
        let controller = NewSessionController(defaults: defaults) { [weak self] session in
            self?.open(session)
        }
        newSessionController = controller
        guard let sheet = controller.window else { return }
        window.beginSheet(sheet) { [weak self] _ in
            self?.newSessionController = nil
            self?.refresh()
        }
    }

    @objc func openSelectedSession(_ sender: Any?) {
        guard let session = selectedSession else { return }
        open(session)
    }

    private func highlightDropTarget(_ index: IndexPath?) {
        for item in 0..<sessions.count {
            let path = IndexPath(item: item, section: 0)
            (collection.item(at: path) as? SessionItem)?.setDropTarget(path == index)
        }
    }

    private func explainSessionNeeded() {
        let alert = NSAlert()
        alert.messageText = sessions.isEmpty ? "Start a session first." : "Drop the package on a session."
        alert.informativeText = sessions.isEmpty
            ? "A package is installed into a running session. Start a session, then drop the package on its screen."
            : "A package is installed into the session whose screen it is dropped on."
        alert.addButton(withTitle: "OK")
        if let window {
            alert.beginSheetModal(for: window) { _ in }
        } else {
            alert.runModal()
        }
    }

    private func dropPackages(_ urls: [URL], at index: IndexPath) {
        guard sessions.indices.contains(index.item) else { return }
        let session = sessions[index.item]
        PackageDrop.handle(urls, into: session, in: window) { [weak self] text in self?.setInstalling(session.id, text) }
    }

    private func contextMenu(for event: NSEvent) -> NSMenu? {
        guard let index = collection.indexPathForItem(at: collection.convert(event.locationInWindow, from: nil)),
              sessions.indices.contains(index.item) else { return nil }
        collection.deselectAll(nil)
        collection.selectItems(at: [index], scrollPosition: [])
        let session = sessions[index.item]
        guard let handler = menus[session.id] else { return nil }
        return handler.menu(grid: true)
    }

    @objc func showSelectedDetails(_ sender: Any?) {
        guard let session = selectedSession, let window else { return }
        let alert = NSAlert()
        alert.messageText = SessionItem.captionText(session)
        alert.informativeText = "Device: \(DeviceNames.name(for: session.device)) (\(session.device))\niOS: \(session.release)\nSession: \(session.id)\nProcess: \(session.pid)"
        alert.addButton(withTitle: "OK")
        alert.beginSheetModal(for: window) { _ in }
    }

    @objc func stopSelectedSession(_ sender: Any?) {
        guard let session = selectedSession, let window else { return }
        let alert = NSAlert()
        alert.messageText = "Stop \"\(SessionItem.captionText(session))\"?"
        alert.informativeText = "The device stops. Its window stays open and shows that the session has ended."
        alert.addButton(withTitle: "Stop Session")
        alert.addButton(withTitle: "Cancel")
        alert.buttons[0].hasDestructiveAction = true
        alert.beginSheetModal(for: window) { [weak self] response in
            guard response == .alertFirstButtonReturn else { return }
            self?.stop(session)
        }
    }

    func open(_ session: SessionInfo) {
        if let existing = liveWindows[session.id] {
            existing.showWindow(nil)
            existing.window?.makeKeyAndOrderFront(nil)
            return
        }
        let controller = LiveSessionController(session: session, defaults: defaults) { [weak self] id in
            self?.liveWindows[id] = nil
        }
        liveWindows[session.id] = controller
        controller.onRestart = { [weak self] restarted in
            self?.refresh()
            self?.open(restarted)
        }
        controller.showWindow(nil)
        controller.window?.makeKeyAndOrderFront(nil)
    }

    private func stop(_ session: SessionInfo) {
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try Client.object("stop", ["session": session.id, "timeout_ms": 60000]) }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                if case .failure(let error) = result {
                    Problem.present(error, in: self.window)
                }
                self.refresh()
            }
        }
    }

    func windowWillClose(_ notification: Notification) {
        feed.stopAll()
    }
}
