// State and small helpers stay here; behaviour is split across topic extensions
// swiftlint:disable file_length

import Foundation
import FileTransferCore
import Combine

enum TransferLogLevel: String {
    case info = "INFO"
    case warn = "WARN"
    case error = "ERROR"
}

// ──────────────────────────────────────────────────────────────────────────────
//  TransferCore — thin Swift wrapper around the C++ TransferEngine (via C bridge)
//  @MainActor ensures all @Published mutations happen on the main thread.
//  Uses Unmanaged<TransferCore> as the callback userData to avoid global state.
//
//  This file holds state + small helpers only; behaviour lives in the sibling
//  extension files in the same directory, grouped by topic:
//    • TransferCore+Engine.swift     engine lifecycle, server / client connection
//    • TransferCore+Sending.swift    send queue and single-file sending
//    • TransferCore+Callbacks.swift  C callbacks, progress and history bookkeeping
//    • TransferCore+Discovery.swift  LAN discovery beacon listener
//  Members touched from those files cannot be private (Swift private is
//  file-scoped), hence the internal storage below.
// ──────────────────────────────────────────────────────────────────────────────

// Keeping state on one type keeps @MainActor mutation paths together
// swiftlint:disable type_body_length
@MainActor
final class TransferCore: ObservableObject {

    // MARK: - Published state

    @Published var isServerRunning = false
    @Published var isConnected = false
    @Published var devices: [ConnectedDevice] = []
    @Published var serverIP = TransferCore.resolveLocalIP()

    // Client-mode text field state (persists across tab switches)
    @Published var targetIP = ""
    @Published var targetPort: String = UserDefaults.standard.string(forKey: "defaultPort") ?? "8800"

    /// Default port pre-filled into the Client port field. Persisted and applied immediately.
    @Published var defaultPort: String = UserDefaults.standard.string(forKey: "defaultPort") ?? "8800" {
        didSet {
            UserDefaults.standard.set(defaultPort, forKey: "defaultPort")
            targetPort = defaultPort
        }
    }

    /// Whether the bottom log console is shown (default true). Persisted.
    /// object(forKey:) is used instead of bool(forKey:) so the default is true, not false.
    @Published var showLogConsole: Bool = UserDefaults.standard.object(forKey: "showLogConsole") as? Bool ?? true {
        didSet { UserDefaults.standard.set(showLogConsole, forKey: "showLogConsole") }
    }

    /// Server beacon: advertise this device's IP:port on the LAN while listening.
    /// Persisted; pushed to the engine on change and at server start.
    @Published var beaconOn: Bool = UserDefaults.standard.object(forKey: "beaconOn") as? Bool ?? true {
        didSet {
            UserDefaults.standard.set(beaconOn, forKey: "beaconOn")
            if let engine = handle { ft_set_discovery_enabled(engine, beaconOn) }
        }
    }

    /// Client listener: discover peers broadcasting on the LAN. Persisted, off by default.
    private static let discoverPeersMigratedKey = "discoverPeersDefaultOffMigrated"

    private static func initialDiscoverPeers() -> Bool {
        let defaults = UserDefaults.standard
        guard !defaults.bool(forKey: discoverPeersMigratedKey) else {
            return defaults.object(forKey: "discoverPeers") as? Bool ?? false
        }
        // One-time migration from the old implicit true default.
        defaults.set(false, forKey: "discoverPeers")
        defaults.set(true, forKey: discoverPeersMigratedKey)
        return false
    }

    @Published var discoverPeers: Bool = TransferCore.initialDiscoverPeers() {
        didSet {
            UserDefaults.standard.set(discoverPeers, forKey: "discoverPeers")
            if discoverPeers { startPeerDiscovery() } else { pausePeerDiscovery() }
        }
    }

    /// Beacon/listener address; empty = broadcast, 224.x-239.x = multicast.
    @Published var discoveryAddress: String =
        UserDefaults.standard.string(forKey: "discoveryAddress") ?? "239.255.88.1" {
        didSet {
            UserDefaults.standard.set(discoveryAddress, forKey: "discoveryAddress")
            applyDiscoveryEndpoint()
        }
    }

    /// UDP port paired with `discoveryAddress`.
    @Published var discoveryPort: String =
        UserDefaults.standard.string(forKey: "discoveryPort") ?? "8801" {
        didSet {
            UserDefaults.standard.set(discoveryPort, forKey: "discoveryPort")
            applyDiscoveryEndpoint()
        }
    }

    /// Peers seen on the LAN via the discovery beacon (newest first).
    @Published var discoveredServers: [DiscoveredServer] = []

