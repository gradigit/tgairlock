import Foundation

@main struct ReconnectOwner {
    @MainActor static func main() async throws {
        let store = ReviewStore()
        let monitor = Task { await store.monitor() }
        defer { monitor.cancel() }
        for _ in 0..<100 where store.snapshot == nil {
            try await Task.sleep(for: .milliseconds(50))
        }
        guard let original = store.snapshot, original.items.count == 1,
              original.items[0].stage == "confirm" else { exit(1) }
        func signal(_ value: String) {
            FileHandle.standardOutput.write(Data((value + "\n").utf8))
        }
        signal("connected")
        if CommandLine.arguments.contains("--decision") {
            guard readLine() == "confirm" else { exit(8) }
            await store.perform("confirm", proposal: original.items[0])
            guard store.status.contains("unknown") else { exit(9) }
        }
        for _ in 0..<100 where !store.canReconnect {
            try await Task.sleep(for: .milliseconds(50))
        }
        guard store.canReconnect, store.snapshot == nil, !store.busy else { exit(2) }
        signal("disconnected")
        guard readLine() == "retry" else { exit(3) }
        await store.reconnect()
        guard store.canReconnect, store.snapshot == nil else { exit(4) }
        signal("rejected")
        guard readLine() == "retry" else { exit(5) }
        await store.reconnect()
        guard !store.canReconnect, let fresh = store.snapshot,
              fresh.items.isEmpty, !fresh.stopped, fresh.nonce != original.nonce else { exit(6) }
        guard store.status.contains("previous decision") == CommandLine.arguments.contains("--decision") else { exit(10) }
        signal("reconnected")
        for _ in 0..<100 where store.snapshot?.stopped != true {
            try await Task.sleep(for: .milliseconds(50))
        }
        guard store.snapshot?.stopped == true else { exit(7) }
        await store.channel.close()
    }
}
