@preconcurrency import Metal
import SceneKit

/// The result of loading any format.
nonisolated struct LoadedModel: @unchecked Sendable {
    var node: SCNNode
    var min: SIMD3<Float>
    var max: SIMD3<Float>
    var zUp = false
    var metersPerUnit = 0.0
    var triangles = 0
    var points = 0
    var hasOriginal = false
    var notice = ""
    var layers: [Layer] = []
    var meshes: [MeshPart] = []
}

nonisolated struct ModelError: LocalizedError {
    var errorDescription: String?
    init(_ text: String) { errorDescription = text }
}

/// The result of the `meshc` helper: a flat file mapped into memory, or shared memory.
/// Metal reads vertices straight from the mapping, so nothing is copied.
nonisolated final class MeshFile: @unchecked Sendable {
    struct Texture: Decodable {
        var image: Int, uv: Int, clampS: Bool, clampT: Bool, nearest: Bool, transform: [Float]
    }
    struct Material: Decodable {
        var name: String, base: [CGFloat], metallic: CGFloat, roughness: CGFloat, cutoff: Float, normalScale: CGFloat
        var emissive: [CGFloat], alpha: String, unlit: Bool, packedMR: Bool
        var baseTex, metalTex, roughTex, normalTex, emissiveTex, occlusionTex, opacityTex: Texture?
    }
    struct Mesh: Decodable {
        var material: Int, points: Bool, vertexCount: Int, indexCount: Int
        var stride: Int, vertices: Int, idx: Int
        var nrm: Int?, uv0: Int?, uv1: Int?, col: Int?, tan: Int?
        var min: [Float], max: [Float], runs: [Int], boxes: [Float]
    }
    struct Image: Decodable { var path: String, offset: Int, length: Int }
    struct Row: Decodable { var name: String, parent: Int, hidden: Bool }
    struct Header: Decodable {
        var up: String, metersPerUnit: Double, original: Bool, notice: String, layers: [Row]
        var images: [Image], materials: [Material], meshes: [Mesh]
        var triangles: Int, points: Int
    }

    let header: Header
    private let buffer: MTLBuffer
    private let start: Int

    convenience init(url: URL, device: MTLDevice) throws {
        let fd = open(url.path, O_RDONLY)
        guard fd >= 0 else { throw ModelError("The preview could not be opened.") }
        defer { close(fd) }
        try self.init(fd: fd, shared: false, device: device)
    }

    /// `shared`: this is shared memory and not a file.
    init(fd: Int32, shared: Bool, device: MTLDevice) throws {
        var info = stat()
        fstat(fd, &info)
        let size = Int(info.st_size)
        let page = Int(getpagesize())
        let length = (size + page - 1) / page * page
        guard size > 16, let map = mmap(nil, length, PROT_READ | PROT_WRITE, shared ? MAP_SHARED : MAP_PRIVATE, fd, 0), map != MAP_FAILED else {
            throw ModelError("The preview could not be opened.")
        }
        let first = Int(map.load(fromByteOffset: 8, as: UInt64.self))
        guard first > 16, first <= size,
              let json = String(bytes: UnsafeRawBufferPointer(start: map + 16, count: first - 16), encoding: .utf8)
                ?? String(bytes: UnsafeRawBufferPointer(start: map + 16, count: first - 16), encoding: .isoLatin1),
              let end = json.lastIndex(of: "}"),
              let header = try? JSONDecoder().decode(Header.self, from: Data(json[...end].utf8)) else {
            munmap(map, length)
            throw ModelError("The preview could not be read.")
        }
        guard let buffer = device.makeBuffer(bytesNoCopy: map, length: length, options: .storageModeShared, deallocator: { munmap($0, $1) }) else {
            munmap(map, length)
            throw ModelError("This model is too large for this Mac.")
        }
        self.header = header
        self.buffer = buffer
        self.start = first
    }

    func makeModel() -> LoadedModel {
        // Without its own transaction this thread would commit later, over what the view has set by then.
        SCNTransaction.begin()
        defer { SCNTransaction.commit() }
        // Only see-through materials need the alpha of their picture. Elsewhere it often holds
        // other data, and would darken or erase the color.
        let seeThrough = Set(header.materials.filter { $0.alpha != "opaque" }.flatMap { [$0.baseTex?.image, $0.opacityTex?.image] })
        let images = header.images.enumerated().map { loadImage($1, keepAlpha: seeThrough.contains($0)) }
        let materials = header.materials.map { makeMaterial($0, images: images) }
        let root = SCNNode()
        var meshes: [MeshPart] = []
        var lo = SIMD3<Float>(repeating: .infinity), hi = SIMD3<Float>(repeating: -.infinity)
        for mesh in header.meshes where mesh.indexCount > 0 && mesh.min[0] <= mesh.max[0] {
            guard let vertices = block(mesh.vertices, mesh.vertexCount * mesh.stride), let indices = block(mesh.idx, mesh.indexCount * 4) else { continue }
            func source(_ offset: Int?, _ semantic: SCNGeometrySource.Semantic, _ format: MTLVertexFormat) -> SCNGeometrySource? {
                offset.map { SCNGeometrySource(buffer: vertices, vertexFormat: format, semantic: semantic, vertexCount: mesh.vertexCount, dataOffset: $0, dataStride: mesh.stride) }
            }
            let sources = [source(0, .vertex, .float3), source(mesh.nrm, .normal, .float3), source(mesh.uv0, .texcoord, .float2),
                           source(mesh.uv1, .texcoord, .float2), source(mesh.col, .color, .float4), source(mesh.tan, .tangent, .float4)].compactMap { $0 }
            let element = SCNGeometryElement(buffer: indices, primitiveType: mesh.points ? .point : .triangles,
                                             primitiveCount: mesh.points ? mesh.indexCount : mesh.indexCount / 3, bytesPerIndex: 4)
            if mesh.points {
                element.pointSize = 1
                element.minimumPointScreenSpaceRadius = 1.5
                element.maximumPointScreenSpaceRadius = 3
            }
            let geometry = SCNGeometry(sources: sources, elements: [element])
            let a = SIMD3(mesh.min[0], mesh.min[1], mesh.min[2]), b = SIMD3(mesh.max[0], mesh.max[1], mesh.max[2])
            geometry.boundingBox = (SCNVector3(a), SCNVector3(b))
            var material = materials[mesh.material]
            if mesh.tan == nil, header.materials[mesh.material].normalTex != nil {
                // SceneKit draws a normal map without tangents as solid black.
                material = material.copy() as! SCNMaterial
                material.normal.contents = nil
            }
            geometry.materials = [material]
            let node = SCNNode(geometry: geometry)
            root.addChildNode(node)
            // A file without part names, such as STL, is one layer.
            let r = mesh.runs, q = mesh.boxes
            let runs = header.layers.isEmpty ? [Run(layer: 0, start: 0, count: mesh.indexCount, min: a, max: b)]
                : (0..<r.count / 3).map { Run(layer: r[$0 * 3], start: r[$0 * 3 + 1], count: r[$0 * 3 + 2],
                                              min: SIMD3(q[$0 * 6], q[$0 * 6 + 1], q[$0 * 6 + 2]), max: SIMD3(q[$0 * 6 + 3], q[$0 * 6 + 4], q[$0 * 6 + 5])) }
            meshes.append(MeshPart(node: node, runs: runs, points: mesh.points, vertices: vertices, stride: mesh.stride, indices: indices, materials: [material]))
            lo = simd_min(lo, a); hi = simd_max(hi, b)
        }
        return LoadedModel(node: root, min: lo, max: hi, zUp: header.up == "z", metersPerUnit: header.metersPerUnit,
                           triangles: header.triangles, points: header.points, hasOriginal: header.original,
                           notice: header.notice, layers: header.layers.isEmpty ? [Layer(name: "", parent: -1)] : header.layers.map { Layer(name: $0.name, parent: $0.parent, hidden: $0.hidden) }, meshes: meshes)
    }

    private func data(_ offset: Int, _ length: Int) -> Data {
        let keep = buffer
        return Data(bytesNoCopy: buffer.contents() + start + offset, count: length, deallocator: .custom { _, _ in _ = keep })
    }

    /// A Metal buffer on top of one page-aligned block of the file.
    private func block(_ offset: Int, _ length: Int) -> MTLBuffer? {
        let page = Int(getpagesize()), keep = buffer
        return Loader.device.makeBuffer(bytesNoCopy: buffer.contents() + start + offset, length: (length + page - 1) / page * page, options: .storageModeShared) { _, _ in _ = keep }
    }

    private func loadImage(_ image: Image, keepAlpha: Bool) -> CGImage? {
        let source = image.length > 0 ? CGImageSourceCreateWithData(data(image.offset, image.length) as CFData, nil)
            : image.path.isEmpty ? nil : CGImageSourceCreateWithURL(URL(fileURLWithPath: image.path) as CFURL, nil)
        guard let source else { return nil }
        if !keepAlpha, let opaque = Self.opaque(source) { return opaque }
        // Decode now, away from the main thread. 4K is plenty for a preview.
        return CGImageSourceCreateThumbnailAtIndex(source, 0, [
            kCGImageSourceCreateThumbnailFromImageAlways: true, kCGImageSourceThumbnailMaxPixelSize: 4096,
            kCGImageSourceShouldCacheImmediately: true] as CFDictionary)
    }

    /// The picture with its alpha ignored. Nil when it has no alpha.
    private static func opaque(_ source: CGImageSource) -> CGImage? {
        guard (CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any])?[kCGImagePropertyHasAlpha] as? Bool == true,
              let image = CGImageSourceCreateImageAtIndex(source, 0, nil), let space = image.colorSpace else { return nil }
        let skip: CGImageAlphaInfo
        switch image.alphaInfo {
        case .last: skip = .noneSkipLast
        case .first: skip = .noneSkipFirst
        default: return nil
        }
        let info = CGBitmapInfo(rawValue: image.bitmapInfo.rawValue & ~CGBitmapInfo.alphaInfoMask.rawValue | skip.rawValue)
        guard let bytes = image.dataProvider?.data, let provider = CGDataProvider(data: bytes),
              let plain = CGImage(width: image.width, height: image.height, bitsPerComponent: image.bitsPerComponent, bitsPerPixel: image.bitsPerPixel,
                                  bytesPerRow: image.bytesPerRow, space: space, bitmapInfo: info, provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
        else { return nil }
        let largest = max(image.width, image.height)
        guard largest > 4096 else { return plain }
        let w = image.width * 4096 / largest, h = image.height * 4096 / largest
        guard let ctx = CGContext(data: nil, width: max(w, 1), height: max(h, 1), bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return plain }
        ctx.draw(plain, in: CGRect(x: 0, y: 0, width: w, height: h))
        return ctx.makeImage() ?? plain
    }

    private func makeMaterial(_ m: Material, images: [CGImage?]) -> SCNMaterial {
        let out = SCNMaterial()
        out.name = m.name
        out.lightingModel = m.unlit ? .constant : .physicallyBased
        out.isDoubleSided = true
        func set(_ property: SCNMaterialProperty, _ tex: Texture?) -> Bool {
            guard let tex, images.indices.contains(tex.image), let image = images[tex.image] else { return false }
            property.contents = image
            property.wrapS = tex.clampS ? .clamp : .repeat
            property.wrapT = tex.clampT ? .clamp : .repeat
            property.magnificationFilter = tex.nearest ? .nearest : .linear
            property.mipFilter = .linear
            property.maxAnisotropy = 8
            property.mappingChannel = tex.uv
            let t = tex.transform
            if t != [0, 0, 1, 1, 0] {
                let c = cos(t[4]), s = sin(t[4])
                var x = matrix_identity_float4x4
                x.columns.0 = [c * t[2], -s * t[2], 0, 0]
                x.columns.1 = [s * t[3], c * t[3], 0, 0]
                x.columns.3 = [t[0], t[1], 0, 1]
                property.contentsTransform = SCNMatrix4(x)
            }
            return true
        }
        let tint = linear(m.base[0], m.base[1], m.base[2])
        if set(out.diffuse, m.baseTex) {
            if m.base[..<3].contains(where: { $0 < 0.999 }) { out.multiply.contents = tint }
        } else { out.diffuse.contents = tint }
        if set(out.metalness, m.metalTex) {
            out.metalness.textureComponents = m.packedMR ? .blue : .red
            out.metalness.intensity = m.metallic
        } else { out.metalness.contents = m.metallic }
        if set(out.roughness, m.roughTex) {
            out.roughness.textureComponents = m.packedMR ? .green : .red
            out.roughness.intensity = m.roughness
        } else { out.roughness.contents = m.roughness }
        if set(out.normal, m.normalTex) { out.normal.intensity = m.normalScale }
        if set(out.ambientOcclusion, m.occlusionTex) { out.ambientOcclusion.textureComponents = .red }
        var surface = ""
        if m.emissive.contains(where: { $0 > 0 }) {
            if set(out.emission, m.emissiveTex) { surface = "_surface.emission.rgb *= float3(\(m.emissive.map { "\(Float($0))" }.joined(separator: ", ")));" }
            else if m.emissiveTex == nil { out.emission.contents = linear(m.emissive[0], m.emissive[1], m.emissive[2]) }
        }
        switch m.alpha {
        case "blend":
            out.transparency = m.base[3]
            out.transparencyMode = .aOne
            out.writesToDepthBuffer = m.base[3] > 0.95
        case "mask":
            if set(out.transparent, m.opacityTex) {
                let alpha = images[m.opacityTex!.image]!.alphaInfo
                out.transparent.textureComponents = [.none, .noneSkipLast, .noneSkipFirst].contains(alpha) ? .red : .alpha
            }
            out.shaderModifiers = [.fragment: """
            #pragma arguments
            float cutoff;
            #pragma body
            if (_output.color.a < cutoff) discard_fragment();
            """]
            out.setValue(m.cutoff, forKey: "cutoff")
        default:
            // Ignore alpha stored in the texture of an opaque material.
            if m.baseTex != nil { surface += "_surface.diffuse.a = 1.0;"; out.blendMode = .replace }
        }
        if !surface.isEmpty { out.shaderModifiers = (out.shaderModifiers ?? [:]).merging([.surface: surface]) { $1 } }
        return out
    }

    private func linear(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat) -> CGColor {
        CGColor(colorSpace: CGColorSpace(name: CGColorSpace.extendedLinearSRGB)!, components: [r, g, b, 1])!
    }
}
