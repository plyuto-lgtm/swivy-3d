import AppKit
import SwiftUI
import SceneKit

/// The panel on the right: layers on top, facts and the cut below.
final class SidebarController: NSViewController {
    let layers: LayersController
    private let state: LayerState, facts: NSHostingView<FactsView>
    private let heading = NSTextField(labelWithString: "Layers")
    private var listHeight: NSLayoutConstraint!, factsHeight: NSLayoutConstraint!, withList: [NSLayoutConstraint] = [], alone: NSLayoutConstraint!

    init(_ state: LayerState) {
        self.state = state
        layers = LayersController(state)
        facts = NSHostingView(rootView: FactsView(state: state))
        super.init(nibName: nil, bundle: nil)
    }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }

    override func loadView() {
        view = NSView()
        heading.font = .systemFont(ofSize: NSFont.smallSystemFontSize, weight: .semibold)
        // The sidebar sets the width, the text sets the height.
        facts.sizingOptions = []
        let list = layers.view, free = view.safeAreaLayoutGuide
        list.clipsToBounds = true
        for v in [heading, list, facts] { v.translatesAutoresizingMaskIntoConstraints = false; view.addSubview(v) }
        // A long list scrolls, so the facts always stay in the window.
        listHeight = list.heightAnchor.constraint(equalToConstant: 0)
        listHeight.priority = .init(490)
        factsHeight = facts.heightAnchor.constraint(equalToConstant: 0)
        factsHeight.priority = .init(900)
        state.onFacts = { [weak self] in self?.factsHeight.constant = $0 }
        withList = [facts.topAnchor.constraint(equalTo: list.bottomAnchor, constant: 6)]
        alone = facts.topAnchor.constraint(equalTo: free.topAnchor, constant: 8)
        NSLayoutConstraint.activate([
            heading.leadingAnchor.constraint(equalTo: free.leadingAnchor, constant: 16), heading.topAnchor.constraint(equalTo: free.topAnchor, constant: 8),
            list.leadingAnchor.constraint(equalTo: free.leadingAnchor), list.trailingAnchor.constraint(equalTo: free.trailingAnchor),
            list.topAnchor.constraint(equalTo: heading.bottomAnchor, constant: 2), listHeight, factsHeight,
            facts.leadingAnchor.constraint(equalTo: free.leadingAnchor), facts.trailingAnchor.constraint(equalTo: free.trailingAnchor),
            facts.bottomAnchor.constraint(lessThanOrEqualTo: free.bottomAnchor),
        ])
        layers.onHeight = { [weak self] in self?.listHeight.constant = $0 }
        arrange()
    }

    func show(_ url: URL, _ format: Format) { facts.rootView = FactsView(state: state, url: url, format: format) }
    func reload() {
        layers.reload()
        if isViewLoaded { arrange() }
    }
    /// One part needs no list.
    private func arrange() {
        let one = (state.model?.layers.count ?? 0) < 2
        heading.isHidden = one
        layers.view.isHidden = one
        NSLayoutConstraint.deactivate(one ? withList : [alone])
        NSLayoutConstraint.activate(one ? [alone] : withList)
    }
}

/// A few short lines about the file, or about the selected parts, and the cut.
struct FactsView: View {
    var state: LayerState
    var url: URL?
    var format: Format?

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            if (state.model?.layers.count ?? 0) > 1 { Divider() }
            if let model = state.model, !state.selected.isEmpty { SelectionFacts(state: state, model: model) } else { file }
            if state.model != nil {
                Divider()
                CutControl(state: state)
            }
        }
        .font(.subheadline)
        .padding(.horizontal, 16)
        .padding(.bottom, 12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .fixedSize(horizontal: false, vertical: true)
        .onGeometryChange(for: Double.self) { $0.size.height } action: { state.onFacts?($0) }
        .frame(maxHeight: .infinity, alignment: .top)
    }

    private var file: some View {
        Facts {
            if let format { row("Kind", [format.name, size].compactMap { $0 }.joined(separator: ", ")) }
            if let model = state.model, let shown = state.shown {
                row("Size", LengthUnit.box(shown.max - shown.min, meters: model.metersPerUnit))
                if model.triangles > 0 { row("Triangles", shown.triangles.formatted()) }
                if model.points > 0 { row("Points", shown.points.formatted()) }
                if model.layers.count > 1 { row("Parts", parts(model)) }
            }
        }
    }
    private var size: String? { url.flatMap { try? $0.resourceValues(forKeys: [.fileSizeKey]).fileSize }?.formatted(.byteCount(style: .file)) }

    /// "792", or "12 of 792" when some are hidden.
    private func parts(_ model: LoadedModel) -> String {
        let all = Set(model.meshes.flatMap { $0.runs.map(\.layer) }), visible = state.visible
        let on = all.filter { visible[$0] }.count
        return on == all.count ? all.count.formatted() : "\(on.formatted()) of \(all.count.formatted())"
    }
}

