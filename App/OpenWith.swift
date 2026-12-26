import AppKit

/// Finds the apps on this Mac that can edit a file.
struct EditorApp {
    var url: URL
    var id: String
    var name: String { FileManager.default.displayName(atPath: url.path).replacingOccurrences(of: ".app", with: "") }
    var icon: NSImage {
        let icon = NSWorkspace.shared.icon(forFile: url.path)
        icon.size = NSSize(width: 16, height: 16)
        return icon
    }
}

enum OpenWith {
    private static let blender = "org.blenderfoundation.blender"
    /// Apps that read a format but don't tell macOS about it.
    private static let freeCAD = "org.freecad.FreeCAD"
    private static let print: Set<Format> = [.threeMF, .stl, .step, .obj]
    /// Apps that read a format but don't always tell macOS about it. Some changed their id over the years.
    private static let known: [(ids: [String], formats: Set<Format>)] = [
        (["com.electron.plasticity"], [.plasticity, .step, .iges, .stl, .obj]),
        (["com.shapr3d.shapr"], [.step, .iges, .stl, .threeMF]),
        (["com.autodesk.fusion360"], [.f3d, .step, .iges, .stl, .obj, .threeMF, .fbx]),
        ([blender], [.blend, .stl, .obj, .ply, .gltf, .fbx, .usd, .abc]),
        (["net.maxon.cinema4d"], [.c4d, .obj, .fbx, .gltf, .usd, .abc, .dae, .stl, .step, .iges, .threeDS, .dxf]),
        ([freeCAD], [.fcstd, .step, .iges, .brep, .stl, .obj, .amf, .off, .wrl, .dxf]),
        (["com.mcneel.rhinoceros.8", "com.mcneel.rhinoceros.7"], [.step, .iges, .stl, .obj, .fbx, .threeMF, .ply, .gltf, .threeDS, .wrl, .dxf]),
        (["com.bambulab.bambu-studio"], print.union([.gltf, .fbx, .usd, .abc, .ply])),
        (["com.orcaslicer.OrcaSlicer", "com.softfever3d.orca-slicer"], print.union([.gltf, .fbx, .usd, .abc, .ply])),
        // The slash is really part of these ids.
        (["com.prusa3d.slic3r/", "com.prusa3d.slic3r"], print.union([.amf])),
        (["nl.ultimaker.cura_UltiMaker_Cura", "nl.ultimaker.cura"], [.threeMF, .stl, .obj]),
        (["com.creality.crealityprint"], print),
        (["com.elegoo3d.elegoo-slicer", "com.elegoo3d.elegoo-slicer/"], print),
        (["com.anycubic.anycubicslicer"], print),
        (["com.qiditech.qidi-studio"], print),
        (["com.snapmaker.snapmaker-orca"], print),
        (["com.merill.slic3r/"], print),
        (["com.vcg.meshlab"], [.stl, .obj, .ply, .threeMF, .dae, .off, .threeDS, .wrl, .x3d, .xyz]),
        (["com.cccorp.CloudCompare"], [.ply, .stl, .obj, .pcd, .las, .xyz, .off, .dxf]),
        (["org.opencascade.cadassistant"], [.step, .iges, .brep, .stl, .obj, .ply, .gltf]),
        (["com.luxion.keyshot"], [.step, .iges, .obj, .stl, .fbx, .gltf, .usd]),
        (["com.adobe.stager"], [.obj, .fbx, .gltf, .usd, .stl]),
    ]
    /// Viewers and text editors are not what "open in" is for.
    private static let ignored: Set<String> = ["com.apple.Preview", "com.apple.dt.Xcode", "com.apple.TextEdit", "com.apple.archiveutility", "com.apple.QuickTimePlayerX"]

    /// Best match first.
    static func apps(for url: URL, format: Format) -> [EditorApp] {
        var out: [EditorApp] = []
        func add(_ app: URL) {
            guard let id = Bundle(url: app)?.bundleIdentifier, id != Bundle.main.bundleIdentifier, !ignored.contains(id), !out.contains(where: { $0.id == id }) else { return }
            out.append(EditorApp(url: app, id: id))
        }
        let ws = NSWorkspace.shared
        if let id = UserDefaults.standard.string(forKey: "Editor.\(format.rawValue)"), let app = ws.urlForApplication(withBundleIdentifier: id) { add(app) }
        if let app = ws.urlForApplication(toOpen: url), claims(app, format) { add(app) }
        // Apps that tell macOS about the format open the file for sure, so they come first.
        let found = known.filter { $0.formats.contains(format) }.compactMap { $0.ids.lazy.compactMap { ws.urlForApplication(withBundleIdentifier: $0) }.first }
        for app in found where claims(app, format) { add(app) }
        for app in found { add(app) }
        for app in ws.urlsForApplications(toOpen: url) where claims(app, format) { add(app) }
        return out
    }

    /// True when the app lists this format itself, not just "any text file".
    private static func claims(_ app: URL, _ format: Format) -> Bool {
        guard let types = Bundle(url: app)?.infoDictionary?["CFBundleDocumentTypes"] as? [[String: Any]] else { return false }
        let ids = Set(format.types.map(\.identifier)), extensions = Set(format.extensions)
        return types.contains { type in
            !ids.isDisjoint(with: type["LSItemContentTypes"] as? [String] ?? [])
                || !extensions.isDisjoint(with: (type["CFBundleTypeExtensions"] as? [String] ?? []).map { $0.lowercased() })
        }
    }

    static func open(_ url: URL, format: Format, in app: EditorApp) {
        let config = NSWorkspace.OpenConfiguration()
        let done: @Sendable (NSRunningApplication?, (any Error)?) -> Void = { _, error in
            guard let error else { return }
            Task { @MainActor in NSAlert(error: error).runModal() }
        }
        if app.id == blender, format != .blend {
            // Blender opens only .blend files directly. Start it with an empty scene and import.
            let call = switch format {
            case .stl: "wm.stl_import"
            case .obj: "wm.obj_import"
            case .ply: "wm.ply_import"
            case .fbx: "wm.fbx_import"
            case .usd: "wm.usd_import"
            case .abc: "wm.alembic_import"
            default: "import_scene.gltf"
            }
            config.createsNewApplicationInstance = true
            config.arguments = ["--python-expr", """
            import bpy, sys
            for o in list(bpy.data.objects): bpy.data.objects.remove(o)
            bpy.ops.\(call)(filepath=sys.argv[sys.argv.index('--') + 1])
            """, "--", url.path]
            NSWorkspace.shared.openApplication(at: app.url, configuration: config, completionHandler: done)
        } else if app.id == freeCAD {
            // FreeCAD ignores other formats when macOS hands them over, but reads them from its arguments.
            config.createsNewApplicationInstance = true
            config.arguments = [url.path]
            NSWorkspace.shared.openApplication(at: app.url, configuration: config, completionHandler: done)
        } else {
            NSWorkspace.shared.open([url], withApplicationAt: app.url, configuration: config, completionHandler: done)
        }
    }

    static func remember(_ app: EditorApp, for format: Format) {
        UserDefaults.standard.set(app.id, forKey: "Editor.\(format.rawValue)")
    }
}
