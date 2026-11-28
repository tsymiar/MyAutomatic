import SwiftUI
import AppKit
import Combine
import UniformTypeIdentifiers

// MARK: - Chat View (LAN text/photo chat over KCP, interoperable with Device2Device)

struct ChatView: View {
    @EnvironmentObject var core: TransferCore
    @State private var previewImage: NSImage?
    @State private var controlsExpanded = false

    var body: some View {
        VStack(spacing: 0) {
            header
            Divider()
            HStack(spacing: 0) {
                peerList
                Divider()
                conversation
                Divider()
                controlPanel
            }
        }
        .frame(minWidth: 0, maxWidth: .infinity, minHeight: 0, maxHeight: .infinity)
        .overlay {
            if let image = previewImage {
                ImagePreview(image: image) { previewImage = nil }
            }
        }
    }

    private var header: some View {
        HStack(spacing: 10) {
            Image(systemName: core.chatRunning ? "bubble.left.and.bubble.right.fill"
                                               : "bubble.left.and.bubble.right")
                .font(.title3)
                .foregroundColor(core.chatRunning ? .green : .secondary)
            Text("LAN Chat")
                .font(.title2.bold())
            Text(core.chatRunning ? "Listening" : "Stopped")
                .font(.caption)
                .foregroundColor(core.chatRunning ? .green : .secondary)
            Spacer()
            Text(verbatim: "udp/\(core.chatPort)")
                .font(.caption)
                .foregroundColor(.secondary)
        }
        .padding(.horizontal)
        .padding(.vertical, 10)
    }

