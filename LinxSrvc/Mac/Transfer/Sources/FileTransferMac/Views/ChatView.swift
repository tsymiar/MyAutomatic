import SwiftUI
import AppKit
import Combine
import UniformTypeIdentifiers

// MARK: - Chat View (LAN text/photo chat over KCP, interoperable with Device2Device)

// The view body and its state stay together; subviews live in sibling extensions
// swiftlint:disable type_body_length
struct ChatView: View {
    @EnvironmentObject var core: TransferCore
    @State var previewImage: NSImage?
    @State var controlsExpanded = false
    // Drives the pulsing ring around the mic button while dictating.
    @State private var micPulse = false
    // Transient error toast (auto-dismisses; no inline error row).
    @State private var toastMessage: String?
    @State private var toastDismissWork: DispatchWorkItem?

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
        // Transient error toast, floating above the composer.
        .overlay(alignment: .bottom) {
            if let message = toastMessage {
                HStack(spacing: 8) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .foregroundColor(.red)
                    Text(message)
                        .font(.callout)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .padding(.horizontal, 14)
                .padding(.vertical, 9)
                .background(.regularMaterial,
                            in: RoundedRectangle(cornerRadius: 10))
                .overlay(RoundedRectangle(cornerRadius: 10)
                    .stroke(Color.red.opacity(0.5), lineWidth: 1))
                .padding(.bottom, 18)
                .transition(.move(edge: .bottom).combined(with: .opacity))
            }
        }
        .onChange(of: core.speechRecognizer.errorMessage) { error in
            guard let error, !error.isEmpty else { return }
            showToast(error)
        }
    }

    // MARK: - Error toast

    private func showToast(_ message: String) {
        toastDismissWork?.cancel()
        withAnimation { toastMessage = message }
        let work = DispatchWorkItem {
            withAnimation { toastMessage = nil }
        }
        toastDismissWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 4, execute: work)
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
            // While dictating, mirror each partial transcript into the draft.
            .onChange(of: core.speechRecognizer.transcript) { newText in
                if core.speechRecognizer.isRecording && !newText.isEmpty {
                    core.chatDraft = newText
                }
            }

            Divider()

            VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .bottom, spacing: TransferUI.spacingS) {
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

                // Voice message: tap to record, tap again to send, discard from
                // the status row below. Mutually exclusive with dictation.
                Button {
                    core.toggleVoiceMemo()
                } label: {
                    Image(systemName: core.voiceRecorder.isRecording
                          ? "stop.circle.fill" : "waveform")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundColor(core.voiceRecorder.isRecording
                                         ? .white : .accentColor)
                        .frame(width: 32, height: 32)
                        .background(Circle().fill(
                            core.voiceRecorder.isRecording
                                ? Color.red
                                : Color.accentColor.opacity(0.12)))
                }
                .buttonStyle(.plain)
                .help(core.voiceRecorder.isRecording
                      ? "Send voice message" : "Record a voice message (tap again to send)")
                .disabled(!core.chatRunning || core.chatTargetIP.isEmpty)

                // Compose field. The dictation mic sits inside the same bezel
                // as the text, like a search field's clear button.
                HStack(spacing: 0) {
                    MacTextView(text: $core.chatDraft,
                                placeholder: core.speechRecognizer.isRecording
                                    ? "listening…" : "type a message… (Shift+Enter for newline)",
                                isDisabled: !core.chatRunning || core.chatTargetIP.isEmpty,
                                bordered: false,
                                onSubmit: { core.sendChatMessage() })
                        // Two visible lines; longer drafts scroll inside the field.
                        .frame(height: 44)

                    // Voice dictation (Apple Speech). Tap to start/stop; the
                    // transcript streams into the draft via the onChange above.
                    Button {
                        core.toggleVoiceInput()
                    } label: {
                        Image(systemName: core.speechRecognizer.isRecording
                              ? "mic.fill" : "mic")
                            .font(.system(size: 12, weight: .semibold))
                            .foregroundColor(core.speechRecognizer.isRecording
                                             ? .white : .secondary)
                            .frame(width: 22, height: 22)
                            .background(Circle().fill(
                                core.speechRecognizer.isRecording
                                    ? Color.red
                                    : Color.secondary.opacity(0.12)))
                            // Pulsing ring makes live-recording unmistakable.
                            .overlay(
                                Group {
                                    if core.speechRecognizer.isRecording {
                                        Circle()
                                            .stroke(Color.red, lineWidth: 1.5)
                                            .scaleEffect(micPulse ? 1.35 : 1.05)
                                            .opacity(micPulse ? 0.1 : 0.6)
                                            .animation(.easeInOut(duration: 0.8)
                                                .repeatForever(autoreverses: true),
                                                       value: micPulse)
                                    }
                                }
                            )
                    }
                    .buttonStyle(.plain)
                    .frame(width: 30, height: 44)
                    .padding(.trailing, 4)
                    .help(core.speechRecognizer.isRecording
                          ? "Stop dictation" : "Dictate a message")
                    .disabled(!core.chatRunning || core.chatTargetIP.isEmpty)
                    .onChange(of: core.speechRecognizer.isRecording) { recording in
                        micPulse = recording
                    }
                }
                .background(
                    RoundedRectangle(cornerRadius: 4)
                        .strokeBorder(Color(nsColor: .separatorColor), lineWidth: 1)
                )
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

            if core.speechRecognizer.isRecording {
                HStack(spacing: 6) {
                    Circle().fill(Color.red).frame(width: 6, height: 6)
                    Text("Listening… tap the mic again to stop")
                        .font(.caption2)
                        .foregroundColor(.secondary)
                }
                .padding(.horizontal, TransferUI.spacingM)
            }
            if core.voiceRecorder.isRecording {
                HStack(spacing: 6) {
                    Circle().fill(Color.red).frame(width: 6, height: 6)
                    Text(String(format: "Recording voice message… %d:%02d (tap the red button to send, max 30s)",
                                Int(core.voiceRecorder.elapsed) / 60,
                                Int(core.voiceRecorder.elapsed) % 60))
                        .font(.caption2)
                        .foregroundColor(.secondary)
                    Spacer(minLength: 0)
                    Button {
                        core.cancelVoiceMemo()
                    } label: {
                        Label("Discard", systemImage: "xmark.circle")
                            .font(.caption2)
                            .foregroundColor(.secondary)
                    }
                    .buttonStyle(.plain)
                    .help("Discard this memo")
                }
                .padding(.horizontal, TransferUI.spacingM)
            }
            }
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
