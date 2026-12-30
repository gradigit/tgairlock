import SwiftUI
import AppKit

// MARK: - Look and feel

/// Telegram blue, used as the app accent.
let telegramBlue = Color(red: 0.16, green: 0.67, blue: 0.93)

extension View {
    /// A Liquid Glass card on macOS 26 and later, frosted material before.
    @ViewBuilder func glassCard(cornerRadius: CGFloat = 18) -> some View {
        if #available(macOS 26.0, *) {
            self.padding(18).glassEffect(.regular, in: .rect(cornerRadius: cornerRadius))
        } else {
            self.padding(18).background(.regularMaterial, in: RoundedRectangle(cornerRadius: cornerRadius))
        }
    }

    @ViewBuilder func primaryGlassButton() -> some View {
        if #available(macOS 26.0, *) {
            self.buttonStyle(.glassProminent).tint(telegramBlue)
        } else {
            self.buttonStyle(.borderedProminent).tint(telegramBlue)
        }
    }

    @ViewBuilder func glassButton() -> some View {
        if #available(macOS 26.0, *) {
            self.buttonStyle(.glass)
        } else {
            self.buttonStyle(.bordered)
        }
    }
}

/// Round chat or profile photo, or initials on a gradient when there is none.
struct Avatar: View {
    let title: String
    let photo: String?
    var size: CGFloat = 36

    var body: some View {
        Group {
            if let photo, let data = Data(base64Encoded: photo), let image = NSImage(data: data) {
                Image(nsImage: image).resizable().scaledToFill()
            } else {
                ZStack {
                    LinearGradient(colors: [telegramBlue, telegramBlue.opacity(0.6)],
                                   startPoint: .topLeading, endPoint: .bottomTrailing)
                    Text(initials).font(.system(size: size * 0.4, weight: .semibold)).foregroundStyle(.white)
                }
            }
        }
        .frame(width: size, height: size)
        .clipShape(Circle())
    }

    private var initials: String {
        let words = title.split(separator: " ").prefix(2)
        let letters = words.compactMap { $0.first }.map(String.init).joined()
        return letters.isEmpty ? "#" : letters.uppercased()
    }
}

// MARK: - Root

enum Pane: Hashable {
    case approvals
    case chat(String)
    case settings
}

/// The owner app for a live or offline pilot: approvals first, then chats and
/// settings. Every change is a signed owner command.
struct SettingsAppView: View {
    @ObservedObject var store: ReviewStore
    @State private var pane: Pane? = .approvals
    @State private var details: [String: ChatDetails] = [:]
    @State private var addingChat = false
    @State private var changingMany = false
    @State private var confirmStop = false

    var body: some View {
        NavigationSplitView {
            sidebar
                .navigationSplitViewColumnWidth(min: 230, ideal: 260)
        } detail: {
            ZStack {
                LinearGradient(colors: [telegramBlue.opacity(0.10), .clear],
                               startPoint: .top, endPoint: .center).ignoresSafeArea()
                detail
            }
            .safeAreaInset(edge: .top) {
                if state?.stopped == true { StoppedBanner(store: store) }
            }
        }
        .tint(telegramBlue)
        .frame(minWidth: 900, minHeight: 600)
        .toolbar { toolbar }
        .confirmationDialog("Stop all sending?", isPresented: $confirmStop, titleVisibility: .visible) {
            Button("Stop sending in every chat", role: .destructive) {
                Task { await store.perform(prefix + "stop") }
            }
        } message: {
            Text("Drafts waiting for approval are cancelled and nothing is sent, including autonomous messages, until you resume. Agents can still read.")
        }
        .sheet(isPresented: $addingChat) {
            AddChatSheet(store: store, isPresented: $addingChat)
        }
        .sheet(isPresented: $changingMany) {
            BulkPermissionsSheet(store: store, isPresented: $changingMany)
        }
        .task { await store.monitor() }
        .onChange(of: pane) { _, next in
            if case .chat(let id) = next { Task { await open(id) } }
        }
        #if TG_OWNER_FIXTURE
        .task { await FixtureVerification.run(store: store) }
        #endif
    }

    private var state: Snapshot? { store.snapshot }
    private var entries: [ReadScope] { state?.reader ?? [] }
    private var prefix: String { state?.pilot == "offline" ? "offline " : "pilot " }

    // MARK: Sidebar

