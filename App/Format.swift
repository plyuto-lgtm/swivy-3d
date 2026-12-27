import UniformTypeIdentifiers

/// Every file format the app can show.
nonisolated enum Format: String, CaseIterable, Sendable {
    case step, iges, brep, stl, obj, threeMF = "3mf", ply, gltf, fbx, usd, dae, abc, scn, plasticity, blend, c4d, f3d
    // Rare ones
    case fcstd, threeDS = "3ds", wrl, x3d, iv, dxf, amf, off, lwo, vox, drc, pcd, las, xyz, splat, vdb, mtlx

    init?(url: URL) {
        let ext = url.pathExtension.lowercased()
        guard let match = Format.allCases.first(where: { $0.extensions.contains(ext) }) else { return nil }
        self = match
    }

    var extensions: [String] {
        switch self {
        case .step: ["step", "stp", "stpz"]
        case .iges: ["iges", "igs"]
        case .brep: ["brep", "brp"]
        case .gltf: ["glb", "gltf", "vrm"]
        case .usd: ["usdz", "usd", "usda", "usdc"]
        case .wrl: ["wrl", "vrml", "wrz"]
        case .x3d: ["x3d", "x3dv", "x3dz"]
        case .xyz: ["xyz", "pts", "ptx"]
        case .splat: ["splat", "spz"]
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
        case .fcstd: "FreeCAD (FCStd)"
        case .wrl: "VRML (WRL)"
        case .iv: "Open Inventor (IV)"
        case .dxf: "DXF, 3D only"
        case .lwo: "LightWave (LWO)"
        case .vox: "MagicaVoxel (VOX)"
        case .drc: "Draco (DRC)"
        case .pcd: "PCD points"
        case .las: "LAS points"
        case .xyz: "XYZ, PTS, PTX points"
        case .splat: "Splat, SPZ"
        case .vdb: "OpenVDB (VDB)"
        case .mtlx: "MaterialX (MTLX)"
        default: rawValue.uppercased()
        }
    }

    /// Shown in their own part of the settings.
    var isRare: Bool { [.fcstd, .threeDS, .wrl, .x3d, .iv, .dxf, .amf, .off, .lwo, .vox, .drc, .pcd, .las, .xyz, .splat, .vdb, .mtlx].contains(self) }
    var isCAD: Bool { [.step, .iges, .brep, .plasticity, .f3d, .fcstd].contains(self) }
    /// Formats Apple's own frameworks read well.
    var isApple: Bool { [.usd, .dae, .abc, .scn].contains(self) }
    /// Slow to read and stored in one file, so the result is worth keeping.
    var isCached: Bool { [.step, .iges, .brep, .blend, .fcstd].contains(self) }

    /// The types macOS picks for these files. Other apps may add their own types for the same extension.
    var mainTypes: [UTType] { extensions.compactMap { UTType(filenameExtension: $0) }.reduce(into: []) { if !$0.contains($1) { $0.append($1) } } }
    var types: [UTType] {
        extensions.flatMap { UTType.types(tag: $0, tagClass: .filenameExtension, conformingTo: nil) }
    }
}
