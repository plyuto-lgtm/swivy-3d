import Foundation
import Synchronization
import XPC

/// Runs the file loader for the Space preview. It is a service of its own with almost no rights,
/// so a damaged or hostile file can do no harm.
nonisolated enum LoaderService {
    private struct Interrupted: Error {}

    static func run(_ url: URL, kind: String, to out: URL, progress: @escaping @Sendable (Double) -> Void) async throws {
        // The service ends after every file, so a request can arrive too late. The last try reads CAD in the slow, safe way.
        for attempt in 1...3 {
            do { return try await once(url, kind: kind, to: out, serial: attempt == 3, progress: progress) } catch is Interrupted {}
        }
        throw ModelError("This file could not be read. It may be damaged.")
    }

    private static func once(_ url: URL, kind: String, to out: URL, serial: Bool, progress: @escaping @Sendable (Double) -> Void) async throws {
        // Hands over the right to read this file.
        let mark = try url.bookmarkData(options: .minimalBookmark)
        let fd = open(out.path, O_RDWR | O_CREAT | O_TRUNC, 0o600)
        guard fd >= 0 else { throw ModelError("The preview file can’t be written.") }
        defer { close(fd) }
        let result = AsyncThrowingStream<Void, any Error>.makeStream()
        let queue = DispatchQueue(label: "loader", qos: .userInitiated)
        nonisolated(unsafe) let peer = xpc_connection_create("com.plyuto.swivy.preview.loader", queue)
        xpc_connection_set_event_handler(peer) { event in
            if xpc_get_type(event) == XPC_TYPE_ERROR { result.continuation.finish(throwing: Interrupted()); return }
            if let done = xpc_dictionary_get_string(event, "done") {
                var error = String(cString: done)
                // macOS lets a preview read only the file itself.
                if error.contains(".bin") { error = "This model is split into several files. Open it in Swivy 3D to see it." }
                result.continuation.finish(throwing: error.isEmpty ? nil : ModelError(error))
            } else { progress(xpc_dictionary_get_double(event, "progress")) }
        }
        xpc_connection_resume(peer)
        defer { xpc_connection_cancel(peer) }
        let message = xpc_dictionary_create(nil, nil, 0)
        mark.withUnsafeBytes { xpc_dictionary_set_data(message, "file", $0.baseAddress!, $0.count) }
        xpc_dictionary_set_string(message, "kind", kind)
        xpc_dictionary_set_bool(message, "serial", serial)
        xpc_dictionary_set_fd(message, "out", fd)
        xpc_connection_send_message(peer, message)
        // A closed preview ends this loop, and the connection with it.
        for try await _ in result.stream {}
        try Task.checkCancellation()
    }
}