    private var sidebar: some View {
        List(selection: $pane) {
            Section {
                Label {
                    HStack {
                        Text("Approvals")
                        Spacer()
                        if totalPending > 0 {
                            Text("\(totalPending)").font(.caption.bold()).foregroundStyle(.white)
                                .padding(.horizontal, 7).padding(.vertical, 2)
                                .background(telegramBlue, in: Capsule())
                        }
                    }
                } icon: { Image(systemName: "checkmark.seal") }
                .tag(Pane.approvals)
            }
            Section("Chats") {
                ForEach(entries) { entry in
                    HStack(spacing: 10) {
                        Avatar(title: entry.title ?? entry.alias, photo: details[entry.id]?.photo, size: 28)
                        VStack(alignment: .leading, spacing: 1) {
                            Text(entry.title ?? entry.alias).lineLimit(1)
                            Text(modeLabel(entry.mode, autonomous: entry.auto ?? 0))
                                .font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer()
                        if let pending = entry.pending, pending > 0 {
                            Circle().fill(telegramBlue).frame(width: 8, height: 8)
                        }
                    }
                    .tag(Pane.chat(entry.id))
                }
                if state?.editable == true {
                    Button { addingChat = true } label: {
                        Label("Add chat", systemImage: "plus.circle")
                    }
                    .buttonStyle(.plain).foregroundStyle(telegramBlue)
                }
                if entries.count > 1 {
                    Button { changingMany = true } label: {
                        Label("Change several chats", systemImage: "checklist")
                    }
                    .buttonStyle(.plain).foregroundStyle(telegramBlue)
                }
            }
        }
        .listStyle(.sidebar)
        .safeAreaInset(edge: .bottom) { connectionFooter }
    }

    private var connectionFooter: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(spacing: 6) {
                Circle().fill(state == nil ? .orange : .green).frame(width: 7, height: 7)
                Text(networkLabel).font(.caption.weight(.medium))
            }
            OwnerStatus(store: store).font(.caption).foregroundStyle(.secondary)
        }
        .padding(12).frame(maxWidth: .infinity, alignment: .leading)
    }

    private var networkLabel: String {
        switch state?.pilot {
        case "prod": return "Telegram · real account"
        case "testdc": return "Telegram test network"
        case "offline": return "Offline replay"
        default: return "Not connected"
        }
    }

    private var totalPending: Int { entries.reduce(0) { $0 + ($1.pending ?? 0) } }

    @ToolbarContentBuilder private var toolbar: some ToolbarContent {
        ToolbarItemGroup(placement: .primaryAction) {
            if state?.editable == true {
                Button { addingChat = true } label: { Label("Add chat", systemImage: "plus") }
                    .help("Add a Telegram chat agents can read")
            }
            Button { pane = .settings } label: { Label("Settings", systemImage: "gearshape") }
                .help("Settings: what agents can change, owner key, emergency")
                .keyboardShortcut(",", modifiers: .command)
            if state?.stopped == true {
                Button {
                    Task { await store.perform(prefix + "resume") }
                } label: { Label("Resume sending", systemImage: "play.circle.fill") }
                    .help("Sending is stopped. Resume it.")
            } else {
                Button(role: .destructive) { confirmStop = true } label: {
                    Label("Stop sending", systemImage: "stop.circle.fill")
                }
                .help("Emergency stop: cancel waiting drafts and stop all sending")
                .disabled(state == nil)
            }
        }
    }

    // MARK: Detail

    @ViewBuilder private var detail: some View {
        if state == nil {
            ContentUnavailableView {
                Label("Not connected", systemImage: "bolt.horizontal.circle")
            } description: {
                OwnerStatus(store: store)
            }
        } else {
            switch pane ?? .approvals {
            case .approvals: ApprovalsPane(store: store, select: { pane = .chat($0) })
            case .chat(let id):
                if let entry = entries.first(where: { $0.id == id }) {
                    ChatPane(store: store, entry: entry, details: details[id],
                             reload: { Task { await load(id) } })
                } else {
                    ContentUnavailableView("Chat removed", systemImage: "bubble.left.and.exclamationmark.bubble.right")
                }
            case .settings: SettingsPane(store: store)
            }
        }
    }

    private func open(_ id: String) async {
        // Selection only feeds the activity list; permissions come from the
        // chat list. Load details only while this chat is still shown.
        if state?.selected != id { await store.perform("select " + id) }
        if details[id] == nil, pane == .chat(id) { await load(id) }
    }

    private func load(_ id: String) async {
        if let next = try? await store.channel.request("details " + id).details, next.id == id {
            details[id] = next
        }
    }
}

func modeLabel(_ mode: String?, autonomous: Int = 0) -> String {
    switch mode {
    case "readonly": return "Read only"
    case "directed": return autonomous > 0 ? "Autonomous · up to \(autonomous)/hour" : "Sends after your approval"
    case "confirmed": return "Asks twice (legacy)"
    case "automatic": return "Automatic rule active"
    case "hidden": return "Access revoked"
    default: return "Unknown"
    }
}

/// Shown across the top of every page while sending is stopped.
struct StoppedBanner: View {
    @ObservedObject var store: ReviewStore

    var body: some View {
        HStack(spacing: 12) {
            Image(systemName: "stop.circle.fill").font(.title2).foregroundStyle(.red)
            VStack(alignment: .leading, spacing: 2) {
                Text("Sending is stopped").font(.headline)
                Text("Nothing is sent in any chat, including autonomous messages. Agents can still read.")
                    .font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            Button {
                Task { await store.perform((store.snapshot?.pilot == "offline" ? "offline " : "pilot ") + "resume") }
            } label: { Label("Resume sending", systemImage: "play.fill") }
                .primaryGlassButton().disabled(store.busy)
        }
        .glassCard(cornerRadius: 16)
        .padding(.horizontal, 28).padding(.top, 8)
    }
}

func historyLabel(_ days: Int) -> String {
    days == 0 ? "All history" : days == 1 ? "1 day" : "\(days) days"
}

/// History window: all history, or a number of days set with a slider
/// (up to a year) or typed (up to ten years). 0 means all history.
struct HistoryPicker: View {
    @Binding var days: Int

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Toggle("All history", isOn: Binding(get: { days == 0 },
                                                set: { days = $0 ? 0 : 30 }))
                .toggleStyle(.switch)
            if days != 0 {
                HStack(spacing: 10) {
                    Slider(value: Binding(get: { Double(min(max(days, 1), 365)) },
                                          set: { days = Int($0.rounded()) }),
                           in: 1...365) {
                        EmptyView()
                    } minimumValueLabel: { Text("1d").font(.caption) } maximumValueLabel: { Text("1y").font(.caption) }
                    TextField("Days", value: Binding(get: { days },
                                                     set: { days = min(max($0, 1), 3650) }),
                              format: .number)
                        .textFieldStyle(.roundedBorder).frame(width: 70).multilineTextAlignment(.trailing)
                    Text("days").foregroundStyle(.secondary)
                }
                HStack(spacing: 6) {
                    ForEach([7, 30, 90, 365], id: \.self) { preset in
                        Button(preset == 365 ? "1 year" : "\(preset) days") { days = preset }
                            .buttonStyle(.bordered).controlSize(.small)
                    }
                }
            }
        }
    }
}

// MARK: - Approvals

struct ApprovalsPane: View {
    @ObservedObject var store: ReviewStore
    let select: (String) -> Void
    @State private var expanded: Set<String> = []

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                Text("Approvals").font(.largeTitle.bold())
                if let state = store.snapshot {
                    let entries = state.reader ?? []
                    let current = entries.first { $0.id == state.selected }
                    let elsewhere = entries.filter { $0.id != state.selected && ($0.pending ?? 0) > 0 }
                    ForEach(elsewhere) { entry in
                        Button {
                            Task { await store.perform("select " + entry.id) }
                        } label: {
                            Label("\(entry.pending ?? 0) waiting in \(entry.title ?? entry.alias)", systemImage: "bell.badge")
                        }.glassButton()
                    }
                    ForEach(state.requests ?? []) { request in
                        SettingRequestCard(store: store, request: request, state: state)
                    }
                    if state.items.isEmpty && (state.requests ?? []).isEmpty {
                        ContentUnavailableView("Nothing to approve",
                            systemImage: "checkmark.circle",
                            description: Text("Messages your agents propose, and setting changes they ask for, appear here."))
                            .frame(maxWidth: .infinity).padding(.top, 60)
                    }
                    ForEach(state.items) { item in
                        ApprovalCard(store: store, item: item, scope: current, state: state,
                                     expanded: expanded.contains(item.id),
                                     toggle: { if !expanded.insert(item.id).inserted { expanded.remove(item.id) } })
                    }
                }
            }
            .padding(28).frame(maxWidth: 820, alignment: .leading)
        }
    }

    private func banner(_ title: String, _ text: String, _ icon: String, _ color: Color) -> some View {
        HStack(spacing: 12) {
            Image(systemName: icon).font(.title2).foregroundStyle(color)
            VStack(alignment: .leading) {
                Text(title).font(.headline)
                Text(text).foregroundStyle(.secondary)
            }
        }.frame(maxWidth: .infinity, alignment: .leading).glassCard()
    }
}

