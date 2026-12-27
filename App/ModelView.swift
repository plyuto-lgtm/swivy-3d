import SceneKit

enum Look: Int, CaseIterable {
    case original, shaded, normals
    var title: String { ["Original", "Shaded", "Normals"][rawValue] }
}

enum Angle: Int, CaseIterable {
    case perspective, front, back, left, right, top, bottom
    var title: String { ["Default", "Front", "Back", "Left", "Right", "Top", "Bottom"][rawValue] }
    /// Yaw and pitch in radians.
    var rotation: SIMD2<Double> {
        switch self {
        case .perspective: [0.6, 0.42]
        case .front: [0, 0]
        case .back: [.pi, 0]
        case .left: [-.pi / 2, 0]
        case .right: [.pi / 2, 0]
        case .top: [0, .pi / 2]
        case .bottom: [0, -.pi / 2]
        }
    }
}

/// Shows one model. Drag rotates, two-finger scroll pans, pinch zooms.
/// It draws only when something changes, so an idle window uses no power.
final class ModelView: SCNView {
    private struct Pose: Equatable {
        var target = SIMD3<Double>.zero
        var yaw = Angle.perspective.rotation.x, pitch = Angle.perspective.rotation.y
        var distance = 4.0
    }

    private let cameraNode = SCNNode()
    private let camera = SCNCamera()
    private let holder = SCNNode()
    /// `bare` has no vertex colors, because SceneKit would mix them into every material.
    private struct Entry {
        var part: MeshPart, original: SCNGeometry, bare: SCNGeometry
        /// What is on screen now. Nil when every layer is hidden.
        var shown: [Run], current: (original: SCNGeometry, bare: SCNGeometry)?
    }
    /// Models use bit 1, so clicks go through the tint.
    private static let tintMask = 2
    private var tints: [SCNNode] = []
    private var selected: Set<Int> = []
    private var entries: [Entry] = []
    private var model: LoadedModel?
    /// The visible part of the model, which Zoom to Fit shows.
    private var center = SIMD3<Double>.zero, half = SIMD3<Double>(repeating: 0.5)
    private var shownBox: (min: SIMD3<Float>, max: SIMD3<Float>)?
    private var pose = Pose()
    private var animation: (from: Pose, to: Pose, start: CFTimeInterval)?
    private var spin = SIMD2<Double>.zero
    private var lastDrag: TimeInterval = 0
    private var link: CADisplayLink?
    private var fitted = true
    private var dragged = 0.0
    private let fov = 32.0 * .pi / 180
    private var cut = Cut()
    /// The cut in the space of the scene: everything beyond it is gone.
    private var plane: (normal: SIMD3<Float>, distance: Float)?
    /// Materials that know the cut, with the shaders they had before.
    private var sliced: [ObjectIdentifier: (material: SCNMaterial, before: [SCNShaderModifierEntryPoint: String]?)] = [:]

    private(set) var look = Look.shaded
    /// Height of the toolbar. The view continues by the same amount below the window,
    /// so its center is the center of the free area and the model never hides under the toolbar.
    var topInset = 0.0
    var onResize: (() -> Void)?
    /// The sidebar is moving. The camera waits until it is done.
    var isSliding = false {
        didSet {
            // The last picture keeps its size until the next one is ready. SceneKit would stretch it to the new width.
            layer?.contentsGravity = isSliding ? .center : .resizeAspectFill
            guard oldValue, !isSliding else { return }
            let old = animation?.to ?? pose, new = settled(old)
            if new != old { go(to: new, animated: true) }
        }
    }
    /// Called when the camera or the model turns.
    var onTurn: (() -> Void)?
    /// Called after a click. The second value is true when the click adds to the selection.
    var onPick: ((CGPoint, Bool) -> Void)?
    var hasModel: Bool { model != nil }

