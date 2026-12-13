import Foundation
import AVFoundation

// ──────────────────────────────────────────────────────────────────────────────
//  VoiceMemoPlayer — playback for voice message bubbles.
//
//  One AVAudioPlayer at a time; the playing bubble shows a progress bar while
//  any other bubble shows a plain play button. Observed indirectly by the view
//  layer through TransferCore's change forwarding (same pattern as
//  SpeechRecognizer).
// ──────────────────────────────────────────────────────────────────────────────

@MainActor
final class VoiceMemoPlayer: NSObject, ObservableObject, AVAudioPlayerDelegate {
    /// Message currently playing (nil when idle).
    @Published private(set) var playingMessageID: UUID?
    /// Playback position as a 0...1 fraction of the memo duration.
    @Published private(set) var progress: Double = 0

    private var player: AVAudioPlayer?
    private var ticker: Timer?

    /// Toggle playback for a bubble. Starting a different memo stops the old one.
    func toggle(_ messageID: UUID, data: Data) {
        if playingMessageID == messageID {
            stop()
        } else {
            stop()
            guard let player = try? AVAudioPlayer(data: data, fileTypeHint: "m4a") else {
                return
            }
            player.delegate = self
            player.play()
            self.player = player
            playingMessageID = messageID
            progress = 0
            startTicker()
        }
    }

    /// Stop playback and release the player.
    func stop() {
        ticker?.invalidate()
        ticker = nil
        player?.stop()
        player = nil
        playingMessageID = nil
        progress = 0
    }

    private func startTicker() {
        ticker?.invalidate()
        ticker = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self, let player = self.player else { return }
                self.progress = player.duration > 0
                    ? player.currentTime / player.duration : 0
            }
        }
    }

    nonisolated func audioPlayerDidFinishPlaying(_ player: AVAudioPlayer, successfully flag: Bool) {
        Task { @MainActor [weak self] in
            self?.stop()
        }
    }
}
