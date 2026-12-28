// Chat events and message handling stay together to avoid cross-file jumps
// swiftlint:disable file_length

import Foundation
import AppKit
import ImageIO
import UniformTypeIdentifiers
import FileTransferCore

// ──────────────────────────────────────────────────────────────────────────────
//  TransferCore — LAN chat backed by the KCP messenger in FileTransferCore.
//  Events arrive on C++ worker threads; the trampoline hops to the main actor
//  before any @Published state is touched.
// ──────────────────────────────────────────────────────────────────────────────

@MainActor
extension TransferCore {

    /// Install the event sink once and start listening. Returns false on a bad port.
    func startChat() -> Bool {
        guard let chatPortNumber = UInt16(chatPort), chatPortNumber > 0,
              let discoveryPortNumber = UInt16(chatDiscoveryPort),
              discoveryPortNumber > 0 else {
            appendLog("Invalid chat port \(chatPort) or discovery port \(chatDiscoveryPort)", level: .error)
            return false
        }
        guard !chatRunning else { return true }

        ft_chat_set_event_callback(chatEventTrampoline,
                                   Unmanaged.passUnretained(self).toOpaque())
        appendLog("Chat start: \(chatName) on \(serverIP), chat udp/\(chatPortNumber), "
                  + "discovery \(chatDiscoveryAddress):\(discoveryPortNumber)")
        let ret = ft_chat_start(chatName, serverIP, chatPortNumber,
                                discoveryPortNumber, chatDiscoveryAddress)
        guard ret == 0 else {
            appendLog("Chat start failed (code \(ret))", level: .error)
            return false
        }
        chatRunning = true
        return true
    }

    func stopChat() {
        guard chatRunning else { return }
        ft_chat_stop()
        chatRunning = false
        chatPeers.removeAll()
        chatExpectedSends.removeAll()
        appendLog("LAN chat over")
    }

    func refreshChat() {
        guard chatRunning else { return }
        ft_chat_refresh()
        appendLog("LAN discovery refreshed (announce sent, peers re-pushed)")
    }

    /// Queue a message for the selected peer. The sending bubble is created by
    /// the native SENDING event, which carries the id used for delivery updates.
    func sendChatMessage() {
        let text = chatDraft.trimmingCharacters(in: .whitespacesAndNewlines)
        guard chatRunning, !text.isEmpty, !chatTargetIP.isEmpty else { return }
        let ret = ft_chat_send_text(chatTargetIP, chatTargetPort, text)
        if ret == 0 {
            chatExpectedSends.append(.new)
            chatDraft = ""
        } else {
            appendLog("Chat send failed (code \(ret))", level: .error)
        }
    }

    // MARK: - Voice dictation

    /// Dictation language, forwarded for the settings Picker binding.
    var speechLocale: String {
        get { speechRecognizer.localeIdentifier }
        set { speechRecognizer.localeIdentifier = newValue }
    }

    /// Toggle mic dictation. Partial transcripts are mirrored into chatDraft by
    /// ChatView's onChange(of:) binding; stopping keeps the final text for review
    /// before sending (never auto-sends).
    func toggleVoiceInput() {
        guard chatRunning, !chatTargetIP.isEmpty else { return }
        Task { @MainActor in
            if speechRecognizer.isRecording {
                speechRecognizer.stopRecording()
            } else {
                await speechRecognizer.startRecording()
                if let err = speechRecognizer.errorMessage {
                    appendLog("Voice input: \(err)", level: .error)
                }
            }
        }
    }

    // MARK: - Voice memos (voice messages)

    /// Toggle voice message capture: first tap starts recording, second tap
    /// sends the memo, cancelVoiceMemo() discards it. Dictation and memos share
    /// the microphone, so starting one stops the other.
    func toggleVoiceMemo() {
        guard chatRunning, !chatTargetIP.isEmpty else { return }
        Task { @MainActor in
            if voiceRecorder.isRecording {
                sendVoiceMemo()
            } else {
                if speechRecognizer.isRecording { speechRecognizer.stopRecording() }
                voicePlayer.stop()
                await voiceRecorder.startRecording()
                if let err = voiceRecorder.errorMessage {
                    appendLog("Voice memo: \(err)", level: .error)
                }
            }
        }
    }

