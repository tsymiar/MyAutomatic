import Foundation
import AVFoundation

// ──────────────────────────────────────────────────────────────────────────────
//  VoiceMemoRecorder — push-to-send voice messages for the LAN chat.
//
//  Records AAC (m4a) straight off the microphone — compressed on device so a
//  30-second memo stays well inside the 256KB wire limit (~120KB). Shares the
//  microphone-permission flow with SpeechRecognizer.
//
//  macOS 13+. One recorder instance per TransferCore; only one memo can be
//  captured at a time, and dictation must not run concurrently (both own the
//  input node implicitly through the shared audio session).
// ──────────────────────────────────────────────────────────────────────────────

@MainActor
final class VoiceMemoRecorder: ObservableObject {
    /// True while a memo is being captured.
    @Published private(set) var isRecording = false
    /// Elapsed seconds for the in-progress memo (drives the UI timer).
    @Published private(set) var elapsed: TimeInterval = 0
    @Published private(set) var errorMessage: String?

    static let maxLength: TimeInterval = 30

    /// Fired on the main actor when the memo reaches the cap; the owner
    /// (TransferCore) auto-sends whatever is on tape.
    var onHitCap: (() -> Void)?

    private var recorder: AVAudioRecorder?
    private var fileURL: URL?
    private var ticker: Timer?
    private var firedCap = false

    /// Start a new memo. Microphone permission is requested lazily.
    func startRecording() async {
        stopRecording(discard: true)

        guard await requestMicAccess() else {
            errorMessage = "Microphone access not authorized (system settings)"
            return
        }

        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("voicememo-\(UUID().uuidString).m4a")
        let settings: [String: Any] = [
            AVFormatIDKey: kAudioFormatMPEG4AAC,
            AVSampleRateKey: 16000.0,
            AVNumberOfChannelsKey: 1,
            AVEncoderBitRateKey: 32000,
        ]
        do {
            let recorder = try AVAudioRecorder(url: url, settings: settings)
            recorder.record(forDuration: VoiceMemoRecorder.maxLength)
            self.recorder = recorder
            self.fileURL = url
            elapsed = 0
            isRecording = true
            startTicker()
        } catch {
            errorMessage = "Recorder failed: \(error.localizedDescription)"
        }
    }

    /// Finish the memo; returns its bytes and duration, or nil when nothing
    /// usable was captured (too short / never started).
    func finishRecording() -> (data: Data, duration: TimeInterval)? {
        stopTicker()
        guard isRecording, let url = fileURL else {
            stopRecording(discard: true)
            return nil
        }
        let duration = recorder?.currentTime ?? elapsed
        recorder?.stop()
        recorder = nil
        isRecording = false
        firedCap = false

        // A tap shorter than ~0.7s is treated as accidental.
        guard duration >= 0.7, let data = try? Data(contentsOf: url) else {
            try? FileManager.default.removeItem(at: url)
            fileURL = nil
            return nil
        }
        try? FileManager.default.removeItem(at: url)
        fileURL = nil
        return (data, duration)
    }

    /// Abort the current memo without producing output.
    func cancelRecording() {
        stopRecording(discard: true)
    }

    private func stopRecording(discard: Bool) {
        stopTicker()
        firedCap = false
        if let recorder = recorder {
            recorder.stop()
            if discard, let url = fileURL {
                try? FileManager.default.removeItem(at: url)
            }
        }
        recorder = nil
        fileURL = nil
        isRecording = false
        if discard { elapsed = 0 }
    }

    private func stopTicker() {
        ticker?.invalidate()
        ticker = nil
    }

    private func startTicker() {
        ticker?.invalidate()
        firedCap = false
        ticker = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self, self.isRecording else { return }
                self.elapsed = self.recorder?.currentTime ?? self.elapsed
                if self.elapsed >= VoiceMemoRecorder.maxLength && !self.firedCap {
                    self.firedCap = true
                    self.onHitCap?()
                }
            }
        }
    }

    private func requestMicAccess() async -> Bool {
        if #available(macOS 14.0, *) {
            return await AVCaptureDevice.requestAccess(for: .audio)
        }
        return await withCheckedContinuation { continuation in
            AVCaptureDevice.requestAccess(for: .audio) { granted in
                continuation.resume(returning: granted)
            }
        }
    }
}
