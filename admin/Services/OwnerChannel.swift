import Foundation
import Darwin
import os

/// Control Panel diagnostics in the unified log (subsystem local.tgk.review):
/// `log show --last 1h --predicate 'subsystem == "local.tgk.review"'`.
/// Verbs and outcomes only, never message text, keys or signatures.
let ownerLog = Logger(subsystem: "local.tgk.review", category: "owner")

/// First word or two of an owner command, without its arguments.
func commandVerb(_ command: String) -> String {
    let words = command.split(separator: " ", maxSplits: 2).map(String.init)
    guard let first = words.first else { return "" }
    if words.count > 1, words[1].count <= 16, !words[1].allSatisfy(\.isNumber) {
        return first + " " + words[1]
    }
    return first
}

actor OwnerChannel {
    private var persistent: PersistentOwner?
    private let worker = Process()
    private let input = Pipe()
    private let output = Pipe()
    private var directory: URL?
    private var buffer = Data()
    private var keyPath: String?

    private func line() throws -> Data {
        while true {
            if let i = buffer.firstIndex(of: 10) {
                let bytes = Data(buffer[..<i])
                buffer.removeSubrange(...i)
                return bytes
            }
            var descriptor = pollfd(fd: output.fileHandleForReading.fileDescriptor, events: Int16(POLLIN), revents: 0)
            guard buffer.count < 2_000_000, poll(&descriptor, 1, 3000) > 0 else {
                throw CocoaError(.fileReadCorruptFile)
            }
            var bytes = [UInt8](repeating: 0, count: 16384)
            let count = Darwin.read(descriptor.fd, &bytes, bytes.count)
            guard count > 0 else { throw CocoaError(.fileReadCorruptFile) }
            buffer.append(contentsOf: bytes.prefix(count))
        }
    }

    func start() throws -> String {
        let arguments = CommandLine.arguments
        if let i = arguments.firstIndex(where: { $0 == "--attach-simulation" || $0 == "--attach-reader" || $0 == "--attach-pilot" }) {
            guard arguments.count == i+3 || arguments.count == i+4,
                  let requirement = WorkerPins.requirements[arguments[i]] else { throw PersistentOwner.Failure.invalid }
            // Optional fourth argument: the worker's macOS UID when it runs as a separate user.
            var service = geteuid()
            if arguments.count == i+4 {
                guard let value = uid_t(arguments[i+3]), value != 0 else { throw PersistentOwner.Failure.invalid }
                service = value
            }
            keyPath = arguments[i+2]
            persistent = try Self.open(socketPath: arguments[i+1], keyPath: arguments[i+2],
                                       requirement: requirement, service: service)
            let snapshot = try persistent?.request("list")
            let expected = snapshot?.pilot != nil ? "--attach-pilot" :
                snapshot?.reader != nil ? "--attach-reader" : "--attach-simulation"
            guard arguments[i] == expected else {
                throw PersistentOwner.Failure.invalid
            }
            return arguments[i+1]
        }
        let folder = URL(fileURLWithPath: "/private/tmp/tgk-" + UUID().uuidString)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: false,
                                                 attributes: [.posixPermissions: 0o700])
        directory = folder
        let path = folder.appendingPathComponent("review.sock").path
        guard let binary = Bundle.main.executableURL else { throw CocoaError(.fileNoSuchFile) }
        worker.executableURL = binary.deletingLastPathComponent().appendingPathComponent("tgkd")
        worker.arguments = ["--owner-simulation", path]
        worker.standardInput = input
        worker.standardOutput = output
        worker.environment = ["PATH": "/usr/bin:/bin"]
        try worker.run()
        guard try line() == Data("ready".utf8) else { throw CocoaError(.fileReadCorruptFile) }
        return path
    }

    /// Connect with the owner key. If the worker refuses it and a key change
    /// left a new key in KEY.next (its reply was lost, or the app quit before
    /// swapping the files), the worker may already accept only the new key:
    /// try it, and keep it as the owner key once the worker accepts it. A key
    /// the worker accepts is one the current key authorized, so a planted
    /// file gains nothing.
    private static func open(socketPath: String, keyPath: String, requirement: String,
                             service: uid_t) throws -> PersistentOwner {
        do {
            let owner = try PersistentOwner(socketPath: socketPath, keyPath: keyPath,
                                            requirement: requirement, service: service)
            ownerLog.notice("connected to the worker")
            return owner
        } catch PersistentOwner.Failure.authentication {
            ownerLog.notice("connect: Touch ID cancelled or unavailable")
            throw PersistentOwner.Failure.authentication // Touch ID cancelled: no second prompt
        } catch {
            ownerLog.error("connect failed: \(String(describing: error), privacy: .public)")
            let next = keyPath + ".next"
            guard FileManager.default.fileExists(atPath: next),
                  let owner = try? PersistentOwner(socketPath: socketPath, keyPath: next,
                                                   requirement: requirement, service: service)
            else { throw error }
            guard Darwin.rename(next, keyPath) == 0 else { throw PersistentOwner.Failure.invalid }
            ownerLog.notice("connected with the pending new key; it is now the owner key")
            return owner
        }
    }

    func request(_ command: String) throws -> Snapshot {
        let verb = commandVerb(command)
        let polling = ["list", "select", "preview", "details", "sticker", "directory"].contains(verb)
        let start = ContinuousClock.now
        do {
            let snapshot = try requestInner(command)
            let ms = Int((ContinuousClock.now - start) / .milliseconds(1))
            if !polling || !snapshot.accepted || ms > 1000 {
                ownerLog.notice("command \(verb, privacy: .public) accepted=\(snapshot.accepted, privacy: .public) ms=\(ms, privacy: .public) error=\(snapshot.error ?? "", privacy: .public)")
            }
            return snapshot
        } catch {
            ownerLog.error("command \(verb, privacy: .public) failed: \(String(describing: error), privacy: .public)")
            throw error
        }
    }

    private func requestInner(_ command: String) throws -> Snapshot {
        if let persistent { return try persistent.request(command) }
        guard worker.isRunning else { throw CocoaError(.fileReadUnknown) }
        try input.fileHandleForWriting.write(contentsOf: Data((command + "\n").utf8))
        return try JSONDecoder().decode(Snapshot.self, from: line())
    }

    /// Replace the owner key with a new fingerprint-only Secure Enclave key:
    /// create it beside the current one, prove it (Touch ID with the new
    /// key), authorize the change (Touch ID with the current key), then
    /// swap the files. The worker restarts and accepts only the new key.
    func rotateKey() throws -> Snapshot {
        guard let persistent, let keyPath else { throw PersistentOwner.Failure.invalid }
        let next = keyPath + ".next"
        Darwin.unlink(next)
        _ = try PersistentOwner.enroll(next)
        let (pub, proof) = try PersistentOwner.rotationProof(next)
        let snapshot: Snapshot
        do {
            snapshot = try persistent.request("owner rotate \(pub) \(proof)")
        } catch PersistentOwner.Failure.authentication {
            // Touch ID cancelled before anything was sent: nothing changed.
            Darwin.unlink(next)
            throw PersistentOwner.Failure.authentication
        } catch {
            ownerLog.error("key change: no answer from the worker, outcome unknown")
            // The worker may have saved the change before the reply was lost.
            // Keep the new key: the next connection tries it (see `open`).
            throw PersistentOwner.Failure.outcomeUnknown
        }
        guard snapshot.accepted else {
            Darwin.unlink(next)
            return snapshot
        }
        // The old key no longer signs anything the worker accepts.
        guard Darwin.rename(next, keyPath) == 0 else { throw PersistentOwner.Failure.invalid }
        return snapshot
    }

    func close() {
        if persistent != nil {
            persistent = nil
            return
        }
        try? input.fileHandleForWriting.close()
        if worker.isRunning { worker.terminate(); worker.waitUntilExit() }
        if let directory {
            try? FileManager.default.removeItem(at: directory)
            self.directory = nil
        }
    }
}
