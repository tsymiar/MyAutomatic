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
            appendLog("ERROR: invalid chat port \(chatPort) or discovery port \(chatDiscoveryPort)")
            return false
        }
        guard !chatRunning else { return true }

        ft_chat_set_event_callback(chatEventTrampoline,
                                   Unmanaged.passUnretained(self).toOpaque())
        let ret = ft_chat_start(chatName, serverIP, chatPortNumber,
                                discoveryPortNumber, chatDiscoveryAddress)
        guard ret == 0 else {
            appendLog("ERROR: chat start failed (code \(ret))")
            return false
        }
        chatRunning = true
        appendLog("LAN chat listening on udp/\(chatPortNumber) as \(chatName)")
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
            appendLog("ERROR: chat send failed (code \(ret))")
        }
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
            guard let data = try? Data(contentsOf: url) else {
                Task { @MainActor in self?.appendLog("ERROR: could not read chosen image") }
                return
            }
            Task { @MainActor in self?.sendChatImage(data) }
        }
    }

    /// Compress to the native 256KB base64 limit, then let MSI create the bubble.
    func sendChatImage(_ data: Data) {
        guard chatRunning, !chatTargetIP.isEmpty else { return }
        let base64: String
        let jpeg: Data
        if let compressed = chatImageBase64(data), let decoded = Data(base64Encoded: compressed) {
            base64 = compressed
            jpeg = decoded
        } else {
            // Fallback for already-small JPEGs that ImageIO cannot re-encode.
            let raw = data.base64EncodedString()
            guard raw.utf8.count <= kChatImageMaxBase64Bytes else {
                appendLog("ERROR: image could not be compressed below 256KB")
                return
            }
            base64 = raw
            jpeg = data
        }
        let ret = ft_chat_send_image(chatTargetIP, chatTargetPort, base64)
        if ret == 0 {
            chatOutgoingImages.append(jpeg)
            chatExpectedSends.append(.new)
            appendLog("Chat: sent image (\(base64.utf8.count) base64 bytes)")
        } else {
            appendLog("ERROR: image send failed (code \(ret))")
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
        case .sending, .sendingImage, .delivery:
            applyChatSendState(event)
        case .received(let ip, let name, let body):
            appendIncomingMessage(text: body, ip: ip, name: name, imageData: nil)
        case .image(let ip, let name, let base64):
            appendIncomingMessage(text: "[Photo]", ip: ip, name: name,
                                  imageData: Data(base64Encoded: base64))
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
            if case .restore(let bubbleID) = popExpectedSend() {
                chatPendingMessages[bubbleID] = (ip, id)
            } else {
                let message = ChatMessage(kind: .sent, text: body, peerName: chatName,
                                          peerIP: ip, peerPort: chatTargetPort,
                                          timestamp: Date(), status: .sending)
                appendMessage(message, pendingFor: (ip, id))
            }
        case .sendingImage(let ip, let id):
            if case .restore(let bubbleID) = popExpectedSend() {
                chatPendingMessages[bubbleID] = (ip, id)
            } else {
                let imageData = chatOutgoingImages.isEmpty ? nil : chatOutgoingImages.removeFirst()
                let message = ChatMessage(kind: .sent, text: "[Photo]", peerName: chatName,
                                          peerIP: ip, peerPort: chatTargetPort,
                                          timestamp: Date(), status: .sending,
                                          imageData: imageData)
                appendMessage(message, pendingFor: (ip, id))
            }
        case .delivery(_, let id, let delivered, let detail):
            // Native ids are unique per messenger instance; the ACK's reported
            // peer IP may differ from the dialed IP, so match by id only.
            guard let messageID = chatPendingMessages
                .first(where: { $0.value.1 == id })?.key else { return }
            if let index = chatMessages.firstIndex(where: { $0.id == messageID }) {
                chatMessages[index].status = delivered ? .delivered : .failed
                if !delivered && !detail.isEmpty { appendLog("Chat: \(detail)") }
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

    private func appendIncomingMessage(text: String, ip: String, name: String, imageData: Data?) {
        let message = ChatMessage(kind: .received, text: text, peerName: name,
                                  peerIP: ip, peerPort: 0, timestamp: Date(),
                                  imageData: imageData)
        appendMessage(message)
    }

    /// Retry in place: bubble stays, the next MST/MSI event re-binds it via the
    /// expectation FIFO instead of creating a new one.
    func retryMessage(_ message: ChatMessage) {
        guard chatRunning, message.kind == .sent, message.status == .failed,
              let index = chatMessages.firstIndex(where: { $0.id == message.id }) else { return }
        let ret: Int32
        if let jpeg = message.imageData {
            ret = ft_chat_send_image(message.peerIP, message.peerPort, jpeg.base64EncodedString())
        } else {
            ret = ft_chat_send_text(message.peerIP, message.peerPort, message.text)
        }
        guard ret == 0 else {
            appendLog("ERROR: retry failed (code \(ret))")
            return
        }
        chatMessages[index].status = .sending
        chatExpectedSends.append(.restore(message.id))
    }

    /// Abandon a retry: late ACKs are ignored, the bubble stays failed.
    func cancelRetry(_ message: ChatMessage) {
        guard message.kind == .sent, message.status == .sending,
              let index = chatMessages.firstIndex(where: { $0.id == message.id }) else { return }
        chatExpectedSends.removeAll { $0 == .restore(message.id) }
        chatPendingMessages.removeValue(forKey: message.id)
        chatMessages[index].status = .failed
    }

    func clearChatHistory() {
        chatMessages.removeAll()
        chatPendingMessages.removeAll()
        chatOutgoingImages.removeAll()
        chatExpectedSends.removeAll()
    }

    /// Safety net: a missing expectation falls back to creating a fresh bubble.
    private func popExpectedSend() -> ExpectedBubble {
        chatExpectedSends.isEmpty ? .new : chatExpectedSends.removeFirst()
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