    private var peerList: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(verbatim: "Peers (\(core.chatPeers.count))")
                .font(.caption.bold())
                .foregroundColor(.secondary)
            if core.chatPeers.isEmpty {
                Text(core.chatRunning ? "Waiting for peers…" : "Start chat to discover peers")
                    .font(.caption)
                    .foregroundColor(.secondary)
            } else {
                List(core.chatPeers) { peer in
                    Button {
                        core.selectChatPeer(peer)
                    } label: {
                        HStack {
                            Image(systemName: core.chatTargetIP == peer.ip
                                  && core.chatTargetPort == peer.port
                                  ? "checkmark.circle.fill" : "circle")
                                .foregroundColor(.accentColor)
                            VStack(alignment: .leading) {
                                Text(peer.name).font(.body)
                                Text(verbatim: peer.ip + ":" + String(peer.port))
                                    .font(.caption2)
                                    .foregroundColor(.secondary)
                            }
                        }
                    }
                    .buttonStyle(.plain)
                }
                .listStyle(.plain)
                .frame(maxHeight: .infinity)
            }
            Spacer()
        }
        .frame(width: 190)
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
    }

    private var conversation: some View {
        VStack(spacing: 0) {
            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 10) {
                        ForEach(core.chatMessages) { message in
                            bubble(message)
                                .id(message.id)
                        }
                    }
                    .padding()
                }
                .onChange(of: core.chatMessages.count) { _ in
                    if let last = core.chatMessages.last {
                        withAnimation { proxy.scrollTo(last.id, anchor: .bottom) }
                    }
                }
            }

            Divider()

            HStack(spacing: 8) {
                Button {
                    core.chooseChatImage()
                } label: {
                    Image(systemName: "paperclip")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundColor(.accentColor)
                        .frame(width: 32, height: 32)
                        .background(Circle().fill(Color.accentColor.opacity(0.12)))
                }
                .buttonStyle(.plain)
                .help("Send a photo (or drop one here)")
                .disabled(!core.chatRunning || core.chatTargetIP.isEmpty)

                MacTextField(text: $core.chatDraft, placeholder: "type a message…",
                             height: 32,
                             isDisabled: !core.chatRunning || core.chatTargetIP.isEmpty,
                             onSubmit: { core.sendChatMessage() })
                Button {
                    core.sendChatMessage()
                } label: {
                    Image(systemName: "paperplane.fill")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundColor(.white)
                        .frame(width: 32, height: 32)
                        .background(Circle().fill(canSend ? Color.accentColor
                                                          : Color.secondary.opacity(0.3)))
                }
                .buttonStyle(.plain)
                .disabled(!canSend)
                .help("send message")
            }
            .padding()
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .onDrop(of: [UTType.image], isTargeted: nil) { providers in
            guard let provider = providers.first else { return false }
            provider.loadDataRepresentation(forTypeIdentifier: UTType.image.identifier) { data, _ in
                guard let data else { return }
                Task { @MainActor in core.sendChatImage(data) }
            }
            return true
        }
        .overlay(Group {
            if core.chatTargetIP.isEmpty {
                Text("Select a peer to start chatting")
                    .font(.callout)
                    .foregroundColor(.secondary)
            }
        })
    }

    /// Collapsible right-hand column: full settings when expanded, icon-only when folded.
    private var controlPanel: some View {
        VStack(spacing: 12) {
            if controlsExpanded {
                ScrollView {
                    VStack(alignment: .leading, spacing: 12) {
                        Text("Chat Controls").font(.headline)
                        Divider()
                        settingRow("Name", $core.chatName, placeholder: "Device name")
                        settingRow("Chat port", $core.chatPort, placeholder: "39001", width: 70)
                        settingRow("Discovery port", $core.chatDiscoveryPort,
                                   placeholder: "39000", width: 70)
                        settingRow("Discovery addr", $core.chatDiscoveryAddress,
                                   placeholder: "255.255.255.255")
                        Toggle("Switch to Chat on new message", isOn: $core.chatAutoSwitch)
                            .font(.callout)
                            .fixedSize(horizontal: false, vertical: true)
                        if !core.chatAutoSwitch {
                            Toggle("Hide message content in notifications",
                                   isOn: $core.chatHideNotificationBody)
                                .font(.callout)
                                .transition(.opacity.combined(with: .move(edge: .top)))
                            Text("Off: macOS notification instead of switching.")
                                .font(.caption)
                                .foregroundColor(.secondary)
                                .transition(.opacity)
                        }
                        Text("Restart chat to apply port and address changes.")
                            .font(.caption)
                            .foregroundColor(.secondary)
                    }
                }
                .frame(width: 200)
                .frame(maxHeight: .infinity)
            } else {
                VStack(spacing: 16) {
                    startStopIcon
                    refreshIcon
                    clearIcon
                }
            }

            Spacer(minLength: 0)

            if controlsExpanded {
                VStack(spacing: 8) {
                    startStopButton
                    HStack(spacing: 8) {
                        refreshButton
                        clearButton
                    }
                }
                .frame(width: 200)
            }

            Button {
                withAnimation(.easeInOut(duration: 0.15)) { controlsExpanded.toggle() }
            } label: {
                Image(systemName: controlsExpanded ? "chevron.right" : "chevron.left")
            }
            .buttonStyle(.borderless)
            .help(controlsExpanded ? "Collapse controls" : "Expand controls")
        }
        .padding()
        .frame(maxHeight: .infinity, alignment: .top)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.4))
    }

    private var startStopButton: some View {
        Button {
            if core.chatRunning { core.stopChat() } else { _ = core.startChat() }
        } label: {
            Label(core.chatRunning ? "Over" : "Start",
                  systemImage: core.chatRunning ? "stop.circle" : "play.circle")
                .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderedProminent)
    }

    private var startStopIcon: some View {
        Button {
            if core.chatRunning { core.stopChat() } else { _ = core.startChat() }
        } label: {
            Image(systemName: core.chatRunning ? "stop.circle.fill" : "play.circle.fill")
                .font(.title2)
                .foregroundColor(core.chatRunning ? .red : .green)
        }
        .buttonStyle(.borderless)
        .help(core.chatRunning ? "Over chat" : "Start chat")
    }

    private var refreshButton: some View {
        Button { core.refreshChat() } label: {
            Label("Refresh", systemImage: "arrow.triangle.2.circlepath")
                .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderless)
        .disabled(!core.chatRunning)
    }

    private var refreshIcon: some View {
        Button { core.refreshChat() } label: {
            Image(systemName: "arrow.triangle.2.circlepath").font(.title3)
        }
        .buttonStyle(.borderless)
        .disabled(!core.chatRunning)
        .help("Refresh peers")
    }

    private var clearButton: some View {
        Button(role: .destructive) { core.clearChatHistory() } label: {
            Label("Clear", systemImage: "trash")
                .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderless)
        .disabled(core.chatMessages.isEmpty)
    }

    private var clearIcon: some View {
        Button(role: .destructive) { core.clearChatHistory() } label: {
            Image(systemName: "trash").font(.title3)
        }
        .buttonStyle(.borderless)
        .disabled(core.chatMessages.isEmpty)
        .help("Clear history")
    }

    @ViewBuilder
    private func settingRow(_ label: String, _ text: Binding<String>,
                            placeholder: String, width: CGFloat? = nil) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label).font(.caption).foregroundColor(.secondary)
            MacTextField(text: text, placeholder: placeholder, width: width)
        }
    }

    @ViewBuilder
    private func bubble(_ message: ChatMessage) -> some View {
        let sent = message.kind == .sent
        HStack(alignment: .bottom, spacing: 6) {
            if sent { Spacer(minLength: 0) }
            if !sent {
                peerAvatar(message.peerName)
            }
            VStack(alignment: sent ? .trailing : .leading, spacing: 3) {
                if !sent {
                    HStack(spacing: 5) {
                        Text(message.peerName)
                        Text(chatTimeFormatter.string(from: message.timestamp))
                            .fontWeight(.regular)
                    }
                    .font(.caption2.bold())
                    .foregroundColor(.secondary)
                }

                if let data = message.imageData, let image = NSImage(data: data) {
                    Image(nsImage: image)
                        .resizable()
                        .scaledToFit()
                        .frame(maxWidth: 260, maxHeight: 200)
                        .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
                        .overlay(RoundedRectangle(cornerRadius: 12, style: .continuous)
                            .strokeBorder(Color.primary.opacity(0.08)))
                        .onTapGesture { previewImage = image }
                } else {
                    Text(message.text)
                        .font(.body)
                        .textSelection(.enabled)
                        .foregroundColor(sent ? .white : .primary)
                        .padding(.horizontal, 11)
                        .padding(.vertical, 7)
                        .background(BubbleShape(tailRight: sent)
                            .fill(sent ? Color.accentColor
                                      : Color(nsColor: .controlBackgroundColor)))
                        .overlay(BubbleShape(tailRight: sent)
                            .stroke(Color.primary.opacity(sent ? 0 : 0.08), lineWidth: 1))
                }

                if sent {
                    statusRow(message)
                }
            }
            .frame(maxWidth: 420, alignment: sent ? .trailing : .leading)
            if !sent { Spacer(minLength: 0) }
        }
    }

    /// 24pt initial avatar; hue is stable per peer name.
    private func peerAvatar(_ name: String) -> some View {
        Text(String(name.first ?? "?"))
            .font(.caption.bold())
            .foregroundColor(.white)
            .frame(width: 24, height: 24)
            .background(Circle().fill(Color(hue: avatarHue(name),
                                            saturation: 0.45, brightness: 0.75)))
    }

    private func avatarHue(_ name: String) -> Double {
        let sum = name.unicodeScalars.reduce(0 as UInt32) { $0 &+ $1.value }
        return Double(sum % 360) / 360
    }

    /// Chat up + peer selected + non-empty draft.
    private var canSend: Bool {
        core.chatRunning && !core.chatTargetIP.isEmpty
            && !core.chatDraft.trimmingCharacters(in: .whitespaces).isEmpty
    }

    /// Time + delivery state for outgoing bubbles.
    private func statusRow(_ message: ChatMessage) -> some View {
        HStack(spacing: 4) {
            Text(chatTimeFormatter.string(from: message.timestamp))
                .font(.caption2)
                .foregroundColor(.secondary)
            switch message.status {
            case .sending:
                Image(systemName: "clock")
                    .font(.caption2)
                    .foregroundColor(.secondary)
                    .help("sending…")
                Button { core.cancelRetry(message) } label: {
                    Image(systemName: "xmark.circle.fill")
                        .font(.caption)
                }
                .buttonStyle(.plain)
                .help("cancel and mark as failed")
            case .delivered:
                Image(systemName: "checkmark")
                    .font(.caption2.weight(.semibold))
                    .foregroundColor(.green)
                    .help("delivered")
            case .failed:
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.caption2)
                    .foregroundColor(.red)
                    .help("failed to deliver")
                Button { core.retryMessage(message) } label: {
                    Image(systemName: "arrow.clockwise.circle.fill")
                        .font(.caption)
                }
                .buttonStyle(.plain)
                .help("retry sending")
            }
        }
    }
}