    /// Send whatever the recorder captured; nothing happens on a stray tap.
    func sendVoiceMemo() {
        guard chatRunning, let memo = voiceRecorder.finishRecording() else { return }
        sendChatAudio(memo.data, duration: memo.duration)
    }

    /// Discard the in-progress memo.
    func cancelVoiceMemo() {
        voiceRecorder.cancelRecording()
    }

    /// Play or pause a voice memo bubble.
    func toggleVoiceMemoPlayback(_ message: ChatMessage) {
        guard let data = message.audioData else { return }
        voicePlayer.toggle(message.id, data: data)
    }

    /// Present the system image picker and queue the chosen photo for the selected peer.
    func chooseChatImage() {
        guard chatRunning, !chatTargetIP.isEmpty else { return }
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.image]
        panel.allowsMultipleSelection = false
        panel.message = "Choose an image to send"
        panel.begin { [weak self] result in
            guard result == .OK, let url = panel.url else { return }
            // Read + compress off the main thread (up to 16 JPEG re-encodes).
            Task.detached(priority: .userInitiated) { [weak self] in
                guard let core = self else { return }
                let data = try? Data(contentsOf: url)
                let compressed = data.flatMap(chatImageBase64)
                await MainActor.run {
                    core.finishChatImage(raw: data, compressed: compressed)
                }
            }
        }
    }

    /// Compress in the background, then queue the send (drop-path entry).
    func sendChatImage(_ data: Data) {
        guard chatRunning, !chatTargetIP.isEmpty else { return }
        Task.detached(priority: .userInitiated) { [weak self] in
            guard let core = self else { return }
            let compressed = chatImageBase64(data)
            await MainActor.run {
                core.finishChatImage(raw: data, compressed: compressed)
            }
        }
    }

    /// Queue the send for the MSI event (compression already done).
    private func finishChatImage(raw: Data?, compressed: String?) {
        guard chatRunning, !chatTargetIP.isEmpty else { return }
        let base64: String
        let jpeg: Data
        if let compressed, let decoded = Data(base64Encoded: compressed) {
            base64 = compressed
            jpeg = decoded
        } else if let raw {
            // Fallback for already-small JPEGs that ImageIO cannot re-encode.
            let raw64 = raw.base64EncodedString()
            guard raw64.utf8.count <= kChatImageMaxBase64Bytes else {
                appendLog("Image could not be compressed below 256KB", level: .error)
                return
            }
            base64 = raw64
            jpeg = raw
        } else {
            appendLog("Could not read chosen image", level: .error)
            return
        }
        let ret = ft_chat_send_image(chatTargetIP, chatTargetPort, base64)
        if ret == 0 {
            chatOutgoingImages.append(jpeg)
            chatExpectedSends.append(.new)
            appendLog("Chat: sent image (\(base64.utf8.count) base64 bytes)")
        } else {
            appendLog("Image send failed (code \(ret))", level: .error)
        }
    }

    /// Queue a recorded voice memo for the selected peer (AAC bytes + duration).
    func sendChatAudio(_ data: Data, duration: TimeInterval) {
        guard chatRunning, !chatTargetIP.isEmpty else { return }
        let base64 = data.base64EncodedString()
        guard base64.utf8.count <= kChatImageMaxBase64Bytes else {
            appendLog("Voice memo exceeds the 256KB wire limit", level: .error)
            return
        }
        let ret = ft_chat_send_audio(chatTargetIP, chatTargetPort, base64)
        if ret == 0 {
            chatOutgoingAudio.append((data, duration))
            chatExpectedSends.append(.new)
            appendLog(String(format: "Chat: sent voice memo (%.1fs)", duration))
        } else {
            appendLog("Voice memo send failed (code \(ret))", level: .error)
        }
    }

    /// Select a peer from the discovered list (or clear the selection).
    func selectChatPeer(_ peer: ChatPeer?) {
        if let peer {
            chatTargetIP = peer.ip
            chatTargetPort = peer.port
        } else {
            chatTargetIP = ""
        }
    }

    // MARK: - Event handling

    func handleChatEvent(type: Int32, text: String) {
        let event = ChatEvent(type: type, text: text)
        switch event {
        case .peerClear, .peerAdd, .peerRemove:
            applyChatPeerEvent(event)
        case .listening(let ip, let port, let name):
            appendLog("LAN chat ready: \(name) (\(ip):\(port))")
        case .sending, .sendingImage, .sendingAudio, .delivery:
            applyChatSendState(event)
        case .received(let ip, let name, let body):
            appendIncomingMessage(text: body, ip: ip, name: name, imageData: nil)
        case .image(let ip, let name, let base64):
            appendIncomingMessage(text: "[Photo]", ip: ip, name: name,
                                  imageData: Data(base64Encoded: base64))
        case .audio(let ip, let name, let base64):
            let data = Data(base64Encoded: base64)
            appendIncomingMessage(text: "[Voice]", ip: ip, name: name,
                                  imageData: nil, audioData: data,
                                  audioDuration: data.map(audioDurationEstimate) ?? 0)
        case .unknown:
            break
        }
    }

    /// Peer list: add/remove/clear, retarget when the selected peer leaves
    private func applyChatPeerEvent(_ event: ChatEvent) {
        switch event {
        case .peerClear:
            chatPeers.removeAll()
        case .peerAdd(let ip, let port, let name):
            let peer = ChatPeer(ip: ip, port: port, name: name)
            if !chatPeers.contains(peer) { chatPeers.append(peer) }
        case .peerRemove(let ip, let port, let name):
            chatPeers.removeAll {
                $0.ip == ip && $0.port == port && $0.name == name
            }
            if chatTargetIP == ip, chatTargetPort == port { selectChatPeer(nil) }
        default:
            break
        }
    }

    /// MST/MSI create or re-bind a bubble; delivery events flip its status
    private func applyChatSendState(_ event: ChatEvent) {
        switch event {
        case .sending(let ip, let id, let body):
            bindOrCreateBubble(ip: ip, id: id, text: body, imageData: nil,
                expected: popExpectedSend(isImage: false, body: body, peerIP: ip))
        case .sendingImage(let ip, let id):
            let imageData = chatOutgoingImages.isEmpty ? nil : chatOutgoingImages.removeFirst()
            bindOrCreateBubble(ip: ip, id: id, text: "[Photo]", imageData: imageData,
                expected: popExpectedSend(isImage: true, body: "", peerIP: ip))
        case .sendingAudio(let ip, let id):
            let memo = chatOutgoingAudio.isEmpty ? nil : chatOutgoingAudio.removeFirst()
            bindOrCreateBubble(ip: ip, id: id, text: "[Voice]", imageData: nil,
                audio: memo,
                expected: popExpectedSend(isImage: false, isAudio: true, body: "[Voice]", peerIP: ip))
        case .delivery(_, let id, let delivered, let detail):
            // Native ids are unique per messenger instance; the ACK's reported
            // peer IP may differ from the dialed IP, so match by id only.
            guard let messageID = chatPendingMessages
                .first(where: { $0.value.1 == id })?.key else { return }
            if let index = chatMessages.firstIndex(where: { $0.id == messageID }) {
                chatMessages[index].status = delivered ? .delivered : .failed
                if !delivered && !detail.isEmpty { appendLog("Chat: \(detail)", level: .error) }
            }
            chatPendingMessages.removeValue(forKey: messageID)
        default:
            break
        }
    }

    /// Append a bubble, record its pending native id, keep the history bounded
    private func appendMessage(_ message: ChatMessage, pendingFor pending: (ip: String, id: UInt64)? = nil) {
        chatMessages.append(message)
        if let pending { chatPendingMessages[message.id] = pending }
        trimChatMessages()
    }

    /// Consume the send expectation: a matching restore re-binds the existing
    /// bubble, anything else creates a fresh one.
    private func bindOrCreateBubble(ip: String, id: UInt64, text: String,
                                    imageData: Data?,
                                    audio: (data: Data, duration: TimeInterval)? = nil,
                                    expected: ExpectedBubble?) {
        if case .restore(let bubbleID, _, _, _, _) = expected,
           let index = chatMessages.firstIndex(where: { $0.id == bubbleID }) {
            chatMessages[index].status = .sending
            chatPendingMessages[bubbleID] = (ip, id)
            return
        }
        let message = ChatMessage(kind: .sent, text: text, peerName: chatName,
                                  peerIP: ip, peerPort: chatPeerPort(for: ip),
                                  timestamp: Date(), status: .sending,
                                  imageData: imageData,
                                  audioData: audio?.data,
                                  audioDuration: audio?.duration ?? 0)
        appendMessage(message, pendingFor: (ip, id))
    }

    /// Port of the peer list entry for `ip`; the dialled port as fallback.
    private func chatPeerPort(for ip: String) -> UInt16 {
        chatPeers.first { $0.ip == ip }?.port ?? chatTargetPort
    }

    private func appendIncomingMessage(text: String, ip: String, name: String,
                                       imageData: Data?,
                                       audioData: Data? = nil,
                                       audioDuration: TimeInterval = 0) {
        let message = ChatMessage(kind: .received, text: text, peerName: name,
                                  peerIP: ip, peerPort: 0, timestamp: Date(),
                                  imageData: imageData,
                                  audioData: audioData,
                                  audioDuration: audioDuration)
        appendMessage(message)
    }

    /// Retry in place: bubble stays, the next MST/MSI event re-binds it via the
    /// expectation FIFO instead of creating a new one.
    func retryFailedMsg(_ message: ChatMessage) {
        guard chatRunning, message.kind == .sent, message.status == .failed,
              let index = chatMessages.firstIndex(where: { $0.id == message.id }) else { return }
        let ret: Int32
        if let jpeg = message.imageData {
            ret = ft_chat_send_image(message.peerIP, message.peerPort, jpeg.base64EncodedString())
        } else if let audio = message.audioData {
            ret = ft_chat_send_audio(message.peerIP, message.peerPort, audio.base64EncodedString())
        } else {
            ret = ft_chat_send_text(message.peerIP, message.peerPort, message.text)
        }
        guard ret == 0 else {
            appendLog("Retry failed (code \(ret))", level: .error)
            return
        }
        chatMessages[index].status = .sending
        if message.audioData != nil {
            chatOutgoingAudio.append((message.audioData!, message.audioDuration))
        }
        chatExpectedSends.append(.restore(id: message.id, peerIP: message.peerIP,
                                          body: message.text, isImage: message.imageData != nil,
                                          isAudio: message.audioData != nil))
    }

    /// Abandon a retry: late ACKs are ignored, the bubble stays failed.
    func cancelRetry(_ message: ChatMessage) {
        guard message.kind == .sent, message.status == .sending,
              let index = chatMessages.firstIndex(where: { $0.id == message.id }) else { return }
        chatExpectedSends.removeAll {
            if case .restore(let id, _, _, _, _) = $0 { return id == message.id }
            return false
        }
        chatPendingMessages.removeValue(forKey: message.id)
        chatMessages[index].status = .failed
    }

    func clearChatHistory() {
        chatMessages.removeAll()
        chatPendingMessages.removeAll()
        chatOutgoingImages.removeAll()
        chatOutgoingAudio.removeAll()
        chatExpectedSends.removeAll()
    }

    /// Consume the first matching expectation; stale restores are dropped so
    /// they can't bind a later message to the wrong bubble.
    private func popExpectedSend(isImage: Bool, isAudio: Bool = false,
                                 body: String, peerIP: String) -> ExpectedBubble? {
        guard !chatExpectedSends.isEmpty else { return nil }
        for index in chatExpectedSends.indices {
            let expected = chatExpectedSends[index]
            if case .new = expected {
                chatExpectedSends.remove(at: index)
                return expected
            }
            if case .restore(let id, let ip, _, let expectedImage, let expectedAudio) = expected {
                let alive = chatMessages.first { $0.id == id }
                let matches = ip == peerIP && expectedImage == isImage
                    && expectedAudio == isAudio
                    && alive?.status == .sending
                    && (isImage || isAudio || alive?.text == body)
                if matches {
                    chatExpectedSends.remove(at: index)
                    return expected
                }
                // Stale: drop it and keep scanning.
                chatExpectedSends.remove(at: index)
            }
        }
        return nil
    }

    private func trimChatMessages() {
        let overflow = chatMessages.count - 300
        guard overflow > 0 else { return }
        let removed = chatMessages.prefix(overflow)
        for message in removed { chatPendingMessages.removeValue(forKey: message.id) }
        chatMessages.removeFirst(overflow)
    }
}

