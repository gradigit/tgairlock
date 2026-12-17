import SwiftUI

struct PermissionsView: View {
    @ObservedObject var store: ReviewStore
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Telegram settings").font(.title2.bold())
                Spacer()
                Button("Done") { dismiss() }.disabled(store.busy)
            }
            Text("Offline simulation · Account 1 · Shared agent 2").foregroundStyle(.secondary)
            ScrollView {
                VStack(spacing: 16) {
                    ForEach(store.snapshot?.policies ?? []) { policy in
                        PolicyEditor(store: store, policy: policy)
                            .id("\(policy.id)-\(policy.revision)")
                    }
                }
            }
            Label("Saved Messages and Secret Chats are permanently hidden.", systemImage: "lock.fill")
                .font(.callout)
            OwnerStatus(store: store).foregroundStyle(.secondary)
        }.padding(24).frame(width: 620, height: 630)
    }
}

private struct PolicyEditor: View {
    @ObservedObject var store: ReviewStore
    let policy: ChatPolicy
    @State private var modes: [Int]
    init(store: ReviewStore, policy: ChatPolicy) {
        self.store = store
        self.policy = policy
        _modes = State(initialValue: policy.modes)
    }
    let labels = ["Hidden", "Read only", "Confirm exact message", "On instruction", "Custom"]
    var body: some View {
        GroupBox {
            VStack(alignment: .leading, spacing: 10) {
                Picker("Access", selection: $modes[0]) {
                    ForEach(labels.indices, id: \.self) { i in Text(labels[i]).tag(i) }
                }.onChange(of: modes[0]) { _, preset in
                    let level = (2...3).contains(preset) ? preset : 0
                    modes = [preset, level, level, 0, level == 0 ? 0 : 2]
                }
                if modes[0] >= 2 {
                    operation("New messages", 1)
                    operation("Replies", 2)
                    operation("File uploads", 4)
                    operation("Reactions · 👍", 3)
                    Text("Files require permission for both the message and the upload.").font(.caption)
                    if modes.dropFirst().contains(4) {
                        VStack(alignment: .leading, spacing: 4) {
                            Label("Automatic rules · test sender 42", systemImage: "bolt.fill").bold()
                            if modes[1] == 4 { Text("/status → New message “Available.”") }
                            if modes[2] == 4 { Text("/ack → Reply “Received.”") }
                            if modes[3] == 4 { Text("/like → React 👍") }
                            Text("At most one action per minute and ten per 24 hours. Only replay tests generate events.")
                        }.font(.callout).foregroundStyle(.secondary)
                    }
                }
                HStack {
                    Text("Saving cancels pending requests for this group.")
                        .font(.caption).foregroundStyle(.secondary)
                    Spacer()
                    Button("Save") {
                        let rule = modes.map(String.init).joined()
                        Task { await store.perform("policy \(policy.id) \(policy.revision) \(rule)") }
                    }.disabled(modes == policy.modes)
                }
            }.padding(8)
        } label: {
            Text("Support · Group \(policy.peer) · Topic 4").font(.headline)
        }.disabled(store.busy)
    }
    private func operation(_ label: String, _ index: Int) -> some View {
        Picker(label, selection: $modes[index]) {
            Text("Disabled").tag(0)
            Text(labels[2]).tag(2)
            if modes[0] >= 3 { Text(labels[3]).tag(3) }
            if modes[0] == 4 && index != 4 { Text("Automatic · fixed rule").tag(4) }
        }
    }
}
