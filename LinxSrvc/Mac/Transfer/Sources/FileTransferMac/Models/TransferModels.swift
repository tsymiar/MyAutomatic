import Foundation

/// Per-role status text shared by the Server and Client tabs. One `@Published`
/// value keeps both tabs' state together while each role stays logically distinct.
struct RoleStatus {
    var server: String = ""
    var client: String = ""
}

struct TransferTask: Identifiable, Equatable {
    let id = UUID()
    let fileName: String
    let fileSize: UInt64
    let direction: Direction
    let peerIP: String
    var bytesTransferred: UInt64 = 0
    var status: TransferStatus = .pending

    enum Direction: String { case sending, receiving }
    enum TransferStatus: String {
        case pending, transferring, completed, failed, cancelled
    }

    var progress: Double {
        fileSize > 0 ? Double(bytesTransferred) / Double(fileSize) : 0
    }

    // No custom ==: SwiftUI diffs fields; an id-only == would hide changed-progress rows.
}

struct ReceivedFile: Identifiable {
    let id = UUID()
    let fileName: String
    let fileSize: UInt64
    let fromIP: String
    let savedPath: URL
    let receivedAt: Date
}

/// A peer discovered on the LAN via the discovery beacon.
struct DiscoveredServer: Identifiable, Equatable {
    // Different ports on one IP are distinct sessions; using ip alone would collide row ids.
    var id: String { "\(ip):\(port)" }
    let ip: String
    let port: UInt16
    var lastSeen: Date
    var isStale = false
}

/// Server-side device snapshot. A short-lived connection stays listed as
/// offline so the device remains visible after the socket closes.
struct ConnectedDevice: Identifiable, Equatable {
    var id: String { "\(ip):\(port)" }
    let ip: String
    let port: UInt16
    let online: Bool
    let lastSeen: Date
    // Live receive state from the engine snapshot; an empty file name means idle.
    let transferringFile: String
    let transferred: UInt64
    let total: UInt64
}

/// Log line with a stable identity: trimming the buffer must not shift row ids.
struct LogEntry: Identifiable {
    let id = UUID()
    let text: String
}