/// The actual sticker image of a proposal: the emoji label alone is set by
/// the pack's author and can hide any picture.
struct StickerPreview: View {
    @ObservedObject var store: ReviewStore
    let id: String
    @State private var image: NSImage?
    @State private var failed = false

    var body: some View {
        Group {
            if let image {
                Image(nsImage: image).resizable().scaledToFit().frame(maxWidth: 128, maxHeight: 128)
            } else if failed {
                Text("Sticker image unavailable: check it before approving.")
                    .font(.caption).foregroundStyle(.orange)
            } else {
                ProgressView().controlSize(.small)
            }
        }
        .task(id: id) {
            image = nil
            failed = false
            let answer = try? await store.channel.request("sticker " + id).stickerImage
            if let data = answer?.data.flatMap({ Data(base64Encoded: $0) }), let picture = NSImage(data: data) {
                image = picture
            } else {
                failed = true
            }
        }
    }
}

struct ApprovalCard: View {
    @ObservedObject var store: ReviewStore
    let item: Proposal
    let scope: ReadScope?
    let state: Snapshot
    let expanded: Bool
    let toggle: () -> Void

    private var directed: Bool { state.pilotMode == "directed" }
    private var prefix: String { state.pilot == "offline" ? "offline " : "pilot " }
    private var command: String { (directed ? "submit" : item.stage) + (item.fileName == nil ? "" : "file") }
    private var actionLabel: String {
        if directed {
            if item.edit { return "Edit" }
            if item.deletion { return "Delete" }
            if item.forward { return "Forward" }
            if item.scheduleAt != nil { return "Schedule" }
            return item.fileName != nil ? "Upload" : item.reaction ? "React" : "Send"
        }
        return item.confirmation ? "Confirm" : "Authorize"
    }
    private var kind: String {
        if item.edit { return "Edit your message" }
        if item.deletion { return "Delete your message" }
        if item.forward { return "Forward" }
        if item.sticker != nil { return item.reply ? "Sticker reply" : "Sticker" }
        let base = item.reaction ? "Reaction" : item.reply ? "Reply" : item.fileName != nil ? "Attachment" : "Message"
        return item.scheduleAt != nil ? "Scheduled " + base.lowercased() : base
    }
    private var contextLabel: String {
        if item.reaction { return "Reacting to" }
        if item.edit { return "Current text" }
        if item.deletion { return "Message to delete" }
        if item.forward { return "Forwarding from \(item.sourceChat ?? "another chat")" }
        return "Replying to"
    }
    private var usable: Bool {
        guard let scope else { return false }
        let writable = directed || state.pilotMode == "confirmed"
        return writable && !store.busy && !state.stopped && scope.visible && scope.peer == item.peer &&
            item.topic != nil && UInt64(scope.topic) == item.topic &&
            (!item.hasTarget || item.replyContext != nil)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 10) {
                Avatar(title: scope?.title ?? scope?.alias ?? "Chat", photo: nil, size: 34)
                VStack(alignment: .leading, spacing: 2) {
                    Text(scope?.title ?? scope?.alias ?? "Chat").font(.headline)
                    Text("\(kind) · request #\(item.action)").font(.caption).foregroundStyle(.secondary)
                }
                Spacer()
                Label("\(item.remaining)s", systemImage: "timer").font(.callout.monospacedDigit())
                    .foregroundStyle(item.remaining < 60 ? .orange : .secondary)
            }
            if item.hasTarget {
                VStack(alignment: .leading, spacing: 4) {
                    Text(contextLabel).font(.caption).foregroundStyle(.secondary)
                    ReviewTextView(text: item.replyContext.map { $0.isEmpty ? "(media without text)" : $0 }
                                   ?? "Original unavailable")
                        .foregroundStyle(.secondary).textSelection(.enabled)
                }
                .padding(10).frame(maxWidth: .infinity, alignment: .leading)
                .overlay(alignment: .leading) { Rectangle().fill(item.deletion ? .red : telegramBlue).frame(width: 3) }
            }
            if let when = item.scheduleAt {
                Label("Sends \(Date(timeIntervalSince1970: TimeInterval(when)).formatted(date: .abbreviated, time: .shortened))",
                      systemImage: "clock").font(.callout)
            }
            if let sticker = item.sticker {
                Label("Sticker \(sticker)", systemImage: "face.smiling").font(.title3)
                StickerPreview(store: store, id: item.id)
            }
            if item.edit {
                Text("New text").font(.caption).foregroundStyle(.secondary)
            }
            if !item.text.isEmpty {
                ReviewTextView(text: item.text).font(.title3).textSelection(.enabled)
            }
            if let format = item.format, !format.isEmpty {
                Label(format, systemImage: "textformat").font(.caption.monospaced()).foregroundStyle(.secondary)
            }
            AttachmentReview(item: item, channel: store.channel).textSelection(.enabled)
            Button(expanded ? "Hide exact bytes" : "Show exact bytes", action: toggle).buttonStyle(.link)
            if expanded {
                Text(verbatim: item.text.utf8.map { String(format: "%02x", $0) }.joined(separator: " "))
                    .font(.caption.monospaced()).textSelection(.enabled)
            }
            HStack {
                Button("Reject", role: .destructive) {
                    Task { await store.perform(prefix + "reject", proposal: item) }
                }.glassButton()
                Spacer()
                Button {
                    Task { await store.perform(prefix + command, proposal: item) }
                } label: {
                    Label(actionLabel, systemImage: "paperplane.fill").padding(.horizontal, 8)
                }
                .primaryGlassButton()
                .keyboardShortcut(.return, modifiers: .command)
            }
            .disabled(!usable)
        }
        .glassCard(cornerRadius: 22)
    }
}

// MARK: - Chat

