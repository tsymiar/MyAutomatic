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
//  Native NSTextView wrapper — multiline composer with Enter-to-send
// ──────────────────────────────────────────────────────────────────────────────

/// Multiline chat composer. Enter sends, Shift+Enter inserts a line break;
/// IME composition is left alone so candidates can be confirmed normally.
struct MacTextView: NSViewRepresentable {
    @Binding var text: String
    let placeholder: String
    var isDisabled: Bool = false
    var bordered: Bool = true
    var onSubmit: (() -> Void)? = nil

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        scroll.drawsBackground = false
        scroll.borderType = bordered ? .bezelBorder : .noBorder

        let view = PlaceholderTextView()
        view.placeholderString = placeholder
        view.isEditable = !isDisabled
        view.isSelectable = !isDisabled
        view.font = NSFont.systemFont(ofSize: NSFont.systemFontSize)
        view.isRichText = false
        view.textContainerInset = NSSize(width: 5, height: 4)
        view.textContainer?.widthTracksTextView = true
        view.autoresizingMask = [.width]
        view.delegate = context.coordinator
        scroll.documentView = view
        return scroll
    }

    func updateNSView(_ scroll: NSScrollView, context: Context) {
        guard let view = scroll.documentView as? PlaceholderTextView else { return }
        if view.string != text {
            view.string = text
        }
        view.placeholderString = placeholder
        view.isEditable = !isDisabled
        view.isSelectable = !isDisabled
        scroll.borderType = bordered ? .bezelBorder : .noBorder
        context.coordinator.onSubmit = onSubmit
    }

    func makeCoordinator() -> Coordinator {
        Coordinator(text: $text)
    }

    final class Coordinator: NSObject, NSTextViewDelegate {
        private var text: Binding<String>
        var onSubmit: (() -> Void)?

        init(text: Binding<String>) {
            self.text = text
        }

        func textDidChange(_ notification: Notification) {
            guard let view = notification.object as? NSTextView else { return }
            text.wrappedValue = view.string
        }

        func textView(_ view: NSTextView, doCommandBy commandSelector: Selector) -> Bool {
            guard commandSelector == #selector(NSResponder.insertNewline(_:)) else {
                return false
            }
            if view.hasMarkedText() {
                return false
            }
            let shift = NSApp.currentEvent?.modifierFlags.contains(.shift) ?? false
            if shift {
                return false
            }
            onSubmit?()
            return true
        }
    }
}

/// Draws a placeholder while the composer is empty; NSTextView has no native one.
final class PlaceholderTextView: NSTextView {
    var placeholderString = "" {
        didSet { needsDisplay = true }
    }

    override func draw(_ rect: NSRect) {
        super.draw(rect)
        guard string.isEmpty, !placeholderString.isEmpty else { return }
        let attributes: [NSAttributedString.Key: Any] = [
            .font: font ?? NSFont.systemFont(ofSize: NSFont.systemFontSize),
            .foregroundColor: NSColor.placeholderTextColor
        ]
        let origin = NSPoint(x: textContainerInset.width,
                             y: textContainerInset.height)
        (placeholderString as NSString).draw(at: origin, withAttributes: attributes)
    }
}

// ──────────────────────────────────────────────────────────────────────────────
//  Shared: visual language
// ──────────────────────────────────────────────────────────────────────────────

/// Shared spacing and radii keep the four tabs on the same visual rhythm.
enum TransferUI {
    static let spacingXS: CGFloat = 4
    static let spacingS: CGFloat = 8
    static let spacingM: CGFloat = 12
    static let spacingL: CGFloat = 16
    static let cornerRadius: CGFloat = 12
    static let headerIconSize: CGFloat = 28
}

/// Compact status pill shared by connection and discovery indicators.
struct StatusBadge: View {
    let title: String
    let symbol: String
    let color: Color

    var body: some View {
        Label {
            Text(title).font(.caption2.bold())
        } icon: {
            Image(systemName: symbol)
        }
        .padding(.horizontal, TransferUI.spacingS)
        .padding(.vertical, 3)
        .background(Capsule().fill(color.opacity(0.16)))
        .foregroundColor(color)
    }
}

