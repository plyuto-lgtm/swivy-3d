import AppKit
import SwiftUI
import UniformTypeIdentifiers

final class ViewerController: NSWindowController, NSWindowDelegate, NSToolbarDelegate, NSMenuItemValidation, NSSharingServicePickerToolbarItemDelegate {
    private let modelView = ModelView()
    private var overlay: NSView?
    private var progress = LoadProgress()
    private var model: LoadedModel?
    private var task: Task<Void, Never>?
    private var reload: Task<Void, Never>?
    private var stamp: Date?
    private var editors: [EditorApp] = []

    private let lookControl = NSSegmentedControl(labels: Look.allCases.map(\.title), trackingMode: .selectOne, target: nil, action: nil)
    private var editorItem: NSMenuToolbarItem?
    private var zoomItem: NSToolbarItem?

    private let state = LayerState()
    private let backdrop: BackdropView
    private let split = SplitController()
    private let sidebar: SidebarController
    private let inspector: NSSplitViewItem
    private static var corner = NSPoint.zero
    /// Added to the names of the saved sizes, so test runs never change the window the user sees next.
    static var saveSuffix = ""

    init() {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 960, height: 680),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView], backing: .buffered, defer: true)
        sidebar = SidebarController(state)
        backdrop = BackdropView(modelView)
        let content = NSViewController()
        content.view = backdrop
        // Blurred desktop behind the model, toolbar buttons floating on top.
        let main = NSSplitViewItem(viewController: content)
        // Look and Open In stay in the toolbar, also with an open sidebar.
        main.minimumThickness = 620
        // The blur continues under the inspector.
        if #available(macOS 26.0, *) { main.automaticallyAdjustsSafeAreaInsets = true }
        inspector = NSSplitViewItem(inspectorWithViewController: sidebar)
        inspector.minimumThickness = 240
        inspector.maximumThickness = 320
        super.init(window: window)
        for item in [main, inspector] { item.canCollapse = item !== main; split.addSplitViewItem(item) }
        inspector.isCollapsed = true
        // Open or closed, like last time.
        split.splitView.autosaveName = "Inspector" + Self.saveSuffix
        window.contentViewController = split
        window.setContentSize(NSSize(width: 960, height: 680))
        window.titlebarAppearsTransparent = true
        window.titlebarSeparatorStyle = .none
        window.contentMinSize = NSSize(width: 660, height: 420)
        window.tabbingIdentifier = "Model"
        window.toolbarStyle = .unified
        window.isRestorable = Self.saveSuffix.isEmpty
        window.delegate = self
        shouldCascadeWindows = false
        // Same size as last time, each new window a step lower.
        if !window.setFrameUsingName("Viewer" + Self.saveSuffix) { window.center() }
        window.setFrameAutosaveName("Viewer" + Self.saveSuffix)
        Self.corner = window.cascadeTopLeft(from: Self.corner)

        state.onHide = { [weak self] in
            guard let self else { return }
            showVisible()
            sidebar.layers.refreshEyes()
        }
        state.onSelect = { [weak self] in
            guard let self else { return }
            modelView.highlight(state.inside(state.selected))
            sidebar.layers.syncSelection()
        }
        state.onCut = { [weak self] old in
            guard let self else { return }
            // A new cut opens toward the viewer.
            if state.cut.isOn, !old.isOn || state.cut.axis != old.axis { state.cut = modelView.facing(state.cut, anyAxis: !old.isOn) }
            modelView.setCut(state.cut)
        }
        sidebar.layers.onOpen = { [weak self] in self?.focus([$0]) }
        modelView.onResize = { [weak self] in self?.fitToolbar() }
        split.onSlide = { [weak self] in self?.slide($0) }
        modelView.onPick = { [weak self] in self?.pick(at: $0, adding: $1) }

        lookControl.target = self
        lookControl.action = #selector(lookPicked)
        lookControl.selectedSegment = Look.shaded.rawValue
        let toolbar = NSToolbar(identifier: "Viewer")
        toolbar.delegate = self
        toolbar.displayMode = .iconOnly
        window.toolbar = toolbar
    }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }

    private var file: (URL, Format)? {
        guard let document = document as? ModelDocument, let url = document.fileURL else { return nil }
        return (url, document.format)
    }

    override var document: AnyObject? {
        didSet { if document != nil, task == nil { load(keepCamera: false) } }
    }

    // MARK: Loading

    private func load(keepCamera: Bool) {
        guard let (url, format) = file else { return }
        task?.cancel()
        stamp = modified(url)
        updateEditors()
        sidebar.show(url, format)
        let document = document as? ModelDocument, early = document?.early
        document?.early = nil
        progress = early?.progress ?? LoadProgress()
        let progress = progress
        progress.seconds = max(Double((try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0) / 15e6, 1)
        if !keepCamera {
            // Fast files never show a spinner.
            Task { [weak self] in
                try? await Task.sleep(for: .milliseconds(250))
                guard let self, self.progress === progress, !progress.done else { return }
                if format == .blend { progress.note = "Opening with Blender…" }
                self.setOverlay(LoadingView(progress: progress))
            }
        }
        task = Task { [weak self] in
            do {
                let model = if let early {
                    try await withTaskCancellationHandler { try await early.task.value } onCancel: { early.task.cancel() }
                } else { try await Loader.load(url, format: format, progress: progress) }
                guard let self, !Task.isCancelled else { return }
                progress.done = true
                self.model = model
                self.setOverlay(nil as EmptyView?)
                self.modelView.show(model, keepCamera: keepCamera)
                self.state.show(model, fileName: url.lastPathComponent)
                self.showVisible(fit: !keepCamera)
                self.modelView.highlight(self.state.inside(self.state.selected))
                self.sidebar.reload()
                self.modelView.setAccessibilityLabel("3D model, \(self.summary(model))")
                self.updateControls()
            } catch {
                guard let self, !Task.isCancelled, !(error is CancellationError) else { return }
                progress.done = true
                // A half-written export: keep showing the last good version.
                if keepCamera, self.model != nil { return }
                let image = StoredPicture.load(url, format: format)
                self.setOverlay(FailureView(message: error.localizedDescription, picture: image, app: self.editors.first?.name) { [weak self] in self?.openInEditor(nil) })
                self.updateControls()
            }
        }
    }

    private func modified(_ url: URL) -> Date? {
        (try? FileManager.default.attributesOfItem(atPath: url.path))?[.modificationDate] as? Date
    }

    func fileChanged() {
        reload?.cancel()
        reload = Task { [weak self] in
            // Wait until the exporting app has finished writing.
            try? await Task.sleep(for: .milliseconds(500))
            guard !Task.isCancelled, let self, let (url, _) = self.file, let now = self.modified(url), now != self.stamp else { return }
            self.load(keepCamera: self.model != nil)
        }
    }

    private func setOverlay(_ content: (some View)?) {
        overlay?.removeFromSuperview()
        overlay = nil
        guard let content else { return }
        let view = NSHostingView(rootView: content)
        // The text must never change the size of the window.
        view.sizingOptions = []
        overlay = view
        backdrop.overlay(view)
    }

    func windowWillClose(_ notification: Notification) {
        task?.cancel()
        reload?.cancel()
    }

    // MARK: Title

    private func summary(_ m: LoadedModel) -> String {
        var parts: [String] = []
        parts.append(LengthUnit.box(m.max - m.min, meters: m.metersPerUnit))
        if m.triangles > 0 { parts.append("\(m.triangles.formatted(.number.notation(.compactName))) triangles") }
        if m.points > 0 { parts.append("\(m.points.formatted(.number.notation(.compactName))) points") }
        if !m.notice.isEmpty { parts.append(m.notice) }
        return parts.joined(separator: " · ")
    }
    /// The window title and Zoom to Fit follow what is visible.
    private func showVisible(fit: Bool = false) {
        guard let part = state.shown else { return }
        modelView.setVisible(state.visible, box: (part.min, part.max), fit: fit)
        window?.subtitle = summary(part)
    }

    private func updateControls() {
        window?.subtitle = state.shown.map(summary) ?? ""
        for look in Look.allCases { lookControl.setEnabled(isAvailable(look), forSegment: look.rawValue) }
        lookControl.selectedSegment = modelView.look.rawValue
        window?.toolbar?.validateVisibleItems()
    }
    private func isAvailable(_ look: Look) -> Bool { model.map { look == .original ? $0.hasOriginal : look == .shaded || $0.triangles > 0 } ?? false }

    // MARK: Actions

    @objc private func lookPicked() { setLook(Look(rawValue: lookControl.selectedSegment)!) }
    @objc func chooseLook(_ sender: NSMenuItem) { setLook(Look(rawValue: sender.tag)!) }
    private func setLook(_ look: Look) {
        guard isAvailable(look) else { return }
        modelView.setLook(look)
        updateControls()
    }
    @objc func chooseAngle(_ sender: NSMenuItem) { modelView.look(from: Angle(rawValue: sender.tag)!) }
    @objc func zoomIn(_ sender: Any?) { modelView.zoom(by: 1.3) }
    @objc func zoomOut(_ sender: Any?) { modelView.zoom(by: 1 / 1.3) }
    @objc func zoomToFit(_ sender: Any?) { modelView.fit() }
    @objc func toggleOrthographic(_ sender: Any?) { modelView.isOrthographic.toggle() }
    @objc func toggleUpAxis(_ sender: Any?) { modelView.toggleZUp() }
    var isLoaded: Bool { model != nil }
    var isSidebarHidden: Bool { inspector.isCollapsed }
    @objc func toggleInspector(_ sender: Any?) { split.toggleInspector(sender) }
    @objc func showAllLayers(_ sender: Any?) { state.showAll() }

    /// Clicks select parts only while the sidebar shows what was selected.
    private func pick(at point: CGPoint, adding: Bool) {
        guard !inspector.isCollapsed else { return }
        let layer = modelView.layer(at: point)
        if adding, let layer { state.selected.formSymmetricDifference([layer]) } else if !adding { state.selected = layer.map { [$0] } ?? [] }
    }
    private func focus(_ layers: Set<Int>) {
        guard let model else { return }
        let box = model.measure(state.inside(layers))
        modelView.focus(min: box.min, max: box.max)
    }

    @objc func copy(_ sender: Any?) {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.writeObjects([picture()])
    }
    func picture() -> NSImage { modelView.picture() }

    func validateMenuItem(_ item: NSMenuItem) -> Bool {
        switch item.action {
        case #selector(chooseLook):
            item.state = model != nil && modelView.look.rawValue == item.tag ? .on : .off
            return isAvailable(Look(rawValue: item.tag)!)
        case #selector(toggleOrthographic): item.state = modelView.isOrthographic ? .on : .off
        case #selector(toggleUpAxis): item.state = modelView.zUp ? .on : .off
        case #selector(openInEditor):
            item.title = editors.first.map { "Open in \($0.name)" } ?? "Open in…"
            return !editors.isEmpty
        case #selector(openInOther): return true
        case #selector(toggleDefault):
            guard let type = fileType, let ext = file?.0.pathExtension.uppercased() else { return false }
            item.title = "Always Open \(ext) Files in Swivy 3D"
            item.state = DefaultApps.has(type) ? .on : .off
            return true
        case #selector(toggleInspector): item.title = inspector.isCollapsed ? "Show Sidebar" : "Hide Sidebar"; return true
        case #selector(showAllLayers): return !state.hidden.isEmpty
        default: break
        }
        return model != nil
    }

    // MARK: Open in another app

    private func updateEditors() {
        guard let (url, format) = file else { return }
        editors = OpenWith.apps(for: url, format: format)
        guard let item = editorItem else { return }
        let first = editors.first
        item.image = first?.icon ?? NSImage(systemSymbolName: "arrow.up.forward.app", accessibilityDescription: "Open in another app")
        item.label = first.map { "Open in \($0.name)" } ?? "Open in…"
        item.toolTip = item.label
        item.menu = editorMenu()
        fitToolbar()
    }

    /// Drawing a heavy model for every step of the sidebar would make the whole window stutter.
    /// So the model only moves along, and is drawn once at the start or the end.
    private func slide(_ moving: Bool) {
        let full = split.view.bounds.width
        // The toolbar changes once too, while it has the room.
        if moving, inspector.isCollapsed { fitToolbar(full - max(sidebar.view.frame.width, inspector.minimumThickness)) }
        if moving { modelView.isSliding = true }
        backdrop.hold(moving ? full : nil)
        if !moving { modelView.isSliding = false; fitToolbar() }
    }

    /// Narrow windows show only the icon of the other app and leave zoom to the trackpad and the View menu.
    /// AppKit could move the buttons to its » menu, but at some widths it never decides and keeps a whole core busy.
    private func fitToolbar(_ width: Double? = nil) {
        guard width != nil || !modelView.isSliding else { return }
        let width = width ?? modelView.frame.width, narrow = width < 780
        if let zoomItem, zoomItem.isHidden != narrow { zoomItem.isHidden = narrow }
        guard let item = editorItem else { return }
        let title = width < 960 && !editors.isEmpty ? "" : item.label
        if item.title != title { item.title = title }
    }

    private func editorMenu() -> NSMenu {
        let menu = NSMenu()
        for (i, app) in editors.enumerated() {
            let item = menu.addItem(withTitle: app.name, action: #selector(openInPicked), keyEquivalent: "")
            item.image = app.icon
            item.tag = i
            item.target = self
        }
        if !editors.isEmpty { menu.addItem(.separator()) }
        menu.addItem(withTitle: "Other…", action: #selector(openInOther), keyEquivalent: "").target = self
        return menu
    }

    @objc func openInEditor(_ sender: Any?) {
        guard let (url, format) = file else { return }
        guard let app = editors.first else { return openInOther(sender) }
        OpenWith.open(url, format: format, in: app)
    }
    @objc private func openInPicked(_ sender: NSMenuItem) {
        guard let (url, format) = file, editors.indices.contains(sender.tag) else { return }
        let app = editors[sender.tag]
        OpenWith.remember(app, for: format)
        OpenWith.open(url, format: format, in: app)
        updateEditors()
    }
    /// Double-click in Finder opens files of this type here. One type, so macOS asks one question.
    @objc func toggleDefault(_ sender: Any?) {
        guard let type = fileType else { return }
        Task { await DefaultApps.set([type], !DefaultApps.has(type)) }
    }
    private var fileType: UTType? { file.flatMap { UTType(filenameExtension: $0.0.pathExtension) } }
    @objc func openInOther(_ sender: Any?) {
        guard let window, let (url, format) = file else { return }
        let panel = NSOpenPanel()
        panel.directoryURL = URL(filePath: "/Applications")
        panel.allowedContentTypes = [.application]
        panel.prompt = "Open"
        panel.message = "Choose an app to open “\(url.lastPathComponent)”."
        panel.beginSheetModal(for: window) { [weak self] result in
            guard result == .OK, let app = panel.url, let id = Bundle(url: app)?.bundleIdentifier else { return }
            let editor = EditorApp(url: app, id: id)
            OpenWith.remember(editor, for: format)
            OpenWith.open(url, format: format, in: editor)
            self?.updateEditors()
        }
    }

    // MARK: Toolbar

    private static let look = NSToolbarItem.Identifier("look")
    private static let zoom = NSToolbarItem.Identifier("zoom"), editor = NSToolbarItem.Identifier("editor"), share = NSToolbarItem.Identifier("share")

    func toolbarDefaultItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        [.flexibleSpace, Self.look, .space, Self.zoom, .space, Self.editor, Self.share, .inspectorTrackingSeparator, .flexibleSpace, .toggleInspector]
    }
    func toolbarAllowedItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] { toolbarDefaultItemIdentifiers(toolbar) }

    func toolbar(_ toolbar: NSToolbar, itemForItemIdentifier id: NSToolbarItem.Identifier, willBeInsertedIntoToolbar flag: Bool) -> NSToolbarItem? {
        switch id {
        case Self.look:
            let item = NSToolbarItem(itemIdentifier: id)
            item.label = "Look"
            item.view = lookControl
            item.visibilityPriority = .high
            let menu = NSMenuItem(title: "Look", action: nil, keyEquivalent: "")
            menu.submenu = NSMenu()
            for look in Look.allCases {
                let entry = menu.submenu!.addItem(withTitle: look.title, action: #selector(chooseLook), keyEquivalent: "")
                entry.tag = look.rawValue
                entry.target = self
            }
            item.menuFormRepresentation = menu
            return item
        case Self.zoom:
            func image(_ name: String, _ text: String) -> NSImage { NSImage(systemSymbolName: name, accessibilityDescription: text)! }
            let item = NSToolbarItemGroup(itemIdentifier: id, images: [image("minus.magnifyingglass", "Zoom out"), image("arrow.up.left.and.down.right.magnifyingglass", "Zoom to fit"), image("plus.magnifyingglass", "Zoom in")],
                                          selectionMode: .momentary, labels: ["Zoom Out", "Zoom to Fit", "Zoom In"], target: self, action: #selector(zoomGroup))
            item.label = "Zoom"
            zoomItem = item
            item.controlRepresentation = .expanded
            item.visibilityPriority = .low
            for (sub, tip) in zip(item.subitems, ["Zoom out", "Zoom to fit", "Zoom in"]) { sub.toolTip = tip }
            return item
        case Self.editor:
            let item = NSMenuToolbarItem(itemIdentifier: id)
            item.target = self
            item.action = #selector(openInEditor)
            item.isBordered = true
            item.showsIndicator = true
            item.visibilityPriority = .high
            editorItem = item
            updateEditors()
            return item
        case Self.share:
            let item = NSSharingServicePickerToolbarItem(itemIdentifier: id)
            item.delegate = self
            item.visibilityPriority = .low
            return item
        default: return nil
        }
    }
    @objc private func zoomGroup(_ sender: NSToolbarItemGroup) {
        [zoomOut, zoomToFit, zoomIn][sender.selectedIndex](nil)
    }
    func items(for pickerToolbarItem: NSSharingServicePickerToolbarItem) -> [Any] { file.map { [$0.0] } ?? [] }
}

/// Tells when the sidebar starts and stops to move, also from its own toolbar button.
private final class SplitController: NSSplitViewController {
    var onSlide: ((Bool) -> Void)?
    private var slides = 0
    override func toggleInspector(_ sender: Any?) {
        slides += 1
        onSlide?(true)
        NSAnimationContext.runAnimationGroup { _ in super.toggleInspector(sender) } completionHandler: {
            MainActor.assumeIsolated {
                self.slides -= 1
                if self.slides == 0 { self.onSlide?(false) }
            }
        }
    }
}

/// The window background: a live blur of whatever is behind the window.
/// macOS makes it solid by itself when Reduce Transparency is on.
private final class BackdropView: NSVisualEffectView {
    private let modelView: ModelView
    private let axes: AxisView
    private let compass: NSView
    /// The model view is as wide as the free area, or keeps one width while the sidebar moves.
    private lazy var follows = modelView.widthAnchor.constraint(equalTo: safeAreaLayoutGuide.widthAnchor)
    private lazy var held = modelView.widthAnchor.constraint(equalToConstant: 0)
    init(_ modelView: ModelView) {
        self.modelView = modelView
        axes = AxisView(modelView)
        compass = glass(axes, radius: AxisView.size / 2)
        super.init(frame: .zero)
        material = .hudWindow
        blendingMode = .behindWindow
        state = .active
        addSubview(modelView)
        compass.isHidden = true
        addSubview(compass)
        // Only the free area counts. The inspector and the toolbar float above the rest.
        let free = safeAreaLayoutGuide
        for v in [modelView, compass] { v.translatesAutoresizingMaskIntoConstraints = false }
        NSLayoutConstraint.activate([
            modelView.centerXAnchor.constraint(equalTo: free.centerXAnchor), follows,
            modelView.topAnchor.constraint(equalTo: topAnchor), modelView.centerYAnchor.constraint(equalTo: free.centerYAnchor),
            compass.trailingAnchor.constraint(equalTo: free.trailingAnchor, constant: -12), compass.topAnchor.constraint(equalTo: free.topAnchor, constant: 8),
            compass.widthAnchor.constraint(equalToConstant: AxisView.size), compass.heightAnchor.constraint(equalToConstant: AxisView.size),
        ])
        modelView.onTurn = { [weak self] in
            self?.compass.isHidden = self?.modelView.hasModel != true
            self?.axes.needsDisplay = true
        }
    }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }
    /// Keeps the width of the model view, whatever happens around it.
    func hold(_ width: Double?) {
        // Never both at once, or the window would grow to make room for them.
        (width == nil ? held : follows).isActive = false
        if let width { held.constant = width }
        (width == nil ? follows : held).isActive = true
        layoutSubtreeIfNeeded()
    }
    /// Loading and error screens lie on top of the model.
    func overlay(_ view: NSView) {
        view.translatesAutoresizingMaskIntoConstraints = false
        addSubview(view)
        let free = safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            view.leadingAnchor.constraint(equalTo: free.leadingAnchor), view.trailingAnchor.constraint(equalTo: free.trailingAnchor),
            view.topAnchor.constraint(equalTo: free.topAnchor), view.bottomAnchor.constraint(equalTo: free.bottomAnchor),
        ])
    }
    override var mouseDownCanMoveWindow: Bool { true }
    /// Only the strip behind the toolbar ends up here. It works like any title bar.
    override func mouseDown(with event: NSEvent) {
        guard event.clickCount == 2 else { window?.performDrag(with: event); return }
        switch UserDefaults.standard.string(forKey: "AppleActionOnDoubleClick") {
        case "Minimize": window?.performMiniaturize(nil)
        case "None": break
        default: window?.performZoom(nil)
        }
    }
}