struct ChatPane: View {
    @ObservedObject var store: ReviewStore
    let entry: ReadScope
    let details: ChatDetails?
    let reload: () -> Void
    @State private var confirmRemove = false
    @State private var confirmAutonomous = false
    @State private var historyDraft: Int?

    private var state: Snapshot? { store.snapshot }
    private var autonomous: Int { entry.auto ?? 0 }

    /// Mode changes use the chat's policy ID from the chat list, so the
    /// page never has to select the chat first (that once stalled behind a
    /// slow details request). Read only also ends autonomy in the worker.
    private func setLevel(_ value: String, current: String, policy: String) async {
        switch value {
        case "readonly":
            if current != "readonly" { await store.perform(prefix + "set readonly \(entry.id) \(policy)") }
        case "directed":
            if autonomous > 0 { await store.perform("roster auto \(entry.alias) 0") }
            if current != "directed" { await store.perform(prefix + "set directed \(entry.id) \(policy)") }
        default:
            confirmAutonomous = true
        }
    }
    private var prefix: String { state?.pilot == "offline" ? "offline " : "pilot " }
    private var selected: Bool { state?.selected == entry.id }
    private var first: Bool { state?.reader?.first?.id == entry.id }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                header
                permissions
                if let pinned = details?.info?.pinned {
                    VStack(alignment: .leading, spacing: 6) {
                        Label("Pinned", systemImage: "pin.fill").font(.caption.bold()).foregroundStyle(telegramBlue)
                        Text(pinned.text).textSelection(.enabled)
                    }.frame(maxWidth: .infinity, alignment: .leading).glassCard()
                }
                members
                if selected, let history = state?.history, !history.isEmpty { activity(history) }
                if state?.editable == true && !first {
                    Button("Remove from agents", role: .destructive) { confirmRemove = true }
                        .glassButton()
                }
            }
            .padding(28).frame(maxWidth: 820, alignment: .leading)
        }
        .confirmationDialog("Let agents send to \(entry.title ?? entry.alias) without asking?",
                            isPresented: $confirmAutonomous, titleVisibility: .visible) {
            Button("Turn on autonomous sending", role: .destructive) {
                Task {
                    if entry.mode != "directed", let policy = entry.policyId {
                        await store.perform(prefix + "set directed \(entry.id) \(policy)")
                    }
                    await store.perform("roster auto \(entry.alias) 10")
                }
            }
        } message: {
            Text("Agents can send up to 10 messages an hour here as you, with no approval. You can lower or raise the limit, and Stop sending halts everything.")
        }
        .confirmationDialog("Remove \(entry.title ?? entry.alias)?", isPresented: $confirmRemove, titleVisibility: .visible) {
            Button("Remove and cancel its pending sends", role: .destructive) {
                Task { await store.perform("roster remove " + entry.alias) }
            }
        } message: {
            Text("Agents lose access to this chat. You can add it again later.")
        }
    }

    private var header: some View {
        HStack(spacing: 18) {
            Avatar(title: entry.title ?? entry.alias, photo: details?.photo, size: 72)
            VStack(alignment: .leading, spacing: 4) {
                Text(entry.title ?? entry.alias).font(.largeTitle.bold())
                Text(subtitle).foregroundStyle(.secondary)
                if let about = details?.info?.description, !about.isEmpty {
                    Text(about).font(.callout).foregroundStyle(.secondary).lineLimit(3)
                }
            }
            Spacer()
            Button(action: reload) { Image(systemName: "arrow.clockwise") }.glassButton().help("Refresh details")
        }
    }

    private var subtitle: String {
        var parts = [String]()
        if let type = details?.info?.type { parts.append(type.capitalized) }
        if let count = details?.info?.member_count { parts.append("\(count) members") }
        parts.append("alias \(entry.alias)")
        if entry.topic != "0" { parts.append("topic \(details?.info?.topic ?? entry.topic)") }
        return parts.joined(separator: " · ")
    }

    private var permissions: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("What agents can do").font(.headline)
            if entry.peer == state?.account {
                // Saved Messages: read-only by design; no sending controls.
                Label("Read only. Agents can never send, edit or delete in Saved Messages.",
                      systemImage: "lock.fill").foregroundStyle(.secondary)
            } else if let policy = entry.policyId, let current = entry.mode {
                let level = current == "directed" ? (autonomous > 0 ? "autonomous" : "directed") : "readonly"
                Picker("Sending", selection: Binding(
                    get: { level },
                    set: { value in
                        guard value != level else { return }
                        Task { await setLevel(value, current: current, policy: policy) }
                    })) {
                    Text("Read only").tag("readonly")
                    Text("Send after my approval").tag("directed")
                    Text("Autonomous").tag("autonomous")
                }
                .pickerStyle(.segmented)
                .disabled(store.busy || state?.stopped == true || !entry.visible || current == "hidden")
                Text(levelHelp(level)).font(.caption).foregroundStyle(.secondary)
                if level == "autonomous" {
                    HStack {
                        Label("Agents send on their own", systemImage: "bolt.fill").foregroundStyle(.orange)
                        Spacer()
                        Stepper("Up to \(autonomous) per hour", value: Binding(
                            get: { autonomous },
                            set: { value in Task { await store.perform("roster auto \(entry.alias) \(value)") } }
                        ), in: 1...60).fixedSize().disabled(store.busy)
                    }
                    Text("Beyond the limit, messages wait in Approvals. Stop sending halts everything.")
                        .font(.caption).foregroundStyle(.secondary)
                }
                if current == "hidden" {
                    Button("Restore read-only access") {
                        Task {
                            if !selected { await store.perform("select " + entry.id) }
                            await store.perform(prefix + "restore " + policy)
                        }
                    }.primaryGlassButton()
                }
                // The fixed one-sender trigger rule (/like, /ack, /status) is no
                // longer offered; Autonomous covers agent-driven replies. Only an
                // already active rule is still shown so it can be seen and ended.
                if selected, let state, state.pilotMode == "automatic",
                   let scope = state.reader?.first(where: { $0.id == state.selected }) {
                    AutomaticRuleView(state: state, scope: scope) { command in
                        Task { await store.perform(prefix + "policy " + command + " " + policy) }
                    }.id(policy)
                }
            } else {
                ProgressView().controlSize(.small)
            }
            Divider()
            HStack {
                Label("History agents can read", systemImage: "clock.arrow.circlepath")
                Spacer()
                Text(historyLabel(entry.days)).foregroundStyle(.secondary)
            }
            if state?.editable == true {
                HistoryPicker(days: Binding(get: { historyDraft ?? entry.days },
                                            set: { historyDraft = $0 }))
                    .disabled(store.busy || state?.restarting == true)
                if let draft = historyDraft, draft != entry.days {
                    HStack {
                        Text("Applying restarts the worker for a few seconds.")
                            .font(.caption).foregroundStyle(.secondary)
                        Spacer()
                        Button("Cancel") { historyDraft = nil }.glassButton()
                        Button("Apply") {
                            Task {
                                await store.perform("roster days \(entry.alias) \(draft)")
                                historyDraft = nil
                            }
                        }.primaryGlassButton()
                    }
                }
            }
        }
        .glassCard()
    }

    @ViewBuilder private var members: some View {
        if let list = details?.members {
            VStack(alignment: .leading, spacing: 10) {
                Text("Members").font(.headline)
                if let error = list.error {
                    Text(error).foregroundStyle(.secondary)
                }
                ForEach(list.members) { member in
                    HStack(spacing: 10) {
                        Avatar(title: member.name ?? member.user_id, photo: nil, size: 28)
                        VStack(alignment: .leading, spacing: 1) {
                            Text(member.name ?? "User \(member.user_id)")
                            if let username = member.username {
                                Text("@" + username).font(.caption).foregroundStyle(.secondary)
                            }
                        }
                        Spacer()
                        if member.role != "member" {
                            Text(member.role.capitalized).font(.caption.bold())
                                .padding(.horizontal, 8).padding(.vertical, 2)
                                .background(telegramBlue.opacity(0.15), in: Capsule())
                        }
                    }
                }
            }.frame(maxWidth: .infinity, alignment: .leading).glassCard()
        } else if details == nil {
            HStack { ProgressView().controlSize(.small); Text("Loading chat details…").foregroundStyle(.secondary) }
        }
    }

    private func activity(_ history: [DeliveryChange]) -> some View {
        // History lists every transition, newest first; show each request once.
        var seen = Set<String>()
        let latest = history.filter { seen.insert($0.action).inserted }
        return VStack(alignment: .leading, spacing: 8) {
            Text("Recent activity").font(.headline)
            ForEach(latest) { change in
                HStack {
                    Text(Date(timeIntervalSince1970: change.time), format: .dateTime.month().day().hour().minute())
                        .foregroundStyle(.secondary)
                    Text("Request #\(change.action)")
                    Spacer()
                    Text(stateLabel(change.state)).bold()
                }.font(.callout)
            }
        }.frame(maxWidth: .infinity, alignment: .leading).glassCard()
    }

    private func levelHelp(_ level: String) -> String {
        switch level {
        case "readonly": return "Agents can read but not send."
        case "directed": return "Agents draft; nothing is sent until you approve it in Approvals."
        default: return "Agents send as you without asking, within the hourly limit."
        }
    }

    private func stateLabel(_ value: String) -> String {
        switch value {
        case "instruction", "confirmation": return "Waiting for you"
        case "sent": return "Sent"
        case "expired": return "Expired"
        case "cancelled": return "Cancelled"
        case "failed": return "Failed"
        case "unknown": return "Outcome unknown"
        case "pending", "dispatching", "checking": return "Sending…"
        default: return value.capitalized
        }
    }
}

