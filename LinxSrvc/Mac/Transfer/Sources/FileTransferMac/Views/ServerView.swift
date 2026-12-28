// MARK: - Server View (receive files from peer device)
import SwiftUI
import AppKit

struct ServerView: View {
    @EnvironmentObject var core: TransferCore
    @State private var portText = UserDefaults.standard.string(forKey: "defaultPort") ?? "8800"
    @State private var showSettings = false

    var body: some View {
        VStack(spacing: 0) {
            VStack(spacing: TransferUI.spacingS) {
                HStack(spacing: TransferUI.spacingS) {
                    Image(systemName: core.isServerRunning ? "arrow.down.circle.fill" : "arrow.down.circle")
                        .font(.system(size: TransferUI.headerIconSize, weight: .semibold))
                        .foregroundColor(core.isServerRunning ? .green : .secondary)
                    Text("Receive Files from Device")
                        .font(.title2.bold())
                    Spacer()

                    Button {
                        showSettings.toggle()
                    } label: {
                        Image(systemName: "gearshape")
                            .font(.title3)
                            .foregroundColor(.secondary)
                            .frame(width: 28, height: 28)
                            .background(Circle().fill(Color.secondary.opacity(0.10)))
                    }
                    .buttonStyle(.plain)
                    .help("Settings")
                    .accessibilityLabel("Settings")
                    .popover(isPresented: $showSettings, arrowEdge: .bottom) {
                        TransferSettingsPanel()
                    }
                }

                HStack(spacing: TransferUI.spacingS) {
                    Text("Your IP:")
                        .foregroundColor(.secondary)
                    Text(core.serverIP)
                        .font(.system(.body, design: .monospaced))
                        .foregroundColor(.accentColor)
                        .textSelection(.enabled)

                    Text("Port:")
                        .foregroundColor(.secondary)
                        .padding(.leading, TransferUI.spacingM)

                    if core.isServerRunning {
                        Text(portText)
                            .font(.system(.body, design: .monospaced))
                    } else {
                        MacTextField(text: $portText, placeholder: "8800", width: 90)
                    }

                    Spacer()

                    if core.isServerRunning && core.beaconOn {
                        StatusBadge(title: "LAN",
                                    symbol: "dot.radiowaves.left.and.right",
                                    color: .green)
                            .help("Broadcasting this device's IP:port on the LAN every 3s "
                                  + "so peers can find it automatically")
                    }
                }
            }
            .padding()
            .background(Color(nsColor: .controlBackgroundColor).opacity(0.5))

            Divider()

            HStack(spacing: TransferUI.spacingS) {
                Image(systemName: core.isServerRunning
                      ? "antenna.radiowaves.left.and.right"
                      : "antenna.radiowaves.left.and.right.slash")
                    .font(.system(size: 18, weight: .semibold))
                    .foregroundColor(core.isServerRunning ? .green : .secondary)
                if core.isServerRunning && core.beaconOn {
                    Label("Broadcasting on LAN", systemImage: "dot.radiowaves.left.and.right")
                        .font(.caption2)
                        .foregroundColor(.green)
                        .help("Periodically announcing this device's IP:port so peers can find it automatically")
                } else if core.isServerRunning {
                    Label("Broadcast off", systemImage: "antenna.radiowaves.left.and.right.slash")
                        .font(.caption2)
                        .foregroundColor(.secondary)
                        .help("LAN broadcast is off — peers must enter this device's IP:port manually")
                }
                Text(shortTransferStatus(core.status.server))
                    .font(.caption)
                    .foregroundColor(.secondary)
                if core.transferSpeed > 0 {
                    Text(formatSpeed(core.transferSpeed))
                        .font(.caption.monospacedDigit())
                        .foregroundColor(.secondary)
                        .help("Current transfer rate")
                }
                Spacer()

                if core.isServerRunning {
                    Button(role: .destructive) {
                        core.stopServer()
                    } label: {
                        Label("STOP", systemImage: "stop.fill")
                    }
                    .buttonStyle(.borderedProminent)
                    .frame(minWidth: 140)
                    .help("Stop listening and disconnect all clients")
                } else {
                    Button {
                        guard let port = UInt16(portText), port > 0 else {
                            core.status.server = "Invalid port number: \(portText)"
                            core.appendLog(core.status.server, level: .error)
                            return
                        }
                        core.startFtfServer(port: port)
                    } label: {
                        Label("Start Listening", systemImage: "play.fill")
                    }
                    .buttonStyle(.borderedProminent)
                    .frame(minWidth: 140)
                    .accessibilityLabel("Start server")
                }
            }
            .padding(.horizontal, TransferUI.spacingL)
            .padding(.vertical, TransferUI.spacingS)

            Divider()

            if core.isServerRunning {
                if core.serverProgressBarHidden {
                    Button {
                        core.showServerProgressBar()
                    } label: {
                        Label("Show Progress", systemImage: "eye")
                            .font(.caption)
                    }
                    .buttonStyle(.plain)
                    .foregroundColor(.secondary)
                    .padding(.horizontal, TransferUI.spacingL)
                    .help("Show the transfer progress bar again")
                } else if core.totalBytes > 0 {
                    TransferProgressBar(status: core.status.server, progress: core.progress,
                                        transferred: core.transferredBytes, total: core.totalBytes,
                                        fileName: core.transferFileName)
                        .onTapGesture(count: 2) { core.serverProgressBarHidden = true }
                        .help("Double-click to hide the progress bar")
                }

                List {
                    Section {
                        if core.devices.isEmpty {
                            HStack {
                                Image(systemName: "info.circle")
                                    .foregroundColor(.secondary)
                                Text("Waiting at \(core.serverIP):\(portText)")
                                    .foregroundColor(.secondary)
                            }
                        } else {
                            ForEach(core.devices) { device in
                                VStack(alignment: .leading, spacing: 2) {
                                    HStack(spacing: 8) {
                                        Circle()
                                            .fill(device.online
                                                  ? Color.green
                                                  : Color.secondary.opacity(0.5))
                                            .frame(width: 8, height: 8)
                                        VStack(alignment: .leading, spacing: 0) {
                                            Text(device.ip)
                                                .font(.system(.body, design: .monospaced))
                                            Text(String(device.port))
                                                .font(.caption.monospacedDigit())
                                                .foregroundColor(.secondary)
                                        }
                                        Spacer()
                                        Text(device.online ? "Connected"
                                             : "Last seen " + timeFormatter.string(from: device.lastSeen))
                                            .font(.caption)
                                            .foregroundColor(.secondary)
                                    }
                                    // Live receive state for this client; empty name means idle.
                                    if !device.transferringFile.isEmpty {
                                        HStack(spacing: 6) {
                                            Image(systemName: "arrow.down.doc")
                                                .font(.caption2)
                                                .foregroundColor(.blue)
                                            Text(device.transferringFile)
                                                .font(.caption)
                                                .lineLimit(1)
                                                .truncationMode(.middle)
                                            Spacer()
                                            if device.total > 0 {
                                                let pct = Int(Double(device.transferred)
                                                              / Double(device.total) * 100)
                                                Text("\(formatBytes(device.transferred)) / "
                                                     + "\(formatBytes(device.total)) (\(pct)%)")
                                                    .font(.caption.monospacedDigit())
                                                    .foregroundColor(.secondary)
                                            }
                                        }
                                        .padding(.leading, TransferUI.spacingL)
                                    }
                                }
                            }
                        }
                    } header: {
                        let onlineCount = core.devices.filter(\.online).count
                        Text("Devices — \(onlineCount) connected, \(core.devices.count) total")
                    }

                    if !core.receivedFiles.isEmpty {
                        Section("Received Files — \(core.receivedFiles.count)") {
                            ForEach(core.receivedFiles) { file in
                                ReceivedFileRow(file: file)
                            }
                        }
                    }
                }
                .listStyle(.inset)
            } else {
                BlankPanelView(symbol: "arrow.down.doc",
                               title: "Start listening to receive files.")
            }
        }
        // Connection events refresh devices immediately; this low-frequency reconcile guards against missed events.
        .task(id: core.isServerRunning) {
            while core.isServerRunning && !Task.isCancelled {
                core.refreshDevices()
                try? await Task.sleep(nanoseconds: 2_000_000_000)
            }
        }
        .onChange(of: core.defaultPort) { newValue in
            // Settings changes take effect immediately; never override a running server's port.
            if !core.isServerRunning { portText = newValue }
        }
        .onChange(of: core.progress) { newValue in
            core.handleServerProgressChange(newValue)
        }
        .onAppear {
            // Returning to this tab mid-transfer (the auto-hide never fired while
            // the view was gone): make sure the bar is visible again.
            if core.totalBytes > 0 && core.progress < 1.0 {
                core.showServerProgressBar()
            }
        }
    }
}