/// Rounded rect with a 4pt tail corner on the speaking side (outgoing: bottom-right).
private struct BubbleShape: Shape {
    let tailRight: Bool

    func path(in rect: CGRect) -> Path {
        let radius: CGFloat = 12, tail: CGFloat = 4
        let bl = tailRight ? radius : tail
        let br = tailRight ? tail : radius
        var outline = Path()
        outline.move(to: CGPoint(x: rect.minX + radius, y: rect.minY))
        outline.addLine(to: CGPoint(x: rect.maxX - radius, y: rect.minY))
        outline.addArc(center: CGPoint(x: rect.maxX - radius, y: rect.minY + radius), radius: radius,
                       startAngle: .degrees(270), endAngle: .degrees(0), clockwise: false)
        outline.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY - br))
        outline.addArc(center: CGPoint(x: rect.maxX - br, y: rect.maxY - br), radius: br,
                       startAngle: .degrees(0), endAngle: .degrees(90), clockwise: false)
        outline.addLine(to: CGPoint(x: rect.minX + bl, y: rect.maxY))
        outline.addArc(center: CGPoint(x: rect.minX + bl, y: rect.maxY - bl), radius: bl,
                       startAngle: .degrees(90), endAngle: .degrees(180), clockwise: false)
        outline.addLine(to: CGPoint(x: rect.minX, y: rect.minY + radius))
        outline.addArc(center: CGPoint(x: rect.minX + radius, y: rect.minY + radius), radius: radius,
                       startAngle: .degrees(180), endAngle: .degrees(270), clockwise: false)
        outline.closeSubpath()
        return outline
    }
}