    init() {
        super.init(frame: .zero, options: [SCNView.Option.preferredDevice.rawValue: Loader.device])
        let scene = SCNScene()
        self.scene = scene
        camera.fieldOfView = fov * 180 / .pi
        camera.projectionDirection = .vertical
        cameraNode.camera = camera
        scene.rootNode.addChildNode(cameraNode)
        scene.rootNode.addChildNode(holder)
        let key = SCNLight()
        key.type = .directional
        key.intensity = 420
        let keyNode = SCNNode()
        keyNode.light = key
        keyNode.eulerAngles = SCNVector3(-0.7, -0.6, 0)
        cameraNode.addChildNode(keyNode)
        scene.lightingEnvironment.contents = Self.light
        scene.lightingEnvironment.intensity = 1.0
        pointOfView = cameraNode
        antialiasingMode = .multisampling4X
        rendersContinuously = false
        autoenablesDefaultLighting = false
        isJitteringEnabled = false
        preferredFramesPerSecond = 120
        registerForDraggedTypes([.fileURL])
        setAccessibilityElement(true)
        setAccessibilityRole(.image)
        // Clear, so the blurred window material shows behind the model.
        backgroundColor = .clear
    }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }

    // MARK: Model

    func show(_ new: LoadedModel, keepCamera: Bool) {
        tints = []
        selected = []
        holder.childNodes.forEach { $0.removeFromParentNode() }
        model = new
        entries = []
        // The shared materials live on, so they must forget the old cut.
        for s in sliced.values { s.material.shaderModifiers = s.before }
        sliced = [:]
        shownBox = nil
        for part in new.meshes {
            guard let g = part.node.geometry else { continue }
            // USD files keep a separate index list per source, so the channels must stay in step.
            let keep = g.sources.indices.filter { g.sources[$0].semantic != .color && !(part.points && g.sources[$0].semantic == .tangent) }
            let channels = g.geometrySourceChannels.flatMap { $0.count == g.sources.count ? $0 : nil }
            let bare = SCNGeometry(sources: keep.map { g.sources[$0] }, elements: g.elements, sourceChannels: channels.map { c in keep.map { c[$0] } })
            bare.boundingBox = g.boundingBox
            entries.append(Entry(part: part, original: g, bare: bare, shown: part.runs, current: (g, bare)))
        }
        holder.addChildNode(new.node)
        placeModel()
        shownBox = (new.min, new.max)
        (center, half) = place(shownBox!)
        placeCut()
        setLook(new.hasOriginal ? (keepCamera ? look : .original) : (keepCamera && look != .original ? look : .shaded))
        if !keepCamera { pose = Pose(); fit(animated: false) }
        applyCamera()
        // One frame later, so the model itself is on screen first.
        Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(300))
            self?.warmUp(new.node)
        }
    }

    /// Scales every model to the same size, so tiny screws and whole buildings behave alike.
    private func placeModel() {
        guard let model else { return }
        let size = SIMD3<Double>(model.max - model.min), center = SIMD3<Double>((model.max + model.min) / 2)
        let scale = 2 / Swift.max(simd_length(size), 1e-12)
        var turn = simd_quatd(ix: 0, iy: 0, iz: 0, r: 1)
        if zUp { turn = simd_quatd(angle: -.pi / 2, axis: [1, 0, 0]) }
        var m = simd_double4x4(turn) * simd_double4x4(diagonal: [scale, scale, scale, 1])
        m.columns.3 = simd_double4(-(turn.act(center) * scale), 1)
        model.node.simdTransform = simd_float4x4(columns: (SIMD4<Float>(m.columns.0), SIMD4<Float>(m.columns.1), SIMD4<Float>(m.columns.2), SIMD4<Float>(m.columns.3)))
        placeCut()
    }

    /// A box of the file, in the space of the camera.
    private func place(_ box: (min: SIMD3<Float>, max: SIMD3<Float>)) -> (center: SIMD3<Double>, half: SIMD3<Double>) {
        let t = model?.node.simdTransform ?? matrix_identity_float4x4
        var a = SIMD3<Double>(repeating: .infinity), b = -a
        for i in 0..<8 {
            let p = t * SIMD4(i & 1 == 0 ? box.min.x : box.max.x, i & 2 == 0 ? box.min.y : box.max.y, i & 4 == 0 ? box.min.z : box.max.z, 1)
            let v = SIMD3<Double>(Double(p.x), Double(p.y), Double(p.z))
            a = simd_min(a, v); b = simd_max(b, v)
        }
        return ((a + b) / 2, (b - a) / 2)
    }

    private var upSwapped = false
    var zUp: Bool { (model?.zUp ?? false) != upSwapped }
    func toggleZUp() { upSwapped.toggle(); placeModel(); if let shownBox { (center, half) = place(shownBox) }; fit(animated: false) }

    // MARK: Look

    func setLook(_ new: Look) {
        look = new
        for e in entries {
            if new != .original { e.current?.bare.materials = [new == .normals ? normals : e.part.points ? dots : clay] }
            let g = new == .original ? e.current?.original : e.current?.bare
            if e.part.node.geometry !== g { e.part.node.geometry = g }
        }
        slice()
        needsDisplay = true
    }

    private let clay: SCNMaterial = {
        let m = SCNMaterial()
        m.lightingModel = .physicallyBased
        m.diffuse.contents = NSColor(white: 0.78, alpha: 1)
        m.roughness.contents = 0.55
        m.metalness.contents = 0
        m.isDoubleSided = true
        return m
    }()

    /// Points have no surface that could catch light.
    private let dots: SCNMaterial = {
        let m = SCNMaterial()
        m.lightingModel = .constant
        m.diffuse.contents = NSColor(white: 0.55, alpha: 1)
        return m
    }()

    /// Every direction has its own color, seen from the camera: right is red, up is green, toward you is blue.
    private let normals: SCNMaterial = {
        let m = SCNMaterial()
        m.lightingModel = .constant
        m.isDoubleSided = true
        m.shaderModifiers = [.fragment: """
        float3 v = normalize(_surface.view);
        float3 x = normalize(cross(float3(0.0, 1.0, 0.0), v));
        float3 raw = normalize(_surface.normal);
        float3 n = float3(dot(raw, x), dot(raw, cross(v, x)), max(dot(raw, v), 0.0));
        float3 c = saturate(n * 0.5 + 0.5) * mix(0.72, 1.0, smoothstep(0.0, 0.45, n.z));
        _output.color = float4(pow(c, float3(2.2)), 1.0);
        """]
        return m
    }()

    // MARK: Cut

    func setCut(_ new: Cut) {
        cut = new
        placeCut()
        slice()
        needsDisplay = true
    }

    /// The same cut, open toward the camera. With `anyAxis` it also takes the axis that faces the camera most.
    func facing(_ cut: Cut, anyAxis: Bool) -> Cut {
        guard let turn = model?.node.simdTransform.inverse else { return cut }
        let back = SIMD3<Float>(axes(pose).back), v = turn * SIMD4(back, 0)
        var cut = cut
        if anyAxis {
            // Flat models have nothing to cut in the thin direction.
            let size = shownBox.map { $0.max - $0.min } ?? .one, thin = size.max() * 0.001
            cut.axis = (0..<3).max { (size[$0] > thin ? abs(v[$0]) : -1) < (size[$1] > thin ? abs(v[$1]) : -1) }!
        }
        cut.flipped = v[cut.axis] < 0
        return cut
    }

    var cutNormal: SIMD3<Float>? { plane?.normal }

    private func placeCut() {
        guard cut.isOn, let model else { plane = nil; return }
        let t = model.node.simdTransform, a = cut.axis
        var normal = SIMD4<Float>.zero, point = SIMD4<Float>(0, 0, 0, 1)
        normal[a] = cut.flipped ? -1 : 1
        point[a] = simd_mix(shownBox?.min[a] ?? model.min[a], shownBox?.max[a] ?? model.max[a], Float(cut.position))
        let n = simd_normalize(simd_make_float3(t * normal))
        plane = (n, simd_dot(n, simd_make_float3(t * point)))
    }

    /// Without a cut every material keeps its own shaders, so nothing gets slower.
    private func slice() {
        guard let plane else {
            for s in sliced.values { s.material.shaderModifiers = s.before }
            sliced = [:]
            return
        }
        let value = NSValue(scnVector4: SCNVector4(plane.normal.x, plane.normal.y, plane.normal.z, plane.distance))
        func add(_ m: SCNMaterial, painted: Bool) {
            guard sliced[ObjectIdentifier(m)] == nil else { return }
            sliced[ObjectIdentifier(m)] = (m, m.shaderModifiers)
            m.shaderModifiers = (m.shaderModifiers ?? [:]).merging([.surface: Self.knife + (painted ? Self.paint : "") + (m.shaderModifiers?[.surface] ?? "")]) { $1 }
        }
        add(tint, painted: false)
        for e in entries {
            guard let g = look == .original ? e.current?.original : e.current?.bare else { continue }
            // One flat color fills the cut by itself. Textures and vertex colors would show the far wall instead.
            let mixed = look == .original && !e.part.points && g.sources.contains { $0.semantic == .color }
            for m in g.materials { add(m, painted: m === clay || mixed || look == .original && !Self.isColor(m.diffuse.contents)) }
        }
        for s in sliced.values { s.material.setValue(value, forKey: "cut") }
    }

    private static func isColor(_ contents: Any?) -> Bool {
        guard let contents else { return true }
        return contents is NSColor || CFGetTypeID(contents as CFTypeRef) == CGColor.typeID
    }

    /// Where the cut goes through a solid part, the first thing behind it is the inner side of that part.
    /// Painted like the flat cut itself, it closes the hole without any new triangles.
    private static let knife = """
    #pragma arguments
    float4 cut;
    #pragma body
    float4 cutPoint = scn_frame.inverseViewTransform * float4(_surface.position, 1.0);
    if (dot(cutPoint.xyz, cut.xyz) > cut.w + 0.00001) discard_fragment();
    float3 cutNormal = normalize((scn_frame.viewTransform * float4(cut.xyz, 0.0)).xyz);
    bool isCut = !isFrontFacing && dot(cutNormal, _surface.view) > 0.0;
    if (isCut) { _surface.normal = cutNormal; _surface.roughness = 1.0; _surface.metalness = 0.0; }

    """
    /// The color of the cut where the model has no single color of its own.
    private static let paint = "if (isCut) _surface.diffuse.rgb = float3(0.9, 0.16, 0.07);\n"

    // MARK: Layers

    /// Shows only some layers. Meshes hold many layers, so a new triangle list is made for the rest.
    /// `box` is the size of what stays visible. The camera moves there only when asked to.
    func setVisible(_ visible: [Bool], box: (min: SIMD3<Float>, max: SIMD3<Float>)? = nil, fit: Bool = false) {
        if let box, shownBox == nil || box != shownBox! { shownBox = box; (center, half) = place(box); fitted = false; placeCut() }
        if fit { self.fit(animated: false) }
        for i in entries.indices {
            let e = entries[i], runs = e.part.runs.filter { visible[$0.layer] }
            guard runs.count != e.shown.count else { continue }
            entries[i].shown = runs
            if runs.isEmpty { entries[i].current = nil }
            else if runs.count == e.part.runs.count { entries[i].current = (e.original, e.bare) }
            else if let element = element(e.part, runs) {
                func only(_ g: SCNGeometry) -> SCNGeometry {
                    let copy = SCNGeometry(sources: g.sources, elements: [element])
                    copy.materials = g.materials
                    copy.boundingBox = g.boundingBox
                    return copy
                }
                entries[i].current = (only(e.original), only(e.bare))
            }
        }
        setLook(look)
        highlight(selected)
    }

    private func element(_ part: MeshPart, _ runs: [Run]) -> SCNGeometryElement? {
        guard let indices = part.indices else { return part.node.geometry?.elements.first }
        let count = runs.reduce(0) { $0 + $1.count }
        var data = Data(capacity: count * 4)
        for r in runs { data.append(indices.contents().advanced(by: r.start * 4).assumingMemoryBound(to: UInt8.self), count: r.count * 4) }
        let e = SCNGeometryElement(data: data, primitiveType: part.points ? .point : .triangles, primitiveCount: part.points ? count : count / 3, bytesPerIndex: 4)
        if part.points { e.pointSize = 1; e.minimumPointScreenSpaceRadius = 1.5; e.maximumPointScreenSpaceRadius = 3 }
        return e
    }

    /// Tints the selected layers with the accent color.
    func highlight(_ layers: Set<Int>) {
        selected = layers
        tints.forEach { $0.removeFromParentNode() }
        tints = []
        if !layers.isEmpty {
            for e in entries {
                let runs = e.shown.filter { layers.contains($0.layer) }
                guard !runs.isEmpty else { continue }
                let elements = e.part.indices == nil ? e.bare.elements : element(e.part, runs).map { [$0] } ?? []
                let node = tinted(e.bare, elements)
                e.part.node.addChildNode(node)
                tints.append(node)
            }
        }
        needsDisplay = true
    }

    private func tinted(_ bare: SCNGeometry, _ elements: [SCNGeometryElement]) -> SCNNode {
        tint.diffuse.contents = NSColor.controlAccentColor
        let g = SCNGeometry(sources: bare.sources.filter { $0.semantic == .vertex }, elements: elements, sourceChannels: nil)
        g.boundingBox = bare.boundingBox
        g.materials = [tint]
        let node = SCNNode(geometry: g)
        node.renderingOrder = 10
        node.categoryBitMask = Self.tintMask
        return node
    }

    /// Draws one empty triangle with the tint, so its shaders are ready before the first click on a part.
    /// `prepare` of SceneKit is not enough: the first click still waited 45 ms.
    private func warmUp(_ shown: SCNNode) {
        guard model?.node === shown, tints.isEmpty, let e = entries.first(where: { !$0.part.points && $0.part.indices != nil }) else { return }
        let node = tinted(e.bare, [SCNGeometryElement(data: Data(count: 12), primitiveType: .triangles, primitiveCount: 1, bytesPerIndex: 4)])
        e.part.node.addChildNode(node)
        tints = [node]
        needsDisplay = true
    }

    private let tint: SCNMaterial = {
        let m = SCNMaterial()
        m.lightingModel = .constant
        m.transparency = 0.6
        m.writesToDepthBuffer = false
        m.isDoubleSided = true
        // Pull the tint a little toward the camera, so it lies on top of the part.
        m.shaderModifiers = [.geometry: """
        float4 eye = scn_node.modelViewTransform * float4(_geometry.position.xyz, 1.0);
        eye.xyz *= 0.9995;
        _geometry.position = scn_node.inverseModelViewTransform * eye;
        """]
        return m
    }()

    /// The layer under a point of the view.
    func layer(at point: CGPoint) -> Int? {
        var near = SIMD3<Float>(unprojectPoint(SCNVector3(point.x, point.y, 0))), far = SIMD3<Float>(unprojectPoint(SCNVector3(point.x, point.y, 1)))
        if let plane {
            // Only what the cut leaves can be clicked.
            let a = simd_dot(plane.normal, near) - plane.distance, b = simd_dot(plane.normal, far) - plane.distance
            if a > 0, b > 0 { return nil }
            if a > 0 { near = simd_mix(near, far, SIMD3(repeating: a / (a - b))) } else if b > 0 { far = simd_mix(near, far, SIMD3(repeating: a / (a - b))) }
        }
        let hits = scene!.rootNode.hitTestWithSegment(from: SCNVector3(near), to: SCNVector3(far), options: [
            SCNHitTestOption.searchMode.rawValue: SCNHitTestSearchMode.closest.rawValue, SCNHitTestOption.backFaceCulling.rawValue: false, SCNHitTestOption.categoryBitMask.rawValue: 1])
        if let hit = hits.first, let e = entries.first(where: { $0.part.node === hit.node }) { return e.shown.first?.layer }
        // SceneKit can't look into the shared memory of files read by the helper, so those are searched here.
        var best = Float.infinity, layer: Int?
        for e in entries where !e.part.points {
            guard let v = e.part.vertices?.contents(), let ix = e.part.indices?.contents().assumingMemoryBound(to: UInt32.self) else { continue }
            let from = e.part.node.simdConvertPosition(near, from: nil), way = e.part.node.simdConvertPosition(far, from: nil) - from, stride = e.part.stride
            for run in e.shown where Self.hits(run, from, way, best) && Self.nearest(v, stride, ix, run, from, way, &best) { layer = run.layer }
        }
        return layer
    }

    /// Whether a ray reaches the box around some triangles before it reaches `best`.
    private nonisolated static func hits(_ run: Run, _ from: SIMD3<Float>, _ way: SIMD3<Float>, _ best: Float) -> Bool {
        // A little room, so flat parts and rounding never lose a click.
        let room = simd_length(run.max - run.min) * 0.0001 + 1e-6 * simd_reduce_max(simd_max(abs(run.min), abs(run.max)))
        var near: Float = 0, far = best
        for i in 0..<3 {
            let lo = run.min[i] - room - from[i], hi = run.max[i] + room - from[i]
            if way[i] == 0 { if lo > 0 || hi < 0 { return false }; continue }
            let a = lo / way[i], b = hi / way[i]
            near = max(near, min(a, b)); far = min(far, max(a, b))
        }
        return near <= far
    }

    /// Finds the first triangle on a ray. Returns true when it is closer than `best`.
    private nonisolated static func nearest(_ v: UnsafeMutableRawPointer, _ stride: Int, _ ix: UnsafePointer<UInt32>, _ run: Run, _ from: SIMD3<Float>, _ way: SIMD3<Float>, _ best: inout Float) -> Bool {
        func at(_ k: Int) -> SIMD3<Float> {
            let p = v + Int(ix[k]) * stride
            return SIMD3(p.loadUnaligned(as: Float.self), p.loadUnaligned(fromByteOffset: 4, as: Float.self), p.loadUnaligned(fromByteOffset: 8, as: Float.self)) - from
        }
        var found = false
        for k in Swift.stride(from: run.start, to: run.start + run.count - 2, by: 3) {
            let a = at(k), ab = at(k + 1) - a, ac = at(k + 2) - a, p = simd_cross(way, ac), det = simd_dot(ab, p)
            guard det != 0 else { continue }
            let u = -simd_dot(a, p) / det
            guard u >= 0, u <= 1 else { continue }
            let q = simd_cross(-a, ab), w = simd_dot(way, q) / det, t = simd_dot(ac, q) / det
            if w >= 0, u + w <= 1, t >= 0, t < best { best = t; found = true }
        }
        return found
    }

    /// Moves the camera to one part of the model.
    func focus(min lo: SIMD3<Float>, max hi: SIMD3<Float>) {
        let box = place((lo, hi))
        fitted = false
        go(to: contained(fitted(pose, center: box.center, half: box.half)), animated: true)
    }

    // MARK: Light

    /// The studio light with everything SceneKit derives from it. Every new view would do that work again, for 40 ms.
    /// The result is kept in a file, so it is made only once per macOS version.
    nonisolated(unsafe) static let light: Any = {
        let folder = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0].appending(path: "com.plyuto.swivy", directoryHint: .isDirectory)
        let v = ProcessInfo.processInfo.operatingSystemVersion, version = "\(v.majorVersion).\(v.minorVersion).\(v.patchVersion)"
        let file = folder.appending(path: "Light 1 (\(version), \(Loader.device.name))")
        if let data = try? Data(contentsOf: file), let ready = try? SCNMaterialProperty.precomputedLightingEnvironmentContents(with: data) { return ready }
        guard let data = try? SCNMaterialProperty.precomputedLightingEnvironmentData(forContents: studio, device: Loader.device),
              let ready = try? SCNMaterialProperty.precomputedLightingEnvironmentContents(with: data) else { return studio }
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        try? data.write(to: file, options: .atomic)
        return ready
    }()

    /// Soft studio light: bright ceiling, two side panels, darker floor.
    nonisolated private static let studio: CGImage = {
        let w = 512, h = 256
        let ctx = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                            bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
        let sky = CGGradient(colorsSpace: ctx.colorSpace, colors: [0.32, 0.5, 0.62, 0.95].map { CGColor(gray: $0, alpha: 1) } as CFArray, locations: [0, 0.45, 0.6, 1])!
        ctx.drawLinearGradient(sky, start: .zero, end: CGPoint(x: 0, y: h), options: [])
        for (x, width) in [(70.0, 90.0), (330.0, 60.0)] {
            let glow = CGGradient(colorsSpace: ctx.colorSpace, colors: [CGColor(gray: 1, alpha: 0.95), CGColor(gray: 1, alpha: 0)] as CFArray, locations: [0.35, 1])!
            ctx.saveGState()
            ctx.translateBy(x: x + width / 2, y: 160)
            ctx.scaleBy(x: 1, y: 0.8)
            ctx.drawRadialGradient(glow, startCenter: .zero, startRadius: 0, endCenter: .zero, endRadius: width / 1.4, options: [])
            ctx.restoreGState()
        }
        return ctx.makeImage()!
    }()

    // MARK: Camera

    private func axes(_ p: Pose) -> (right: SIMD3<Double>, up: SIMD3<Double>, back: SIMD3<Double>) {
        let q = simd_quatd(angle: p.yaw, axis: [0, 1, 0]) * simd_quatd(angle: -p.pitch, axis: [1, 0, 0])
        return (q.act([1, 0, 0]), q.act([0, 1, 0]), q.act([0, 0, 1]))
    }

    private func applyCamera() {
        let (r, u, b) = axes(pose), eye = pose.target + b * pose.distance
        SCNTransaction.begin()
        SCNTransaction.disableActions = true
        cameraNode.simdTransform = simd_float4x4(SIMD4(SIMD3<Float>(r), 0), SIMD4(SIMD3<Float>(u), 0), SIMD4(SIMD3<Float>(b), 0), SIMD4(SIMD3<Float>(eye), 1))
        // The model always fits in a sphere of radius 1 around the origin.
        let depth = simd_dot(eye, b)
        camera.zNear = Swift.max(depth - 1.05, camera.usesOrthographicProjection ? depth - 1.05 : pose.distance * 0.02)
        camera.zFar = Swift.max(depth + 1.05, camera.zNear + 0.01)
        camera.orthographicScale = pose.distance * tan(fov / 2)
        SCNTransaction.commit()
        needsDisplay = true
        onTurn?()
    }

    private func fitted(_ p: Pose, center: SIMD3<Double>? = nil, half box: SIMD3<Double>? = nil) -> Pose {
        var p = p
        let half = box ?? self.half
        p.target = center ?? self.center
        let (r, u, b) = axes(p)
        let height = Double(Swift.max(bounds.height, 1)), aspect = Double(Swift.max(bounds.width, 1)) / height
        let t = tan(fov / 2), free = Swift.max((height - 2 * topInset) / height, 0.2)
        var d = 0.0
        for i in 0..<8 {
            let c = SIMD3(i & 1 == 0 ? half.x : -half.x, i & 2 == 0 ? half.y : -half.y, i & 4 == 0 ? half.z : -half.z)
            let depth = camera.usesOrthographicProjection ? 0 : simd_dot(c, b)
            d = Swift.max(d, depth + abs(simd_dot(c, u)) / (t * free), depth + abs(simd_dot(c, r)) / (t * aspect))
        }
        p.distance = Swift.max(d * 1.15, 0.05)
        return p
    }

    func fit(animated: Bool = true) {
        fitted = true
        go(to: fitted(pose), animated: animated)
    }

    func look(from angle: Angle) {
        var p = pose
        p.yaw = angle.rotation.x + ((pose.yaw - angle.rotation.x) / (2 * .pi)).rounded() * 2 * .pi
        p.pitch = angle.rotation.y
        fitted = true
        go(to: fitted(p), animated: true)
    }

    var viewAxes: (right: SIMD3<Double>, up: SIMD3<Double>, back: SIMD3<Double>) { axes(pose) }

    /// Looks at the model from one of the six main directions and keeps the zoom.
    func look(along direction: SIMD3<Double>) {
        var p = animation?.to ?? pose
        p.pitch = asin(Swift.min(Swift.max(direction.y, -1), 1))
        let yaw = abs(direction.y) > 0.5 ? 0 : atan2(direction.x, direction.z)
        p.yaw = yaw + ((pose.yaw - yaw) / (2 * .pi)).rounded() * 2 * .pi  // the short way round
        go(to: fitted ? fitted(p) : contained(p), animated: true)
    }

    /// Rotates right away, without a spin afterwards.
    func orbit(_ dx: Double, _ dy: Double) {
        animation = nil
        spin = .zero
        rotate(SIMD2(dx, dy) * 0.02)
        applyCamera()
    }

    func zoom(by factor: Double, animated: Bool = true) {
        fitted = false
        var p = animation?.to ?? pose
        p.distance = clampDistance(p.distance / factor)
        go(to: contained(p), animated: animated)
    }

    var isOrthographic: Bool {
        get { camera.usesOrthographicProjection }
        set { camera.usesOrthographicProjection = newValue; if fitted { fit(animated: false) } else { applyCamera() } }
    }

    /// The model never gets smaller than a quarter of its size in Zoom to Fit.
    private func clampDistance(_ d: Double) -> Double { Swift.min(Swift.max(d, 0.005), Swift.max(fitted(pose).distance * 4, pose.distance)) }

    /// Keeps the model in the view, like a page in Preview: it stays in the middle while all of it is visible,
    /// and a closer view moves only until the edge of the model comes in.
    private func contained(_ p: Pose) -> Pose {
        let a = axes(p), all = [a.right, a.up, a.back], offset = all.map { simd_dot(p.target - center, $0) }
        let deep = simd_dot(abs(a.back), half), back = Swift.min(Swift.max(offset[2], -deep), deep)
        // The same free space around the model as in Zoom to Fit.
        let height = Double(Swift.max(bounds.height, 1)), t = tan(fov / 2) / 1.15
        let view = [t * Double(Swift.max(bounds.width, 1)) / height, t * Swift.max((height - 2 * topInset) / height, 0.2)]
        var low = [0, 0, back], high = low
        for i in 0..<8 {
            let c = SIMD3(i & 1 == 0 ? half.x : -half.x, i & 2 == 0 ? half.y : -half.y, i & 4 == 0 ? half.z : -half.z)
            let away = Swift.max(p.distance + (camera.usesOrthographicProjection ? 0 : back - simd_dot(c, a.back)), 0)
            for k in 0..<2 {
                let x = simd_dot(c, all[k])
                low[k] = Swift.min(low[k], x + view[k] * away)
                high[k] = Swift.max(high[k], x - view[k] * away)
            }
        }
        var out = p
        out.target = center
        for k in 0..<3 { out.target += all[k] * Swift.min(Swift.max(offset[k], low[k]), high[k]) }
        return out
    }

    private func go(to p: Pose, animated: Bool) {
        spin = .zero
        guard animated, !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion, window?.occlusionState.contains(.visible) == true else {
            animation = nil
            pose = p
            applyCamera()
            return
        }
        animation = (pose, p, CACurrentMediaTime())
        startLink()
    }

    private func startLink() {
        guard link == nil else { return }
        link = displayLink(target: self, selector: #selector(tick))
        link?.add(to: .main, forMode: .common)
    }

    @objc private func tick(_ sender: CADisplayLink) {
        if let a = animation {
            let t = Swift.min((CACurrentMediaTime() - a.start) / 0.32, 1), k = 1 - pow(1 - t, 3)
            pose.target = simd_mix(a.from.target, a.to.target, SIMD3(repeating: k))
            pose.yaw = a.from.yaw + (a.to.yaw - a.from.yaw) * k
            pose.pitch = a.from.pitch + (a.to.pitch - a.from.pitch) * k
            pose.distance = a.from.distance * pow(a.to.distance / a.from.distance, k)
            if t >= 1 { animation = nil }
        } else if simd_length(spin) > 0.02 {
            let dt = Swift.min(sender.targetTimestamp - sender.timestamp, 1.0 / 30)
            rotate(spin * dt)
            spin *= exp(-dt * 5)
        } else {
            link?.invalidate()
            link = nil
            return
        }
        applyCamera()
    }

    private func rotate(_ d: SIMD2<Double>) {
        pose.yaw -= d.x
        pose.pitch = Swift.min(Swift.max(pose.pitch + d.y, -.pi / 2), .pi / 2)
        pose = contained(pose)
    }

    private func pan(_ dx: Double, _ dy: Double) {
        animation = nil
        fitted = false
        let k = 2 * pose.distance * tan(fov / 2) / Double(Swift.max(bounds.height, 1)), (r, u, _) = axes(pose)
        pose.target += (-r * dx + u * dy) * k
        pose = contained(pose)
        applyCamera()
    }

    /// Zooms while the point under the pointer stays in place.
    private func zoom(_ factor: Double, at event: NSEvent) {
        animation = nil
        fitted = false
        let old = pose.distance
        pose.distance = clampDistance(old / factor)
        let p = convert(event.locationInWindow, from: nil), (r, u, _) = axes(pose)
        let k = 2 * (old - pose.distance) * tan(fov / 2) / Double(Swift.max(bounds.height, 1))
        pose.target += (r * Double(p.x - bounds.midX) + u * Double(p.y - bounds.midY)) * k
        pose = contained(pose)
        applyCamera()
    }

    // MARK: Events

    override var acceptsFirstResponder: Bool { true }
    override var mouseDownCanMoveWindow: Bool { false }
    /// The strip under the toolbar belongs to the window, so it can be dragged there.
    override func hitTest(_ point: NSPoint) -> NSView? {
        let p = convert(point, from: superview)
        return p.y > bounds.height - topInset ? nil : super.hitTest(point)
    }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    /// The display link holds the view, so stop it when the window closes.
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        guard window == nil else { return }
        link?.invalidate()
        link = nil
        animation = nil
        spin = .zero
    }

    /// SceneKit draws again for every call, also when the size stays the same and the view only moves.
    override func setFrameSize(_ size: NSSize) {
        if size != frame.size { super.setFrameSize(size) }
    }

    override func layout() {
        super.layout()
        if let superview { topInset = Double(superview.safeAreaInsets.top) }
        onResize?()
        guard !isSliding else { return }
        if let a = animation { animation = (a.from, settled(a.to), a.start) } else { pose = settled(pose); applyCamera() }
    }
    private func settled(_ p: Pose) -> Pose { fitted ? fitted(p) : contained(p) }

    override func mouseDown(with event: NSEvent) {
        window?.makeFirstResponder(self)
        animation = nil
        spin = .zero
        dragged = 0
        if event.clickCount == 2 { fit() }
    }
    override func mouseDragged(with event: NSEvent) {
        dragged += abs(event.deltaX) + abs(event.deltaY)
        if event.modifierFlags.contains(.shift) || event.modifierFlags.contains(.option) { return pan(event.deltaX, event.deltaY) }
        let d = SIMD2(Double(event.deltaX), Double(event.deltaY)) * 0.009
        let dt = Swift.max(event.timestamp - lastDrag, 0.004)
        spin = dt > 0.1 ? .zero : spin * 0.6 + (d / dt) * 0.4
        let speed = simd_length(spin)
        if speed > 5 { spin *= 5 / speed }  // a quick flick turns the model, it doesn't launch it
        lastDrag = event.timestamp
        rotate(d)
        applyCamera()
    }
    override func mouseUp(with event: NSEvent) {
        if dragged < 4, event.clickCount == 1 { onPick?(convert(event.locationInWindow, from: nil), !event.modifierFlags.isDisjoint(with: [.command, .shift])) }
        guard event.timestamp - lastDrag < 0.05, simd_length(spin) > 0.3, !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion else { spin = .zero; return }
        startLink()
    }
    override func rightMouseDragged(with event: NSEvent) { pan(event.deltaX, event.deltaY) }
    override func otherMouseDragged(with event: NSEvent) { pan(event.deltaX, event.deltaY) }

    override func scrollWheel(with event: NSEvent) {
        if event.hasPreciseScrollingDeltas, !event.modifierFlags.contains(.command) {
            pan(event.scrollingDeltaX, event.scrollingDeltaY)
        } else {
            zoom(exp(event.scrollingDeltaY * (event.hasPreciseScrollingDeltas ? 0.006 : 0.06)), at: event)
        }
    }
    override func magnify(with event: NSEvent) { zoom(1 + event.magnification, at: event) }
    override func smartMagnify(with event: NSEvent) { fit() }
    override func rotate(with event: NSEvent) {
        rotate(SIMD2(Double(event.rotation) * .pi / 180, 0))
        applyCamera()
    }

    override func keyDown(with event: NSEvent) {
        let step = 0.2
        switch event.specialKey {
        case .leftArrow: turn(-step, 0)
        case .rightArrow: turn(step, 0)
        case .upArrow: turn(0, -step)
        case .downArrow: turn(0, step)
        default: nextResponder?.keyDown(with: event)
        }
    }
    private func turn(_ x: Double, _ y: Double) {
        var p = animation?.to ?? pose
        p.yaw -= x
        p.pitch = Swift.min(Swift.max(p.pitch + y, -.pi / 2), .pi / 2)
        go(to: contained(p), animated: true)
    }

    // MARK: Drop a file to open it

    private func files(_ info: NSDraggingInfo) -> [URL] {
        (info.draggingPasteboard.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true]) as? [URL] ?? []).filter { Format(url: $0) != nil }
    }
    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation { files(sender).isEmpty ? [] : .generic }
    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let urls = files(sender)
        for url in urls { NSDocumentController.shared.openDocument(withContentsOf: url, display: true) { _, _, _ in } }
        return !urls.isEmpty
    }

    /// Picture of the model on a clear background.
    func picture() -> NSImage { snapshot() }
}
