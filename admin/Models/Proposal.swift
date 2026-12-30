import Foundation

struct Proposal: Identifiable, Codable, Sendable {
    let id: String
    let peer: String
    let topic: UInt64?
    let action: String
    let operation: String
    let text: String
    let format: String?
    let target: String
    let replyContext: String?
    let stage: String
    let remaining: Int
    let media: String?
    let fileName: String?
    let byteCount: Int?
    let digest: String?
    let prefixHex: String?
    /// Emoji of a sticker (the worker chose the sticker from its catalog).
    let sticker: String?
    /// Unix seconds when a scheduled message goes out.
    let scheduleAt: Int?
    /// Title of the chat a forwarded message comes from.
    let sourceChat: String?

    var confirmation: Bool { stage == "confirm" }
    var reply: Bool { operation == "reply" }
    var reaction: Bool { operation == "react" }
    var edit: Bool { operation == "edit" }
    var deletion: Bool { operation == "delete" }
    var forward: Bool { operation == "forward" }
    /// The proposal acts on an existing message the owner must see.
    var hasTarget: Bool { reply || reaction || edit || deletion || forward }
    var button: String {
        if reaction { return confirmation ? "Confirm simulated reaction" : "Authorize simulated reaction" }
        if confirmation { return "Confirm simulated send" }
        return reply && fileName == nil ? "Authorize simulated reply" : "Authorize draft"
    }
}

struct DeliveryChange: Identifiable, Codable, Sendable {
    let id: UInt64
    let time: TimeInterval
    let action: String
    let state: String
    let receipt: String
}

struct Snapshot: Codable, Sendable {
    let accepted: Bool
    let stopped: Bool
    let items: [Proposal]
    let policies: [ChatPolicy]
    let preview: AttachmentPage?
    let nonce: String?
    let reader: [ReadScope]?
    let pilot: String?
    let selected: String?
    let pilotMode: String?
    let policyId: String?
    let automaticSender: String?
    let automaticRule: String?
    let automaticRemaining: Int?
    let history: [DeliveryChange]?
    let automaticSource: String?
    let automaticState: String?
    let account: String?
    let editable: Bool?
    let agentAdmin: Bool?
    let permissions: [String: Int]?
    let ceiling: Int?
    let requests: [SettingRequest]?
    let error: String?
    let restarting: Bool?
    let details: ChatDetails?
    let directory: [DirectoryChat]?
    /// Answer to "sticker FINGERPRINT": the image of a waiting sticker.
    let stickerImage: StickerImage?
}

struct StickerImage: Codable, Sendable {
    let mime: String?
    let data: String?
    let error: String?
}

/// A user an approved group creation would add (the IDs are signed).
struct RequestMember: Codable, Sendable, Identifiable {
    let id: String
    let name: String?
}

/// An agent's request to change a setting the owner set to "Ask me".
struct SettingRequest: Codable, Sendable, Identifiable {
    let request_id: String
    let setting: String
    let chat: String
    let value: String
    let reason: String
    let state: String
    let created: Int
    let mode: String?
    let per_hour: Int?
    let applied_by_worker: Bool
    /// Signed with an approval so it applies to exactly what was shown.
    let digest: String?
    /// The chat's real title (add_chat), or a member count (create_group).
    let title: String?
    /// create_group: every user the group would add, as signed.
    let members: [RequestMember]?
    var id: String { request_id }
}

struct ChatInfo: Codable, Sendable {
    struct Pinned: Codable, Sendable { let id: String; let text: String }
    let title: String
    let type: String
    let chat_id: String
    let unread: Int?
    let has_photo: Bool?
    let description: String?
    let member_count: Int?
    let pinned: Pinned?
    let topic: String?
}

struct Member: Codable, Sendable, Identifiable {
    let user_id: String
    let name: String?
    let username: String?
    let role: String
    var id: String { user_id }
}

struct MemberList: Codable, Sendable {
    let members: [Member]
    let total: Int?
    let error: String?
}

struct ChatDetails: Codable, Sendable {
    let id: String
    let info: ChatInfo?
    let members: MemberList?
    let photo: String?
}

struct DirectoryChat: Codable, Sendable, Identifiable {
    let chat_id: String
    let title: String
    let type: String
    let alias: String?
    var id: String { chat_id }
}

struct ReadScope: Codable, Sendable, Identifiable {
    let clientUID: String?
    let id: String
    let alias: String
    let peer: String
    let topic: String
    let days: Int
    let mode: String?
    let visible: Bool
    let title: String?
    let pending: Int?
    let auto: Int?
    /// The chat's current policy identity, signed with a mode change so it
    /// applies only to the policy the owner saw.
    let policyId: String?
}


struct ChatPolicy: Identifiable, Codable, Sendable {
    let id: String
    let peer: String
    let revision: Int
    let modes: [Int]
}

struct AttachmentPage: Codable, Sendable {
    let id: String
    let offset: Int
    let hex: String

    // Treat the attachment as untrusted bytes. No document parsers or active links.
    var dump: String {
        let digits = Array(hex.utf8)
        guard digits.count <= 8192, digits.count.isMultiple(of: 2) else { return "" }
        var rows = [String]()
        for start in stride(from: 0, to: digits.count, by: 16) {
            var bytes = ""
            var ascii = ""
            for index in stride(from: start, to: start + 16, by: 2) {
                guard index < digits.count else { bytes += "   "; continue }
                let pair = String(decoding: digits[index...(index + 1)], as: UTF8.self)
                guard let byte = UInt8(pair, radix: 16) else { return "" }
                bytes += pair + " "
                ascii += (32...126).contains(byte) ? String(UnicodeScalar(byte)) : "."
            }
            rows.append(String(format: "%08x  ", offset + start / 2) + bytes + " " + ascii)
        }
        return rows.joined(separator: "\n")
    }
}