/// Full image with pinch/scroll zoom around the pointer, drag to pan, double-click to reset.
private struct ImagePreview: View {
    let image: NSImage
    let close: () -> Void

    @State private var scale: CGFloat = 1
    @State private var offset: CGSize = .zero
    @State private var gestureScale: CGFloat = 1
    @State private var dragStart: CGSize = .zero

    private let minScale: CGFloat = 1
    private let maxScale: CGFloat = 8

    var body: some View {
        GeometryReader { geo in
            ZStack {
                Color.black.opacity(0.88).ignoresSafeArea()

                Image(nsImage: image)
                    .resizable()
                    .scaledToFit()
                    .frame(width: geo.size.width - 64, height: geo.size.height - 96)
                    .scaleEffect(scale)
                    .offset(offset)
                    .contentShape(Rectangle())
                    .gesture(
                        MagnificationGesture()
                            .onChanged { value in
                                let factor = value / gestureScale
                                gestureScale = value
                                zoom(by: factor, around: mousePoint(in: geo), bounds: geo.size)
                            }
                            .onEnded { _ in gestureScale = 1; clampOffset(bounds: geo.size) }
                    )
                    .simultaneousGesture(
                        DragGesture()
                            .onChanged { value in
                                guard scale > 1 else { return }
                                offset = CGSize(width: dragStart.width + value.translation.width,
                                                height: dragStart.height + value.translation.height)
                            }
                            .onEnded { _ in dragStart = offset; clampOffset(bounds: geo.size) }
                    )
                    .onTapGesture(count: 2) {
                        withAnimation(.easeOut(duration: 0.15)) {
                            if scale > 1 {
                                scale = 1
                                offset = .zero
                                dragStart = .zero
                            } else {
                                scale = 2.5
                                offset = .zero
                                dragStart = .zero
                            }
                        }
                    }

                VStack {
                    Spacer()
                    HStack(spacing: 16) {
                        Text("Scroll or pinch to zoom · drag to pan · double-click to reset")
                            .font(.caption)
                            .foregroundColor(.secondary)
                        Button("Close", action: close)
                            .keyboardShortcut(.escape)
                    }
                    .padding(.bottom, 20)
                }
            }
            .contentShape(Rectangle())
            .onTapGesture { if scale <= 1 { close() } }
            .onReceive(scrollWheelPublisher) { event in
                let factor = pow(1.002, -event.scrollingDeltaY)
                zoom(by: factor, around: event.locationInWindow, bounds: geo.size)
                clampOffset(bounds: geo.size)
            }
            .onAppear { ScrollWheelMonitor.shared.install() }
            .onDisappear { ScrollWheelMonitor.shared.uninstall() }
        }
    }

