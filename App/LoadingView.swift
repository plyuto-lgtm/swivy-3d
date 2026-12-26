import SwiftUI

@Observable final class LoadProgress {
    var value = 0.0
    var note = "Opening…"
    @ObservationIgnored var done = false
    @ObservationIgnored var start = Date.now
    /// A guess from the file size.
    @ObservationIgnored var seconds = 1.0

    /// CAD files report nothing for seconds while they are read, so the bar also follows the guess.
    func shown(at now: Date) -> Double { max(value, 0.9 * (1 - exp(-1.8 * now.timeIntervalSince(start) / seconds))) }
}

struct LoadingView: View {
    var progress: LoadProgress
    var body: some View {
        VStack(spacing: 10) {
            if progress.value > 0 {
                TimelineView(.periodic(from: .now, by: 0.1)) { ProgressView(value: progress.shown(at: $0.date)).frame(width: 200) }
            } else {
                ProgressView().controlSize(.small)
            }
            Text(progress.note).foregroundStyle(.secondary)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
}