private let kChatImageMaxBase64Bytes = 256 * 1024

/// Voice memos are recorded as AAC at 32kbps mono → ~4000 bytes per second.
/// The wire payload carries no duration, so receivers estimate from size.
let kVoiceBytesPerSecond: Double = 4000

/// Estimate a voice memo's length from its decoded byte count.
func audioDurationEstimate(_ data: Data) -> TimeInterval {
    max(0.5, Double(data.count) / kVoiceBytesPerSecond)
}

/// Compress an arbitrary image to a JPEG base64 string within the native wire limit.
/// ImageIO handles HEIC/PNG/JPEG alike; NSImage.cgImage() returns nil for some HEIC files.
private func chatImageBase64(_ data: Data) -> String? {
    guard let source = CGImageSourceCreateWithData(data as CFData, nil),
          let cg = CGImageSourceCreateImageAtIndex(source, 0, nil) else { return nil }
    for side in [1024, 800, 640, 480] {
        for quality: CGFloat in [0.8, 0.7, 0.6, 0.5] {
            guard let base64 = jpegBase64(cg, maxSide: side, quality: quality) else { continue }
            if base64.utf8.count <= kChatImageMaxBase64Bytes { return base64 }
        }
    }
    return nil
}

private func jpegBase64(_ image: CGImage, maxSide: Int, quality: CGFloat) -> String? {
    let scale = min(1, CGFloat(maxSide) / CGFloat(max(image.width, image.height)))
    let width = max(1, Int(CGFloat(image.width) * scale))
    let height = max(1, Int(CGFloat(image.height) * scale))
    guard let ctx = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8,
                              bytesPerRow: 0, space: CGColorSpaceCreateDeviceRGB(),
                              bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return nil }
    ctx.draw(image, in: CGRect(x: 0, y: 0, width: width, height: height))
    guard let cg = ctx.makeImage() else { return nil }
    let rep = NSBitmapImageRep(cgImage: cg)
    guard let jpeg = rep.representation(using: .jpeg,
                                        properties: [.compressionFactor: quality]) else { return nil }
    return jpeg.base64EncodedString()
}

/// C callback trampoline at file scope so its address stays valid for the ABI.
private func chatEventTrampoline(_ userData: UnsafeMutableRawPointer?,
                                 _ type: Int32,
                                 _ message: UnsafePointer<CChar>?) {
    guard let userData, let message else { return }
    let core = Unmanaged<TransferCore>.fromOpaque(userData).takeUnretainedValue()
    let text = String(cString: message)
    Task { @MainActor in
        core.handleChatEvent(type: type, text: text)
    }
}
