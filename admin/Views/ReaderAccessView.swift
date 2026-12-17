import SwiftUI

struct ReaderAccessView: View {
    @ObservedObject var store: ReviewStore

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Label("Test reader · Read only", systemImage: "lock.shield").font(.title2.bold())
                Spacer()
                Button("Revoke all", role: .destructive) {
                    Task { await store.perform("revoke all") }
                }.disabled(store.busy || store.snapshot?.reader?.isEmpty != false)
            }
            Text("Revoked entries stay hidden after restart. Closing this window leaves the reader running.")
                .foregroundStyle(.secondary)
            if let entries = store.snapshot?.reader {
                if entries.isEmpty {
                    ContentUnavailableView("All access revoked", systemImage: "lock.fill")
                } else {
                    List(entries) { entry in
                        HStack {
                            VStack(alignment: .leading, spacing: 5) {
                                Text(verbatim: entry.alias).font(.headline)
                                if let uid = entry.clientUID {
                                    Text("Client UID \(uid)").font(.caption.monospacedDigit())
                                }
                                Text("Chat \(entry.peer) · Topic \(entry.topic) · \(entry.days)d history")
                                    .font(.caption).foregroundStyle(.secondary)
                            }
                            Spacer()
                            Text(entry.visible ? "Available" : "Suspended")
                            Button("Revoke", role: .destructive) {
                                Task { await store.perform("revoke " + entry.id) }
                            }.disabled(store.busy)
                        }.padding(.vertical, 6)
                    }
                }
            } else {
                Spacer()
            }
            OwnerStatus(store: store)
            Text(verbatim: store.socket).font(.caption.monospaced()).textSelection(.enabled)
        }
        .padding(24).frame(minWidth: 660, minHeight: 460)
        .task { await store.monitor() }
        #if TG_OWNER_FIXTURE
        .task {
            guard CommandLine.arguments.contains("--verify") else { return }
            for _ in 0..<100 {
                if let entries = store.snapshot?.reader, entries.map(\.alias) == ["approved", "updates", "other"],
                   entries.allSatisfy(\.visible) {
                    await store.perform("revoke " + entries[1].id)
                    break
                }
                try? await Task.sleep(for: .milliseconds(100))
            }
            NSApplication.shared.terminate(nil)
        }
        #endif
    }
}
