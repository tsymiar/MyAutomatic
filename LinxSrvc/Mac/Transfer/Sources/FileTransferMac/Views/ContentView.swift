import SwiftUI
import AppKit
import UniformTypeIdentifiers
import UserNotifications

// ──────────────────────────────────────────────────────────────────────────────
//  Native NSTextField wrapper — bypasses SwiftUI responder-chain issues on macOS
// ──────────────────────────────────────────────────────────────────────────────

struct MacTextField: NSViewRepresentable {
    @Binding var text: String
    let placeholder: String
    var width: CGFloat?
    /// Fixed height override; nil keeps the field's intrinsic height.
    var height: CGFloat? = nil
    var isDisabled: Bool = false
    // Called when the user presses Return; lets a field act as a form row (e.g. connect / pull).
    var onSubmit: (() -> Void)? = nil

    func makeNSView(context: Context) -> NSTextField {
        let field = NSTextField()
        field.placeholderString = placeholder
        field.isEditable = !isDisabled
        field.isSelectable = !isDisabled
        field.isBordered = true
        field.bezelStyle = .roundedBezel
        field.focusRingType = .default
        field.font = NSFont.systemFont(ofSize: NSFont.systemFontSize)
        field.delegate = context.coordinator
        field.translatesAutoresizingMaskIntoConstraints = false
        if onSubmit != nil {
            field.target = context.coordinator
            field.action = #selector(Coordinator.submit)
        }
        if let fieldWidth = width {
            field.widthAnchor.constraint(equalToConstant: fieldWidth).isActive = true
        }
        if let fieldHeight = height {
            field.heightAnchor.constraint(equalToConstant: fieldHeight).isActive = true
        }
        return field
    }

    func updateNSView(_ nsView: NSTextField, context: Context) {
        if nsView.stringValue != text {
            nsView.stringValue = text
        }
        nsView.isEditable = !isDisabled
        nsView.isSelectable = !isDisabled
        // Keep the closure current so it captures fresh state each render.
        context.coordinator.onSubmit = onSubmit
    }

    func makeCoordinator() -> Coordinator {
        Coordinator(text: $text)
    }

    final class Coordinator: NSObject, NSTextFieldDelegate {
        private var text: Binding<String>
        var onSubmit: (() -> Void)?

        init(text: Binding<String>) {
            self.text = text
        }

        func controlTextDidChange(_ obj: Notification) {
            guard let field = obj.object as? NSTextField else { return }
            text.wrappedValue = field.stringValue
        }

        @objc func submit() { onSubmit?() }
    }
}

// ──────────────────────────────────────────────────────────────────────────────
//  Shared: progress bar used by ServerView & ClientView
// ──────────────────────────────────────────────────────────────────────────────

/// Short status for UI display: strips the "[ip:port] " prefix and the
/// "|on-disk path" suffix from raw C++ status strings — the log console and
/// file list already show those details.
func shortTransferStatus(_ status: String) -> String {
    var s = status
    if let pipe = s.firstIndex(of: "|") {
        s = String(s[..<pipe])
    }
    if s.hasPrefix("["), let bracket = s.firstIndex(of: "]") {
        s = s[s.index(after: bracket)...].trimmingCharacters(in: .whitespaces)
    }
    return s
}

struct TransferProgressBar: View {
    let status: String
    let progress: Double
    let transferred: UInt64
    let total: UInt64
    var compact: Bool = false
    // Left label prefers the file name: the status bar already shows the verb, keeping the two distinct.
    var fileName: String = ""

    var body: some View {
        ProgressView(value: progress) {
            HStack {
                Text(fileName.isEmpty ? shortTransferStatus(status) : fileName)
                    .font(.caption)
                Spacer()
                Text("\(formatBytes(transferred)) / \(formatBytes(total))")
                    .font(.caption.monospacedDigit())
                    .foregroundColor(.secondary)
            }
        }
        .progressViewStyle(.linear)
        .padding(compact ? 6 : 16)
    }
}

// ──────────────────────────────────────────────────────────────────────────────
//  ContentView — 3-tab file transfer UI backed by TransferCore (C++ core)
// ──────────────────────────────────────────────────────────────────────────────