    @Published var status = RoleStatus()          // per-tab status text (server / client)
    @Published var transferFileName = ""          // file shown on the progress bar
    @Published var transferredBytes: UInt64 = 0
    @Published var totalBytes: UInt64 = 0
    @Published var progress: Double = 0           // 0.0 … 1.0

    /// Server progress bar auto-hide. After a receive completes the bar stays up
    /// briefly, then hides. Lives here (not in ServerView @State) so the
    /// hidden/shown state survives tab switches — the view is recreated on return.
    @Published var serverProgressBarHidden = false
    private var serverBarAutoHideTask: Task<Void, Never>?
    private static let serverBarAutoHideDelay: UInt64 = 1_200_000_000

    /// Drives the auto-hide from ServerView's onChange(of: progress).
    func handleServerProgressChange(_ newValue: Double) {
        guard totalBytes > 0 else { return }
        if newValue >= 1.0 {
            // Server-side progress carries the "[ip:port] " prefix; a client-side
            // send completing must not hide the bar on the Receive tab.
            guard status.server.hasPrefix("[") else { return }
            serverBarAutoHideTask?.cancel()
            serverBarAutoHideTask = Task { [delay = Self.serverBarAutoHideDelay] in
                try? await Task.sleep(nanoseconds: delay)
                guard !Task.isCancelled else { return }
                serverProgressBarHidden = true
                serverBarAutoHideTask = nil
            }
        } else {
            // A new transfer started: cancel the pending hide and show the bar again.
            showServerProgressBar()
        }
    }

    /// Cancel a pending auto-hide and make the bar visible again.
    func showServerProgressBar() {
        serverBarAutoHideTask?.cancel()
        serverBarAutoHideTask = nil
        if serverProgressBarHidden { serverProgressBarHidden = false }
    }

    @Published var isBusy = false                 // true while sending
    @Published var isConnecting = false           // true while ft_connect is in flight
    @Published var pendingPartialNames: [String] = []  // cancelled sends awaiting partial-file deletion

    /// Transfer rate sampled from progress callbacks, bytes/s; 0 when idle.
    /// Shared by both roles — it tracks the same shared transferredBytes counter.
    @Published var transferSpeed: Double = 0
    private var speedLastBytes: UInt64 = 0
    private var speedLastTime: Double = 0

    // MARK: - LAN chat state

    @Published var chatRunning = false
    @Published var chatPeers: [ChatPeer] = []
    @Published var chatMessages: [ChatMessage] = []
    @Published var chatTargetIP = ""
    @Published var chatTargetPort: UInt16 = 39000
    @Published var chatDraft = ""

    /// Voice dictation for the chat compose box. Owns its own audio/permission state.
    let speechRecognizer = SpeechRecognizer()
    /// Voice message capture (AAC) and playback, both nested observable objects.
    let voiceRecorder = VoiceMemoRecorder()
    let voicePlayer = VoiceMemoPlayer()
    /// Re-emits the nested observable objects' change notifications. SwiftUI's
    /// @EnvironmentObject only observes TransferCore itself — @Published changes
    /// on a nested ObservableObject would otherwise never re-render any view
    /// (mic button, listening row, transcript mirror all depend on this).
    private var nestedForwarding: [AnyCancellable] = []

    init() {
        nestedForwarding = [
            speechRecognizer.objectWillChange,
            voiceRecorder.objectWillChange,
            voicePlayer.objectWillChange
        ].map { publisher in
            publisher.sink { [weak self] _ in self?.objectWillChange.send() }
        }
        // A memo that reaches the 30s cap auto-sends what's on tape.
        voiceRecorder.onHitCap = { [weak self] in self?.sendVoiceMemo() }
    }

    /// Maps a stable bubble id to the native message id used by delivery
    /// events, kept out of ChatMessage so the model stays diffable.
    var chatPendingMessages: [UUID: (String, UInt64)] = [:]
    /// Compressed JPEG waiting for the native MSI event, in send order.
    var chatOutgoingImages: [Data] = []
    /// Voice memo (AAC bytes + duration) waiting for the native MSA event, in send order.
    var chatOutgoingAudio: [(data: Data, duration: TimeInterval)] = []
    /// FIFO matching native MST/MSI event order (see ExpectedBubble).
    var chatExpectedSends: [ExpectedBubble] = []

