import Foundation
import FileTransferCore

// FT_EVT_* C enum imports as Int; widen once to UInt32 (the callback event type).
private let evtNone          = UInt32(FT_EVT_NONE)
private let evtSessionOpened = UInt32(FT_EVT_SESSION_OPENED)
private let evtSessionClosed = UInt32(FT_EVT_SESSION_CLOSED)
private let evtReceiveStart  = UInt32(FT_EVT_RECEIVE_START)
private let evtComplete      = UInt32(FT_EVT_TRANSFER_COMPLETE)
private let evtCancelled     = UInt32(FT_EVT_TRANSFER_CANCELLED)

/// Batches C++ log lines into one main-thread delivery.
final class LogRelay {
    static let shared = LogRelay()

    private let lock = NSLock()
    private var pending: [String] = []
    private var scheduled = false
    private var deliver: (([String]) -> Void)?

    func setDeliver(_ block: (([String]) -> Void)?) {
        lock.lock()
        deliver = block
        lock.unlock()
    }

    func enqueue(_ line: String) {
        lock.lock()
        pending.append(line)
        if pending.count > 200 { pending.removeFirst(pending.count - 200) }
        guard !scheduled else { lock.unlock(); return }
        scheduled = true
        lock.unlock()
        DispatchQueue.main.async { [weak self] in self?.flush() }
    }

    private func flush() {
        lock.lock()
        let lines = pending
        pending.removeAll(keepingCapacity: true)
        scheduled = false
        let block = deliver
        lock.unlock()
        block?(lines)
    }
}

// ──────────────────────────────────────────────────────────────────────────────
//  TransferCore — C callback wiring and progress handling
//  Both trampolines pass self to C as userData via Unmanaged, so no global
//  state is needed.
// ──────────────────────────────────────────────────────────────────────────────

@MainActor
extension TransferCore {

    // MARK: - Callback wiring (uses Unmanaged to avoid global state)

    /// Called by makeEngine() in +Engine, so it cannot be private.
    func installCallbacks(_ engine: FT_Handle) {
        let progTrampoline: FT_ProgressCallback = { rawSelf, cur, tot, stPtr, event in
            let status = stPtr.map { String(cString: $0) } ?? ""
            let core = Unmanaged<TransferCore>.fromOpaque(rawSelf!).takeUnretainedValue()
            DispatchQueue.main.async {
                core.handleProgress(current: cur, total: tot, status: status, event: event)
            }
        }
        callbackRef = progTrampoline
        ft_set_progress_callback(engine, progTrampoline, Unmanaged.passUnretained(self).toOpaque())

        LogRelay.shared.setDeliver { [weak self] lines in
            Task { @MainActor in
                guard let self else { return }
                for line in lines { self.appendTimestampedLog(line) }
            }
        }
        let logTrampoline: FT_LogCallback = { _, msgPtr in
            LogRelay.shared.enqueue(msgPtr.map { String(cString: $0) } ?? "")
        }
        logCallbackRef = logTrampoline
        ft_set_log_callback(logTrampoline, nil)
    }

    /// Called on the main thread by the trampoline above.
    /// `event` is the C-side FT_EVT_* code; event types are decided by the
    /// code, never by parsing the status string.
    private func handleProgress(current: UInt64, total: UInt64, status: String, event: UInt8) {
        let evt = UInt32(event)

        // Session events only refresh the device list; they must not overwrite the status bar or progress.
        guard evt != evtSessionOpened, evt != evtSessionClosed else {
            refreshDevices()
            return
        }

        updateProgressState(current: current, total: total, text: status)
        // Route binding by the "[ip:port] " prefix so send/receive don't cross-bind.
        let serverSide = status.hasPrefix("[")
        updateActiveTask(evt: evt, current: current, serverSide: serverSide)
        if evt == evtReceiveStart { beginReceiveTask(total: total, status: status, serverSide: serverSide) }
        if evt == evtComplete || evt == evtCancelled {
            zeroTransferSpeed()
            finishTerminalTask(evt: evt, status: status, serverSide: serverSide)
        }
    }

