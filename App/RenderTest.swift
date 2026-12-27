import SceneKit

/// Test hook: Swivy --render <out folder> file...
/// Draws every file in each look, so all formats can be checked at once. With --cut the models are cut open.
enum RenderTest {
    static func run(_ arguments: [String]) {
        let out = URL(filePath: arguments[0], directoryHint: .isDirectory)
        Task {
            for path in arguments.dropFirst() {
                let url = URL(filePath: path), start = CACurrentMediaTime()
                guard let format = Format(url: url) else { continue }
                do {
                    let model = try await Loader.load(url, format: format) { _ in }
                    let loaded = CACurrentMediaTime() - start
                    let view = ModelView()
                    view.frame = NSRect(x: 0, y: 0, width: 640, height: 480)
                    view.show(model, keepCamera: false)
                    if CommandLine.arguments.contains("--cut") { view.setCut(view.facing(Cut(isOn: true), anyAxis: true)) }
                    _ = view.snapshot()  // the studio light is prepared during the first frame
                    try? await Task.sleep(for: .milliseconds(200))
                    for look in Look.allCases where look == .original ? model.hasOriginal : look == .shaded || model.triangles > 0 {
                        view.setLook(look)
                        if look == .normals { try? await Task.sleep(for: .milliseconds(700)) }
                        let image = view.snapshot()
                        let name = "\(url.deletingPathExtension().lastPathComponent)-\(url.pathExtension)-\(look).png"
                        try NSBitmapImageRep(data: image.tiffRepresentation!)!.representation(using: .png, properties: [:])!.write(to: out.appending(path: name))
                    }
                    print(String(format: "%.2fs load, %.2fs total  %@  %@ %d tris %@", loaded, CACurrentMediaTime() - start, url.lastPathComponent, "\(model.max - model.min)", model.triangles, model.notice))
                } catch { print("FAIL \(url.lastPathComponent): \(error.localizedDescription)") }
            }
            exit(0)
        }
    }

    /// Swivy --time file...: opens every file five times and prints the time until the first picture is drawn.
    /// Slow formats are opened as new files the first time, and from the saved copy after that.
    static func time(_ paths: [String]) {
        Task {
            for path in paths {
                let url = URL(filePath: path)
                guard let format = Format(url: url) else { continue }
                var times: [Double] = [], size = ""
                for _ in 0..<5 {
                    let start = CACurrentMediaTime()
                    guard let model = try? await Loader.load(url, format: format, progress: { _ in }) else { print("FAIL \(url.lastPathComponent)"); break }
                    let view = ModelView()
                    view.frame = NSRect(x: 0, y: 0, width: 1200, height: 800)
                    view.show(model, keepCamera: false)
                    _ = view.snapshot()
                    times.append(CACurrentMediaTime() - start)
                    size = model.points > 0 ? "\(model.points) points" : "\(model.triangles) triangles"
                }
                let all = times.map { String(format: "%.2f", $0) }.joined(separator: " ")
                print("\(url.lastPathComponent)  \(size)  \(all) s")
            }
            exit(0)
        }
    }

