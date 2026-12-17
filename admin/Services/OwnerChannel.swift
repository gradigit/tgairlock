import Foundation
import Darwin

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
            persistent = try PersistentOwner(socketPath: arguments[i+1], keyPath: arguments[i+2],
                                             requirement: requirement, service: service)
            let snapshot = try persistent?.request("list")
            let expected = snapshot?.pilot != nil ? "--attach-pilot" :
                snapshot?.reader != nil ? "--attach-reader" : "--attach-simulation"
            guard arguments[i] == expected else {
                throw PersistentOwner.Failure.invalid
            }
            return arguments[i+1]
        }
        let folder = URL(fileURLWithPath: "/private/tmp/tgairlock-" + UUID().uuidString)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: false,
                                                 attributes: [.posixPermissions: 0o700])
        directory = folder
        let path = folder.appendingPathComponent("review.sock").path
        guard let binary = Bundle.main.executableURL else { throw CocoaError(.fileNoSuchFile) }
        worker.executableURL = binary.deletingLastPathComponent().appendingPathComponent("tgairlockd")
        worker.arguments = ["--owner-simulation", path]
        worker.standardInput = input
        worker.standardOutput = output
        worker.environment = ["PATH": "/usr/bin:/bin"]
        try worker.run()
        guard try line() == Data("ready".utf8) else { throw CocoaError(.fileReadCorruptFile) }
        return path
    }

    func request(_ command: String) throws -> Snapshot {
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
        let snapshot = try persistent.request("owner rotate \(pub) \(proof)")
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
