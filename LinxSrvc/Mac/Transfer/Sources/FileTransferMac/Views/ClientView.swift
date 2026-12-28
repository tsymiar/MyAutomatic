// MARK: - Client View (send files to peer device)
import SwiftUI
import AppKit

struct ClientView: View {
    @EnvironmentObject var core: TransferCore
    @State private var isDragging = false
    @State private var pullFileName = ""

    var body: some View {
        VStack(spacing: 0) {
            header
            Divider()
            statusBar
            Divider()
            content
        }
        // Claim full tab height, top-aligned: without a greedy child the view centers, leaving a blank band above.
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top)
    }

    // MARK: - Header

    private var header: some View {
        VStack(spacing: TransferUI.spacingS) {
            HStack(spacing: TransferUI.spacingS) {
                Image(systemName: core.isConnected ? "arrow.up.circle.fill" : "arrow.up.circle")
                    .font(.system(size: TransferUI.headerIconSize, weight: .semibold))
                    .foregroundColor(core.isConnected ? .orange : .secondary)
                Text("Send Files to Device")
                    .font(.title2.bold())
                Spacer()
            }

            HStack(spacing: TransferUI.spacingS) {
                Text("Target IP:")
                    .foregroundColor(.secondary)
                MacTextField(text: $core.targetIP, placeholder: "192.168.x.x",
                             width: 180, isDisabled: core.isConnected,
                             onSubmit: { connect() })

                Text("Port:")
                    .foregroundColor(.secondary)
                MacTextField(text: $core.targetPort, placeholder: "8800",
                             width: 90, isDisabled: core.isConnected,
                             onSubmit: { connect() })

                Spacer()

                connectButton
            }
        }
        .padding()
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.5))
    }

    @ViewBuilder
    private var connectButton: some View {
        if core.isConnected {
            Button(role: .destructive) {
                core.disconnect()
            } label: {
                Label("Disconnect", systemImage: "link.slash")
            }
            .buttonStyle(.borderedProminent)
            // Disable disconnect while sending: destroying an engine blocked in ft_send_file is use-after-free.
            .disabled(core.isBusy)
            .frame(minWidth: 140)
        } else {
            Button {
                connect()
            } label: {
                Label("Connect", systemImage: "link")
            }
            .buttonStyle(.borderedProminent)
            .disabled(core.targetIP.isEmpty || core.isConnecting)
            .frame(minWidth: 140)
            .accessibilityLabel("Connect")
        }
    }

    // MARK: - Status bar

    private var statusBar: some View {
        HStack(spacing: TransferUI.spacingS) {
            Image(systemName: core.isConnected ? "checkmark.circle.fill" : "xmark.circle")
                .font(.system(size: 18, weight: .semibold))
                .foregroundColor(core.isConnected ? .green : .secondary)
            Text(shortTransferStatus(core.status.client))
                .font(.caption)
                .foregroundColor(.secondary)
            Spacer()
        }
        .padding(.horizontal, TransferUI.spacingL)
        .padding(.vertical, TransferUI.spacingS)
    }

    // MARK: - Content

    @ViewBuilder
    private var content: some View {
        if core.isConnected {
            connectedContent
        } else {
            idleContent
        }
    }

    private var connectedContent: some View {
        VStack {
            // Only transfers from this tab: totalBytes is shared state,
            // so server-side receives must not inflate this view.
            if core.isBusy || !core.pendingPartialNames.isEmpty {
                HStack {
                    TransferProgressBar(status: core.status.client, progress: core.progress,
                                        transferred: core.transferredBytes, total: core.totalBytes,
                                        compact: true, fileName: core.transferFileName)
                    if core.isBusy {
                        Button {
                            core.cancelTransfer()
                        } label: {
                            Image(systemName: "xmark.circle.fill")
                                .font(.title3)
                                .foregroundColor(.red)
                                .frame(width: 30, height: 30)
                                .background(Circle().fill(Color.red.opacity(0.12)))
                        }
                        .buttonStyle(.plain)
                        .padding(.trailing, TransferUI.spacingM)
                        .help("Cancel the ongoing transfer")
                        .accessibilityLabel("Cancel transfer")
                    } else {
                        // Cancelled: the peer keeps the partial files — offer deletion
                        Button {
                            core.deletePartialFile()
                        } label: {
                            Image(systemName: "trash.fill")
                                .font(.title3)
                                .foregroundColor(.red)
                                .frame(width: 30, height: 30)
                                .background(Circle().fill(Color.red.opacity(0.12)))
                        }
                        .buttonStyle(.plain)
                        .padding(.trailing, TransferUI.spacingM)
                        .help("Delete partial files left on the peer")
                        .accessibilityLabel("Delete partial files on peer")
                    }
                }
            }

            dropZone

            pullSection
        }
        .frame(maxHeight: .infinity, alignment: .top)
    }

    private var dropZone: some View {
        ZStack {
            RoundedRectangle(cornerRadius: TransferUI.cornerRadius)
                .strokeBorder(style: StrokeStyle(lineWidth: 2, dash: [8, 4]))
                .foregroundColor(isDragging ? .accentColor : .secondary.opacity(0.4))
                .background(
                    RoundedRectangle(cornerRadius: TransferUI.cornerRadius)
                        .fill(isDragging
                              ? Color.accentColor.opacity(0.10)
                              : Color(nsColor: .controlBackgroundColor).opacity(0.35))
                )

            VStack(spacing: TransferUI.spacingM) {
                Image(systemName: "doc.badge.plus")
                    .font(.system(size: 36))
                    .foregroundColor(.secondary)
                Text("Drop files here")
                    .font(.headline)
                    .foregroundColor(.secondary)
                Text("or")
                    .font(.caption)
                    .foregroundColor(.secondary)
                Button {
                    pickAndSendFiles()
                } label: {
                    Label("Select Files…", systemImage: "folder")
                }
                .disabled(core.isBusy)
            }
        }
        .frame(height: 160)
        .padding()
        .onDrop(of: [.fileURL], isTargeted: $isDragging) { providers in
            handleDrop(providers)
            return true
        }
    }

    // MARK: - Pull from peer

    private var pullSection: some View {
        HStack(spacing: TransferUI.spacingS) {
            Image(systemName: "arrow.down.doc")
                .foregroundColor(.secondary)
            Text("Remote file:")
                .foregroundColor(.secondary)
            MacTextField(text: $pullFileName, placeholder: "e.g. local.doc",
                         width: 220, isDisabled: core.isBusy,
                         onSubmit: { core.requestFile(pullFileName) })
            Button {
                core.requestFile(pullFileName)
            } label: {
                Label("Pull from Peer", systemImage: "arrow.down.to.line")
            }
            // Mutually exclusive with sending: push/pull must not interleave on one connection.
            .disabled(core.isBusy
                      || pullFileName.trimmingCharacters(in: .whitespaces).isEmpty)
            Spacer()
        }
        .padding(.horizontal, TransferUI.spacingL)
        .padding(.bottom, TransferUI.spacingM)
    }

    private var idleContent: some View {
        VStack(alignment: .leading, spacing: TransferUI.spacingM) {
            // Multicast listening toggle. The client's status row intentionally shows
            // only connection state (not the server's broadcast status); here the panel
            // owns its own "listening" control distinct from the server side.
            HStack {
                Image(systemName: core.discoverPeers
                      ? "dot.radiowaves.left.and.right"
                      : "dot.radiowaves.left.and.right.slash")
                    .foregroundColor(core.discoverPeers ? .green : .secondary)
                Text(core.discoverPeers ? "Listening for devices" : "Not listening")
                    .font(.caption)
                    .foregroundColor(.secondary)
                Spacer()
                Button {
                    core.discoverPeers.toggle()
                } label: {
                    Label(core.discoverPeers ? "Pause listening" : "Start listening",
                          systemImage: core.discoverPeers ? "pause.circle" : "play.circle")
                }
                .controlSize(.small)
            }
            .padding(.horizontal)

            if core.discoverPeers {
                DiscoveredPeersView()
                Divider()
            }

            BlankPanelView(symbol: "arrow.up.doc",
                           title: "Connect to a device, then drop files here.")
        }
    }

}

