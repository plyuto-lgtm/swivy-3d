import UniformTypeIdentifiers

/// Every file format the app can show.
nonisolated enum Format: String, CaseIterable, Sendable {
    case step, iges, brep, stl, obj, threeMF = "3mf", ply, gltf, fbx, usd, dae, abc, scn, plasticity, blend, c4d, f3d

    init?(url: URL) {
        let ext = url.pathExtension.lowercased()
        guard let match = Format.allCases.first(where: { $0.extensions.contains(ext) }) else { return nil }
        self = match
    }

    var extensions: [String] {
        switch self {
        case .step: ["step", "stp"]
        case .iges: ["iges", "igs"]
        case .brep: ["brep", "brp"]
        case .gltf: ["glb", "gltf"]
        case .usd: ["usdz", "usd", "usda", "usdc"]
        default: [rawValue]
        }
    }

    var name: String {
        switch self {
        case .step: "STEP"
        case .iges: "IGES"
        case .brep: "BREP"
        case .gltf: "glTF, GLB"
        case .usd: "USD, USDZ"
        case .dae: "Collada (DAE)"
        case .abc: "Alembic (ABC)"
        case .scn: "SceneKit (SCN)"
        case .plasticity: "Plasticity"
        case .blend: "Blender"
        case .c4d: "Cinema 4D (C4D)"
        case .f3d: "Fusion (F3D)"
        default: rawValue.uppercased()
        }
    }

    var isCAD: Bool { [.step, .iges, .brep, .plasticity, .f3d].contains(self) }
    /// Formats Apple's own frameworks read well.
    var isApple: Bool { [.usd, .dae, .abc, .scn].contains(self) }
    /// Slow to read and stored in one file, so the result is worth keeping.
    var isCached: Bool { [.step, .iges, .brep, .blend].contains(self) }
    /// Already owned by another app on most Macs, so it is not switched on for you.
    var hasOwnApp: Bool { [.plasticity, .blend, .c4d, .f3d, .scn].contains(self) }

    /// The types macOS picks for these files. Other apps may add their own types for the same extension.
    var mainTypes: [UTType] { extensions.compactMap { UTType(filenameExtension: $0) } }
    var types: [UTType] {
        extensions.flatMap { UTType.types(tag: $0, tagClass: .filenameExtension, conformingTo: nil) }
    }
}
