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
    /// Decoded AAC bytes for a voice memo bubble; nil for other kinds.
    var audioData: Data?
    /// Recording length in seconds, shown on the voice bubble.
    var audioDuration: TimeInterval = 0

    enum Kind: String { case sent, received, system }
    enum Status: String { case sending, delivered, failed }
}

/// Next MST/MSI/MSA event: create a bubble or re-bind a restored one (FIFO, event order = call order).
/// Restores carry a signature so stale retries can't bind the wrong bubble.
enum ExpectedBubble: Equatable {
    case new
    case restore(id: UUID, peerIP: String, body: String, isImage: Bool, isAudio: Bool)
}

/// Parsed form of the native event payloads pushed by LanMessenger.
enum ChatEvent {
    case peerClear
    case peerAdd(ip: String, port: UInt16, name: String)
    case peerRemove(ip: String, port: UInt16, name: String)
    case listening(ip: String, port: UInt16, name: String)
    case sending(ip: String, messageID: UInt64, body: String)
    case sendingImage(ip: String, messageID: UInt64)
    case sendingAudio(ip: String, messageID: UInt64)
    case delivery(ip: String, messageID: UInt64, delivered: Bool, detail: String)
    case received(ip: String, name: String, body: String)
    case image(ip: String, name: String, base64: String)
    case audio(ip: String, name: String, base64: String)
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
        guard let verb = fields(text, 4).first else { return .unknown }
        switch verb {
        case "MLN": return parseListening(text)
        case "MST": return parseSending(text)
        case "MSI": return parseSendingImage(text)
        case "MSA": return parseSendingAudio(text)
        case "MDV", "MUD", "MSF": return parseDelivery(text, verb: verb)
        case "MRT": return parseReceived(text)
        case "MRI": return parseImage(text)
        case "MRA": return parseAudio(text)
        default: return .unknown
        }
    }

    private static func parseListening(_ text: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard parts.count >= 4, let port = UInt16(parts[2]) else { return .unknown }
        return .listening(ip: parts[1], port: port, name: parts[3])
    }

    private static func parseSending(_ text: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard parts.count >= 4, let id = UInt64(parts[2]) else { return .unknown }
        return .sending(ip: parts[1], messageID: id, body: parts[3])
    }

    private static func parseSendingImage(_ text: String) -> ChatEvent {
        let parts = fields(text, 3)
        guard parts.count >= 3, let id = UInt64(parts[2]) else { return .unknown }
        return .sendingImage(ip: parts[1], messageID: id)
    }

    private static func parseSendingAudio(_ text: String) -> ChatEvent {
        let parts = fields(text, 3)
        guard parts.count >= 3, let id = UInt64(parts[2]) else { return .unknown }
        return .sendingAudio(ip: parts[1], messageID: id)
    }

    private static func parseDelivery(_ text: String, verb: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard parts.count >= 3, let id = UInt64(parts[2]) else { return .unknown }
        let detail = parts.count >= 4 ? parts[3] : ""
        return .delivery(ip: parts[1], messageID: id,
                         delivered: verb == "MDV", detail: detail)
    }

    private static func parseReceived(_ text: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard parts.count >= 4 else { return .unknown }
        return .received(ip: parts[1], name: parts[2], body: parts[3])
    }

    private static func parseImage(_ text: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard parts.count >= 4 else { return .unknown }
        return .image(ip: parts[1], name: parts[2], base64: parts[3])
    }

    private static func parseAudio(_ text: String) -> ChatEvent {
        let parts = fields(text, 4)
        guard parts.count >= 4 else { return .unknown }
        return .audio(ip: parts[1], name: parts[2], base64: parts[3])
    }
}
