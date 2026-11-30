import SwiftUI
import AppKit
import Combine
import UniformTypeIdentifiers

// MARK: - Chat View (LAN text/photo chat over KCP, interoperable with Device2Device)

struct ChatView: View {
    @EnvironmentObject var core: TransferCore
    @State var previewImage: NSImage?
    @State var controlsExpanded = false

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
        HStack(spacing: TransferUI.spacingS) {
            Image(systemName: core.chatRunning ? "bubble.left.and.bubble.right.fill"
                                               : "bubble.left.and.bubble.right")
                .font(.system(size: 22, weight: .semibold))
                .foregroundColor(core.chatRunning ? .green : .secondary)
            Text("LAN Chat")
                .font(.title2.bold())
            StatusBadge(title: core.chatRunning ? "Listening" : "Stopped",
                        symbol: core.chatRunning ? "dot.radiowaves.left.and.right" : "slash.circle",
                        color: core.chatRunning ? .green : .secondary)
            Spacer()
            Text(verbatim: "udp/\(core.chatPort)")
                .font(.caption.monospacedDigit())
                .foregroundColor(.secondary)
        }
        .padding(.horizontal, TransferUI.spacingL)
        .padding(.vertical, TransferUI.spacingM)
    }

    private var peerList: some View {
        VStack(alignment: .leading, spacing: TransferUI.spacingS) {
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
        .frame(width: 200)
        .padding(.horizontal, TransferUI.spacingM)
        .padding(.vertical, TransferUI.spacingS)
    }

    private var conversation: some View {
        VStack(spacing: 0) {
            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: TransferUI.spacingM) {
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

            HStack(spacing: TransferUI.spacingS) {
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
            .padding(TransferUI.spacingM)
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

    /// Chat up + peer selected + non-empty draft.
    private var canSend: Bool {
        core.chatRunning && !core.chatTargetIP.isEmpty
            && !core.chatDraft.trimmingCharacters(in: .whitespaces).isEmpty
    }
}