    /// Keep the content point under the cursor fixed while scaling.
    private func zoom(by factor: CGFloat, around point: CGPoint, bounds: CGSize) {
        let newScale = min(max(scale * factor, minScale), maxScale)
        guard newScale != scale else { return }
        let actual = newScale / scale
        let center = CGPoint(x: bounds.width / 2, y: bounds.height / 2)
        let px = point.x - center.x
        let py = point.y - center.y
        offset = CGSize(width: px - (px - offset.width) * actual,
                        height: py - (py - offset.height) * actual)
        scale = newScale
        if scale <= minScale { offset = .zero; dragStart = .zero }
    }

    private func clampOffset(bounds: CGSize) {
        guard scale > 1 else { offset = .zero; dragStart = .zero; return }
        let maxX = bounds.width * (scale - 1) / 2
        let maxY = bounds.height * (scale - 1) / 2
        offset.width = min(max(offset.width, -maxX), maxX)
        offset.height = min(max(offset.height, -maxY), maxY)
        dragStart = offset
    }

    /// Screen → container coordinates (AppKit Y is flipped relative to SwiftUI).
    private func mousePoint(in geo: GeometryProxy) -> CGPoint {
        let screen = NSEvent.mouseLocation
        guard let window = NSApp.keyWindow else { return CGPoint(x: geo.size.width / 2,
                                                                 y: geo.size.height / 2) }
        let frame = geo.frame(in: .global)
        return CGPoint(x: screen.x - window.frame.minX - frame.minX,
                       y: window.frame.maxY - screen.y - frame.minY)
    }

    private var scrollWheelPublisher: some Publisher<NSEvent, Never> {
        NotificationCenter.default.publisher(for: .scrollWheelNotification)
            .compactMap { $0.object as? NSEvent }
    }
}

private extension Notification.Name {
    static let scrollWheelNotification = Notification.Name("ImagePreviewScrollWheel")
}

/// Forwards scroll-wheel events so zoom works with a mouse as well as a trackpad pinch.
private final class ScrollWheelMonitor {
    static let shared = ScrollWheelMonitor()
    private var monitor: Any?

    func install() {
        guard monitor == nil else { return }
        monitor = NSEvent.addLocalMonitorForEvents(matching: .scrollWheel) { event in
            NotificationCenter.default.post(name: .scrollWheelNotification, object: event)
            return event
        }
    }

    func uninstall() {
        guard let monitor else { return }
        NSEvent.removeMonitor(monitor)
        self.monitor = nil
    }
}
