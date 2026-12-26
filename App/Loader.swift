import CryptoKit
import ModelIO
import SceneKit
import Synchronization
import USDKit

/// Turns a file on disk into a scene. All work happens off the main thread.
nonisolated enum Loader {
    static let device = MTLCreateSystemDefaultDevice()!
    private static var helper: URL { Bundle.main.bundleURL.appending(path: "Contents/Helpers/meshc") }
    private static let cache = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
        .appending(path: "com.plyuto.swivy/Meshes", directoryHint: .isDirectory)
    private static let cacheLimit = 1_000_000_000

    @concurrent static func load(_ url: URL, format: Format, progress: @escaping @Sendable (Double) -> Void) async throws -> LoadedModel {
        if format == .f3d { throw ModelError("Fusion files use a closed format, so only Fusion can show them in 3D.") }
        if format == .c4d { throw ModelError("Cinema 4D files use a closed format, so only Cinema 4D can show them in 3D.") }
        if format.isApple { return try loadApple(url, format: format) }

        try FileManager.default.createDirectory(at: cache, withIntermediateDirectories: true)
        let target = cache.appending(path: try key(for: url) + ".mesh")
        if format.isCached, let file = try? MeshFile(url: target) {
            try? FileManager.default.setAttributes([.modificationDate: Date()], ofItemAtPath: target.path)
            return file.makeModel()
        }
        #if !SPACE_PREVIEW
        // Fast formats are not kept, so they never touch the disk.
        if !format.isCached { return try await share(url, kind: format.rawValue, progress: progress).makeModel() }
        #endif
        let temp = cache.appending(path: UUID().uuidString + ".part")
        defer { try? FileManager.default.removeItem(at: temp) }
        if format == .blend {
            let glb = cache.appending(path: UUID().uuidString + ".glb")
            defer { try? FileManager.default.removeItem(at: glb) }
            try await exportFromBlender(url, to: glb)
            do { try await convert(glb, kind: "gltf", to: temp, progress: progress) }
            catch is ModelError { throw ModelError("This Blender file has no visible objects.") }
        } else {
            try await convert(url, kind: format.rawValue, to: temp, progress: progress)
        }
        try Task.checkCancellation()
        // The Space preview has no shared memory, so there it is a file. The mapping outlives it.
        guard format.isCached else { return try MeshFile(url: temp).makeModel() }
        // One atomic step, so two windows can load the same file at the same time.
        guard rename(temp.path, target.path) == 0 else { throw ModelError("The preview could not be saved.") }
        let model = try MeshFile(url: target).makeModel()
        trimCache()
        return model
    }

    private static func convert(_ url: URL, kind: String, to out: URL, progress: @escaping @Sendable (Double) -> Void) async throws {
        #if SPACE_PREVIEW
        try await LoaderService.run(url, kind: kind, to: out, progress: progress)
        #else
        try await twice { try await run(helper, [kind, url.path, out.path], environment: $0, progress: progress) }
        #endif
    }

    #if !SPACE_PREVIEW
    /// The helper writes straight into memory that this app can see too.
    private static func share(_ url: URL, kind: String, progress: @escaping @Sendable (Double) -> Void) async throws -> MeshFile {
        try await twice { environment in
            let fd = openSharedMemory()
            guard fd >= 0 else { throw ModelError("This model is too large for this Mac.") }
            defer { close(fd) }
            try await run(helper, [kind, url.path, "-"], environment: environment, input: FileHandle(fileDescriptor: fd), progress: progress)
            return try MeshFile(fd: fd, shared: true)
        }
    }

    /// Parallel CAD reading can fail on unusual files. Then it runs once more in the slow, safe way.
    private static func twice<T>(_ work: ([String: String]) async throws -> T) async throws -> T {
        do { return try await work([:]) } catch is HelperCrash {}
        do { return try await work(["MESHC_SERIAL": "1"]) }
        catch is HelperCrash { throw ModelError("This file could not be read. It may be damaged.") }
    }
    #endif

    private struct HelperCrash: Error {}

    private static func run(_ tool: URL, _ arguments: [String], environment: [String: String] = [:], input: FileHandle = .nullDevice,
                            progress: (@Sendable (Double) -> Void)? = nil) async throws {
        let process = Process()
        process.executableURL = tool
        process.arguments = arguments
        process.environment = ProcessInfo.processInfo.environment.merging(environment) { $1 }
        process.qualityOfService = .userInitiated
        let pipe = Pipe()
        process.standardOutput = pipe
        process.standardError = FileHandle.nullDevice
        process.standardInput = input
        let exit = AsyncStream<Void>.makeStream()
        process.terminationHandler = { process in
            running.withLock { _ = $0.removeValue(forKey: ObjectIdentifier(process)) }
            exit.continuation.finish()
        }
        var failure: String?
        try await withTaskCancellationHandler {
            try Task.checkCancellation()
            try process.run()
            running.withLock { $0[ObjectIdentifier(process)] = process }
            if Task.isCancelled { process.terminate() }
            for await line in lines(of: pipe.fileHandleForReading) {
                if line.hasPrefix("progress "), let f = Double(line.dropFirst(9)) { progress?(f) }
                if line.hasPrefix("error ") { failure = String(line.dropFirst(6)) }
                // Everything is written. The helper needs a moment to end, and nobody has to wait for it.
                if line == "done" { return }
            }
            for await _ in exit.stream {}
            try Task.checkCancellation()
            if let failure { throw ModelError(failure) }
            if process.terminationReason == .uncaughtSignal || process.terminationStatus != 0 { throw HelperCrash() }
        } onCancel: {
            if process.isRunning { process.terminate() }
        }
        try Task.checkCancellation()
    }

    /// Lines as they arrive. `FileHandle.bytes` would make every window wait for the slowest file.
    private static func lines(of handle: FileHandle) -> AsyncStream<String> {
        AsyncStream { out in
            nonisolated(unsafe) var rest = Data()
            handle.readabilityHandler = { h in
                let chunk = h.availableData
                if chunk.isEmpty { h.readabilityHandler = nil; out.finish(); return }
                rest.append(chunk)
                while let end = rest.firstIndex(of: 10) {
                    out.yield(String(decoding: rest[..<end], as: UTF8.self))
                    rest = Data(rest[(end + 1)...])
                }
            }
        }
    }

    private static let running = Mutex<[ObjectIdentifier: Process]>([:])
    /// Quitting stops every helper and Blender.
    static func stopAll() { running.withLock { for p in $0.values where p.isRunning { p.terminate() } } }

    // MARK: Blender

    private static func exportFromBlender(_ url: URL, to out: URL) async throws {
        guard let app = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "org.blenderfoundation.blender") else {
            throw ModelError("Blender files need Blender to be installed on this Mac.")
        }
        let script = """
        import bpy, sys
        bpy.ops.export_scene.gltf(filepath=sys.argv[sys.argv.index('--') + 1], export_format='GLB', use_visible=True, \
        export_apply=True, export_animations=False, export_cameras=False, export_lights=False)
        """
        // Scripts stored in the file stay off, so opening a preview is safe.
        do {
            try await run(app.appending(path: "Contents/MacOS/Blender"),
                          ["--background", "--factory-startup", "--disable-autoexec", url.path, "--python-expr", script, "--", out.path])
        } catch is HelperCrash { throw ModelError("Blender could not open this file.") }
        guard FileManager.default.fileExists(atPath: out.path) else { throw ModelError("Blender could not read this file. It may need a newer Blender.") }
    }

    // MARK: Apple formats

    private static func loadApple(_ url: URL, format: Format) throws -> LoadedModel {
        SCNTransaction.begin()
        defer { SCNTransaction.commit() }
        let scene: SCNScene
        do { scene = try SCNScene(url: url, options: [.checkConsistency: false]) }
        catch { throw ModelError("This file is damaged or is not a valid 3D model.") }
        let root = SCNNode()
        for child in scene.rootNode.childNodes { root.addChildNode(child) }
        var triangles = 0, materials = false
        root.enumerateHierarchy { node, _ in
            node.light = nil
            node.camera = nil
            node.removeAllAnimations()
            node.removeAllParticleSystems()
            guard let geometry = node.geometry else { return }
            for e in geometry.elements {
                triangles += count(e)
            }
            for m in geometry.materials {
                m.isDoubleSided = true
                // Many Collada exporters write opacity upside down.
                if m.transparency < 0.01 { m.transparency = 1 }
                if format == .dae, m.transparencyMode == .rgbZero { m.transparencyMode = .aOne; m.transparent.contents = NSColor.white }
                // Older shading models ignore the studio light and leave the shadow side black.
                if m.lightingModel != .physicallyBased, m.lightingModel != .constant {
                    m.lightingModel = .physicallyBased
                    m.metalness.contents = 0.0
                    m.roughness.contents = 0.6
                }
                materials = format != .abc
            }
        }
        guard triangles > 0 else { throw ModelError("This file has no 3D geometry to show.") }
        let (layers, meshes) = Self.layers(root)
        // SceneKit's own Y-up conversion turns the points but not the parts, so the view turns the whole model.
        var meters = 0.0, zUp = false
        if format == .usd {
            if #available(macOS 27.0, *), let stage = try? USDStage.open(url) {
                meters = stage.metersPerUnit
                zUp = stage.upAxis == "Z"
            } else { zUp = MDLAsset(url: url).upAxis.z > 0.5 }
        }
        if format == .dae, let file = try? FileHandle(forReadingFrom: url), let head = try? file.read(upToCount: 65536) {
            let text = String(decoding: head, as: UTF8.self)
            zUp = text.contains("Z_UP")
            meters = text.firstMatch(of: /<unit[^>]*meter="([0-9.eE+-]+)"/).flatMap { Double($0.1) } ?? 0
        }
        let first = meshes[0].runs[0], lo = meshes.map { $0.runs[0].min }.reduce(first.min, simd_min), hi = meshes.map { $0.runs[0].max }.reduce(first.max, simd_max)
        return LoadedModel(node: root, min: lo, max: hi, zUp: zUp, metersPerUnit: meters,
                           triangles: triangles, hasOriginal: materials, layers: layers, meshes: meshes)
    }

    private static func count(_ e: SCNGeometryElement) -> Int {
        // Polygons store their corner counts first, then the corners.
        guard e.primitiveType == .polygon, e.bytesPerIndex > 0 else { return e.primitiveCount }
        return (e.data.count / e.bytesPerIndex - e.primitiveCount) / max(e.indicesChannelCount, 1) - 2 * e.primitiveCount
    }

    /// Every object with a shape is a layer. Wrappers that hold a single object are skipped.
    private static func layers(_ root: SCNNode) -> ([Layer], [MeshPart]) {
        var filled = Set<ObjectIdentifier>()
        root.enumerateHierarchy { node, _ in
            var n: SCNNode? = node.geometry == nil ? nil : node
            while let x = n, filled.insert(ObjectIdentifier(x)).inserted { n = x.parent }
        }
        func inner(_ node: SCNNode) -> [SCNNode] { node.childNodes.filter { filled.contains(ObjectIdentifier($0)) } }
        var layers: [Layer] = [], meshes: [MeshPart] = [], top = root, name: String?
        while top.geometry == nil, inner(top).count == 1 { top = inner(top)[0]; name = top.name ?? name }
        // Parents first, without recursion: some files nest very deep.
        var stack = top.geometry == nil ? inner(top).reversed().map { ($0, -1, String?.none) } : [(top, -1, name)]
        while var (node, parent, fallback) = stack.popLast() {
            fallback = node.name ?? fallback
            while node.geometry == nil, inner(node).count == 1 { node = inner(node)[0]; fallback = node.name ?? fallback }
            let layer = layers.count
            layers.append(Layer(name: fallback ?? "", parent: parent))
            if let g = node.geometry {
                let size = g.elements.reduce(0) { $0 + count($1) }, box = bounds(node, to: root)
                meshes.append(MeshPart(node: node, runs: [Run(layer: layer, start: 0, count: size * 3, min: box.min, max: box.max)], materials: g.materials))
            }
            for child in inner(node).reversed() { stack.append((child, layer, nil)) }
        }
        return (layers, meshes)
    }

    /// Exact size. SceneKit's own box grows when parts are rotated.
    private static func bounds(_ node: SCNNode, to root: SCNNode) -> (min: SIMD3<Float>, max: SIMD3<Float>) {
        var lo = SIMD3<Float>(repeating: .infinity), hi = -lo
        if let geometry = node.geometry, let s = geometry.sources(for: .vertex).first {
            let t = node.simdConvertTransform(matrix_identity_float4x4, to: root)
            func add(_ x: Float, _ y: Float, _ z: Float) {
                let p = t * SIMD4(x, y, z, 1), v = SIMD3(p.x, p.y, p.z)
                if v.x.isFinite, v.y.isFinite, v.z.isFinite { lo = simd_min(lo, v); hi = simd_max(hi, v) }
            }
            let data = s.data, end = s.dataOffset + (s.vectorCount - 1) * s.dataStride + 12
            if s.usesFloatComponents, s.bytesPerComponent == 4, s.componentsPerVector >= 3, s.vectorCount > 0, data.count >= end {
                data.withUnsafeBytes { b in
                    for i in 0..<s.vectorCount {
                        let o = s.dataOffset + i * s.dataStride
                        add(b.loadUnaligned(fromByteOffset: o, as: Float.self), b.loadUnaligned(fromByteOffset: o + 4, as: Float.self), b.loadUnaligned(fromByteOffset: o + 8, as: Float.self))
                    }
                }
            } else {
                let (a, c) = geometry.boundingBox
                for i in 0..<8 { add(Float(i & 1 == 0 ? a.x : c.x), Float(i & 2 == 0 ? a.y : c.y), Float(i & 4 == 0 ? a.z : c.z)) }
            }
        }
        return lo.x <= hi.x ? (lo, hi) : (.zero, .one)
    }

    // MARK: Cache

    private static func key(for url: URL) throws -> String {
        let v = try url.resourceValues(forKeys: [.fileSizeKey, .contentModificationDateKey])
        let text = "8|\(url.path)|\(v.fileSize ?? 0)|\(v.contentModificationDate?.timeIntervalSince1970 ?? 0)"
        return SHA256.hash(data: Data(text.utf8)).map { String(format: "%02x", $0) }.joined()
    }

    static func trimCache() {
        let keys: Set<URLResourceKey> = [.contentModificationDateKey, .fileSizeKey]
        guard let files = try? FileManager.default.contentsOfDirectory(at: cache, includingPropertiesForKeys: Array(keys)) else { return }
        var total = 0
        let dated = files.compactMap { url -> (URL, Date, Int)? in
            guard let v = try? url.resourceValues(forKeys: keys) else { return nil }
            return (url, v.contentModificationDate ?? .distantPast, v.fileSize ?? 0)
        }.sorted { $0.1 > $1.1 }
        for (url, date, size) in dated {
            total += size
            // Open files keep their mapping, so removing one here is safe.
            let stale = url.pathExtension != "mesh" && date.timeIntervalSinceNow < -3600
            if total > cacheLimit || stale { try? FileManager.default.removeItem(at: url) }
        }
    }
}
