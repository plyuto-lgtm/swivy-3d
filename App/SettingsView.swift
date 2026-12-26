import SwiftUI

/// Choose which formats open in Swivy when you double-click them in Finder.
struct SettingsView: View {
    @State private var on: Set<Format> = []
    @State private var busy = false

    var body: some View {
        Form {
            Section {
                toggles(Format.allCases.filter { !$0.isRare })
            } header: {
                Text("Open these files in Swivy 3D by default")
            }
            Section {
                toggles(Format.allCases.filter(\.isRare))
            } header: {
                Text("Rare formats")
            } footer: {
                Text("macOS asks you to confirm each file type, so a format with several types can ask more than once.")
            }
        }
        .formStyle(.grouped)
        .disabled(busy)
        .frame(width: 400, height: 640)
        .onAppear(perform: refresh)
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in refresh() }
    }

    private func toggles(_ formats: [Format]) -> some View {
        ForEach(formats, id: \.self) { format in
            Toggle(format.name, isOn: Binding { on.contains(format) } set: { set(format, $0) })
        }
    }

    private func refresh() { on = Set(Format.allCases.filter { DefaultApps.has($0) }) }

    private func set(_ format: Format, _ value: Bool) {
        busy = true
        Task {
            await DefaultApps.set(format.mainTypes, value)
            refresh()
            busy = false
        }
    }
}
