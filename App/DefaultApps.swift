import AppKit
import UniformTypeIdentifiers

/// Which files open in Swivy when you double-click them in Finder.
/// macOS asks about every single file type, and no app can join those questions. So Swivy never asks for many types
/// at once, only for the one the user picked, and skips the types it already has.
enum DefaultApps {
    static func has(_ type: UTType) -> Bool { NSWorkspace.shared.urlForApplication(toOpen: type).map(isMine) ?? false }
    static func has(_ format: Format) -> Bool { !format.mainTypes.isEmpty && format.mainTypes.allSatisfy(has) }
    private static func isMine(_ app: URL) -> Bool { Bundle(url: app)?.bundleIdentifier == Bundle.main.bundleIdentifier }

    static func set(_ types: [UTType], _ value: Bool) async {
        let ws = NSWorkspace.shared
        for type in types where has(type) != value {
            let key = "Previous.\(type.identifier)", app: URL?
            if value {
                if let old = ws.urlForApplication(toOpen: type) { UserDefaults.standard.set(old.path, forKey: key) }
                app = Bundle.main.bundleURL
            } else {
                // Give the type back to the app that had it before.
                let old = UserDefaults.standard.string(forKey: key).map { URL(filePath: $0) }
                app = old.flatMap { FileManager.default.fileExists(atPath: $0.path) ? $0 : nil } ?? ws.urlsForApplications(toOpen: type).first { !isMine($0) }
            }
            guard let app else { continue }
            // After a "Keep" the other types of the format are left alone too.
            do { try await ws.setDefaultApplication(at: app, toOpen: type) } catch { return }
            if has(type) != value { return }
        }
    }
}
