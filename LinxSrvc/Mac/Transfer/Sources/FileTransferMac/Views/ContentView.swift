import SwiftUI
import Foundation
import UserNotifications

// ──────────────────────────────────────────────────────────────────────────────
//  ContentView — 4-tab file transfer UI backed by TransferCore (C++ core)
//  Shared controls live in TransferComponents.swift.
// ──────────────────────────────────────────────────────────────────────────────

private enum Tab: Int, CaseIterable {
    case server, client, chat, history
}

struct ContentView: View {
    @EnvironmentObject var core: TransferCore
    @State private var selectedTab: Tab = .server

    var body: some View {
        VStack(spacing: 0) {
            // Picker instead of TabView: NSTabView's refusesFirstResponder breaks
            // TextField focus; MacTextField (native NSTextField) bypasses it.
            Picker("", selection: $selectedTab) {
                Label("Server", systemImage: "arrow.down.circle").tag(Tab.server)
                Label("Client", systemImage: "arrow.up.circle").tag(Tab.client)
                Label("Chat", systemImage: "bubble.left.and.bubble.right").tag(Tab.chat)
                Label("History", systemImage: "clock").tag(Tab.history)
            }
            .pickerStyle(.segmented)
            .padding(.horizontal, TransferUI.spacingL)
            .padding(.top, TransferUI.spacingS)

            // Hidden buttons bind ← / → to tab switching; a focused NSTextField
            // consumes arrow keys first, so caret movement stays intact.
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

            Group {
                switch selectedTab {
                case .server: ServerView()
                case .client: ClientView()
                case .chat: ChatView()
                case .history: TransferLogView()
                @unknown default: EmptyView()
                }
            }
            // New message while on another tab: switch or notify.
            .onChange(of: core.chatMessages.count) { _ in
                guard selectedTab != .chat, let last = core.chatMessages.last,
                      last.kind == .received else { return }
                if core.chatAutoSwitch {
                    selectedTab = .chat
                } else {
                    notifyNewMessage(last)
                }
            }
            // Request permission early so the first notification isn't lost.
            .onAppear {
                let center = UNUserNotificationCenter.current()
                center.delegate = ChatNotificationDelegate.shared
                center.requestAuthorization(options: [.alert, .sound]) { _, _ in }
            }
            .onReceive(NotificationCenter.default.publisher(for: .openChatTab)) { _ in
                selectedTab = .chat
            }

            // Always reserve console space so window height stays stable.
            if core.showLogConsole {
                Divider()
                LogConsole(messages: core.logMessages) {
                    core.clearLogs()
                }
                    .frame(height: 140)
            }
        }
        // Zero min height prevents growth when tab content asks for more space.
        .frame(minWidth: 0, maxWidth: .infinity, minHeight: 0, maxHeight: .infinity)
        // Lifetime discovery listener prunes stale peers for the Client tab.
        .task {
            core.startPeerDiscovery()
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                core.pruneDiscoveredServers()
            }
            core.pausePeerDiscovery()
        }
    }

    /// Wrap-around tab switch for the ← / → shortcuts.
    private func switchTab(by delta: Int) {
        let count = Tab.allCases.count
        let next = (selectedTab.rawValue + delta + count) % count
        selectedTab = Tab(rawValue: next) ?? .server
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

/// Foreground banner + sound (suppressed by default); taps open Chat.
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
