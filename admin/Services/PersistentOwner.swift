import Foundation
import Darwin
import CryptoKit
import Security

private extension Data {
    var hexadecimal: String { map { String(format: "%02x", $0) }.joined() }
}

// This transport never launches a daemon or takes ownership of its state directory.
final class PersistentOwner {
    enum Failure: Error { case invalid, disconnected, authentication, outcomeUnknown }
    #if TG_OWNER_FIXTURE
    typealias Key = P256.Signing.PrivateKey
    #else
    typealias Key = SecureEnclave.P256.Signing.PrivateKey
    #endif
    private let key: Key
    private let handle: FileHandle
    private var nonce = ""

    private static func noExtendedACL(_ fd: Int32) -> Bool {
        if let acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED) {
            acl_free(UnsafeMutableRawPointer(acl))
            return false
        }
        return errno == ENOENT
    }

    // Open relative to the directory we checked. A pathname lookup after
    // validation could follow a replacement directory.
    private static func keyFile(_ path: String, creating: Bool) throws -> FileHandle {
        guard path.hasPrefix("/"), !path.utf8.contains(0),
              let separator = path.lastIndex(of: "/") else { throw Failure.invalid }
        let name = String(path[path.index(after: separator)...])
        guard !name.isEmpty, name != ".", name != ".." else { throw Failure.invalid }
        let parent = String(path[..<separator])
        guard !parent.hasSuffix("/") else { throw Failure.invalid }
        let directory = Darwin.open(parent, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
        guard directory >= 0 else { throw Failure.invalid }
        defer { Darwin.close(directory) }
        var info = stat()
        guard fstat(directory, &info) == 0, info.st_uid == geteuid(),
              info.st_mode & 0o7777 == 0o700, noExtendedACL(directory) else {
            throw Failure.invalid
        }
        let access = creating ? O_WRONLY | O_CREAT | O_EXCL : O_RDONLY
        let fd = openat(directory, name, access | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, mode_t(0o600))
        guard fd >= 0 else { throw Failure.invalid }
        guard fstat(fd, &info) == 0, info.st_mode & S_IFMT == S_IFREG,
              info.st_uid == geteuid(), info.st_nlink == 1, info.st_mode & 0o7777 == 0o600,
              noExtendedACL(fd), creating ? info.st_size == 0 : (1...4096).contains(info.st_size)
        else {
            Darwin.close(fd)
            throw Failure.invalid
        }
        return FileHandle(fileDescriptor: fd, closeOnDealloc: true)
    }

    static func enroll(_ path: String) throws -> String {
        #if TG_OWNER_FIXTURE
        let key = Key()
        let blob = key.rawRepresentation
        #else
        guard SecureEnclave.isAvailable, let access = SecAccessControlCreateWithFlags(
            nil, kSecAttrAccessibleWhenUnlockedThisDeviceOnly, [.privateKeyUsage, .biometryCurrentSet], nil
        ) else { throw Failure.authentication }
        let key = try Key(accessControl: access)
        let blob = key.dataRepresentation
        #endif
        let destination = try keyFile(path, creating: true)
        try destination.write(contentsOf: blob)
        try destination.synchronize()
        try destination.close()
        return key.publicKey.x963Representation.hexadecimal
    }

    /// Key rotation: the key at `path` signs its own public key, proving
    /// possession. The current key then authorizes `owner rotate PUB SIG`.
    static func rotationProof(_ path: String) throws -> (pub: String, proof: String) {
        let input = try keyFile(path, creating: false)
        guard let bytes = try input.read(upToCount: 4097), (1...4096).contains(bytes.count) else {
            throw Failure.invalid
        }
        try input.close()
        #if TG_OWNER_FIXTURE
        let key = try Key(rawRepresentation: bytes)
        #else
        let key = try Key(dataRepresentation: bytes)
        #endif
        let pub = key.publicKey.x963Representation.hexadecimal
        do {
            let sig = try key.signature(for: Data("tgk.owner.rotate.v1\n\(pub)".utf8))
            return (pub, sig.derRepresentation.hexadecimal)
        } catch { throw Failure.authentication }
    }

    private static func verifyWorker(_ fd: Int32, requirement: String) throws {
        var token = audit_token_t()
        var length = socklen_t(MemoryLayout.size(ofValue: token))
        guard getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &token, &length) == 0,
              length == MemoryLayout.size(ofValue: token) else { throw Failure.authentication }
        let audit = withUnsafeBytes(of: token) { Data($0) }
        let attributes = [kSecGuestAttributeAudit as String: audit] as CFDictionary
        var code: SecCode?
        var expected: SecRequirement?
        let flags = SecCSFlags(rawValue: 0)
        guard SecCodeCopyGuestWithAttributes(nil, attributes, flags, &code) == errSecSuccess,
              let code,
              SecRequirementCreateWithString(requirement as CFString, flags, &expected) == errSecSuccess,
              let expected,
              SecCodeCheckValidity(code, flags, expected) == errSecSuccess else {
            throw Failure.authentication
        }
    }

    init(socketPath: String, keyPath: String, requirement: String, service: uid_t = geteuid()) throws {
        let input = try Self.keyFile(keyPath, creating: false)
        guard let bytes = try input.read(upToCount: 4097), (1...4096).contains(bytes.count),
              try input.seekToEnd() == UInt64(bytes.count) else {
            throw Failure.invalid
        }
        try input.close()
        #if TG_OWNER_FIXTURE
        key = try Key(rawRepresentation: bytes)
        #else
        key = try Key(dataRepresentation: bytes)
        #endif
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { throw Failure.disconnected }
        handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        var one: Int32 = 1
        var timeout = timeval(tv_sec: 5, tv_usec: 0)
        guard setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, 4) == 0,
              setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.size)) == 0,
              setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.size)) == 0
        else { throw Failure.disconnected }
        var address = sockaddr_un()
        address.sun_family = sa_family_t(AF_UNIX)
        let endpoint = socketPath + ".owner"
        let path = endpoint.utf8CString
        var before = stat()
        guard socketPath.hasPrefix("/"), !socketPath.utf8.contains(0),
              path.count <= MemoryLayout.size(ofValue: address.sun_path),
              lstat(endpoint, &before) == 0, before.st_mode & S_IFMT == S_IFSOCK,
              before.st_uid == service, before.st_nlink == 1 else {
            throw Failure.invalid
        }
        withUnsafeMutableBytes(of: &address.sun_path) { ptr in
            path.withUnsafeBytes { ptr.copyBytes(from: $0) }
        }
        let connected = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        var uid: uid_t = 0
        var gid: gid_t = 0
        var after = stat()
        guard connected == 0, getpeereid(fd, &uid, &gid) == 0, uid == service,
              lstat(endpoint, &after) == 0, after.st_dev == before.st_dev,
              after.st_ino == before.st_ino, after.st_mode == before.st_mode,
              after.st_uid == uid, after.st_nlink == 1 else {
            throw Failure.disconnected
        }
        try Self.verifyWorker(fd, requirement: requirement)
        nonce = String(decoding: try receive(), as: UTF8.self)
        try send(signature("open"))
        _ = try request("list")
    }

    private func signature(_ command: String) throws -> String {
        guard nonce.utf8.count == 64, nonce.utf8.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }) else {
            throw Failure.invalid
        }
        let payload = Data("tgk.owner.v1\n\(nonce)\n\(command)".utf8)
        do { return try key.signature(for: payload).derRepresentation.hexadecimal }
        catch { throw Failure.authentication }
    }

    private func send(_ value: String) throws {
        let bytes = Data(value.utf8)
        guard (1...65536).contains(bytes.count) else { throw Failure.invalid } // matches owner_server.hpp
        var length = UInt32(bytes.count).bigEndian
        var data = withUnsafeBytes(of: &length) { Data($0) }
        data.append(bytes)
        try handle.write(contentsOf: data)
    }

    private func receive() throws -> Data {
        func readExactly(_ count: Int) throws -> Data {
            var result = Data()
            while result.count < count {
                guard let data = try handle.read(upToCount: count - result.count), !data.isEmpty else {
                    throw Failure.disconnected
                }
                result.append(data)
            }
            return result
        }
        let count = try readExactly(4).reduce(0) { $0 * 256 + Int($1) }
        guard (1...2097152).contains(count) else { throw Failure.invalid }
        return try readExactly(count)
    }

    func request(_ command: String) throws -> Snapshot {
        // Read-only queries inside the signed session; changes are signed.
        if command == "list" || command == "directory" || command.hasPrefix("select ") ||
            command.hasPrefix("preview ") || command.hasPrefix("details ") ||
            command.hasPrefix("sticker ") {
            try send(command)
        } else {
            try send(signature(command) + ":" + command)
        }
        let snapshot = try JSONDecoder().decode(Snapshot.self, from: receive())
        guard let next = snapshot.nonce else { throw Failure.invalid }
        nonce = next
        return snapshot
    }
}
