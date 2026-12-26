import AppKit
import SceneKit

/// One row in the Layers list: a part, or a group of parts. Parents come first.
nonisolated struct Layer: Sendable {
    var name: String
    var parent: Int
    /// Hidden in the app that made the file.
    var hidden = false
}

/// Triangles that belong to one layer, and the box around them. Start and count are measured in indices.
nonisolated struct Run: Sendable { var layer: Int, start: Int, count: Int, min: SIMD3<Float>, max: SIMD3<Float> }

/// One drawable mesh. Files read by the helper join many layers in one mesh, which draws much faster.
nonisolated struct MeshPart: @unchecked Sendable {
    var node: SCNNode
    var runs: [Run]
    var points = false
    /// Raw data of files read by the helper.
    var vertices: MTLBuffer?, stride = 0, indices: MTLBuffer?
    var materials: [SCNMaterial] = []
}

/// A flat cut through the model, along one axis of the file.
struct Cut: Equatable {
    var isOn = false, axis = 0
    /// From one end of the model to the other, 0 to 1.
    var position = 0.5
    /// Keeps the upper side instead of the lower one.
    var flipped = false
}

/// What is hidden, selected and cut in one window.
@Observable final class LayerState {
    private(set) var model: LoadedModel?
    /// The same model, with the size of what is visible.
    private(set) var shown: LoadedModel?
    @ObservationIgnored private var fileName = ""
    private(set) var children: [[Int]] = []
    private(set) var roots: [Int] = []
    private(set) var hidden: Set<Int> = []
    var selected: Set<Int> = [] { didSet { if selected != oldValue { onSelect?() } } }
    var cut = Cut() { didSet { if cut != oldValue { onCut?(oldValue) } } }
    @ObservationIgnored var onHide: (() -> Void)?
    @ObservationIgnored var onCut: ((Cut) -> Void)?
    /// The text in the sidebar got another height.
    @ObservationIgnored var onFacts: ((Double) -> Void)?
    @ObservationIgnored var onSelect: (() -> Void)?

    func show(_ new: LoadedModel, fileName: String) {
        self.fileName = fileName
        // After an export the same parts stay hidden.
        let same = model.map { $0.layers.map(\.name) == new.layers.map(\.name) } ?? false
        model = new
        children = Array(repeating: [], count: new.layers.count)
        roots = []
        for (i, layer) in new.layers.enumerated() { if layer.parent >= 0 { children[layer.parent].append(i) } else { roots.append(i) } }
        if !same { hidden = Set(new.layers.indices.filter { new.layers[$0].hidden }); selected = [] }
        measure()
    }

    private func measure() {
        shown = model
        guard let model, !hidden.isEmpty else { return }
        let visible = visible, facts = model.measure(Set(visible.indices.filter { visible[$0] }))
        shown!.triangles = facts.triangles
        shown!.points = facts.parts == 0 ? 0 : model.points
        if facts.parts > 0 { (shown!.min, shown!.max) = (facts.min, facts.max) }
    }

    func name(_ i: Int) -> String {
        let name = model?.layers[i].name.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        if name.isEmpty, model?.layers.count == 1 { return fileName }
        return !name.isEmpty ? name : children[i].isEmpty ? "Part \(i + 1)" : "Group \(i + 1)"
    }

    /// Shown or not, for every layer. A hidden group hides everything inside.
    var visible: [Bool] {
        var out: [Bool] = []
        for (i, layer) in (model?.layers ?? []).enumerated() { out.append(!hidden.contains(i) && (layer.parent < 0 || out[layer.parent])) }
        return out
    }

    /// The given layers and everything inside them.
    func inside(_ layers: Set<Int>) -> Set<Int> {
        var out = layers
        for (i, layer) in (model?.layers ?? []).enumerated() where out.contains(layer.parent) { out.insert(i) }
        return out
    }

    func setHidden(_ layers: Set<Int>, _ hide: Bool) {
        if hide { hidden.formUnion(layers) } else {
            // Showing a part also shows the groups around it.
            for var i in layers { while i >= 0 { hidden.remove(i); i = model!.layers[i].parent } }
        }
        measure()
        onHide?()
    }
    func showOnly(_ layers: Set<Int>) {
        let keep = inside(layers)
        var around = keep
        for var i in layers { while i >= 0 { around.insert(i); i = model!.layers[i].parent } }
        hidden = Set((model?.layers ?? []).indices).subtracting(around)
        measure()
        onHide?()
    }
    func showAll() { hidden = []; measure(); onHide?() }
}

/// The list with every part of the model.
final class LayersController: NSViewController, NSOutlineViewDataSource, NSOutlineViewDelegate, NSMenuDelegate {
    private let state: LayerState
    private let outline = LayerOutline()
    private var syncing = false
    /// Double-click: look at one part.
    var onOpen: ((Int) -> Void)?
    /// The list needs another height.
    var onHeight: ((Double) -> Void)?