// MARK: - Add chat

/// Read only, send after approval, or autonomous with an hourly rate.
struct LevelPicker: View {
    @Binding var level: String
    @Binding var perHour: Int

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Picker("Sending", selection: $level) {
                Text("Read only").tag("readonly")
                Text("Send after my approval").tag("directed")
                Text("Autonomous").tag("autonomous")
            }
            .pickerStyle(.segmented).labelsHidden()
            if level == "autonomous" {
                Stepper("Up to \(perHour) messages per hour, no approval", value: $perHour, in: 1...60)
                Text("Agents send as you without asking, up to this rate. Stop sending halts everything.")
                    .font(.caption).foregroundStyle(.orange)
            }
        }
    }
}

/// Set the same sending level for several chats at once: one signed change
/// (one Touch ID), plus one more when an autonomous rate changes.
struct BulkPermissionsSheet: View {
    @ObservedObject var store: ReviewStore
    @Binding var isPresented: Bool
    @State private var picked = Set<String>()
    @State private var level = "readonly"
    @State private var perHour = 10
    @State private var search = ""
    @State private var confirmAutonomous = false

    private var state: Snapshot? { store.snapshot }
    private var prefix: String { state?.pilot == "offline" ? "offline " : "pilot " }
    /// Chats whose mode can change (not hidden, not Saved Messages).
    private var chats: [ReadScope] {
        (state?.reader ?? []).filter {
            $0.mode != "hidden" && $0.mode != "automatic" && $0.peer != state?.account && $0.policyId != nil &&
                (search.isEmpty || ($0.title ?? $0.alias).localizedCaseInsensitiveContains(search))
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Change several chats").font(.title.bold())
            Text("Pick chats, then choose what agents can do in all of them.").foregroundStyle(.secondary)
            TextField("Search chats", text: $search).textFieldStyle(.roundedBorder)
            List(chats) { chat in
                Button {
                    if !picked.insert(chat.id).inserted { picked.remove(chat.id) }
                } label: {
                    HStack(spacing: 10) {
                        Image(systemName: picked.contains(chat.id) ? "checkmark.square.fill" : "square")
                            .font(.title3)
                            .foregroundStyle(picked.contains(chat.id) ? telegramBlue : .secondary)
                        VStack(alignment: .leading) {
                            Text(chat.title ?? chat.alias)
                            Text(modeLabel(chat.mode, autonomous: chat.auto ?? 0))
                                .font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer()
                    }.contentShape(Rectangle())
                }.buttonStyle(.plain)
            }.frame(height: 300)
            HStack {
                Text("\(picked.count) selected").font(.caption).foregroundStyle(.secondary)
                Spacer()
                if picked.isEmpty {
                    Button("Select all shown") { picked.formUnion(chats.map(\.id)) }.buttonStyle(.link)
                } else {
                    Button("Clear") { picked.removeAll() }.buttonStyle(.link)
                }
            }
            LevelPicker(level: $level, perHour: $perHour)
            HStack {
                Button("Cancel") { isPresented = false }.keyboardShortcut(.cancelAction).glassButton()
                Spacer()
                Button("Apply to \(picked.count) chat\(picked.count == 1 ? "" : "s")") {
                    if level == "autonomous" { confirmAutonomous = true } else { apply() }
                }
                .primaryGlassButton().keyboardShortcut(.defaultAction)
                .disabled(picked.isEmpty || store.busy || state?.stopped == true)
            }
        }
        .padding(26).frame(width: 560)
        .confirmationDialog("Let agents send in \(picked.count) chats without asking?",
                            isPresented: $confirmAutonomous, titleVisibility: .visible) {
            Button("Turn on autonomous sending", role: .destructive) { apply() }
        } message: {
            Text("Up to \(perHour) messages per hour in each chat, as you, with no approval.")
        }
    }

    private func apply() {
        let chosen = chats.filter { picked.contains($0.id) }
        isPresented = false
        Task {
            let target = level == "readonly" ? "readonly" : "directed"
            // One signed mode change for every chat not already there.
            let change = chosen.filter { $0.mode != target }.compactMap { chat in
                chat.policyId.map { "\(chat.id) \($0)" }
            }
            if !change.isEmpty {
                await store.perform(prefix + "set \(target) " + change.joined(separator: " "))
            }
            // Autonomy: set the rate, or end it when moving to approval.
            let rates: [String] = level == "autonomous"
                ? chosen.map { "\($0.alias) \(perHour)" }
                : level == "directed" ? chosen.filter { ($0.auto ?? 0) > 0 }.map { "\($0.alias) 0" } : []
            if !rates.isEmpty {
                await store.perform("roster auto " + rates.joined(separator: " "))
            }
        }
    }
}

struct AddChatSheet: View {
    @ObservedObject var store: ReviewStore
    @Binding var isPresented: Bool
    @State private var chats: [DirectoryChat] = []
    @State private var loading = true
    @State private var search = ""
    @State private var picked = Set<String>()
    @State private var days = 7
    @State private var manual = false
    @State private var manualID = ""
    @State private var manualAlias = ""
    @State private var topic = "0"
    @State private var level = "readonly"
    @State private var perHour = 10

