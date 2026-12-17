#if TG_OWNER_FIXTURE
import SwiftUI
import AppKit

/// Offline QA driver for the owner app (only in fixture builds). It performs
/// the same signed decisions a person would and then quits.
@MainActor enum FixtureVerification {
    private static func decision(_ item: Proposal, directed: Bool) -> String {
        (directed ? "submit" : item.stage) + (item.fileName == nil ? "" : "file")
    }

    private static func changeMode(_ store: ReviewStore, _ value: String, policy: String) async {
        await store.perform("offline policy " + value + " " + policy)
    }

    private static func captureReview() async throws {
        guard let window = NSApp.windows.first(where: { $0.title == "tgairlock Control Panel" }),
              let view = window.contentView else { throw CocoaError(.fileReadUnknown) }
        let directory = Bundle.main.bundleURL.deletingLastPathComponent()
        let initial = window.frame
        defer { window.setFrame(initial, display: true) }
        for height in [600, 940] {
            window.setContentSize(NSSize(width: 900, height: height))
            try await Task.sleep(for: .milliseconds(400))
            let bounds = view.bounds
            guard let bitmap = view.bitmapImageRepForCachingDisplay(in: bounds) else {
                throw CocoaError(.fileWriteUnknown)
            }
            view.cacheDisplay(in: bounds, to: bitmap)
            guard let png = bitmap.representation(using: .png, properties: [:]) else {
                throw CocoaError(.fileWriteUnknown)
            }
            try png.write(to: directory.appendingPathComponent("pilot-\(height).png"), options: .withoutOverwriting)
        }
    }

    static func run(store: ReviewStore) async {
        guard CommandLine.arguments.contains("--verify") else { return }
        for _ in 0..<100 {
            if CommandLine.arguments.contains("--verify-busy-stop") {
                if let state = store.snapshot, state.pilot == "offline", state.account == "1",
                   state.reader?.map(\.alias) == ["approved", "sibling", "other"] {
                    store.busy = true
                    await store.perform("offline stop")
                    break
                }
            } else if CommandLine.arguments.contains("--verify-sibling") {
                if let state = store.snapshot, state.pilot == "offline", state.account == "1",
                   state.reader?.map(\.alias) == ["approved", "sibling", "other"] {
                    await store.perform("select 2")
                    guard let next = store.snapshot, next.selected == "2", next.pilotMode == "directed",
                          let item = next.items.first, item.peer == "-3", item.topic == 5,
                          item.action == "501", item.text == "QA sample", item.operation == "send",
                          item.fileName == nil, !item.confirmation else { break }
                    await store.perform("offline submit", proposal: item)
                    break
                }
            } else if CommandLine.arguments.contains("--verify-directed") || CommandLine.arguments.contains("--verify-rule") {
                if let state = store.snapshot, state.pilot == "offline", state.account == "1",
                   state.reader?.first?.peer == "-3", state.reader?.first?.topic == "4",
                   state.pilotMode == "confirmed", state.items.isEmpty, let policy = state.policyId {
                    await changeMode(store, CommandLine.arguments.contains("--verify-rule") ? "like 42" : "directed", policy: policy)
                    break
                }
            } else if let state = store.snapshot, state.pilot == "offline", state.account == "1",
               let item = state.items.first, item.text == (item.reaction ? "👍" : "QA sample"), item.peer == "-3",
               item.action == "501", !item.confirmation {
                if item.reaction {
                    guard item.replyContext == "original", item.target == "17", item.format == "" else { break }
                }
                if item.reply {
                    guard item.replyContext == "original", item.target == "17", item.format == "bold:0:2" else { break }
                }
                if item.fileName != nil {
                    guard let page = try? await store.channel.request("preview " + item.id + " 0").preview,
                          page.id == item.id, let prefix = item.prefixHex, page.hex.hasPrefix(prefix),
                          item.digest?.count == 64, item.media == "photo" || item.media == "document" else { break }
                }
                if CommandLine.arguments.contains("--verify-window") {
                    guard item.fileName == "sample.bin", item.media == "document" else { break }
                    do { try await captureReview() } catch { break }
                }
                await store.perform("offline " + decision(item, directed: state.pilotMode == "directed"), proposal: item)
                if let next = store.snapshot?.items.first, next.id == item.id, next.confirmation {
                    await store.perform("offline confirm" + (next.fileName == nil ? "" : "file"), proposal: next)
                }
                break
            }
            try? await Task.sleep(for: .milliseconds(100))
        }
        NSApplication.shared.terminate(nil)
    }
}
#endif