    @Published var chatName: String = UserDefaults.standard.string(forKey: "chatName")
        ?? ProcessInfo.processInfo.hostName {
        didSet { UserDefaults.standard.set(chatName, forKey: "chatName") }
    }
    @Published var chatPort: String = UserDefaults.standard.string(forKey: "chatPort") ?? "39000" {
        didSet { UserDefaults.standard.set(chatPort, forKey: "chatPort") }
    }
    @Published var chatDiscoveryPort: String =
        UserDefaults.standard.string(forKey: "chatDiscoveryPort") ?? "39001" {
        didSet { UserDefaults.standard.set(chatDiscoveryPort, forKey: "chatDiscoveryPort") }
    }
    @Published var chatDiscoveryAddress: String =
        UserDefaults.standard.string(forKey: "chatDiscoveryAddress") ?? "239.255.88.2" {
        didSet { UserDefaults.standard.set(chatDiscoveryAddress, forKey: "chatDiscoveryAddress") }
    }
    /// New peer message on another tab: jump to Chat (true) or notify (false).
    @Published var chatAutoSwitch: Bool =
        UserDefaults.standard.object(forKey: "chatAutoSwitch") as? Bool ?? true {
        didSet { UserDefaults.standard.set(chatAutoSwitch, forKey: "chatAutoSwitch") }
    }
    /// Notification body shows "sent a message" instead of the actual text.
    @Published var chatHideNotificationBody: Bool =
        UserDefaults.standard.object(forKey: "chatHideNotificationBody") as? Bool ?? false {
        didSet { UserDefaults.standard.set(chatHideNotificationBody,
                                           forKey: "chatHideNotificationBody") }
    }

    /// ENOTCONN retry policy: exponential backoff vs. short grace then close.
    /// Persisted in UserDefaults; pushed to the engine on change and on every new engine.
    @Published var backoffEnabled: Bool = UserDefaults.standard.bool(forKey: "backoffEnabled") {
        didSet {
            UserDefaults.standard.set(backoffEnabled, forKey: "backoffEnabled")
            if let engine = handle { ft_set_backoff_enabled(engine, backoffEnabled) }
        }
    }

    /// Directory for received files; changing it updates the running engine too. Persisted.
    @Published var savePath: String = {
        let saved = UserDefaults.standard.string(forKey: "savePath")
        let uri = saved.map { URL(fileURLWithPath: $0) }
            ?? FileManager.default.homeDirectoryForCurrentUser
                .appendingPathComponent("Downloads")
                .appendingPathComponent("FileTransfer")
        try? FileManager.default.createDirectory(at: uri, withIntermediateDirectories: true)
        return uri.path
    }() {
        didSet {
            do {
                try FileManager.default.createDirectory(atPath: savePath,
                                                        withIntermediateDirectories: true)
            } catch {
                appendLog("Cannot create receive directory \(savePath): \(error.localizedDescription)",
                          level: .error)
            }
            UserDefaults.standard.set(savePath, forKey: "savePath")
            if let engine = handle { ft_set_save_path(engine, savePath) }
        }
    }

    // MARK: - Internal state

    /// Opaque C++ handle (TransferEngine*) — internal so the +Engine / +Callbacks
    /// extensions can reach it.
    var handle: FT_Handle?

    /// Keep a strong reference to the C callback so it is not deallocated.
    var callbackRef: FT_ProgressCallback?
    var logCallbackRef: FT_LogCallback?
    /// Strong reference to the discovery C callback (kept alive while listening).
    var discoveryCallbackRef: FT_DiscoveryCallback?

    /// True while the LAN discovery listener is active (keeps a bare engine alive).
    var peerDiscoveryActive = false

    /// Port this app's own server is listening on (0 when not serving). Used to
    /// skip its own looped-back beacon while still accepting other local peers
    /// (e.g. the CLI test tool running on the same host).
    var activeServerPort: UInt16 = 0

    @Published var receivedFiles: [ReceivedFile] = []
    @Published var transferTasks: [TransferTask] = []

    /// Console-style log messages (capped at 200 entries).
    @Published var logMessages: [LogEntry] = []
    /// Message keys currently in the console; avoids showing the same text twice.
    var logKeys: Set<String> = []

    /// Queue of files waiting to be sent. Multiple files must go one after
    /// another: sending two files at once over a single connection interleaves
    /// their chunks, while the server writes one file per session in order —
    /// the result on disk would be a mix of both.
    /// Consumed by TransferCore+Sending.swift (internal for that reason).
    var sendQueue: [String] = []

    // MARK: - Lifetime

    /// In-flight tasks split by role: sends/pulls vs server-side receives.
    /// Progress events pick the bucket by the "[ip:port] " status prefix.
    var inFlightSendTaskIDs: [UUID] = []
    var inFlightReceiveTaskIDs: [UUID] = []

    var hasInFlightTasks: Bool {
        !inFlightSendTaskIDs.isEmpty || !inFlightReceiveTaskIDs.isEmpty
    }

    /// Detached C calls holding the raw engine pointer; teardown waits for them.
    var inflightCalls = 0
    /// Teardown requested while calls were in flight.
    var pendingTeardown = false
    /// Invalidates a pending auto-disconnect timer when a new transfer starts.
    var disconnectToken: UInt64 = 0