    init(_ state: LayerState) {
        self.state = state
        super.init(nibName: nil, bundle: nil)
    }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }

    override func loadView() {
        let column = NSTableColumn(identifier: .init("name"))
        column.resizingMask = .autoresizingMask
        outline.addTableColumn(column)
        outline.outlineTableColumn = column
        outline.headerView = nil
        outline.style = .sourceList
        outline.rowSizeStyle = .small
        outline.backgroundColor = .clear
        outline.allowsMultipleSelection = true
        outline.autosaveExpandedItems = false
        outline.dataSource = self
        outline.delegate = self
        outline.target = self
        outline.doubleAction = #selector(opened)
        outline.setAccessibilityLabel("Layers")
        let menu = NSMenu()
        menu.delegate = self
        outline.menu = menu
        let scroll = NSScrollView()
        scroll.documentView = outline
        scroll.drawsBackground = false
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        view = scroll
    }

    func reload() {
        guard isViewLoaded else { return }
        syncing = true
        outline.reloadData()
        // Open small trees, so all parts are visible at once.
        if (state.model?.layers.count ?? 0) <= 60 { outline.expandItem(nil, expandChildren: true) }
        syncing = false
        syncSelection()
        report()
    }
    private func report() { onHeight?(outline.numberOfRows == 0 ? 0 : Double(outline.rect(ofRow: outline.numberOfRows - 1).maxY) + 8) }
    func outlineViewItemDidExpand(_ notification: Notification) { report() }
    func outlineViewItemDidCollapse(_ notification: Notification) { report() }

    /// A part was picked in the 3D view.
    func syncSelection() {
        guard isViewLoaded, !syncing, let layers = state.model?.layers else { return }
        syncing = true
        for i in state.selected {
            var path: [Int] = [], p = layers[i].parent
            while p >= 0 { path.append(p); p = layers[p].parent }
            for p in path.reversed() { outline.expandItem(p as NSNumber) }
        }
        let rows = IndexSet(state.selected.map { outline.row(forItem: $0 as NSNumber) }.filter { $0 >= 0 })
        if rows != outline.selectedRowIndexes { outline.selectRowIndexes(rows, byExtendingSelection: false) }
        if let first = rows.first { outline.scrollRowToVisible(first) }
        syncing = false
    }

    func refreshEyes() {
        let visible = state.visible
        outline.enumerateAvailableRowViews { _, row in
            guard let i = outline.item(atRow: row) as? Int, let cell = outline.view(atColumn: 0, row: row, makeIfNecessary: false) as? LayerCell else { return }
            cell.update(hidden: state.hidden.contains(i), dimmed: !visible[i])
        }
    }

    // MARK: List

    private func list(_ item: Any?) -> [Int] { (item as? Int).map { state.children[$0] } ?? state.roots }
    func outlineView(_ outlineView: NSOutlineView, numberOfChildrenOfItem item: Any?) -> Int { list(item).count }
    func outlineView(_ outlineView: NSOutlineView, child index: Int, ofItem item: Any?) -> Any { list(item)[index] as NSNumber }
    func outlineView(_ outlineView: NSOutlineView, isItemExpandable item: Any) -> Bool { !list(item).isEmpty }

    func outlineView(_ outlineView: NSOutlineView, viewFor tableColumn: NSTableColumn?, item: Any) -> NSView? {
        guard let i = item as? Int else { return nil }
        let id = NSUserInterfaceItemIdentifier("cell")
        let cell = outlineView.makeView(withIdentifier: id, owner: nil) as? LayerCell ?? LayerCell()
        cell.identifier = id
        cell.textField?.stringValue = state.name(i)
        cell.imageView?.image = NSImage(systemSymbolName: state.children[i].isEmpty ? "cube" : "square.3.layers.3d", accessibilityDescription: nil)
        cell.onToggle = { [weak self] in self?.toggle(i) }
        var shown = true, p = i
        while p >= 0 { shown = shown && !state.hidden.contains(p); p = state.model!.layers[p].parent }
        cell.update(hidden: state.hidden.contains(i), dimmed: !shown)
        return cell
    }

    func outlineViewSelectionDidChange(_ notification: Notification) {
        guard !syncing else { return }
        syncing = true
        state.selected = Set(outline.selectedRowIndexes.compactMap { outline.item(atRow: $0) as? Int })
        syncing = false
    }

    /// The eye of a selected row works for the whole selection.
    private func toggle(_ i: Int) {
        let layers = state.selected.contains(i) ? state.selected : [i]
        state.setHidden(layers, !state.hidden.contains(i))
    }
    @objc private func opened() { if let i = outline.item(atRow: outline.clickedRow) as? Int { onOpen?(i) } }

    // MARK: Menu

    private var clicked: Set<Int> {
        guard let i = outline.item(atRow: outline.clickedRow) as? Int else { return [] }
        return state.selected.contains(i) ? state.selected : [i]
    }
    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        let layers = clicked
        if !layers.isEmpty {
            let hidden = layers.isSubset(of: state.hidden)
            menu.addItem(withTitle: hidden ? "Show" : "Hide", action: #selector(toggleClicked), keyEquivalent: "").target = self
            menu.addItem(withTitle: "Show Only This", action: #selector(showOnlyClicked), keyEquivalent: "").target = self
        }
        if !state.hidden.isEmpty { menu.addItem(withTitle: "Show All", action: #selector(showAll), keyEquivalent: "").target = self }
    }
    @objc private func toggleClicked() { let l = clicked; state.setHidden(l, !l.isSubset(of: state.hidden)) }
    @objc private func showOnlyClicked() { state.showOnly(clicked) }
    @objc private func showAll() { state.showAll() }
}

private final class LayerOutline: NSOutlineView {
    /// Space hides and shows the selected rows.
    override func keyDown(with event: NSEvent) {
        if event.charactersIgnoringModifiers == " ", let row = selectedRowIndexes.first,
           let cell = view(atColumn: 0, row: row, makeIfNecessary: false) as? LayerCell { cell.onToggle?() } else { super.keyDown(with: event) }
    }
}

/// Icon, name and an eye that appears under the pointer.
private final class LayerCell: NSTableCellView {
    private let eye = NSButton()
    private var isOff = false, inside = false
    var onToggle: (() -> Void)?

    init() {
        super.init(frame: .zero)
        let icon = NSImageView(), label = NSTextField(labelWithString: "")
        label.lineBreakMode = .byTruncatingMiddle
        label.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        eye.isBordered = false
        eye.imagePosition = .imageOnly
        eye.contentTintColor = .secondaryLabelColor
        eye.target = self
        eye.action = #selector(toggled)
        imageView = icon
        textField = label
        for v in [icon, label, eye] { v.translatesAutoresizingMaskIntoConstraints = false; addSubview(v) }
        NSLayoutConstraint.activate([
            icon.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 2), icon.centerYAnchor.constraint(equalTo: centerYAnchor), icon.widthAnchor.constraint(equalToConstant: 18),
            label.leadingAnchor.constraint(equalTo: icon.trailingAnchor, constant: 5), label.centerYAnchor.constraint(equalTo: centerYAnchor),
            eye.leadingAnchor.constraint(greaterThanOrEqualTo: label.trailingAnchor, constant: 4), eye.trailingAnchor.constraint(equalTo: trailingAnchor),
            eye.centerYAnchor.constraint(equalTo: centerYAnchor), eye.widthAnchor.constraint(equalToConstant: 22), eye.heightAnchor.constraint(equalToConstant: 20),
        ])
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self))
    }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }

    func update(hidden: Bool, dimmed: Bool) {
        isOff = hidden
        eye.image = NSImage(systemSymbolName: hidden ? "eye.slash" : "eye", accessibilityDescription: hidden ? "Show" : "Hide")
        eye.toolTip = hidden ? "Show" : "Hide"
        eye.alphaValue = isOff || inside ? 1 : 0
        textField?.alphaValue = dimmed ? 0.4 : 1
        imageView?.alphaValue = dimmed ? 0.4 : 1
    }
    override func prepareForReuse() { super.prepareForReuse(); inside = false }
    override func mouseEntered(with event: NSEvent) { inside = true; eye.alphaValue = 1 }
    override func mouseExited(with event: NSEvent) { inside = false; eye.alphaValue = isOff ? 1 : 0 }
    @objc private func toggled() { onToggle?() }
}