// MARK: - Settings panel (shown from the gear button in the Server tab)

struct TransferSettingsPanel: View {
    @EnvironmentObject var core: TransferCore

    var body: some View {
        VStack(alignment: .leading, spacing: TransferUI.spacingM) {
            Text("Settings")
                .font(.headline)

            Toggle("Exponential backoff", isOn: $core.backoffEnabled)
            Text("Retry a connection that died before any data arrived (ENOTCONN). "
                + "On: up to 16 retries, delay doubles from 10ms (~655s worst case). "
                + "Off (default): 3 short retries, then close.")
                .font(.caption)
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            Divider()

            Toggle("Broadcast on LAN", isOn: $core.beaconOn)
                .toggleStyle(.switch)
            Text("While listening, announce this device's IP:port on the LAN every 3s "
                 + "so peers can find it without typing an address.")
                .font(.caption)
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            HStack {
                Text("Discovery IP:")
                    .foregroundColor(.secondary)
                MacTextField(text: $core.discoveryAddress,
                             placeholder: "239.255.88.1", width: 150)
                Text("UDP:")
                    .foregroundColor(.secondary)
                MacTextField(text: $core.discoveryPort, placeholder: "8801", width: 60)
            }
            Text("The beacon sender and the peer listener share this IP and UDP port. "
                 + "224.x–239.x joins a multicast group; leave the IP empty for broadcast.")
                .font(.caption)
                .foregroundColor(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            Divider()

            Text("Receive Location")
                .font(.subheadline.bold())
            HStack {
                Text(core.savePath)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .foregroundColor(.secondary)
                Spacer()
                Button("Choose…") {
                    let panel = NSOpenPanel()
                    panel.canChooseDirectories = true
                    panel.canChooseFiles = false
                    panel.canCreateDirectories = true
                    panel.prompt = "Select"
                    if panel.runModal() == .OK, let url = panel.url {
                        core.savePath = url.path
                    }
                }
            }
        }
        .padding(TransferUI.spacingL)
        .frame(width: 360)
    }
}
