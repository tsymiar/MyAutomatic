import Foundation
import FileTransferCore

/// A LAN chat peer discovered by the KCP messenger.
struct ChatPeer: Identifiable, Equatable {
    var id: String { "\(ip):\(port)" }
    let ip: String
    let port: UInt16
    let name: String
}

/// One chat bubble. Delivery state is updated in place by matching the
/// native message id, so the message keeps its identity across state changes.
struct ChatMessage: Identifiable, Equatable {
    let id = UUID()
    let kind: Kind
    let text: String
    let peerName: String
    let peerIP: String
    let peerPort: UInt16
    let timestamp: Date
    var status: Status = .delivered
    /// Decoded JPEG bytes for a photo bubble; nil for text.
    var imageData: Data?

    enum Kind: String { case sent, received, system }
    enum Status: String { case sending, delivered, failed }
}

/// Next MST/MSI event: create a bubble or re-bind a restored one (FIFO, event order = call order).
enum ExpectedBubble: Equatable {
    case new
    case restore(UUID)
}

/// Parsed form of the native event payloads pushed by LanMessenger.
enum ChatEvent {
    case peerClear
    case peerAdd(ip: String, port: UInt16, name: String)
    case peerRemove(ip: String, port: UInt16, name: String)
    case listening(ip: String, port: UInt16, name: String)
    case sending(ip: String, messageID: UInt64, body: String)
    case sendingImage(ip: String, messageID: UInt64)
    case delivery(ip: String, messageID: UInt64, delivered: Bool, detail: String)
    case received(ip: String, name: String, body: String)
    case image(ip: String, name: String, base64: String)
    case unknown

    /// Splits on `|` with a cap so the message body can contain the delimiter.
    private static func fields(_ text: String, _ limit: Int) -> [String] {
        text.split(separator: "|", maxSplits: limit - 1,
                   omittingEmptySubsequences: false).map(String.init)
    }

    init(type: Int32, text: String) {
        switch type {
        case Int32(FT_CHAT_PEER):
            self = Self.parsePeer(text)
        case Int32(FT_CHAT_MESSAGE):
            self = Self.parseMessage(text)
        default:
            self = .unknown
        }
    }

    private static func parsePeer(_ text: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard let verb = parts.first else { return .unknown }
        switch verb {
        case "PCL":
            return .peerClear
        case "PAD", "PDL":
            guard parts.count >= 4, let port = UInt16(parts[2]) else { return .unknown }
            let peer = (parts[1], port, parts[3])
            return verb == "PAD"
                ? .peerAdd(ip: peer.0, port: peer.1, name: peer.2)
                : .peerRemove(ip: peer.0, port: peer.1, name: peer.2)
        default:
            return .unknown
        }
    }

    private static func parseMessage(_ text: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard let verb = parts.first else { return .unknown }
        switch verb {
        case "MLN":
            guard parts.count >= 4, let port = UInt16(parts[2]) else { return .unknown }
            return .listening(ip: parts[1], port: port, name: parts[3])
        case "MST":
            guard parts.count >= 4, let id = UInt64(parts[2]) else { return .unknown }
            return .sending(ip: parts[1], messageID: id, body: parts[3])
        case "MSI":
            guard parts.count >= 3, let id = UInt64(parts[2]) else { return .unknown }
            return .sendingImage(ip: parts[1], messageID: id)
        case "MDV", "MUD", "MSF":
            guard parts.count >= 3, let id = UInt64(parts[2]) else { return .unknown }
            let detail = parts.count >= 4 ? parts[3] : ""
            return .delivery(ip: parts[1], messageID: id,
                             delivered: verb == "MDV", detail: detail)
        case "MRT":
            guard parts.count >= 4 else { return .unknown }
            return .received(ip: parts[1], name: parts[2], body: parts[3])
        case "MRI":
            guard parts.count >= 4 else { return .unknown }
            return .image(ip: parts[1], name: parts[2], base64: parts[3])
        default:
            return .unknown
        }
    }
}
