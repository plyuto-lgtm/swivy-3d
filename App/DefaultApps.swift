import AppKit
import UniformTypeIdentifiers

/// Which files open in Swivy when you double-click them in Finder.
enum DefaultApps {
    /// Files for exchange between apps. Project files stay with the app that made them.
    static var common: [Format] { Format.allCases.filter { !$0.hasOwnApp } }

    static func has(_ format: Format) -> Bool {
        let types = format.mainTypes
        return !types.isEmpty && types.allSatisfy { type in
            NSWorkspace.shared.urlForApplication(toOpen: type).flatMap { Bundle(url: $0)?.bundleIdentifier } == Bundle.main.bundleIdentifier
        }
    }

    static func set(_ formats: [Format], _ value: Bool) async {
        for type in formats.flatMap(\.types) {
            let key = "Previous.\(type.identifier)", ws = NSWorkspace.shared
            if value {
                if let old = ws.urlForApplication(toOpen: type), Bundle(url: old)?.bundleIdentifier != Bundle.main.bundleIdentifier {
                    UserDefaults.standard.set(old.path, forKey: key)
                }
                try? await ws.setDefaultApplication(at: Bundle.main.bundleURL, toOpen: type)
            } else {
                // Give the format back to the app that had it before.
                let old = UserDefaults.standard.string(forKey: key).map { URL(filePath: $0) }
                    ?? ws.urlsForApplications(toOpen: type).first { Bundle(url: $0)?.bundleIdentifier != Bundle.main.bundleIdentifier }
                if let old { try? await ws.setDefaultApplication(at: old, toOpen: type) }
            }
        }
    }

    /// Asks one time, when the first model is on screen.
    static func askOnce(in window: NSWindow) {
        let key = "AskedDefault"
        guard !UserDefaults.standard.bool(forKey: key), window.attachedSheet == nil else { return }
        UserDefaults.standard.set(true, forKey: key)
        guard !common.allSatisfy(has) else { return }
        question().beginSheetModal(for: window) { answer in
            guard answer == .alertFirstButtonReturn else { return }
            Task { await set(common, true) }
        }
    }

    static func question() -> NSAlert {
        let alert = NSAlert()
        alert.messageText = "Open 3D files in Swivy?"
        alert.informativeText = "STEP, STL, OBJ, glTF and other 3D files will open in Swivy. Blender, Plasticity and other project files stay with their own apps."
        alert.addButton(withTitle: "Make Default")
        alert.addButton(withTitle: "Not Now")
        return alert
    }
}
