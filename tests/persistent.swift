import Foundation
@main struct TestOwner {
    static func main() async {
        umask(0o077)
        let argv = CommandLine.arguments
        do {
            if argv[1] == "rotate-proof" {
                let (pub, proof) = try PersistentOwner.rotationProof(argv[2])
                print(pub + " " + proof)
                return
            }
            if argv[1] == "enroll" {
                print(try PersistentOwner.enroll(argv[2]))
                return
            }
            let channel = OwnerChannel()
            _ = try await channel.start()
            var snapshot = try await channel.request(argv[1])
            if let separator = argv.firstIndex(of: "--then"), separator + 1 < argv.count {
                guard snapshot.accepted else { exit(1) }
                snapshot = try await channel.request(argv[separator + 1])
            }
            print(String(decoding: try JSONEncoder().encode(snapshot), as: UTF8.self))
            await channel.close()
        } catch { exit(1) }
    }
}
