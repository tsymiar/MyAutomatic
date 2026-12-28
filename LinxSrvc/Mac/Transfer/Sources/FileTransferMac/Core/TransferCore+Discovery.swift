import Foundation
import FileTransferCore

// ──────────────────────────────────────────────────────────────────────────────
//  TransferCore — LAN discovery (server beacon broadcast is automatic once the
//  server starts; this file covers the client-side listener that parses peer
//  beacons so the user can send files without typing an IP).
// ──────────────────────────────────────────────────────────────────────────────

@MainActor
extension TransferCore {

    // MARK: - Peer discovery (client side)

    /// Start the peer beacon listener. Ensures an engine exists (reusing the one a
    /// running server/client already holds), then listens for UDP beacons and
    /// populates `discoveredServers`. Safe to call when already active.
    func startPeerDiscovery() {
        guard discoverPeers, !peerDiscoveryActive else { return }

        let engine: FT_Handle
        if let existing = handle {
            engine = existing
        } else {
            guard let created = makeEngine() else { return }
            engine = created
            handle = created
        }
        ft_set_discovery_enabled(engine, beaconOn)

        if discoveryCallbackRef == nil {
            discoveryCallbackRef = discoveryTrampoline
        }
        peerDiscoveryActive = true
        appendLog("LAN discovery: listening on udp/\(discoveryPort) via \(discoveryAddress)")
        let started = ft_start_discovery(engine, discoveryCallbackRef,
                                         Unmanaged.passUnretained(self).toOpaque())
        if !started {
            peerDiscoveryActive = false
            appendLog("LAN discovery listener failed to bind udp/\(discoveryPort) "
                      + "(port in use, or not joined to \(discoveryAddress)?)", level: .error)
            destroyEngineIfIdle()  // don't leak the engine on a failed bind
        }
    }

    /// Apply the saved endpoint; both loops snapshot it at start, so restart them.
    func applyDiscoveryEndpoint() {
        guard let engine = handle else { return }
        guard let port = UInt16(discoveryPort), port > 0 else {
            appendLog("Invalid discovery port \(discoveryPort)", level: .error)
            return
        }
        guard ft_set_discovery_endpoint(engine, discoveryAddress, port) else {
            appendLog("Invalid discovery address \(discoveryAddress)", level: .error)
            return
        }
        if peerDiscoveryActive && discoverPeers {
            pausePeerDiscovery()
            startPeerDiscovery()
        }
        if isServerRunning && beaconOn {
            ft_set_discovery_enabled(engine, false)
            ft_set_discovery_enabled(engine, true)
        }
    }

    /// Pause the peer beacon listener and release the engine if nothing else needs it.
    func pausePeerDiscovery() {
        guard peerDiscoveryActive else { return }
        if let engine = handle {
            ft_stop_discovery(engine)
        }
        peerDiscoveryActive = false
        discoveredServers.removeAll()
        appendLog("LAN discovery listener paused")
        destroyEngineIfIdle()
    }

    /// Marshalled from the C discovery trampoline; runs on the main actor.
    func handleDiscoveredServer(ip: String, port: UInt16) {
        // Ignore the beacon from this app's own server (it loops back with our LAN
        // IP). Filter by our server port, not by IP alone, so other processes on
        // the same host (e.g. the CLI test tool) are still discoverable.
        if isServerRunning, ip == TransferCore.resolveLocalIP(), port == activeServerPort {
            return
        }
        let id = "\(ip):\(port)"
        if let idx = discoveredServers.firstIndex(where: { $0.id == id }) {
            discoveredServers[idx].lastSeen = Date()
            discoveredServers[idx].isStale = false
        } else {
            discoveredServers.append(DiscoveredServer(ip: ip, port: port, lastSeen: Date()))
        }
    }

    private static let staleAfter: TimeInterval = 5
    private static let expireAfter: TimeInterval = 20

    /// Gray out peers after one missed 3s beacon; drop them after 20s.
    func pruneDiscoveredServers() {
        guard !discoveredServers.isEmpty else { return }
        let now = Date()
        let staleBefore = now.addingTimeInterval(-Self.staleAfter)
        let expireBefore = now.addingTimeInterval(-Self.expireAfter)
        let local = TransferCore.resolveLocalIP()
        let ownPort = isServerRunning ? activeServerPort : 0
        var next: [DiscoveredServer] = []
        next.reserveCapacity(discoveredServers.count)
        for server in discoveredServers {
            guard server.lastSeen >= expireBefore else { continue }
            // Drop our own server's loopback beacon, but keep other local peers.
            guard !(ownPort != 0 && server.port == ownPort && server.ip == local) else { continue }
            var updated = server
            let stale = server.lastSeen < staleBefore
            if updated.isStale != stale { updated.isStale = stale }
            next.append(updated)
        }
        if next != discoveredServers { discoveredServers = next }
    }
}

/// C callback trampoline: extracts the TransferCore instance from userData and
/// forwards the discovered peer to the main actor. Kept at file scope so it has a
/// stable function address for the C ABI.
private func discoveryTrampoline(_ userData: UnsafeMutableRawPointer?,
                                 _ ip: UnsafePointer<CChar>?,
                                 _ port: UInt16) {
    guard let userData, let ip else { return }
    let core = Unmanaged<TransferCore>.fromOpaque(userData).takeUnretainedValue()
    let ipStr = String(cString: ip)
    Task { @MainActor in
        core.handleDiscoveredServer(ip: ipStr, port: port)
    }
}
