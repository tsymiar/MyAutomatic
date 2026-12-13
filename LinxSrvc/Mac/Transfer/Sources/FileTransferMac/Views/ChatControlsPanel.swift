import SwiftUI

// MARK: - Chat controls panel

extension ChatView {
    /// Collapsible right-hand column: full settings when expanded, icon-only when folded.
    ///
    /// Expanded layout is three stacked bands so nothing important scrolls out of
    /// reach: a pinned title bar, a scrollable settings area that fills the
    /// remaining height, and pinned action buttons with the collapse toggle at
    /// the bottom.
    var controlPanel: some View {
        let panelWidth: CGFloat = 236

        return VStack(spacing: 0) {
            if controlsExpanded {
                // Pinned title bar.
                HStack(spacing: TransferUI.spacingS) {
                    Label("Chat Controls", systemImage: "slider.horizontal.3")
                        .font(.headline)
                }
                .padding(.bottom, TransferUI.spacingS)

                Divider()

                // Scrollable settings — takes all height left over by the pinned bands.
                ScrollView {
                    VStack(alignment: .leading, spacing: TransferUI.spacingM) {
                        settingsSection
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(.vertical, TransferUI.spacingS)
                }
                .frame(width: panelWidth)
                .frame(maxHeight: .infinity)

                Divider()

                // Pinned actions — never scroll away. Collapse toggle sits
                // underneath, at the very bottom of the panel.
                VStack(spacing: TransferUI.spacingS) {
                    startStopButton
                    HStack(spacing: TransferUI.spacingS) {
                        refreshButton
                        clearButton
                    }
                }
                .padding(.top, TransferUI.spacingS)
                .frame(width: panelWidth)

                collapseToggle
                    .padding(.top, TransferUI.spacingXS)
                    .frame(width: panelWidth)
            } else {
                VStack(spacing: TransferUI.spacingL) {
                    startStopIcon
                    refreshIcon
                    clearIcon
                    Spacer(minLength: 0)
                    collapseToggle
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .padding(TransferUI.spacingM)
        // The parent HStack otherwise preserves the expanded panel's ideal width.
        // Give both states an explicit width so folding visibly returns space to chat.
        .frame(width: controlsExpanded ? 260 : 64)
        .frame(maxHeight: .infinity, alignment: .top)
        .clipped()
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.4))
    }

    /// Expand/collapse affordance. Sits at the bottom of the panel in both
    /// states — beneath the action buttons when expanded, beneath the icon
    /// strip when folded.
    var collapseToggle: some View {
        Button {
            withAnimation(.easeInOut(duration: 0.15)) { controlsExpanded.toggle() }
        } label: {
            Image(systemName: controlsExpanded ? "chevron.right" : "chevron.left")
        }
        .buttonStyle(.borderless)
        .help(controlsExpanded ? "Collapse controls" : "Expand controls")
    }

    /// All editable settings, grouped with dividers to keep the scroll area tidy.
    @ViewBuilder
    var settingsSection: some View {
        settingRow("Name", $core.chatName, placeholder: "Device name")
        settingRow("Chat port", $core.chatPort, placeholder: "39000", width: 70)
        settingRow("Discovery address", $core.chatDiscoveryAddress,
                   placeholder: "239.255.88.2")
        settingRow("Discovery port", $core.chatDiscoveryPort,
                   placeholder: "39001", width: 70)

        Divider()

        Text("Voice input").font(.subheadline.bold())
        Picker("Dictation language", selection: $core.speechLocale) {
            ForEach(SpeechRecognizer.supportedLocales, id: \.identifier) { loc in
                Text(loc.localizedString(forIdentifier: loc.identifier)
                     ?? loc.identifier)
                    .tag(loc.identifier)
            }
        }
        .font(.callout)
        Text("Tap the mic in the composer to dictate. On-device when available.")
            .font(.caption)
            .foregroundColor(.secondary)

        Divider()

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