// MARK: - Actions

private extension ClientView {
    func connect() {
        guard !core.targetIP.trimmingCharacters(in: .whitespaces).isEmpty else {
            core.status.client = "Enter the target IP first"
            core.appendLog(core.status.client, level: .error)
            return
        }
        guard let port = UInt16(core.targetPort), port > 0 else {
            core.status.client = "Invalid port number: \(core.targetPort)"
            core.appendLog(core.status.client, level: .error)
            return
        }
        core.connect(to: core.targetIP, port: port)
    }

    func handleDrop(_ providers: [NSItemProvider]) {
        for provider in providers {
            _ = provider.loadObject(ofClass: URL.self) { url, _ in
                guard let url else { return }
                DispatchQueue.main.async {
                    // folders cannot be sent.
                    var isDir: ObjCBool = false
                    if FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir),
                       isDir.boolValue {
                        core.appendLog("Skipped folder: \(url.lastPathComponent)")
                        return
                    }
                    core.postLocalFile(url.path)
                }
            }
        }
    }

    func pickAndSendFiles() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = true
        if panel.runModal() == .OK {
            for url in panel.urls {
                core.postLocalFile(url.path)
            }
        }
    }
}

// MARK: - Peers found by the LAN discovery listener

/// Rows are one-tap shortcuts: connecting means filling in that peer's
/// IP:port, which is what the user would otherwise type by hand.
private struct DiscoveredPeersView: View {
    @EnvironmentObject var core: TransferCore

    var body: some View {
        Group {
            if core.discoveredServers.isEmpty {
                Text("Listening on the LAN — no devices found yet…")
                    .font(.caption)
                    .foregroundColor(.secondary)
            } else {
                VStack(alignment: .leading, spacing: TransferUI.spacingS) {
                    ForEach(core.discoveredServers) { server in
                        Button {
                            core.connect(to: server.ip, port: server.port)
                        } label: {
                            HStack(spacing: TransferUI.spacingS) {
                                Image(systemName: "network")
                                    .foregroundColor(server.isStale ? .secondary : .green)
                                VStack(alignment: .leading, spacing: 0) {
                                    Text(server.ip)
                                        .font(.system(.body, design: .monospaced))
                                    Text(String(server.port))
                                        .font(.caption.monospacedDigit())
                                        .foregroundColor(.secondary)
                                }
                                Spacer()
                                Label(server.isStale ? "Offline" : "Connect", systemImage: "link")
                                    .font(.caption)
                                    .foregroundColor(server.isStale ? .secondary : .blue)
                            }
                            .foregroundColor(server.isStale ? .secondary : .primary)
                        }
                        .buttonStyle(.plain)
                    }
                }
            }
        }
        .padding(.horizontal)
    }
}
