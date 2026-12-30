import SwiftUI

struct ProposalView: View {
    let item: Proposal
    @ObservedObject var store: ReviewStore
    var body: some View {
        Group {
            Text("Support").font(.largeTitle.bold())
            Text("Account 1   ·   Agent 2   ·   Group \(item.peer)   ·   Topic 4").foregroundStyle(.secondary)
            Text(item.reaction ? "Reaction to #\(item.target)" : item.reply ? "Reply to #\(item.target)" : "New message")
            ScrollView {
                VStack(alignment: .leading, spacing: 12) {
                    if let context = item.replyContext {
                        Text("Original message").font(.caption).foregroundStyle(.secondary)
                        ReviewTextView(text: context).foregroundStyle(.secondary)
                        Divider()
                        Text(item.reaction ? "Your reaction" : "Your reply").font(.headline)
                    }
                    ReviewTextView(text: item.text)
                    if let format = item.format, !format.isEmpty {
                        Text(verbatim: "Formatting (style:start:length) " + format).font(.caption.monospaced())
                    }
                    AttachmentReview(item: item, channel: store.channel)
                }
                .textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading).padding()
            }.background(.quaternary, in: RoundedRectangle(cornerRadius: 10))
            Text("Expires in \(item.remaining)s   ·   Request #\(item.action)").monospacedDigit()
            HStack {
                Button("Reject", role: .destructive) { Task { await store.perform("reject", proposal: item) } }
                Spacer()
                Button(item.button) { Task { await store.perform(item.stage, proposal: item) } }
                    .buttonStyle(.borderedProminent)
            }
        }.disabled(store.busy)
    }
}

struct AttachmentReview: View {
    let item: Proposal
    let channel: OwnerChannel
    @State private var inspecting = false

    /// What Telegram will send it as: a voice note or video must not look
    /// like a document.
    private var mediaName: String {
        switch item.media {
        case "photo": return "Photo"
        case "video": return "Video"
        case "voice": return "Voice message"
        case "audio": return "Audio"
        case "animation": return "Animation (GIF)"
        case "document", nil: return "Document"
        case let other?: return "Unrecognized type: " + other
        }
    }

    var body: some View {
        if let file = item.fileName, let size = item.byteCount,
           let digest = item.digest, let prefix = item.prefixHex {
            Divider()
            Label { ReviewTextView(text: file) } icon: { Image(systemName: "paperclip") }
                .font(.headline)
            Text("\(mediaName) · \(size) bytes")
            Text(item.media == "photo" ? "Photos may contain private metadata. Telegram may recompress them." : "Documents may contain private metadata.")
                .foregroundStyle(.secondary)
            Text("SHA-256").foregroundStyle(.secondary)
            Text(verbatim: digest).font(.caption.monospaced())
            Button(inspecting ? "Hide attachment bytes" : "Inspect attachment bytes") {
                inspecting.toggle()
            }.buttonStyle(.link)
            if inspecting {
                AttachmentInspector(channel: channel, id: item.id, size: size, prefix: prefix).id(item.id)
            }
        }
    }
}

private struct AttachmentInspector: View {
    let channel: OwnerChannel
    let id: String
    let size: Int
    let prefix: String
    @State private var offset = 0
    @State private var content = ""
    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Bytes \(offset + 1)–\(min(size, offset + 4096))").monospacedDigit()
                Spacer()
                Button("Previous") { offset -= 4096 }.disabled(offset == 0)
                Button("Next") { offset += 4096 }.disabled(offset + 4096 >= size)
            }
            Text("Offset · Hex · Printable ASCII").font(.caption).foregroundStyle(.secondary)
            ScrollView([.horizontal, .vertical]) {
                Text(verbatim: content).font(.caption.monospaced()).fixedSize()
            }.frame(maxWidth: .infinity, alignment: .leading).frame(height: 145).id(offset)
        }
        .task(id: offset) {
            let start = offset
            content = "Loading…"
            let response = try? await channel.request("preview \(id) \(start)")
            guard !Task.isCancelled, offset == start else { return }
            guard response?.accepted == true, let page = response?.preview,
                  page.id == id, page.offset == start,
                  page.hex.utf8.count == 2 * min(size - start, 4096),
                  start != 0 || page.hex.hasPrefix(prefix) else {
                content = "Preview unavailable"
                return
            }
            content = page.dump
        }
    }
}
