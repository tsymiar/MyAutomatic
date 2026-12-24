import SwiftUI
import Foundation
import UserNotifications

// ──────────────────────────────────────────────────────────────────────────────
//  ContentView — 4-tab file transfer UI backed by TransferCore (C++ core)
//  (shared controls live in TransferComponents.swift)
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
