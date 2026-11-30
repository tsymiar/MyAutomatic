import Foundation
import FileTransferCore

// ──────────────────────────────────────────────────────────────────────────────
//  TransferCore — engine lifecycle and connection (server / client)
//  Extracted from TransferCore.swift so no single class body grows too large.
// ──────────────────────────────────────────────────────────────────────────────

@MainActor
extension TransferCore {

    // MARK: - Engine lifecycle

    /// Create engine, set save path & callback. Returns the handle on success, nil on failure.
    func makeEngine() -> FT_Handle? {
        let engine = ft_create()
        guard let engine else {
            status.client = "Failed to create instance"
            status.server = status.client
            appendLog("ERROR: \(status.server)")
            return nil
        }
        ft_set_save_path(engine, savePath)
        ft_set_backoff_enabled(engine, backoffEnabled)
        // Push the persisted toggle (the engine defaults to broadcasting).
        ft_set_discovery_enabled(engine, beaconOn)
        if UInt16(discoveryPort) == nil {
            appendLog("ERROR: invalid discovery port \(discoveryPort), using default")
        }
        if !ft_set_discovery_endpoint(engine, discoveryAddress,
                                      UInt16(discoveryPort) ?? 0) {
            appendLog("ERROR: invalid discovery address \(discoveryAddress)")
        }
        installCallbacks(engine)
        return engine
    }

    /// Tear down the engine handle cleanly. Defers while detached C calls still hold it.
    private func destroyEngine() {
        guard handle != nil else { return }
        guard inflightCalls == 0 else {
            pendingTeardown = true
            return
        }
        pendingTeardown = false
        guard let engine = handle else { return }
        // ~TransferEngine emits a log; clear callbacks first so it cannot reach a stale self.
        ft_set_progress_callback(engine, nil, nil)
        LogRelay.shared.setDeliver(nil)
        ft_set_log_callback(nil, nil)
        ft_destroy(engine)
        handle = nil
        callbackRef = nil
        logCallbackRef = nil
    }

    /// Called on the main actor when a detached C call finishes.
    func endEngineCall() {
        inflightCalls = max(0, inflightCalls - 1)
        if inflightCalls == 0 && pendingTeardown { destroyEngine() }
    }

    /// Destroy the engine only when neither role needs it. One engine instance
    /// can listen and connect at the same time, so stopping one side must keep
    /// the engine alive while the other side is still active.
    func destroyEngineIfIdle() {
        guard !isServerRunning, !isConnected, !peerDiscoveryActive else { return }
        destroyEngine()
    }

    /// Schedule an auto-disconnect that is cancelled if another transfer starts first.
    func scheduleAutoDisconnect(after seconds: Double) {
        disconnectToken &+= 1
        let token = disconnectToken
        DispatchQueue.main.asyncAfter(deadline: .now() + seconds) { [weak self] in
            guard let self, self.disconnectToken == token, !self.isBusy else { return }
            self.disconnect()
        }
    }

    // MARK: - Server mode

    /// Start receiving on launch with the persisted default port.
    func startServerOnLaunch() {
        guard !isServerRunning else { return }
        guard let port = UInt16(defaultPort), port > 0 else {
            status.server = "Invalid default port: \(defaultPort)"
            appendLog("ERROR: \(status.server)")
            return
        }
        startFtfServer(port: port)
    }

    func startFtfServer(port: UInt16 = 8800) {
        guard !isServerRunning else { return }
        // Reuse the engine a connected client is already using; create one only when absent.
        let engine: FT_Handle
        if let existing = handle {
            engine = existing
        } else {
            guard let created = makeEngine() else { return }
            engine = created
            handle = created
        }

        let ret = ft_start_server(engine, port)
        if ret == 0 {
            devices = []
            resetProgressIfIdle()
            isServerRunning = true
            activeServerPort = port
            status.server = "Server running on port \(port)"
            appendLog(status.server)
        } else {
            status.server = "Server start failed (code \(ret))"
            appendLog("ERROR: \(status.server)")
            destroyEngineIfIdle()
        }
    }

