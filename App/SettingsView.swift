import SwiftUI

/// Choose which formats open in Facet when you double-click them in Finder.
struct SettingsView: View {
    @State private var on: Set<Format> = []
    @State private var busy = false

    var body: some View {
        Form {
            Section {
                ForEach(Format.allCases, id: \.self) { format in
                    Toggle(format.name, isOn: Binding { on.contains(format) } set: { set([format], $0) })
                }
            } header: {
                Text("Open these files in Facet by default")
            } footer: {
                HStack {
                    Spacer()
                    Button("Turn On All 3D Formats") { set(DefaultApps.common, true) }
                }
            }
        }
        .formStyle(.grouped)
        .disabled(busy)
        .frame(width: 400, height: 640)
        .onAppear(perform: refresh)
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in refresh() }
    }

    private func refresh() { on = Set(Format.allCases.filter(DefaultApps.has)) }

    private func set(_ formats: [Format], _ value: Bool) {
        busy = true
        Task {
            await DefaultApps.set(formats, value)
            refresh()
            busy = false
        }
    }
}