    /// Index of the newest in-flight task in the given role bucket, if any.
    private func activeTaskIndex(serverSide: Bool) -> Int? {
        let ids = serverSide ? inFlightReceiveTaskIDs : inFlightSendTaskIDs
        return ids.last.flatMap { id in transferTasks.firstIndex { $0.id == id } }
    }

    /// Write @Published only on change so each callback doesn't recompute the whole view tree.
    private func updateProgressState(current: UInt64, total: UInt64, text: String) {
        // Status-only events (0/0): update text, leave the bar alone.
        guard !(current == 0 && total == 0) else {
            if text.hasPrefix("[") {
                if status.server != text { status.server = text }
            } else {
                if status.client != text { status.client = text }
            }
            return
        }
        if transferredBytes != current { transferredBytes = current }
        if totalBytes != total { totalBytes = total }
        updateTransferSpeed(current)
        // Server-side progress carries an [ip:port] prefix; client-side does not. Route on that.
        if text.hasPrefix("[") {
            if status.server != text { status.server = text }
        } else {
            if status.client != text { status.client = text }
        }
        let newProgress = total > 0 ? Double(current) / Double(total) : 0
        if progress != newProgress { progress = newProgress }
    }

    /// Bind progress/terminal events only to the task this transfer created.
    private func updateActiveTask(evt: UInt32, current: UInt64, serverSide: Bool) {
        guard let idx = activeTaskIndex(serverSide: serverSide) else { return }
        if transferTasks[idx].bytesTransferred != current {
            transferTasks[idx].bytesTransferred = current
        }
        switch evt {
        case evtComplete:
            transferTasks[idx].status = .completed
        case evtCancelled:
            transferTasks[idx].status = .cancelled
        case evtNone:
            if transferTasks[idx].status == .pending {
                transferTasks[idx].status = .transferring
            }
        default:
            break
        }
    }

    /// Receive task: both a server push and a client pull emit this event; total is the real file size.
    private func beginReceiveTask(total: UInt64, status: String, serverSide: Bool) {
        let name = receiveFileName(status)
        transferFileName = name
        var task = TransferTask(
            fileName: name, fileSize: total,
            direction: .receiving, peerIP: peerAddress(status)
        )
        task.status = .transferring
        transferTasks.append(task)
        if serverSide {
            inFlightReceiveTaskIDs.append(task.id)
        } else {
            inFlightSendTaskIDs.append(task.id)
        }
        pruneHistory()
    }

    /// Complete/cancelled event: C++ appends the real on-disk path after "|"; duplicate names may carry a -N suffix.
    private func finishTerminalTask(evt: UInt32, status: String, serverSide: Bool) {
        let parts = status.split(separator: "|", maxSplits: 1, omittingEmptySubsequences: false)
        let pathHint = parts.count == 2 && !parts[1].isEmpty ? String(parts[1]) : nil
        if let pathHint {
            transferFileName = URL(fileURLWithPath: pathHint).lastPathComponent
        }

        if evt == evtComplete, let idx = activeTaskIndex(serverSide: serverSide),
           transferTasks[idx].direction == .receiving, let pathHint {
            recordReceivedFile(transferTasks[idx], savedAt: pathHint)
        }
        if let activeID = (serverSide ? inFlightReceiveTaskIDs : inFlightSendTaskIDs).last {
            if serverSide {
                inFlightReceiveTaskIDs.removeAll { $0 == activeID }
            } else {
                inFlightSendTaskIDs.removeAll { $0 == activeID }
            }
        }
    }

    /// Only the current receive task produces a record; historical tasks are untouched.
    private func recordReceivedFile(_ task: TransferTask, savedAt pathHint: String) {
        let url = URL(fileURLWithPath: pathHint)
        guard !receivedFiles.contains(where: { $0.savedPath == url }) else { return }
        receivedFiles.append(ReceivedFile(
            fileName: url.lastPathComponent, fileSize: task.fileSize,
            fromIP: task.peerIP, savedPath: url, receivedAt: Date()
        ))
    }