    func stopServer() {
        guard isServerRunning else { return }
        ft_stop_server(handle)
        isServerRunning = false
        activeServerPort = 0
        devices = []
        resetProgressIfIdle()
        status.server = "Server stopped"
        appendLog(status.server)
        destroyEngineIfIdle()
    }

    /// Reconcile the device list with the engine. The engine keeps recent
    /// connections after the socket closes, so short-lived peers stay visible.
    func refreshDevices() {
        guard let engine = handle, isServerRunning else { return }
        // Allocate by the engine's current entry count; a fixed 32 would hide devices past the 32nd.
        let capacity = max(1, Int(ft_get_client_count(engine)))
        var buffer = [FT_ClientInfo](repeating: FT_ClientInfo(), count: capacity)
        let count = buffer.withUnsafeMutableBufferPointer { ptr in
            Int(ft_get_clients(engine, ptr.baseAddress, Int32(ptr.count)))
        }
        guard count > 0 else {
            if !devices.isEmpty { devices = [] }
            return
        }

        var snapshot: [ConnectedDevice] = []
        snapshot.reserveCapacity(count)
        for i in 0..<count {
            var ipTuple = buffer[i].ip
            let ipSize = MemoryLayout.size(ofValue: ipTuple)
            let ip = withUnsafePointer(to: &ipTuple) { ptr in
                ptr.withMemoryRebound(to: CChar.self, capacity: ipSize) { String(cString: $0) }
            }
            guard !ip.isEmpty else { continue }
            let info = buffer[i]
            var fileTuple = info.file
            let fileSize = MemoryLayout.size(ofValue: fileTuple)
            let file = withUnsafePointer(to: &fileTuple) { ptr in
                ptr.withMemoryRebound(to: CChar.self, capacity: fileSize) { String(cString: $0) }
            }
            snapshot.append(ConnectedDevice(
                ip: ip, port: info.port, online: info.online,
                lastSeen: Date(timeIntervalSince1970: Double(info.lastSeenMs) / 1000.0),
                transferringFile: file,
                transferred: info.transferred, total: info.total
            ))
        }
        if devices != snapshot { devices = snapshot }
    }

    // MARK: - Client mode

    func connect(to host: String, port: UInt16 = 8800) {
        guard !isConnected, !isConnecting else { return }
        // Reuse the engine a running server is already using; create one only when absent.
        let engine: FT_Handle
        if let existing = handle {
            engine = existing
        } else {
            guard let created = makeEngine() else { return }
            engine = created
            handle = created
        }
        isConnecting = true
        status.client = "Connecting to \(host):\(port)…"
        appendLog(status.client)

        // ft_connect has a 3s connect timeout; keep it off the main thread.
        inflightCalls += 1
        Task.detached { [weak self, engine, host, port] in
            let ret = ft_connect(engine, host, port)
            await MainActor.run { [weak self] in
                guard let self else { return }
                self.endEngineCall()
                self.isConnecting = false
                if ret == 0 {
                    self.isConnected = true
                    // Backfill the fields so pull/cancel paths that read
                    // targetIP/targetPort always see the active peer.
                    self.targetIP = host
                    self.targetPort = String(port)
                    self.resetProgress()
                    self.status.client = "Connected to \(host):\(port)"
                    self.appendLog(self.status.client)
                } else {
                    self.status.client = "Connection to \(host):\(port) failed (code \(ret))"
                    self.appendLog("ERROR: \(self.status.client)")
                    // A running server keeps the shared engine; only an idle engine is destroyed.
                    self.destroyEngineIfIdle()
                }
            }
        }
    }

    func disconnect() {
        guard isConnected || isConnecting else { return }
        ft_disconnect(handle)
        isConnected = false
        status.client = "Disconnected from server"
        appendLog(status.client)
        pendingPartialNames.removeAll()  // hide the progress-bar area too
        resetProgress()
        destroyEngineIfIdle()
    }
}
