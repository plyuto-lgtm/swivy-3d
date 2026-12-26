import AppKit

/// Opens by file extension, also when another app gave the extension its own type.
final class DocumentController: NSDocumentController {
    override func documentClass(forType typeName: String) -> AnyClass? { ModelDocument.self }
    override func beginOpenPanel(_ panel: NSOpenPanel, forTypes types: [String]?, completionHandler: @escaping (Int) -> Void) {
        panel.allowedContentTypes = Format.allCases.flatMap(\.types)
        panel.begin { completionHandler($0.rawValue) }
    }
}

final class ModelDocument: NSDocument {
    private(set) var format = Format.stl
    /// The first load starts before the window exists, so the model is ready sooner.
    var early: (task: Task<LoadedModel, any Error>, progress: LoadProgress)?

    nonisolated override class var autosavesInPlace: Bool { false }
    nonisolated override class func canConcurrentlyReadDocuments(ofType typeName: String) -> Bool { false }
    override var isDocumentEdited: Bool { false }

    /// Returns at once. The window opens first and the model follows.
    nonisolated override func read(from url: URL, ofType typeName: String) throws {
        guard let format = Format(url: url) else { throw ModelError("Swivy 3D can’t open this kind of file.") }
        guard FileManager.default.isReadableFile(atPath: url.path) else { throw CocoaError(.fileReadNoPermission, userInfo: [NSURLErrorKey: url]) }
        MainActor.assumeIsolated {
            self.format = format
            guard windowControllers.isEmpty else { return }
            early?.task.cancel()
            let progress = LoadProgress()
            // Detached, because the main thread is about to be busy with the window.
            early = (Task.detached(priority: .userInitiated) { try await Loader.load(url, format: format, progress: progress) }, progress)
        }
    }

    override func close() {
        early?.task.cancel()
        super.close()
    }

    override func makeWindowControllers() {
        addWindowController(ViewerController())
    }

    /// The file changed on disk, for example after a new export. Show the new version.
    nonisolated override func presentedItemDidChange() {
        super.presentedItemDidChange()
        Task { @MainActor in self.viewer?.fileChanged() }
    }

    private var viewer: ViewerController? { windowControllers.first as? ViewerController }

    override func printOperation(withSettings settings: [NSPrintInfo.AttributeKey: Any]) throws -> NSPrintOperation {
        let image = viewer?.picture() ?? NSImage()
        let info = NSPrintInfo(dictionary: printInfo.dictionary() as! [NSPrintInfo.AttributeKey: Any])
        info.horizontalPagination = .fit
        info.verticalPagination = .fit
        info.orientation = image.size.width > image.size.height ? .landscape : .portrait
        let view = NSImageView(frame: NSRect(origin: .zero, size: info.imageablePageBounds.size))
        view.image = image
        return NSPrintOperation(view: view, printInfo: info)
    }
}
