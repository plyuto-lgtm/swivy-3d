import AppKit

let app = NSApplication.shared
let delegate = AppDelegate()
if CommandLine.arguments.contains(where: { ["--render", "--time", "--gestures", "--toolbar", "--sidebar"].contains($0) }) {
    // Test runs must not open windows for the files on the command line.
    UserDefaults.standard.register(defaults: ["NSTreatUnknownArgumentsAsOpen": "NO", "ApplePersistenceIgnoreState": true])
}
if let i = CommandLine.arguments.firstIndex(of: "--render"), CommandLine.arguments.count > i + 2 {
    RenderTest.run(Array(CommandLine.arguments[(i + 1)...]))
} else if let i = CommandLine.arguments.firstIndex(of: "--time"), CommandLine.arguments.count > i + 1 {
    app.setActivationPolicy(.prohibited)
    RenderTest.time(Array(CommandLine.arguments[(i + 1)...]))
} else if let i = CommandLine.arguments.firstIndex(of: "--gestures"), CommandLine.arguments.count > i + 1 {
    RenderTest.gestures(CommandLine.arguments[i + 1])
} else if let i = CommandLine.arguments.firstIndex(of: "--toolbar"), CommandLine.arguments.count > i + 4 {
    app.setActivationPolicy(.prohibited)  // can never take the focus
    let sizes = CommandLine.arguments[(i + 2)...].compactMap(Double.init)
    RenderTest.toolbar(CommandLine.arguments[i + 1], from: sizes[0], to: sizes[1], step: sizes[2])
} else if let i = CommandLine.arguments.firstIndex(of: "--sidebar"), CommandLine.arguments.count > i + 1 {
    app.setActivationPolicy(.prohibited)
    RenderTest.sidebar(CommandLine.arguments[i + 1])
} else {
    _ = DocumentController()  // the first one becomes the shared one
    app.delegate = delegate
}
app.run()