/// Consistent empty-state placeholder for server, client and history panels.
struct BlankPanelView: View {
    let symbol: String
    let title: String
    var message: String? = nil

    var body: some View {
        VStack(spacing: TransferUI.spacingM) {
            Image(systemName: symbol)
                .font(.system(size: 36, weight: .regular))
                .foregroundColor(.secondary)
            Text(title)
                .font(.headline)
                .foregroundColor(.secondary)
            if let message {
                Text(message)
                    .font(.caption)
                    .foregroundColor(.secondary)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(TransferUI.spacingL)
    }
}

// ──────────────────────────────────────────────────────────────────────────────
//  Shared: progress bar used by ServerView & ClientView
// ──────────────────────────────────────────────────────────────────────────────

/// Status punctuation: running `…`, success `!`, cancelled/deleted `.`.
/// Checked in order, first prefix match wins; the mark replaces the raw punctuation.
private let statusPunctuation: [(prefix: String, mark: String)] = [
    ("Transfer accepted", "…"),
    ("Receiving", "…"),
    ("Pulling", "…"),
    ("Sending", "…"),
    ("Transfer complete", "!"),
    ("Send complete", "!"),
    ("Pull complete", "!"),
    ("Transfer cancelled", "."),
    ("Send cancelled", "."),
    ("Pull cancelled", "."),
    ("Partial deleted", ".")
]

/// Short status for UI display: strips the "[ip:port] " prefix, the
/// "|on-disk path" suffix and the ": <file name>" tail from raw C++ status
/// strings — the status bar shows only the verb with a status punctuation
/// mark; the progress bar, file list and log console already show the file
/// name and raw details.
func shortTransferStatus(_ status: String) -> String {
    var s = status
    if let pipe = s.firstIndex(of: "|") {
        s = String(s[..<pipe])
    }
    if s.hasPrefix("["), let bracket = s.firstIndex(of: "]") {
        s = s[s.index(after: bracket)...].trimmingCharacters(in: .whitespaces)
    }
    for verb in ["Partial deleted", "Receiving", "Pulling"] where s.hasPrefix(verb + ": ") {
        s = verb
        break
    }
    for (prefix, mark) in statusPunctuation where s.hasPrefix(prefix) {
        while let last = s.last, last == "." || last == "!" { s.removeLast() }
        return s + mark
    }
    return s
}

struct TransferProgressBar: View {
    let status: String
    let progress: Double
    let transferred: UInt64
    let total: UInt64
    var compact: Bool = false
    // The status bar owns the transfer status; this label only names the file.
    var fileName: String = ""

    var body: some View {
        ProgressView(value: progress) {
            HStack {
                Text(fileName)
                    .font(.caption)
                Spacer()
                Text("\(formatBytes(transferred)) / \(formatBytes(total))")
                    .font(.caption.monospacedDigit())
                    .foregroundColor(.secondary)
            }
        }
        .progressViewStyle(.linear)
        .padding(compact ? TransferUI.spacingS : TransferUI.spacingL)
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
            .padding(.horizontal, TransferUI.spacingL)
            .padding(.top, TransferUI.spacingS)

            // Hidden buttons bind ← / → to tab switching (wraps around). A focused
            // NSTextField field editor consumes arrow keys first, so caret movement
            // in text fields is unaffected.
            HStack {
                Button("Previous Tab") { switchTab(by: -1) }
                    .keyboardShortcut(.leftArrow, modifiers: [])
                Button("Next Tab") { switchTab(by: 1) }
                    .keyboardShortcut(.rightArrow, modifiers: [])
            }
            .frame(width: 0, height: 0)
            .opacity(0)
            .accessibilityHidden(true)

            Divider()
                .padding(.top, TransferUI.spacingS)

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
                    core.clearLogs()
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
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                core.pruneDiscoveredServers()
            }
            core.stopPeerDiscovery()
        }
    }

    /// Wrap-around tab switch for the ← / → shortcuts.
    private func switchTab(by delta: Int) {
        let count = 4
        selectedTab = ((selectedTab + delta) % count + count) % count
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