/// A floating surface: Liquid Glass, or a blur before macOS 26.
func glass(_ content: NSView, radius: Double) -> NSView {
    if #available(macOS 26.0, *) {
        let view = NSGlassEffectView()
        view.cornerRadius = radius
        view.contentView = content
        return view
    }
    let view = NSVisualEffectView()
    view.material = .popover
    view.state = .active
    view.wantsLayer = true
    view.layer?.cornerRadius = radius
    view.layer?.masksToBounds = true
    content.frame = view.bounds
    content.autoresizingMask = [.width, .height]
    view.addSubview(content)
    return view
}

nonisolated extension LoadedModel {
    /// Size and content of some layers.
    func measure(_ layers: Set<Int>) -> (min: SIMD3<Float>, max: SIMD3<Float>, triangles: Int, parts: Int, materials: [SCNMaterial]) {
        var lo = SIMD3<Float>(repeating: .infinity), hi = -lo, triangles = 0, parts = Set<Int>(), materials: [SCNMaterial] = []
        for mesh in meshes {
            var used = false
            for run in mesh.runs where layers.contains(run.layer) {
                used = true
                parts.insert(run.layer)
                if !mesh.points { triangles += run.count / 3 }
                lo = simd_min(lo, run.min); hi = simd_max(hi, run.max)
            }
            if used { for m in mesh.materials where !materials.contains(where: { $0 === m }) { materials.append(m) } }
        }
        return lo.x <= hi.x ? (lo, hi, triangles, parts.count, materials) : (.zero, .zero, triangles, parts.count, materials)
    }
}