    private var filtered: [DirectoryChat] {
        let open = chats.filter { $0.alias == nil }
        return search.isEmpty ? open : open.filter { $0.title.localizedCaseInsensitiveContains(search) }
    }
    private var taken: Set<String> { Set(store.snapshot?.reader?.map(\.alias) ?? []) }

    /// Unique lowercase short names for the picked chats.
    private var plan: [(chat: DirectoryChat, alias: String)] {
        var used = taken
        return chats.filter { picked.contains($0.id) }.map { chat in
            let base = slug(chat.title)
            var alias = base
            var n = 2
            while used.contains(alias) { alias = String(base.prefix(29)) + "-\(n)"; n += 1 }
            used.insert(alias)
            return (chat, alias)
        }
    }
    private var validManual: Bool {
        !manualAlias.isEmpty && manualAlias.count <= 32 && !taken.contains(manualAlias) &&
            manualAlias.allSatisfy { ($0.isLowercase && $0.isASCII) || $0.isNumber || $0 == "-" || $0 == "_" } &&
            Int64(manualID.filter { !",_ ".contains($0) }) != nil && Int64(topic) != nil
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Add chats").font(.title.bold())
            Text("Agents can read them right away. Choose below whether they may also send.")
                .foregroundStyle(.secondary)
            if !manual {
                TextField("Search your chats", text: $search).textFieldStyle(.roundedBorder)
                Group {
                    if loading {
                        HStack { ProgressView().controlSize(.small); Text("Loading your Telegram chats…") }
                            .frame(maxWidth: .infinity, maxHeight: .infinity)
                    } else if filtered.isEmpty {
                        ContentUnavailableView("No chats found", systemImage: "magnifyingglass")
                    } else {
                        // Plain checkboxes: one click ticks or unticks a chat.
                        List(filtered) { chat in
                            Button {
                                if !picked.insert(chat.id).inserted { picked.remove(chat.id) }
                            } label: {
                                HStack(spacing: 10) {
                                    Image(systemName: picked.contains(chat.id) ? "checkmark.square.fill" : "square")
                                        .font(.title3)
                                        .foregroundStyle(picked.contains(chat.id) ? telegramBlue : .secondary)
                                    Avatar(title: chat.title, photo: nil, size: 28)
                                    VStack(alignment: .leading) {
                                        Text(chat.title)
                                        Text(chat.type.capitalized).font(.caption).foregroundStyle(.secondary)
                                    }
                                    Spacer()
                                }
                                .contentShape(Rectangle())
                            }
                            .buttonStyle(.plain)
                        }
                    }
                }.frame(height: 300)
                HStack {
                    Text(picked.isEmpty ? "Click chats to select them." :
                         "\(picked.count) selected · short names: " + plan.map(\.alias).joined(separator: ", "))
                        .font(.caption).foregroundStyle(.secondary).lineLimit(2)
                    Spacer()
                    if !picked.isEmpty {
                        Button("Clear") { picked.removeAll() }.buttonStyle(.link)
                    } else if !filtered.isEmpty {
                        Button("Select all shown") { picked.formUnion(filtered.map(\.id)) }.buttonStyle(.link)
                    }
                }
            } else {
                Form {
                    TextField("Chat ID (groups start with -100)", text: $manualID)
                    TextField("Forum topic (0 for none)", text: $topic)
                    TextField("Short name for agents", text: $manualAlias)
                }
            }
            Toggle("Enter a chat ID instead", isOn: $manual).toggleStyle(.switch)
            VStack(alignment: .leading, spacing: 6) {
                Text("History agents can read").font(.headline)
                HistoryPicker(days: $days)
            }
            VStack(alignment: .leading, spacing: 6) {
                Text("What agents can do there").font(.headline)
                LevelPicker(level: $level, perHour: $perHour)
            }
            HStack {
                Button("Cancel") { isPresented = false }.keyboardShortcut(.cancelAction).glassButton()
                Spacer()
                Button(manual ? "Add chat" : "Add \(picked.count) chat\(picked.count == 1 ? "" : "s")") {
                    var groups = [String]()
                    if manual {
                        let id = Int64(manualID.filter { !",_ ".contains($0) }) ?? 0
                        groups.append("\(manualAlias) \(id) \(Int64(topic) ?? 0) \(days)")
                    } else {
                        groups = plan.map { "\($0.alias) \($0.chat.chat_id) 0 \(days)" }
                    }
                    isPresented = false
                    let mode = level == "autonomous" ? "auto-\(perHour)" : level
                    Task { await store.perform("roster addas \(mode) " + groups.joined(separator: " ")) }
                }
                .primaryGlassButton().keyboardShortcut(.defaultAction)
                .disabled(manual ? !validManual : picked.isEmpty)
            }
        }
        .padding(26).frame(width: 560)
        .task {
            chats = (try? await store.channel.request("directory").directory) ?? []
            loading = false
            if chats.isEmpty { manual = true }
        }
    }

