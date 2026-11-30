import SwiftUI

// MARK: - Chat controls panel

extension ChatView {
    /// Collapsible right-hand column: full settings when expanded, icon-only when folded.
    var controlPanel: some View {
        VStack(spacing: TransferUI.spacingM) {
            if controlsExpanded {
                ScrollView {
                    VStack(alignment: .leading, spacing: TransferUI.spacingM) {
                        Text("Chat Controls").font(.headline)
                        Divider()
                        settingRow("Name", $core.chatName, placeholder: "Device name")
                        settingRow("Chat port", $core.chatPort, placeholder: "39000", width: 70)
                        settingRow("Discovery port", $core.chatDiscoveryPort,
                                   placeholder: "39001", width: 70)
                        settingRow("Discovery addr", $core.chatDiscoveryAddress,
                                   placeholder: "239.255.88.2")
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
                .frame(width: 220)
                .frame(maxHeight: .infinity)
            } else {
                VStack(spacing: TransferUI.spacingL) {
                    startStopIcon
                    refreshIcon
                    clearIcon
                }
            }

            Spacer(minLength: 0)

            if controlsExpanded {
                VStack(spacing: TransferUI.spacingS) {
                    startStopButton
                    HStack(spacing: TransferUI.spacingS) {
                        refreshButton
                        clearButton
                    }
                }
                .frame(width: 220)
            }

            Button {
                withAnimation(.easeInOut(duration: 0.15)) { controlsExpanded.toggle() }
            } label: {
                Image(systemName: controlsExpanded ? "chevron.right" : "chevron.left")
            }
            .buttonStyle(.borderless)
            .help(controlsExpanded ? "Collapse controls" : "Expand controls")
        }
        .padding(TransferUI.spacingM)
        .frame(maxHeight: .infinity, alignment: .top)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.4))
    }

    var startStopButton: some View {
        Button {
            if core.chatRunning { core.stopChat() } else { _ = core.startChat() }
        } label: {
            Label(core.chatRunning ? "Over" : "Start",
                  systemImage: core.chatRunning ? "stop.circle" : "play.circle")
                .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderedProminent)
    }

    var startStopIcon: some View {
        Button {
            if core.chatRunning { core.stopChat() } else { _ = core.startChat() }
        } label: {
            Image(systemName: core.chatRunning ? "stop.circle.fill" : "play.circle.fill")
                .font(.title2)
                .foregroundColor(core.chatRunning ? .red : .green)
                .frame(width: 32, height: 32)
                .background(Circle().fill((core.chatRunning ? Color.red : Color.green).opacity(0.12)))
        }
        .buttonStyle(.borderless)
        .help(core.chatRunning ? "Over chat" : "Start chat")
    }

    var refreshButton: some View {
        Button { core.refreshChat() } label: {
            Label("Refresh", systemImage: "arrow.triangle.2.circlepath")
                .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderless)
        .disabled(!core.chatRunning)
    }

    var refreshIcon: some View {
        Button { core.refreshChat() } label: {
            Image(systemName: "arrow.triangle.2.circlepath")
                .font(.title3)
                .frame(width: 32, height: 32)
                .background(Circle().fill(Color.accentColor.opacity(0.12)))
        }
        .buttonStyle(.borderless)
        .disabled(!core.chatRunning)
        .help("Refresh peers")
    }

    var clearButton: some View {
        Button(role: .destructive) { core.clearChatHistory() } label: {
            Label("Clear", systemImage: "trash")
                .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderless)
        .disabled(core.chatMessages.isEmpty)
    }

    var clearIcon: some View {
        Button(role: .destructive) { core.clearChatHistory() } label: {
            Image(systemName: "trash")
                .font(.title3)
                .frame(width: 32, height: 32)
                .background(Circle().fill(Color.red.opacity(0.12)))
        }
        .buttonStyle(.borderless)
        .disabled(core.chatMessages.isEmpty)
        .help("Clear history")
    }

    @ViewBuilder
    func settingRow(_ label: String, _ text: Binding<String>,
                    placeholder: String, width: CGFloat? = nil) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label).font(.caption).foregroundColor(.secondary)
            MacTextField(text: text, placeholder: placeholder, width: width)
        }
    }
}