extension Loader {
    nonisolated static func load(_ url: URL, format: Format, progress: LoadProgress) async throws -> LoadedModel {
        try await load(url, format: format) { value in Task { @MainActor in progress.value = value } }
    }
}

private struct FailureView: View {
    var message: String
    var picture: NSImage?
    var app: String?
    var open: () -> Void
    var body: some View {
        VStack(spacing: 16) {
            if let picture {
                Image(nsImage: picture).resizable().scaledToFit().frame(maxWidth: 520, maxHeight: 380)
                Text(message).foregroundStyle(.secondary)
            } else {
                ContentUnavailableView("Can’t Show This Model", systemImage: "cube.transparent", description: Text(message)).fixedSize(horizontal: false, vertical: true)
            }
            if let app { Button("Open in \(app)", action: open).controlSize(.large) }
        }
        .padding(40)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
}

/// The picture that Fusion and Cinema 4D save inside their own files.
enum StoredPicture {
    static func load(_ url: URL, format: Format) -> NSImage? {
        switch format {
        case .f3d: fusion(url)
        case .c4d: cinema(url)
        default: nil
        }
    }

    /// A JPEG near the start of the file, with its length in front.
    private static func cinema(_ url: URL) -> NSImage? {
        guard let file = try? FileHandle(forReadingFrom: url), let head = try? file.read(upToCount: 4096),
              head.count > 8, let at = head.range(of: Data([0xFF, 0xD8, 0xFF]))?.lowerBound, at >= 4 else { return nil }
        let length = head[at - 4..<at].reduce(0) { $0 << 8 | Int($1) }
        guard length < 50_000_000, (try? file.seek(toOffset: UInt64(at))) != nil, let data = try? file.read(upToCount: length) else { return nil }
        return NSImage(data: data)
    }

    /// Fusion files are zip archives.
    private static func fusion(_ url: URL) -> NSImage? {
        let process = Process(), pipe = Pipe()
        process.executableURL = URL(filePath: "/usr/bin/unzip")
        process.arguments = ["-p", url.path, "*/Previews/big.png"]
        process.standardOutput = pipe
        process.standardError = FileHandle.nullDevice
        guard (try? process.run()) != nil, let data = try? pipe.fileHandleForReading.readToEnd() else { return nil }
        return NSImage(data: data)
    }
}