struct ContentView: View {
    @EnvironmentObject var core: TransferCore
    @State private var selectedTab = 0

    var body: some View {
        VStack(spacing: 0) {
            // Picker instead of TabView: NSTabView refusesFirstResponder=YES breaks TextField
            // focus; MacTextField (native NSTextField) bypasses it.
            Picker("", selection: $selectedTab) {
                Label("Server", systemImage: "arrow.down.circle").tag(0)
                Label("Client", systemImage: "arrow.up.circle").tag(1)
                Label("Chat", systemImage: "bubble.left.and.bubble.right").tag(2)
                Label("History", systemImage: "clock").tag(3)
            }
            .pickerStyle(.segmented)
            .padding(.horizontal)
            .padding(.top, 8)

            Divider()
                .padding(.top, 8)

            // Client text field state lives in TransferCore so values persist across tab switches.
            Group {
                switch selectedTab {
                case 0: ServerView()
                case 1: ClientView()
                case 2: ChatView()
                case 3: TransferLogView()
                default: EmptyView()
                }
            }
            // New peer message while on another tab: switch or notify per preference.
            .onChange(of: core.chatMessages.filter { $0.kind == .received }.count) { _ in
                guard selectedTab != 2, let last = core.chatMessages.last,
                      last.kind == .received else { return }
                if core.chatAutoSwitch {
                    selectedTab = 2
                } else {
                    notifyNewMessage(last)
                }
            }
            // Request notification permission early so the first one isn't lost.
            .onAppear {
                let center = UNUserNotificationCenter.current()
                center.delegate = ChatNotificationDelegate.shared
                center.requestAuthorization(options: [.alert, .sound]) { _, _ in }
            }
            .onReceive(NotificationCenter.default.publisher(for: .openChatTab)) { _ in
                selectedTab = 2
            }

            // Keep the console always present so the window height doesn't jump on the first log or on clear.
            if core.showLogConsole {
                Divider()
                LogConsole(messages: core.logMessages) {
                    core.logMessages.removeAll()
                }
                    .frame(height: 140)
            }
        }
        // Zero minimum height keeps the window from growing when a tab's content
        // (e.g. the expanded chat controls) requests more than the available space.
        .frame(minWidth: 0, maxWidth: .infinity, minHeight: 0, maxHeight: .infinity)
        // LAN discovery listener runs for the app's lifetime (while enabled) and
        // prunes stale peers; it backs the Client tab's "Discovered on LAN" list.
        .task {
            core.startPeerDiscovery()
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 3_000_000_000)
                core.pruneDiscoveredServers()
            }
            core.stopPeerDiscovery()
        }
    }

    /// macOS notification for a peer message (auto-switch off).
    private func notifyNewMessage(_ message: ChatMessage) {
        let content = UNMutableNotificationContent()
        content.title = message.peerName
        content.body = core.chatHideNotificationBody ? "sent a message" : message.text
        content.sound = .default
        let request = UNNotificationRequest(identifier: message.id.uuidString,
                                            content: content, trigger: nil)
        UNUserNotificationCenter.current().add(request)
    }
}

/// Banner + sound in the foreground (macOS suppresses both by default); taps open the Chat tab.
final class ChatNotificationDelegate: NSObject, UNUserNotificationCenterDelegate {
    static let shared = ChatNotificationDelegate()

    func userNotificationCenter(_ center: UNUserNotificationCenter,
                                willPresent notification: UNNotification,
                                withCompletionHandler completionHandler:
                                @escaping (UNNotificationPresentationOptions) -> Void) {
        completionHandler([.banner, .sound])
    }

    func userNotificationCenter(_ center: UNUserNotificationCenter,
                                didReceive response: UNNotificationResponse,
                                withCompletionHandler completionHandler: @escaping () -> Void) {
        if response.actionIdentifier == UNNotificationDefaultActionIdentifier {
            NotificationCenter.default.post(name: .openChatTab, object: nil)
        }
        completionHandler()
    }
}

private extension Notification.Name {
    static let openChatTab = Notification.Name("OpenChatTab")
}
