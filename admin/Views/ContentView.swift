import SwiftUI

struct ContentView: View {
    @ObservedObject var store: ReviewStore
    @State private var selection: String?

    @State private var settings = false
    @State private var settingsPresented = false
    var body: some View {
        if CommandLine.arguments.contains("--attach-pilot") {
            SettingsAppView(store: store)
        } else if CommandLine.arguments.contains("--attach-reader") {
            ReaderAccessView(store: store)
        } else {
            simulation
        }
    }

    private var simulation: some View {
        NavigationSplitView {
            List(store.snapshot?.items ?? [], selection: $selection) { item in
                VStack(alignment: .leading, spacing: 5) {
                    Text("Group \(item.peer) · #\(item.action)").font(.headline)
                    Text(item.confirmation ? "Final confirmation" : "Instruction required")
                        .font(.caption).foregroundStyle(.secondary)
                }.padding(.vertical, 5).tag(item.id)
            }.navigationTitle("Requests")
            .navigationSplitViewColumnWidth(min: 210, ideal: 240)
        } detail: {
            VStack(alignment: .leading, spacing: 16) {
                Label("Simulation · No Telegram connection", systemImage: "testtube.2")
                    .foregroundStyle(.orange).font(.headline)
                if let item = store.snapshot?.items.first(where: { $0.id == selection }) {
                    ProposalView(item: item, store: store)
                } else {
                    ContentUnavailableView(store.snapshot?.stopped == true ? "Sending stopped" : "Review queue",
                        systemImage: "tray", description: Text("Select a request to review its recipient and exact text."))
                }
                Divider()
                OwnerStatus(store: store).font(.callout)
                Text(verbatim: store.socket).textSelection(.enabled).font(.caption.monospaced()).foregroundStyle(.secondary)
            }.padding(24)
        }
        .frame(minWidth: 780, minHeight: 520)
        .sheet(isPresented: $settings) {
            PermissionsView(store: store)
                .onAppear { settingsPresented = true }
        }
        .toolbar {
            Button("Settings", systemImage: "gearshape") { settings = true }
                .keyboardShortcut(",", modifiers: .command)
                .disabled(store.snapshot == nil)
            Button("Stop sending", systemImage: "stop.circle", role: .destructive) {
                Task { await store.perform("stop") }
            }.disabled(store.snapshot?.stopped != false)
        }
        .task { await store.monitor() }
        .task {
            guard ProcessInfo.processInfo.arguments.contains("--verify") else { return }
            #if !TG_OWNER_FIXTURE
            guard !ProcessInfo.processInfo.arguments.contains("--attach-simulation") else { return }
            #endif
            #if TG_OWNER_FIXTURE
            let expected = "Review QA\u{202E}txt.exe"
            #else
            let expected = "Review QA"
            #endif
            for _ in 0..<150 {
                if let item = store.snapshot?.items.first, item.text.utf8.elementsEqual(expected.utf8), item.action == "73", item.fileName == "qa.txt", item.byteCount == 9, item.prefixHex == "73616d706c65205141" {
                    #if TG_OWNER_FIXTURE
                    let display = ReviewText(item.text)
                    guard display.escaped, display.visible == #"Review QA\u{202E}txt.exe"# else { break }
                    #endif
                    guard store.snapshot?.policies.map(\.id) == ["c1", "c2"] else { break }
                    settings = true
                    for _ in 0..<30 where !settingsPresented {
                        try? await Task.sleep(for: .milliseconds(100))
                    }
                    guard settingsPresented else { break }
                    settings = false
                    guard let page = try? await store.channel.request("preview " + item.id + " 0").preview,
                          page.id == item.id, page.offset == 0, page.hex == item.prefixHex,
                          page.dump.contains("sample Q") else { break }
                    selection = item.id
                    try? await Task.sleep(for: .seconds(1))
                    await store.perform("reject", proposal: item)
                    try? await Task.sleep(for: .seconds(1))
                    break
                }
                try? await Task.sleep(for: .milliseconds(100))
            }
            NSApplication.shared.terminate(nil)
        }
    }
}