    /// Extract the "[ip:port] " prefix emitted by the server for peer events.
    private func peerAddress(_ status: String) -> String {
        guard status.hasPrefix("["), let close = status.firstIndex(of: "]") else { return "" }
        return String(status[status.index(after: status.startIndex)..<close])
    }

    private func receiveFileName(_ status: String) -> String {
        var s = status
        if s.hasPrefix("["), let close = s.firstIndex(of: "]") {
            s = String(s[s.index(after: close)...]).trimmingCharacters(in: .whitespaces)
        }
        for prefix in ["Receiving: ", "Pulling: "] where s.hasPrefix(prefix) {
            return String(s.dropFirst(prefix.count))
        }
        return s
    }

    // MARK: - History

    /// Whether the task's peer is still connected. Sending rides the client
    /// connection; receiving matches a server-side device entry.
    private func peerOnline(_ task: TransferTask) -> Bool {
        switch task.direction {
        case .sending:
            return isConnected
        case .receiving:
            guard isServerRunning else { return false }  // no server, no live transfer
            let parts = task.peerIP.split(separator: ":")  // "ip:port" from the event prefix
            guard parts.count == 2, let port = UInt16(parts[1]) else { return true }
            guard let device = devices.first(where: {
                $0.ip == String(parts[0]) && $0.port == port
            }) else { return true }  // unknown peer: assume alive, keep the row locked
            return device.online
        }
    }

    /// Delete is offered for unfinished rows; an in-flight row stays locked
    /// while its peer is online so a live transfer cannot lose its history row.
    func canDeleteHistoryTask(_ task: TransferTask) -> Bool {
        guard task.status != .completed else { return false }
        guard task.status == .transferring || task.status == .pending else { return true }
        return !peerOnline(task)
    }

    /// Drop one history row; the id leaves both buckets first so a late callback can't bind it.
    func removeHistoryTask(_ id: UUID) {
        inFlightSendTaskIDs.removeAll { $0 == id }
        inFlightReceiveTaskIDs.removeAll { $0 == id }
        transferTasks.removeAll { $0.id == id }
    }

    /// History cap, applied on each task append.
    private static var maxHistoryTasks: Int { 50 }

    /// GC orphan in-flight ids, then cap by dropping the oldest settled rows.
    func pruneHistory() {
        let live = { (id: UUID) in
            self.transferTasks.contains { $0.id == id && $0.status == .transferring }
        }
        inFlightSendTaskIDs.removeAll { !live($0) }
        inFlightReceiveTaskIDs.removeAll { !live($0) }
        let settled = { (task: TransferTask) in
            task.status != .transferring
                && !self.inFlightSendTaskIDs.contains(task.id)
                && !self.inFlightReceiveTaskIDs.contains(task.id)
        }
        while transferTasks.count > Self.maxHistoryTasks,
              let idx = transferTasks.firstIndex(where: settled) {
            transferTasks.remove(at: idx)
        }
    }

    /// Clear keeps cancelled rows in the task list: the peer may still hold a
    /// partial file from a cancelled send (see `pendingPartialNames`), so the
    /// row stays as a reminder until it is deleted from its context menu.
    private func keptByClear(_ task: TransferTask) -> Bool {
        task.status == .cancelled
    }

    /// True when Clear would remove something — cancelled rows alone don't count.
    var hasClearableHistory: Bool {
        if !receivedFiles.isEmpty { return true }
        return transferTasks.contains { task in
            !keptByClear(task)
                && !inFlightSendTaskIDs.contains(task.id)
                && !inFlightReceiveTaskIDs.contains(task.id)
        }
    }

    /// Clear settled rows and the received list; in-flight rows stay for their
    /// callback, cancelled rows stay until individually deleted.
    func clearFinishedHistory() {
        pruneHistory()  // GC so orphan rows can go too
        transferTasks.removeAll { task in
            !keptByClear(task)
                && !inFlightSendTaskIDs.contains(task.id)
                && !inFlightReceiveTaskIDs.contains(task.id)
        }
        receivedFiles.removeAll()
    }
}
