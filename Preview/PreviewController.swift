import QuickLookUI
import SwiftUI

/// Shows a model when you press Space in Finder. Drag rotates, pinch zooms, like in the app.
final class PreviewController: NSViewController, QLPreviewingController {
    private let modelView = ModelView()
    private var overlay: NSView?
    private var task: Task<Void, Never>?

    override func loadView() {
        Task.detached(priority: .userInitiated) { _ = ModelView.light }
        view = NSView(frame: NSRect(x: 0, y: 0, width: 800, height: 600))
        preferredContentSize = view.frame.size
        modelView.unregisterDraggedTypes()
        fill(modelView)
    }

    func preparePreviewOfFile(at url: URL) async throws {
        guard let format = Format(url: url) else { throw CocoaError(.fileReadUnknown) }
        let progress = LoadProgress()
        progress.seconds = max(Double((try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0) / 15e6, 1)
        task?.cancel()
        // Finder waits with an empty panel, so slow files come up early and show their own progress.
        let ready = AsyncStream<Void>.makeStream()
        task = Task {
            do {
                let model = try await Loader.load(url, format: format) { value in Task { @MainActor in progress.value = value } }
                guard !Task.isCancelled else { return }
                show(model, name: url.lastPathComponent)
            } catch {
                guard !Task.isCancelled else { return }
                setOverlay(ContentUnavailableView("Can’t Show This Model", systemImage: "cube.transparent", description: Text(error.localizedDescription)))
            }
            progress.done = true
            ready.continuation.finish()
        }
        let slow = Task {
            try await Task.sleep(for: .milliseconds(500))
            if !progress.done { setOverlay(LoadingView(progress: progress)) }
            ready.continuation.finish()
        }
        for await _ in ready.stream {}
        slow.cancel()
    }

    override func viewDidDisappear() {
        super.viewDidDisappear()
        task?.cancel()
    }

    private func show(_ model: LoadedModel, name: String) {
        overlay?.removeFromSuperview()
        overlay = nil
        modelView.show(model, keepCamera: false)
        // Layers hidden in the app that made the file stay hidden here.
        let state = LayerState()
        state.show(model, fileName: name)
        if let part = state.shown { modelView.setVisible(state.visible, box: (part.min, part.max), fit: true) }
    }

    private func setOverlay(_ content: some View) {
        overlay?.removeFromSuperview()
        let host = NSHostingView(rootView: content)
        host.sizingOptions = []
        overlay = host
        fill(host)
    }

    private func fill(_ child: NSView) {
        child.frame = view.bounds
        child.autoresizingMask = [.width, .height]
        view.addSubview(child)
    }
}
