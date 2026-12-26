import AppKit
import simd

/// The axis control in the corner, like the one in Blender. Click an axis to look
/// along it, click it again for the other side, drag to rotate.
final class AxisView: NSView {
    static let size = 92.0
    private struct End { var name: String, positive: Bool, color: NSColor, direction: SIMD3<Double>, point: CGPoint, depth: Double }

    private unowned let model: ModelView
    private var hovered: String?
    private var dragged = false

    init(_ model: ModelView) {
        self.model = model
        super.init(frame: NSRect(x: 0, y: 0, width: Self.size, height: Self.size))
        setAccessibilityElement(true)
        setAccessibilityRole(.group)
        setAccessibilityLabel("Axes")
        setAccessibilityCustomActions(Angle.allCases.dropFirst().map { angle in
            NSAccessibilityCustomAction(name: "Look from \(angle.title.lowercased())") { [weak model] in model?.look(from: angle); return true }
        })
    }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }

    override var mouseDownCanMoveWindow: Bool { false }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    /// The six ends on screen, farthest first. Names follow the file's own axes.
    private var ends: [End] {
        let (right, up, back) = model.viewAxes, reach = Self.size / 2 - 15
        let y: SIMD3<Double> = model.zUp ? [0, 0, -1] : [0, 1, 0], z: SIMD3<Double> = model.zUp ? [0, 1, 0] : [0, 0, 1]
        let axes: [(String, NSColor, SIMD3<Double>)] = [("X", .systemRed, [1, 0, 0]), ("Y", .systemGreen, y), ("Z", .systemBlue, z)]
        return axes.flatMap { name, color, d in
            [true, false].map { positive in
                let v = positive ? d : -d
                let p = CGPoint(x: bounds.midX + simd_dot(v, right) * reach, y: bounds.midY + simd_dot(v, up) * reach)
                return End(name: positive ? name : "−" + name, positive: positive, color: color, direction: v, point: p, depth: simd_dot(v, back))
            }
        }.sorted { $0.depth < $1.depth }
    }

    override func draw(_ dirtyRect: NSRect) {
        let center = CGPoint(x: bounds.midX, y: bounds.midY)
        for end in ends {
            let near = (end.depth + 1) / 2, active = hovered == end.name
            let color = end.color.withAlphaComponent(0.5 + 0.5 * near)
            if end.positive {
                let line = NSBezierPath()
                line.move(to: center)
                line.line(to: end.point)
                line.lineWidth = 2
                line.lineCapStyle = .round
                color.setStroke()
                line.stroke()
            }
            let r = end.positive ? 9.0 : 7.0
            let ball = NSBezierPath(ovalIn: NSRect(x: end.point.x - r, y: end.point.y - r, width: 2 * r, height: 2 * r))
            if end.positive || active { (active ? end.color : color).setFill() } else { end.color.withAlphaComponent(0.18 + 0.2 * near).setFill() }
            ball.fill()
            guard end.positive || active else { continue }
            let text = NSAttributedString(string: end.name, attributes: [
                .font: NSFont.systemFont(ofSize: end.positive ? 11 : 9, weight: .bold), .foregroundColor: NSColor.white])
            let s = text.size()
            text.draw(at: CGPoint(x: end.point.x - s.width / 2, y: end.point.y - s.height / 2))
        }
    }

    private func end(at event: NSEvent) -> End? {
        let p = convert(event.locationInWindow, from: nil)
        return ends.last { hypot($0.point.x - p.x, $0.point.y - p.y) < 12 }
    }

    // MARK: Events

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        trackingAreas.forEach(removeTrackingArea)
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self))
    }
    private func hover(_ name: String?) { if hovered != name { hovered = name; needsDisplay = true } }
    override func mouseMoved(with event: NSEvent) { hover(end(at: event)?.name) }
    override func mouseExited(with event: NSEvent) { hover(nil) }

    override func mouseDown(with event: NSEvent) { dragged = false }
    override func mouseDragged(with event: NSEvent) {
        dragged = true
        hover(nil)
        model.orbit(event.deltaX, event.deltaY)
    }
    override func mouseUp(with event: NSEvent) {
        guard !dragged, let end = end(at: event) else { return }
        // Already looking along this axis: show the other side.
        model.look(along: end.depth > 0.999 ? -end.direction : end.direction)
    }
}
