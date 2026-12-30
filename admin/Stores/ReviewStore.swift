import SwiftUI
import LocalAuthentication

@MainActor
final class ReviewStore: ObservableObject {
    let channel = OwnerChannel()
    @Published var snapshot: Snapshot?
    @Published var socket = ""
    @Published var status = "Connecting…"
    @Published var busy = false
    @Published private(set) var canReconnect = false
    private let attached = CommandLine.arguments.contains {
        ["--attach-simulation", "--attach-reader", "--attach-pilot"].contains($0)
    }
    private var uncertainDecision = false
    private var started = false
    private var generation = 0
    /// A change that restarts the worker (chat list, history window) drops
    /// the connection on purpose; reconnect by itself instead of stopping.
    private var expectRestart = false

    func monitor() async {
        guard !started else { return }
        started = true
        await connect()
        while !Task.isCancelled {
            do { try await Task.sleep(for: .seconds(1)) } catch { return }
            guard snapshot != nil, !busy else { continue }
            let epoch = generation
            do {
                let next = try await channel.request("list")
                if epoch == generation { snapshot = next }
            } catch {
                guard epoch == generation else { continue }
                if expectRestart {
                    expectRestart = false
                    await disconnect("Worker restarting to apply your change…")
                    for _ in 0..<15 {
                        do { try await Task.sleep(for: .seconds(2)) } catch { return }
                        guard snapshot == nil else { break }
                        await connect()
                        if snapshot != nil { status = "Change applied. Reconnected."; break }
                    }
                } else {
                    await disconnect("Disconnected. Verify access again.")
                }
            }
        }
    }

    private func disconnect(_ reason: String) async {
        generation += 1
        snapshot = nil
        status = reason
        await channel.close()
        busy = false
        canReconnect = attached
    }

    private func connect() async {
        canReconnect = false
        busy = true
        status = "Connecting…"
        do {
            socket = try await channel.start()
            snapshot = try await channel.request("list")
            status = uncertainDecision ? "Reconnected. Check the previous decision before retrying." : "Connected"
            busy = false
        } catch {
            await disconnect(attached ? "Disconnected. Verify the worker and owner key." : "Simulation unavailable. Reopen the app.")
        }
    }

    func reconnect() async {
        guard canReconnect, !busy, snapshot == nil else { return }
        await connect()
    }

    /// Replace the owner key with a fingerprint-only one (two Touch IDs).
    func rotateKey() async {
        guard snapshot != nil, !busy else { return }
        generation += 1
        let epoch = generation
        busy = true
        defer { if epoch == generation { busy = false } }
        do {
            let response = try await channel.rotateKey()
            guard epoch == generation else { return }
            snapshot = response
            if response.accepted {
                expectRestart = response.restarting == true
                status = "Owner key replaced. Only the new key works now."
            } else {
                status = response.error.map { "Not changed: " + $0 } ?? "Key not replaced"
            }
        } catch PersistentOwner.Failure.outcomeUnknown {
            guard epoch == generation else { return }
            status = "Key change outcome unknown: the worker did not answer. Reconnect; the app keeps whichever key the worker accepts."
        } catch {
            guard epoch == generation else { return }
            status = "Key not replaced: authentication cancelled or unavailable"
        }
    }

    func perform(_ command: String, proposal: Proposal? = nil) async {
        let emergency = ["stop", "pilot stop", "offline stop", "revoke all"].contains(command)
        guard snapshot != nil, !busy || emergency else { return }
        generation += 1
        let epoch = generation
        busy = true
        defer { if epoch == generation { busy = false } }
        if snapshot?.nonce == nil && (command.hasPrefix("policy ") || (proposal != nil && command != "reject")) {
            let context = LAContext()
            context.touchIDAuthenticationAllowableReuseDuration = 0
            let reason = proposal.map { "\($0.button) for group \($0.peer), request \($0.action)" } ?? "Change Telegram simulation permissions"
            do {
                guard try await context.evaluatePolicy(.deviceOwnerAuthentication,
                    localizedReason: reason) else { return }
            } catch {
                if epoch == generation { status = "Authentication cancelled or unavailable" }
                return
            }
        }
        guard epoch == generation else { return }
        do {
            let response = try await channel.request(command + (proposal.map { " " + $0.id } ?? ""))
            guard epoch == generation else { return }
            snapshot = response
            if response.restarting == true { expectRestart = true }
            status = response.accepted
                ? (response.restarting == true ? "Applying… the worker restarts and reconnects." : "Decision recorded")
                : response.error.map { "Not changed: " + $0 } ?? "Request expired or changed"
        } catch PersistentOwner.Failure.authentication {
            guard epoch == generation else { return }
            status = "Authentication cancelled or unavailable"
        } catch {
            guard epoch == generation else { return }
            uncertainDecision = true
            await disconnect("Connection lost. Decision status unknown.")
        }
    }
}

struct OwnerStatus: View {
    @ObservedObject var store: ReviewStore

    var body: some View {
        HStack {
            Text(store.status)
            if store.canReconnect {
                Button("Reconnect") { Task { await store.reconnect() } }
            }
        }
    }
}