    deinit {
        // ~TransferEngine emits logs; clear both callbacks before destroying so
        // no C log can reach a deinitialising self.
        ft_set_log_callback(nil, nil)
        ft_chat_set_event_callback(nil, nil)
        ft_chat_stop()
        if let engine = handle {
            ft_set_progress_callback(engine, nil, nil)
            ft_destroy(engine)
        }
    }

    // MARK: - Logging helper

    func appendLog(_ msg: String, level: TransferLogLevel = .info) {
        appendLine("[\(timeFormatter.string(from: Date()))][\(level.rawValue)][Transfer] \(msg)")
    }

    /// Append a log line that already has a timestamp prefix (e.g. from C++ LOG_* macros).
    /// Avoids double-timestamping.
    func appendTimestampedLog(_ msg: String) {
        appendLine(msg)
    }

    func clearLogs() {
        logMessages.removeAll()
        logKeys.removeAll()
    }

    private static func logKey(_ line: String) -> String {
        guard line.hasPrefix("["), let end = line.firstIndex(of: "]") else { return line }
        return String(line[line.index(after: end)...]).trimmingCharacters(in: .whitespaces)
    }

    private func appendLine(_ line: String) {
        let key = Self.logKey(line)
        guard !logKeys.contains(key) else { return }
        logKeys.insert(key)
        logMessages.append(LogEntry(text: line))
        if logMessages.count > 200 {
            for removed in logMessages.prefix(50) {
                logKeys.remove(Self.logKey(removed.text))
            }
            logMessages.removeFirst(50)
        }
    }

    // MARK: - Progress reset

    /// Feed the sampler from a progress callback; emits a lightly smoothed rate.
    func updateTransferSpeed(_ current: UInt64) {
        let now = Date().timeIntervalSinceReferenceDate
        defer { speedLastBytes = current; speedLastTime = now }
        // Bytes went backwards (a new transfer started) or first callback: reseed without a bogus spike.
        if current < speedLastBytes || speedLastTime == 0 { return }
        let dt = now - speedLastTime
        guard dt >= 0.1 else { return }  // skip micro-intervals; they would spike the rate
        let instant = Double(current - speedLastBytes) / dt
        transferSpeed = transferSpeed > 0 ? instant * 0.6 + transferSpeed * 0.4 : instant
    }

    /// Zero the rate readout and reseed the sampler.
    func zeroTransferSpeed() {
        speedLastBytes = 0
        speedLastTime = 0
        transferSpeed = 0
    }

    /// Reset progress state — called when switching to Receive tab
    /// so the previous send-completion bar doesn't linger.
    func resetProgress() {
        transferredBytes = 0
        totalBytes = 0
        progress = 0
        isBusy = false
        transferFileName = ""
        status.client = ""
        zeroTransferSpeed()
    }

    /// Reset the progress bar only when no client send/pull is in flight.
    /// Server start/stop must not clobber the progress of a concurrent client
    /// transfer: both roles share one engine. isBusy also guards the disconnect
    /// button, so it is never touched here.
    func resetProgressIfIdle() {
        guard !isBusy else { return }
        transferredBytes = 0
        totalBytes = 0
        progress = 0
        transferFileName = ""
        status.server = ""
        zeroTransferSpeed()
    }

    // MARK: - Utilities

    /// Resolve the primary local IPv4 address (en0 / Ethernet / WiFi).
    static func resolveLocalIP() -> String {
        var addr = "127.0.0.1"
        var ifaddr: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifaddr) == 0, let first = ifaddr else { return addr }
        defer { freeifaddrs(ifaddr) }

        for ptr in sequence(first: first, next: { $0.pointee.ifa_next }) {
            let flags = Int32(ptr.pointee.ifa_flags)
            guard let ifaName = ptr.pointee.ifa_name, let sa = ptr.pointee.ifa_addr else { continue }
            let name = String(cString: ifaName)

            guard sa.pointee.sa_family == UInt8(AF_INET),
                  (flags & Int32(IFF_UP)) != 0,
                  !name.hasPrefix("lo"),
                  !name.hasPrefix("utun"),
                  !name.hasPrefix("llw") else { continue }

            var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            // Use the struct size instead of BSD-only sa_len so this compiles for both IPv4 and IPv6.
            let saLen = socklen_t(MemoryLayout<sockaddr_in>.size)
            if getnameinfo(sa, saLen, &host, socklen_t(host.count), nil, 0, NI_NUMERICHOST) == 0 {
                addr = String(cString: host)
                if name == "en0" { break }
            }
        }
        return addr
    }
}