    private func slug(_ title: String) -> String {
        let lowered = title.lowercased().map { ($0.isLetter && $0.isASCII) || $0.isNumber ? $0 : "-" }
        let joined = String(lowered).split(separator: "-").joined(separator: "-")
        let short = String(joined.prefix(32))
        return short.isEmpty ? "chat" : short
    }
}

// MARK: - Settings

struct SettingsPane: View {
    @ObservedObject var store: ReviewStore

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                Text("Settings").font(.largeTitle.bold())
                if let state = store.snapshot {
                    VStack(alignment: .leading, spacing: 10) {
                        Text("Account").font(.headline)
                        row("Telegram account", state.account ?? "—")
                        row("Network", state.pilot == "prod" ? "Main network · real account" : state.pilot == "testdc" ? "Test network" : "Offline replay")
                        row("Worker socket", store.socket)
                    }.glassCard()
                    if state.editable == true {
                        AgentPermissionsCard(store: store, state: state)
                        SavedMessagesCard(store: store, state: state)
                    }
                    if state.pilot == "prod" || state.pilot == "testdc" || state.pilot == "offline" {
                        OwnerKeyCard(store: store)
                    }
                    VStack(alignment: .leading, spacing: 10) {
                        Text("Emergency").font(.headline)
                        HStack {
                            if state.stopped {
                                Button("Resume sending") {
                                    Task { await store.perform((state.pilot == "offline" ? "offline " : "pilot ") + "resume") }
                                }.primaryGlassButton()
                            } else {
                                Button("Stop all sending", role: .destructive) {
                                    Task { await store.perform((state.pilot == "offline" ? "offline " : "pilot ") + "stop") }
                                }.glassButton().tint(.red)
                            }
                            Button("Revoke all access", role: .destructive) {
                                Task { await store.perform("revoke all") }
                            }.glassButton().tint(.red).disabled(state.reader?.isEmpty != false)
                        }
                        Text("Stop cancels waiting drafts and blocks all sending until you resume; agents can still read. Revoke hides every chat from agents.").font(.caption).foregroundStyle(.secondary)
                    }.glassCard()
                }
            }
            .padding(28).frame(maxWidth: 820, alignment: .leading)
        }
    }

    private func row(_ label: String, _ value: String) -> some View {
        HStack {
            Text(label).foregroundStyle(.secondary)
            Spacer()
            Text(value).textSelection(.enabled).font(.callout.monospacedDigit())
        }
    }
}

// MARK: - Agent permissions

/// What agents may change: each setting Off, Ask me (a card in Approvals)
/// or Allowed. Only you can change these; agents never can.
struct AgentPermissionsCard: View {
    @ObservedObject var store: ReviewStore
    let state: Snapshot

    private struct Row { let key, title, detail: String; let maxLevel: Int }
    private let rows: [Row] = [
        Row(key: "chats", title: "Which chats they read",
            detail: "List your chats and add or remove them. New chats start read-only.", maxLevel: 2),
        Row(key: "history", title: "How much history they read",
            detail: "Widen or shorten a chat's history window, e.g. to search a month back.", maxLevel: 2),
        Row(key: "sending", title: "Whether they can send",
            detail: "Turn sending with your approval on or off for a chat. Always asks you.", maxLevel: 1),
        Row(key: "autonomous", title: "Sending without approval",
            detail: "Make a chat autonomous, up to the hourly ceiling below. Allowed only applies to chats already sending with approval.", maxLevel: 2),
        Row(key: "edit", title: "Edit your messages",
            detail: "Change the text of messages this account sent. Allowed follows each chat's sending mode; Ask me always waits for you.", maxLevel: 2),
        Row(key: "delete", title: "Delete your messages",
            detail: "Delete messages this account sent, for everyone. Allowed follows each chat's sending mode; Ask me always waits for you.", maxLevel: 2),
        Row(key: "forward", title: "Forward messages",
            detail: "Forward a message from a chat agents read into another. Allowed follows each chat's sending mode; Ask me always waits for you.", maxLevel: 2),
        Row(key: "schedule", title: "Schedule messages",
            detail: "Send a message later instead of now. Allowed follows each chat's sending mode; Ask me always waits for you.", maxLevel: 2),
        Row(key: "join", title: "Join channels and groups",
            detail: "Join by @username, link or invite link. Joining alone does not let them read it.", maxLevel: 2),
        Row(key: "groups", title: "Create groups",
            detail: "Create a new group, optionally with people from chats they read.", maxLevel: 2),
    ]
    private static let alwaysAsk: Set<String> = ["sending", "autonomous", "edit", "delete", "forward", "schedule", "join", "groups"]
    private var admin: Bool { state.agentAdmin ?? false }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("What agents can change").font(.headline)
            Toggle(isOn: Binding(
                get: { admin },
                set: { on in Task { await store.perform("roster admin " + (on ? "on" : "off")) } }
            )) {
                VStack(alignment: .leading, spacing: 2) {
                    Text("Agent is admin").font(.body.weight(.semibold))
                    Text("Agents can change which chats they read and how much history. Anything that lets them send still asks you. Agents can never change these permissions, stop or revoke.")
                        .font(.caption).foregroundStyle(.secondary)
                }
            }.toggleStyle(.switch)
            Divider()
            ForEach(rows, id: \.key) { row in
                HStack(alignment: .top, spacing: 16) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(row.title)
                        Text(row.detail).font(.caption).foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    Spacer(minLength: 12)
                    Picker(row.title, selection: Binding(
                        get: { admin ? (Self.alwaysAsk.contains(row.key) ? 1 : row.maxLevel)
                                     : min(state.permissions?[row.key] ?? 0, row.maxLevel) },
                        set: { level in Task { await store.perform("roster perm \(row.key) \(level)") } }
                    )) {
                        Text("Off").tag(0)
                        Text("Ask me").tag(1)
                        if row.maxLevel > 1 { Text("Allowed").tag(2) }
                    }
                    .labelsHidden().pickerStyle(.segmented).frame(width: row.maxLevel > 1 ? 230 : 150)
                    .disabled(admin || store.busy)
                }
            }
            Divider()
            Stepper(value: Binding(
                get: { state.ceiling ?? 10 },
                set: { value in Task { await store.perform("roster ceiling \(value)") } }
            ), in: 0...60) {
                Text("Highest autonomous rate agents may set: \(state.ceiling ?? 10) per hour")
            }.disabled(store.busy)
            Text("Ask me requests appear in Approvals and expire after 24 hours. Keep everything Off or Ask me on work accounts.")
                .font(.caption).foregroundStyle(.secondary)
        }.glassCard()
    }
}

