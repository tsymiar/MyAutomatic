import SwiftUI
import AppKit
import Combine

// MARK: - Full-screen image preview

/// Full image with pinch/scroll zoom around the pointer, drag to pan, double-click to reset.
struct ImagePreview: View {
    let image: NSImage
    let close: () -> Void

    @State private var scale: CGFloat = 1
    @State private var offset: CGSize = .zero
    @State private var gestureScale: CGFloat = 1
    @State private var dragStart: CGSize = .zero

    private let minScale: CGFloat = 1
    private let maxScale: CGFloat = 8

    var body: some View {
        GeometryReader { geo in
            ZStack {
                Color.black.opacity(0.88).ignoresSafeArea()

                Image(nsImage: image)
                    .resizable()
                    .scaledToFit()
                    .frame(width: geo.size.width - 64, height: geo.size.height - 96)
                    .scaleEffect(scale)
                    .offset(offset)
                    .contentShape(Rectangle())
                    .gesture(
                        MagnificationGesture()
                            .onChanged { value in
                                let factor = value / gestureScale
                                gestureScale = value
                                zoom(by: factor, around: mousePoint(in: geo), bounds: geo.size)
                            }
                            .onEnded { _ in gestureScale = 1; clampOffset(bounds: geo.size) }
                    )
                    .simultaneousGesture(
                        DragGesture()
                            .onChanged { value in
                                guard scale > 1 else { return }
                                offset = CGSize(width: dragStart.width + value.translation.width,
                                                height: dragStart.height + value.translation.height)
                            }
                            .onEnded { _ in dragStart = offset; clampOffset(bounds: geo.size) }
                    )
                    .onTapGesture(count: 2) {
                        withAnimation(.easeOut(duration: 0.15)) {
                            if scale > 1 {
                                scale = 1
                                offset = .zero
                                dragStart = .zero
                            } else {
                                scale = 2.5
                                offset = .zero
                                dragStart = .zero
                            }
                        }
                    }

                VStack {
                    Spacer()
                    HStack(spacing: 16) {
                        Text("Scroll or pinch to zoom · drag to pan · double-click to reset")
                            .font(.caption)
                            .foregroundColor(.secondary)
                        Button("Close", action: close)
                            .keyboardShortcut(.escape)
                    }
                    .padding(.bottom, 20)
                }
            }
            .contentShape(Rectangle())
            .onTapGesture { if scale <= 1 { close() } }
            .onReceive(scrollWheelPublisher) { event in
                let factor = pow(1.002, -event.scrollingDeltaY)
                zoom(by: factor, around: event.locationInWindow, bounds: geo.size)
                clampOffset(bounds: geo.size)
            }
            .onAppear { ScrollWheelMonitor.shared.install() }
            .onDisappear { ScrollWheelMonitor.shared.uninstall() }
        }
    }

    /// Keep the content point under the cursor fixed while scaling.
    private func zoom(by factor: CGFloat, around point: CGPoint, bounds: CGSize) {
        let newScale = min(max(scale * factor, minScale), maxScale)
        guard newScale != scale else { return }
        let actual = newScale / scale
        let center = CGPoint(x: bounds.width / 2, y: bounds.height / 2)
        let px = point.x - center.x
        let py = point.y - center.y
        offset = CGSize(width: px - (px - offset.width) * actual,
                        height: py - (py - offset.height) * actual)
        scale = newScale
        if scale <= minScale { offset = .zero; dragStart = .zero }
    }

    private func clampOffset(bounds: CGSize) {
        guard scale > 1 else { offset = .zero; dragStart = .zero; return }
        let maxX = bounds.width * (scale - 1) / 2
        let maxY = bounds.height * (scale - 1) / 2
        offset.width = min(max(offset.width, -maxX), maxX)
        offset.height = min(max(offset.height, -maxY), maxY)
        dragStart = offset
    }

    /// Screen → container coordinates (AppKit Y is flipped relative to SwiftUI).
    private func mousePoint(in geo: GeometryProxy) -> CGPoint {
        let screen = NSEvent.mouseLocation
        guard let window = NSApp.keyWindow else { return CGPoint(x: geo.size.width / 2,
                                                                 y: geo.size.height / 2) }
        let frame = geo.frame(in: .global)
        return CGPoint(x: screen.x - window.frame.minX - frame.minX,
                       y: window.frame.maxY - screen.y - frame.minY)
    }

    private var scrollWheelPublisher: some Publisher<NSEvent, Never> {
        NotificationCenter.default.publisher(for: .scrollWheelNotification)
            .compactMap { $0.object as? NSEvent }
    }
}

private extension Notification.Name {
    static let scrollWheelNotification = Notification.Name("ImagePreviewScrollWheel")
}

/// Forwards scroll-wheel events so zoom works with a mouse as well as a trackpad pinch.
private final class ScrollWheelMonitor {
    static let shared = ScrollWheelMonitor()
    private var monitor: Any?

    func install() {
        guard monitor == nil else { return }
        monitor = NSEvent.addLocalMonitorForEvents(matching: .scrollWheel) { event in
            NotificationCenter.default.post(name: .scrollWheelNotification, object: event)
            return event
        }
    }

    func uninstall() {
        guard let monitor else { return }
        NSEvent.removeMonitor(monitor)
        self.monitor = nil
    }
}
