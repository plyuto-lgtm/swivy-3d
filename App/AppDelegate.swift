import AppKit
import SwiftUI

final class AppDelegate: NSObject, NSApplicationDelegate {
    private var settings: NSWindow?

    func applicationWillFinishLaunching(_ notification: Notification) { NSApp.mainMenu = makeMenu() }
    func applicationWillTerminate(_ notification: Notification) { Loader.stopAll() }
    func applicationSupportsSecureRestorableState(_ app: NSApplication) -> Bool { true }

    /// Started without a file: ask for one, like Preview does.
    func applicationShouldOpenUntitledFile(_ sender: NSApplication) -> Bool { true }
    func applicationOpenUntitledFile(_ sender: NSApplication) -> Bool {
        NSDocumentController.shared.openDocument(nil)
        return true
    }

    @objc func showSettings(_ sender: Any?) {
        if settings == nil {
            let window = NSWindow(contentViewController: NSHostingController(rootView: SettingsView()))
            window.title = "Settings"
            window.styleMask = [.titled, .closable]
            window.isReleasedWhenClosed = false
            window.center()
            settings = window
        }
        settings?.makeKeyAndOrderFront(nil)
    }
    @objc func makeDefault(_ sender: Any?) {
        if DefaultApps.question().runModal() == .alertFirstButtonReturn { Task { await DefaultApps.set(DefaultApps.common, true) } }
    }
    @objc func showLicenses(_ sender: Any?) {
        if let url = Bundle.main.url(forResource: "Licenses", withExtension: "txt") { NSWorkspace.shared.open(url) }
    }

    private func makeMenu() -> NSMenu {
        let main = NSMenu()
        func menu(_ title: String) -> NSMenu {
            let item = main.addItem(withTitle: title, action: nil, keyEquivalent: "")
            item.submenu = NSMenu(title: title)
            return item.submenu!
        }
        @discardableResult func add(_ menu: NSMenu, _ title: String, _ action: Selector?, _ key: String = "", _ mods: NSEvent.ModifierFlags = .command, tag: Int = 0) -> NSMenuItem {
            let item = menu.addItem(withTitle: title, action: action, keyEquivalent: key)
            item.keyEquivalentModifierMask = mods
            item.tag = tag
            return item
        }

        let app = menu("Swivy")
        add(app, "About Swivy", #selector(NSApplication.orderFrontStandardAboutPanel(_:)))
        app.addItem(.separator())
        add(app, "Settings…", #selector(showSettings), ",")
        add(app, "Make Swivy the Default…", #selector(makeDefault))
        app.addItem(.separator())
        let services = add(app, "Services", nil)
        services.submenu = NSMenu()
        NSApp.servicesMenu = services.submenu
        app.addItem(.separator())
        add(app, "Hide Swivy", #selector(NSApplication.hide(_:)), "h")
        add(app, "Hide Others", #selector(NSApplication.hideOtherApplications(_:)), "h", [.command, .option])
        add(app, "Show All", #selector(NSApplication.unhideAllApplications(_:)))
        app.addItem(.separator())
        add(app, "Quit Swivy", #selector(NSApplication.terminate(_:)), "q")

        let file = menu("File")
        add(file, "Open…", #selector(NSDocumentController.openDocument(_:)), "o")
        let recent = add(file, "Open Recent", nil)
        recent.submenu = NSMenu(title: "Open Recent")
        add(recent.submenu!, "Clear Menu", #selector(NSDocumentController.clearRecentDocuments(_:)))
        file.addItem(.separator())
        add(file, "Open in…", #selector(ViewerController.openInEditor), "e")
        add(file, "Open in Other App…", #selector(ViewerController.openInOther), "e", [.command, .option])
        file.addItem(.separator())
        add(file, "Close", #selector(NSWindow.performClose(_:)), "w")
        file.addItem(.separator())
        add(file, "Print…", #selector(NSDocument.printDocument(_:)), "p")

        let edit = menu("Edit")
        add(edit, "Undo", Selector(("undo:")), "z")
        add(edit, "Redo", Selector(("redo:")), "z", [.command, .shift])
        edit.addItem(.separator())
        add(edit, "Cut", #selector(NSText.cut(_:)), "x")
        add(edit, "Copy", #selector(NSText.copy(_:)), "c")
        add(edit, "Paste", #selector(NSText.paste(_:)), "v")
        add(edit, "Select All", #selector(NSText.selectAll(_:)), "a")

        let view = menu("View")
        for look in Look.allCases { add(view, look.title, #selector(ViewerController.chooseLook), "\(look.rawValue + 1)", tag: look.rawValue) }
        view.addItem(.separator())
        add(view, "Show Sidebar", #selector(ViewerController.toggleInspector), "i")
        add(view, "Show All Layers", #selector(ViewerController.showAllLayers))
        view.addItem(.separator())
        add(view, "Zoom In", #selector(ViewerController.zoomIn), "+")
        let plus = add(view, "Zoom In", #selector(ViewerController.zoomIn), "=")
        plus.isHidden = true
        plus.allowsKeyEquivalentWhenHidden = true
        add(view, "Zoom Out", #selector(ViewerController.zoomOut), "-")
        add(view, "Zoom to Fit", #selector(ViewerController.zoomToFit), "9")
        view.addItem(.separator())
        let angles = add(view, "Angle", nil)
        angles.submenu = NSMenu(title: "Angle")
        for angle in Angle.allCases { add(angles.submenu!, angle.title, #selector(ViewerController.chooseAngle), "\(angle.rawValue + 1)", [.command, .option], tag: angle.rawValue) }
        add(view, "No Perspective", #selector(ViewerController.toggleOrthographic))
        add(view, "Z Axis Is Up", #selector(ViewerController.toggleUpAxis))
        view.addItem(.separator())
        add(view, "Enter Full Screen", #selector(NSWindow.toggleFullScreen(_:)), "f", [.command, .control])

        let window = menu("Window")
        add(window, "Minimize", #selector(NSWindow.performMiniaturize(_:)), "m")
        add(window, "Zoom", #selector(NSWindow.performZoom(_:)))
        NSApp.windowsMenu = window
        let help = menu("Help")
        add(help, "Open Source Licenses", #selector(showLicenses))
        NSApp.helpMenu = help
        return main
    }
}