    /// Swivy --gestures file: sends real mouse and trackpad events and checks that the camera reacts.
    static func gestures(_ path: String) {
        Task {
            let url = URL(filePath: path)
            guard let model = try? await Loader.load(url, format: Format(url: url)!, progress: { _ in }) else { print("FAIL load"); exit(1) }
            let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 800, height: 600), styleMask: [.titled], backing: .buffered, defer: false)
            let view = ModelView()
            window.contentView = view
            view.show(model, keepCamera: false)
            let camera = view.pointOfView!
            var failed = false
            func check(_ name: String, _ ok: Bool) { print(ok ? "ok  " : "FAIL", name); failed = failed || !ok }
            func mouse(_ type: CGEventType, _ x: Double, _ y: Double, dx: Double = 0, dy: Double = 0, flags: CGEventFlags = []) -> NSEvent {
                let e = CGEvent(mouseEventSource: nil, mouseType: type, mouseCursorPosition: CGPoint(x: x, y: y), mouseButton: type == .rightMouseDragged ? .right : .left)!
                e.setDoubleValueField(.mouseEventDeltaX, value: dx)
                e.setDoubleValueField(.mouseEventDeltaY, value: dy)
                e.flags = flags
                return NSEvent(cgEvent: e)!
            }
            func scroll(_ dy: Int32, _ dx: Int32 = 0, precise: Bool) -> NSEvent {
                NSEvent(cgEvent: CGEvent(scrollWheelEvent2Source: nil, units: precise ? .pixel : .line, wheelCount: 2, wheel1: dy, wheel2: dx, wheel3: 0)!)!
            }
            let middle = simd_make_float3(model.node.simdTransform * SIMD4((model.min + model.max) / 2, 1))
            func reach() -> Float { simd_distance(camera.simdPosition, middle) }
            let start = camera.simdTransform
            view.mouseDragged(with: mouse(.leftMouseDragged, 400, 300, dx: 60, dy: 20))
            check("drag rotates", simd_distance(start.columns.2, camera.simdTransform.columns.2) > 0.1)
            check("drag keeps distance", abs(simd_length(start.columns.3) - simd_length(camera.simdTransform.columns.3)) < 0.01)
            view.fit(animated: false)
            var turned = camera.simdTransform
            view.mouseDragged(with: mouse(.leftMouseDragged, 400, 300, dx: 60, dy: 20, flags: .maskShift))
            check("the whole model stays in the middle", simd_distance(camera.simdPosition, simd_make_float3(turned.columns.3)) < 0.0001)
            view.zoom(by: 3, animated: false)
            turned = camera.simdTransform
            view.mouseDragged(with: mouse(.leftMouseDragged, 400, 300, dx: 60, dy: 20, flags: .maskShift))
            check("shift drag pans", camera.simdTransform.columns.2 == turned.columns.2 && camera.simdPosition != simd_make_float3(turned.columns.3))
            var p = camera.simdPosition
            // Both ways, because a long thin model has no room to move up or down.
            view.scrollWheel(with: scroll(-15, -15, precise: true))
            check("trackpad scroll pans", camera.simdPosition != p && camera.simdTransform.columns.2 == turned.columns.2)
            p = camera.simdPosition
            let far = reach()
            view.scrollWheel(with: scroll(5, precise: false))
            check("mouse wheel zooms in", reach() < far)
            view.fit(animated: false)
            let fit = camera.simdPosition
            view.zoom(by: 2, animated: false)
            check("zoom in halves the distance", abs(reach() / simd_distance(fit, middle) - 0.5) < 0.01)
            view.fit(animated: false)
            check("fit returns", simd_distance(camera.simdPosition, fit) < 0.001)
            // The view can't be moved or zoomed away from the model.
            func corners() -> [CGPoint] {
                (0..<8).map { i in
                    let p = model.node.convertPosition(SCNVector3(i & 1 == 0 ? model.min.x : model.max.x, i & 2 == 0 ? model.min.y : model.max.y, i & 4 == 0 ? model.min.z : model.max.z), to: nil)
                    let s = view.projectPoint(p)
                    return CGPoint(x: s.x, y: s.y)
                }
            }
            func box() -> CGRect { let c = corners(), x = c.map(\.x), y = c.map(\.y); return CGRect(x: x.min()!, y: y.min()!, width: x.max()! - x.min()!, height: y.max()! - y.min()!) }
            var stays = true, fills = true
            for zoom in [0.5, 1, 3] {
                for (dx, dy) in [(1.0, 0.0), (-1, 0), (0, 1), (0, -1), (1, 1), (-1, -1)] {
                    view.fit(animated: false)
                    view.zoom(by: zoom, animated: false)
                    for _ in 0..<200 { view.mouseDragged(with: mouse(.leftMouseDragged, 400, 300, dx: dx * 60, dy: dy * 60, flags: .maskShift)) }
                    for _ in 0..<3 { view.orbit(12, 5) }
                    let seen = box().intersection(view.bounds), whole = box()
                    stays = stays && seen.width >= min(whole.width, 800) * 0.5 && seen.height >= min(whole.height, 600) * 0.5
                    fills = fills && (zoom < 3 || whole.contains(CGPoint(x: 400, y: 300)))
                }
            }
            check("the model can't be moved out of the view", stays)
            check("a close view always shows the model", fills)
            view.fit(animated: false)
            let near = reach()
            for _ in 0..<50 { view.zoom(by: 1 / 1.3, animated: false) }
            check("zoom out stops", reach() < near * 4.5)
            view.fit(animated: false)
            view.look(from: .top)
            try? await Task.sleep(for: .milliseconds(700))
            check("top view looks down", camera.simdTransform.columns.2.y > 0.999)
            view.look(along: [1, 0, 0])
            check("axis click looks from the right", camera.simdTransform.columns.2.x > 0.999)
            view.look(along: [0, -1, 0])
            check("axis click looks from below", camera.simdTransform.columns.2.y < -0.999)
            view.topInset = 52
            check("toolbar strip is left to the window", view.hitTest(NSPoint(x: 400, y: 580)) == nil && view.hitTest(NSPoint(x: 400, y: 300)) != nil)
            let all = Array(repeating: true, count: model.layers.count)
            view.setVisible(all.map { !$0 })
            check("hidden layers disappear", model.meshes.allSatisfy { $0.node.geometry == nil })
            view.setVisible(all)
            check("shown layers return", model.meshes.allSatisfy { $0.node.geometry != nil })
            // Cut: what is gone can't be clicked, and nothing stays behind when the cut is off.
            view.look(from: .front)
            try? await Task.sleep(for: .milliseconds(700))
            view.fit(animated: false)
            @MainActor func picks() -> [Int?] {
                var out: [Int?] = []
                for x in stride(from: 100.0, to: 700, by: 40) { for y in stride(from: 100.0, to: 500, by: 40) { out.append(view.layer(at: CGPoint(x: x, y: y))) } }
                return out
            }
            let whole = picks(), shaders = model.meshes.flatMap { $0.node.geometry!.materials.map { $0.shaderModifiers } }
            let cut = view.facing(Cut(isOn: true), anyAxis: true)
            var empty = cut
            view.setCut(cut)
            let half = picks()
            // A sheet seen from the front is cut across instead.
            let size = model.max - model.min, sheet = size.min() < size.max() * 0.001
            check("cut opens toward the camera", sheet || simd_dot(view.cutNormal!, simd_make_float3(camera.simdTransform.columns.2)) > 0.9)
            check("clicks work in the cut", half.contains { $0 != nil })
            empty.position = cut.flipped ? 1.001 : -0.001
            view.setCut(empty)
            check("nothing to click when all is cut away", picks().allSatisfy { $0 == nil })
            view.setCut(Cut())
            check("the whole model returns", picks() == whole && model.meshes.flatMap { $0.node.geometry!.materials.map { $0.shaderModifiers } } == shaders)
            // A new export of the file must look like the one before.
            for (name, look, cut) in [("shaded", Look.shaded, Cut()), ("normals", .normals, Cut()), ("shaded and cut", .shaded, cut), ("normals and cut", .normals, cut)] {
                view.setLook(look)
                view.setCut(cut)
                try? await Task.sleep(for: .milliseconds(300))
                let old = view.snapshot()
                guard let again = try? await Loader.load(url, format: Format(url: url)!, progress: { _ in }) else { check("reload", false); break }
                view.show(again, keepCamera: true)
                _ = view.snapshot()
                try? await Task.sleep(for: .milliseconds(300))
                check("reload keeps \(name)", view.look == look && difference(old, view.snapshot()) < 0.01)
            }
            view.setCut(Cut())
            view.isOrthographic = true
            check("no perspective", camera.camera!.usesOrthographicProjection)
            exit(failed ? 1 : 0)
        }
    }

    /// The share of clearly different pixels.
    private static func difference(_ a: NSImage, _ b: NSImage) -> Double {
        func pixels(_ image: NSImage) -> [UInt8] {
            var data = [UInt8](repeating: 0, count: 200 * 150 * 4)
            let context = CGContext(data: &data, width: 200, height: 150, bitsPerComponent: 8, bytesPerRow: 800, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
            context.draw(image.cgImage(forProposedRect: nil, context: nil, hints: nil)!, in: CGRect(x: 0, y: 0, width: 200, height: 150))
            return data
        }
        let x = pixels(a), y = pixels(b)
        return Double(zip(x, y).count { abs(Int($0) - Int($1)) > 24 }) / Double(x.count)
    }

    /// Swivy --toolbar file from to step: tries these window widths, with and without the sidebar, and checks that a resting window does no work.
    /// The window stays behind all others and is invisible.
    static func toolbar(_ path: String, from: Double, to: Double, step: Double) {
        func used() -> Double { Double(clock_gettime_nsec_np(CLOCK_PROCESS_CPUTIME_ID)) / 1e9 }
        Task {
            guard let document = try? ModelDocument(contentsOf: URL(filePath: path), ofType: "") else { print("FAIL load"); exit(1) }
            ViewerController.saveSuffix = " Test"
            let controller = ViewerController()
            // The test starts with an open sidebar.
            if controller.isSidebarHidden { controller.toggleInspector(nil) }
            document.addWindowController(controller)
            let window = controller.window!
            window.alphaValue = 0
            window.orderBack(nil)
            try? await Task.sleep(for: .seconds(3))
            var failed = false
            for _ in 0..<2 {
                for width in stride(from: from, through: to, by: step) {
                    window.setContentSize(NSSize(width: width, height: 500))
                    try? await Task.sleep(for: .milliseconds(350))
                    var busy = 1.0
                    // An endless loop stays busy. Late work of the system is over at the second look.
                    for _ in 0..<3 where busy > 0.1 {
                        let before = used()
                        try? await Task.sleep(for: .milliseconds(400))
                        busy = (used() - before) / 0.4
                    }
                    let hidden = window.toolbar!.items.filter { !$0.isVisible }.map(\.itemIdentifier.rawValue).filter { !$0.hasPrefix("NS") }
                    if busy > 0.1 { failed = true }
                    print(busy > 0.1 ? "FAIL" : "ok  ", "sidebar \(controller.isSidebarHidden ? "closed" : "open"), width \(Int(width)), real \(Int(window.frame.width)): \(Int(busy * 100))% busy, not shown \(hidden)")
                }
                controller.toggleInspector(nil)
                try? await Task.sleep(for: .seconds(1))
            }
            // The smallest window makes room for the sidebar by itself, and stays on the screen.
            if !controller.isSidebarHidden { controller.toggleInspector(nil) }
            try? await Task.sleep(for: .seconds(1))
            window.setContentSize(window.contentMinSize)
            window.setFrameOrigin(NSPoint(x: window.screen!.visibleFrame.maxX - window.frame.width, y: window.frame.minY))
            let closed = window.frame
            controller.toggleInspector(nil)
            try? await Task.sleep(for: .seconds(1))
            let fits = window.screen!.visibleFrame.maxX >= window.frame.maxX && window.toolbar!.items.contains { $0.isVisible && $0.itemIdentifier.rawValue == "editor" }
            if controller.isSidebarHidden || !fits { failed = true }
            print(controller.isSidebarHidden || !fits ? "FAIL" : "ok  ", "sidebar opens in a small window: \(closed.minX)-\(closed.maxX) to \(window.frame.minX)-\(window.frame.maxX)")
            exit(failed ? 1 : 0)
        }
    }

    /// Swivy --sidebar file: opens and closes the sidebar and prints how smoothly the window follows.
    /// The window stays behind all others and is almost invisible. Some of it must lie on the free desktop, or macOS doesn't draw it.
    static func sidebar(_ path: String) {
        Task {
            guard let document = try? ModelDocument(contentsOf: URL(filePath: path), ofType: "") else { print("FAIL load"); exit(1) }
            ViewerController.saveSuffix = " Test"
            let controller = ViewerController()
            document.addWindowController(controller)
            let window = controller.window!
            window.alphaValue = 0.02  // a window without any color would never be drawn
            window.setContentSize(NSSize(width: CommandLine.arguments.last.flatMap(Double.init) ?? 1000, height: 850))
            window.ignoresMouseEvents = true
            window.setFrameOrigin(window.screen!.visibleFrame.origin)
            window.orderBack(nil)
            while !controller.isLoaded { try? await Task.sleep(for: .milliseconds(100)) }
            try? await Task.sleep(for: .seconds(3))
            print("visible \(window.occlusionState.contains(.visible)), low power \(ProcessInfo.processInfo.isLowPowerModeEnabled)")
            let draws = DrawCount()
            var failed = false
            func find(_ view: NSView) -> ModelView? { view as? ModelView ?? view.subviews.lazy.compactMap(find).first }
            let model = find(window.contentView!)!
            model.delegate = draws
            for _ in 0..<6 {
                let size = window.frame.size, before = draws.count, clock = FrameClock(window.screen!)
                controller.toggleInspector(nil)
                while model.isSliding { try? await Task.sleep(for: .milliseconds(5)) }
                let count = draws.count - before
                clock.stop()
                // A wide model still gets its new size after that.
                try? await Task.sleep(for: .milliseconds(600))
                let gaps = clock.gaps.sorted(), free = model.superview!.safeAreaLayoutGuide.frame
                let good = count < 5 && window.frame.size == size && abs(model.frame.midX - free.midX) < 1 && abs(model.frame.width - free.width) < 1
                if !good { failed = true }
                print(String(format: "%@ sidebar %@: model drawn %d times while it moves, %d frames, longest gap %.0f ms, %.0f ms of delays", good ? "ok  " : "FAIL", controller.isSidebarHidden ? "closes" : "opens ", count, gaps.count, (gaps.last ?? 0) * 1000, gaps.filter { $0 > 0.025 }.reduce(0) { $0 + $1 - 1.0 / 60 } * 1000))
            }
            exit(failed ? 1 : 0)
        }
    }
}

private final class DrawCount: NSObject, SCNSceneRendererDelegate {
    private(set) nonisolated(unsafe) var count = 0
    nonisolated func renderer(_ renderer: any SCNSceneRenderer, didRenderScene scene: SCNScene, atTime time: TimeInterval) { count += 1 }
}

/// Notes the time between frames that the main thread could follow.
private final class FrameClock: NSObject {
    private(set) var gaps: [Double] = []
    private var last: CFTimeInterval?, link: CADisplayLink?
    init(_ screen: NSScreen) {
        super.init()
        link = screen.displayLink(target: self, selector: #selector(tick))
        link?.add(to: .main, forMode: .common)
    }
    @objc private func tick() {
        let now = CACurrentMediaTime()
        if let last { gaps.append(now - last) }
        last = now
    }
    func stop() { link?.invalidate() }
}
