import SwiftUI
import AppKit

// MARK: - Chat bubble rendering

extension ChatView {
    @ViewBuilder
    func bubble(_ message: ChatMessage) -> some View {
        let sent = message.kind == .sent
        HStack(alignment: .bottom, spacing: 6) {
            if sent { Spacer(minLength: 0) }
            if !sent {
                peerAvatar(message.peerName)
            }
            VStack(alignment: sent ? .trailing : .leading, spacing: TransferUI.spacingXS) {
                if !sent {
                    HStack(spacing: 5) {
                        Text(message.peerName)
                        Text(chatTimeFormatter.string(from: message.timestamp))
                            .fontWeight(.regular)
                    }
                    .font(.caption2.bold())
                    .foregroundColor(.secondary)
                }

                if let data = message.imageData, let image = NSImage(data: data) {
                    Image(nsImage: image)
                        .resizable()
                        .scaledToFit()
                        .frame(maxWidth: 260, maxHeight: 200)
                        .clipShape(RoundedRectangle(cornerRadius: TransferUI.cornerRadius, style: .continuous))
                        .overlay(RoundedRectangle(cornerRadius: TransferUI.cornerRadius, style: .continuous)
                            .strokeBorder(Color.primary.opacity(0.08)))
                        .onTapGesture { previewImage = image }
                } else {
                    Text(message.text)
                        .font(.body)
                        .textSelection(.enabled)
                        .foregroundColor(sent ? .white : .primary)
                        .padding(.horizontal, 11)
                        .padding(.vertical, 7)
                        .background(BubbleShape(tailRight: sent)
                            .fill(sent ? Color.accentColor
                                      : Color(nsColor: .controlBackgroundColor)))
                        .overlay(BubbleShape(tailRight: sent)
                            .stroke(Color.primary.opacity(sent ? 0 : 0.08), lineWidth: 1))
                }

                if sent {
                    statusRow(message)
                }
            }
            .frame(maxWidth: 420, alignment: sent ? .trailing : .leading)
            if !sent { Spacer(minLength: 0) }
        }
    }

    /// 24pt initial avatar; hue is stable per peer name.
    func peerAvatar(_ name: String) -> some View {
        Text(String(name.first ?? "?"))
            .font(.caption.bold())
            .foregroundColor(.white)
            .frame(width: 24, height: 24)
            .background(Circle().fill(Color(hue: avatarHue(name),
                                            saturation: 0.45, brightness: 0.75)))
    }

    func avatarHue(_ name: String) -> Double {
        let sum = name.unicodeScalars.reduce(0 as UInt32) { $0 &+ $1.value }
        return Double(sum % 360) / 360
    }

    /// Time + delivery state for outgoing bubbles.
    func statusRow(_ message: ChatMessage) -> some View {
        HStack(spacing: 4) {
            Text(chatTimeFormatter.string(from: message.timestamp))
                .font(.caption2)
                .foregroundColor(.secondary)
            switch message.status {
            case .sending:
                Image(systemName: "clock")
                    .font(.caption2)
                    .foregroundColor(.secondary)
                    .help("sending…")
                Button { core.cancelRetry(message) } label: {
                    Image(systemName: "xmark.circle.fill")
                        .font(.caption)
                }
                .buttonStyle(.plain)
                .help("cancel and mark as failed")
            case .delivered:
                Image(systemName: "checkmark")
                    .font(.caption2.weight(.semibold))
                    .foregroundColor(.green)
                    .help("delivered")
            case .failed:
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.caption2)
                    .foregroundColor(.red)
                    .help("failed to deliver")
                Button { core.retryMessage(message) } label: {
                    Image(systemName: "arrow.clockwise.circle.fill")
                        .font(.caption)
                }
                .buttonStyle(.plain)
                .help("retry sending")
            }
        }
    }
}

/// Rounded rect with a 4pt tail corner on the speaking side (outgoing: bottom-right).
struct BubbleShape: Shape {
    let tailRight: Bool

    func path(in rect: CGRect) -> Path {
        let radius: CGFloat = TransferUI.cornerRadius, tail: CGFloat = 4
        let bl = tailRight ? radius : tail
        let br = tailRight ? tail : radius
        var outline = Path()
        outline.move(to: CGPoint(x: rect.minX + radius, y: rect.minY))
        outline.addLine(to: CGPoint(x: rect.maxX - radius, y: rect.minY))
        outline.addArc(center: CGPoint(x: rect.maxX - radius, y: rect.minY + radius), radius: radius,
                       startAngle: .degrees(270), endAngle: .degrees(0), clockwise: false)
        outline.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY - br))
        outline.addArc(center: CGPoint(x: rect.maxX - br, y: rect.maxY - br), radius: br,
                       startAngle: .degrees(0), endAngle: .degrees(90), clockwise: false)
        outline.addLine(to: CGPoint(x: rect.minX + bl, y: rect.maxY))
        outline.addArc(center: CGPoint(x: rect.minX + bl, y: rect.maxY - bl), radius: bl,
                       startAngle: .degrees(90), endAngle: .degrees(180), clockwise: false)
        outline.addLine(to: CGPoint(x: rect.minX, y: rect.minY + radius))
        outline.addArc(center: CGPoint(x: rect.minX + radius, y: rect.minY + radius), radius: radius,
                       startAngle: .degrees(180), endAngle: .degrees(270), clockwise: false)
        outline.closeSubpath()
        return outline
    }
}