private struct Facts<Rows: View>: View {
    var title: String?
    @ViewBuilder var rows: Rows
    var body: some View {
        VStack(alignment: .leading, spacing: 5) {
            if let title { Text(title).fontWeight(.semibold).lineLimit(1).truncationMode(.middle) }
            rows
        }
    }
}

private func row(_ name: String, _ value: String) -> some View {
    HStack(spacing: 8) {
        Text(name).foregroundStyle(.secondary)
        Spacer(minLength: 0)
        Text(value).textSelection(.enabled).monospacedDigit().lineLimit(1).truncationMode(.middle).help(value)
    }
}

/// Millimeters for things on a desk, meters for buildings.
struct LengthUnit {
    var symbol = "", scale = 1.0
    init(largest: Double, meters: Double) {
        guard meters > 0 else { return }
        (symbol, scale) = largest * meters >= 10 ? ("m", meters) : ("mm", meters * 1000)
    }
    /// "120 × 80 × 34 mm"
    static func box(_ size: SIMD3<Float>, meters: Double) -> String {
        let unit = LengthUnit(largest: Double(size.max()), meters: meters)
        return [size.x, size.y, size.z].map(unit.number).joined(separator: " × ") + (unit.symbol.isEmpty ? "" : " " + unit.symbol)
    }
    func number(_ v: Float) -> String {
        let v = Double(v) * scale
        return v.formatted(.number.precision(.fractionLength(0...(v >= 100 ? 0 : v >= 1 ? 1 : 3))))
    }
}

private struct SelectionFacts: View {
    var state: LayerState, model: LoadedModel
    var body: some View {
        let picked = state.selected, layers = state.inside(picked), facts = model.measure(layers)
        Facts(title: picked.count == 1 ? state.name(picked.first!) : "\(picked.count) selected") {
            row("Size", LengthUnit.box(facts.max - facts.min, meters: model.metersPerUnit))
            if facts.triangles > 0 { row("Triangles", facts.triangles.formatted()) }
            if layers.count > picked.count { row("Parts", facts.parts.formatted()) }
            if !facts.materials.isEmpty {
                HStack(spacing: 5) {
                    Text(facts.materials.count == 1 ? "Material" : "Materials").foregroundStyle(.secondary)
                    Spacer(minLength: 0)
                    if facts.materials.count == 1, let name = facts.materials[0].name, !name.isEmpty { Text(name).lineLimit(1).truncationMode(.middle) }
                    ForEach(facts.materials.prefix(8), id: \.self) { m in
                        if let color = m.diffuse.contents, CFGetTypeID(color as CFTypeRef) == CGColor.typeID { Swatch(color: Color(cgColor: color as! CGColor)) }
                        else if let color = m.diffuse.contents as? NSColor { Swatch(color: Color(nsColor: color)) }
                    }
                }
            }
        }
    }
}

private struct Swatch: View {
    var color: Color
    var body: some View { Circle().fill(color).stroke(.separator).frame(width: 11, height: 11) }
}

/// Opens the model along one axis, to look inside.
private struct CutControl: View {
    @Bindable var state: LayerState
    var body: some View {
        VStack(spacing: 8) {
            Toggle(isOn: $state.cut.isOn) { Text("Cut").fontWeight(.semibold).frame(maxWidth: .infinity, alignment: .leading) }
                .toggleStyle(.switch)
                .controlSize(.mini)
                .help("Cut the model open and look inside")
            if state.cut.isOn {
                HStack(spacing: 6) {
                    Picker("Axis", selection: $state.cut.axis) { ForEach(0..<3, id: \.self) { Text(["X", "Y", "Z"][$0]) } }
                        .pickerStyle(.segmented)
                        .labelsHidden()
                        .fixedSize()
                    Spacer(minLength: 0)
                    Button("Other Side", systemImage: "arrow.left.arrow.right") { state.cut.flipped.toggle() }
                        .labelStyle(.iconOnly)
                        .help("Show the other side")
                }
                Slider(value: $state.cut.position, in: 0.001...0.999) { Text("Position") }.labelsHidden()
            }
        }
        .controlSize(.small)
    }
}