/// Saved Messages (your own chat) is never readable unless you turn this on.
/// Read-only: agents can never send, edit or delete there, and cannot add it
/// themselves.
struct SavedMessagesCard: View {
    @ObservedObject var store: ReviewStore
    let state: Snapshot
    @State private var confirm = false

    private var entry: ReadScope? {
        guard let account = state.account else { return nil }
        return state.reader?.first { $0.peer == account }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Toggle(isOn: Binding(
                get: { entry != nil },
                set: { on in
                    if on { confirm = true }
                    else if let entry { Task { await store.perform("roster remove " + entry.alias) } }
                }
            )) {
                VStack(alignment: .leading, spacing: 2) {
                    Text("Let agents read Saved Messages").font(.body.weight(.semibold))
                    Text("Read-only, last 30 days to start (change it on its chat page). Agents can never send there or add it themselves. The worker restarts to apply.")
                        .font(.caption).foregroundStyle(.secondary)
                }
            }
            .toggleStyle(.switch)
            .disabled(store.busy || state.account == nil)
        }
        .glassCard()
        .confirmationDialog("Let agents read your Saved Messages?", isPresented: $confirm) {
            Button("Allow reading") {
                if let account = state.account {
                    Task { await store.perform("roster add saved-messages \(account) 0 30") }
                }
            }
        } message: {
            Text("Saved Messages often holds private notes, files and forwarded messages.")
        }
    }
}

/// An agent asked to change a setting; approve or reject it.
struct SettingRequestCard: View {
    @ObservedObject var store: ReviewStore
    let request: SettingRequest
    let state: Snapshot

    private var entry: ReadScope? { state.reader?.first { $0.alias == request.chat } }
    private var title: String {
        switch request.setting {
        case "add_chat": return "Read a new chat"
        case "remove_chat": return "Stop reading a chat"
        case "history_days": return "Change history window"
        case "sending": return "Change sending"
        case "join_chat": return "Join a channel or group"
        case "create_group": return "Create a group"
        default: return request.setting
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 10) {
                Image(systemName: "slider.horizontal.3").font(.title2).foregroundStyle(telegramBlue)
                VStack(alignment: .leading, spacing: 2) {
                    Text(title).font(.headline)
                    Text("Setting request #\(request.request_id) from an agent").font(.caption).foregroundStyle(.secondary)
                }
                Spacer()
            }
            switch request.setting {
            case "join_chat":
                LabeledContent("Chat", value: request.value)
            case "create_group":
                LabeledContent("Title", value: request.value)
                if let members = request.title { LabeledContent("Members", value: members) }
                // Every user the group adds: the approval signs these IDs.
                let members = request.members ?? []
                ForEach(members.indices, id: \.self) { i in
                    LabeledContent {
                        Text(verbatim: members[i].id)
                    } label: {
                        ReviewTextView(text: members[i].name ?? "Unknown user")
                    }
                    .font(.callout).textSelection(.enabled)
                }
            case "add_chat":
                LabeledContent("Chat", value: request.title ?? "Title unknown")
                LabeledContent("Alias", value: request.chat)
                LabeledContent("Details", value: request.value)
            default:
                LabeledContent("Chat", value: entry?.title ?? request.chat)
                if !request.value.isEmpty { LabeledContent("Change to", value: request.value) }
            }
            if !request.reason.isEmpty {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Agent's reason").font(.caption).foregroundStyle(.secondary)
                    ReviewTextView(text: request.reason).textSelection(.enabled)
                }
            }
            HStack {
                Button("Reject", role: .destructive) {
                    Task { await store.perform("request reject " + request.request_id) }
                }.glassButton()
                Spacer()
                Button { Task { await approve() } } label: {
                    Label("Approve", systemImage: "checkmark.seal.fill").padding(.horizontal, 8)
                }.primaryGlassButton()
            }.disabled(store.busy)
        }.glassCard(cornerRadius: 22)
    }

    /// Sending modes are your own policy changes, made here before the
    /// request is marked approved; the worker applies the rest itself.
    private func approve() async {
        if !request.applied_by_worker, request.setting == "sending", let entry {
            if store.snapshot?.selected != entry.id { await store.perform("select " + entry.id) }
            guard let s = store.snapshot, let policy = s.policyId, let current = s.pilotMode else { return }
            let prefix = s.pilot == "offline" ? "offline " : "pilot "
            switch request.mode {
            case "off":
                if (entry.auto ?? 0) > 0 { await store.perform("roster auto \(request.chat) 0") }
                if current != "readonly" { await store.perform(prefix + "policy readonly " + policy) }
            case "approval":
                if current != "directed" { await store.perform(prefix + "policy directed " + policy) }
            case "autonomous":
                if current != "directed" { await store.perform(prefix + "policy directed " + policy) }
                await store.perform("roster auto \(request.chat) \(request.per_hour ?? 0)")
            default: return
            }
        }
        await store.perform("request approve " + request.request_id + (request.digest.map { " " + $0 } ?? ""))
    }
}

/// Replace the owner key with a fingerprint-only one. Your Mac password then
/// no longer approves anything, so a program that can type cannot either.
struct OwnerKeyCard: View {
    @ObservedObject var store: ReviewStore
    @State private var confirm = false

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Owner key").font(.headline)
            Text("Approvals and setting changes are signed with a key in this Mac's Secure Enclave. Replace it with a fingerprint-only key so your password can no longer approve anything. You will touch the sensor twice: once for the new key, once to authorize the change. If you later add or remove a fingerprint, replace the key again.")
                .font(.callout).foregroundStyle(.secondary)
            Button("Replace with fingerprint-only key…") { confirm = true }
                .glassButton().disabled(store.busy)
        }
        .glassCard()
        .confirmationDialog("Replace the owner key?", isPresented: $confirm) {
            Button("Replace key") { Task { await store.rotateKey() } }
        } message: {
            Text("The current key stops working. The worker restarts and the panel reconnects with the new key.")
        }
    }
}
