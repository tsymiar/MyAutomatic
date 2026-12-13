import Foundation
import AVFoundation
import Speech

// ──────────────────────────────────────────────────────────────────────────────
//  SpeechRecognizer — on-device dictation for the LAN chat compose box.
//
//  Uses Apple's Speech framework (no third-party dependency). Transcribes the
//  microphone into a running string via partial results; the SwiftUI layer
//  copies that string into chatDraft so it can be edited before sending.
//  Permission for speech + microphone is requested lazily on first use.
//
//  macOS 13+; on-device recognition is used whenever available so dictation
//  does not require network access (LAN-only setups keep working offline).
// ──────────────────────────────────────────────────────────────────────────────

@MainActor
final class SpeechRecognizer: ObservableObject {
    @Published private(set) var isRecording = false
    @Published private(set) var transcript = ""
    @Published private(set) var errorMessage: String?

    /// BCP-47 tag, e.g. "zh-CN", "en-US". Persisted in UserDefaults.
    @Published var localeIdentifier: String = SpeechRecognizer.loadLocale() {
        didSet {
            UserDefaults.standard.set(localeIdentifier, forKey: "speechLocale")
            if oldValue != localeIdentifier { recognizer = nil }
        }
    }

    private var recognizer: SFSpeechRecognizer?
    private var request: SFSpeechAudioBufferRecognitionRequest?
    private var task: SFSpeechRecognitionTask?
    private let audioEngine = AVAudioEngine()

    private static let localeKey = "speechLocale"
    private static let defaultLocale = "zh-CN"

    private static func loadLocale() -> String {
        let saved = UserDefaults.standard.string(forKey: localeKey) ?? defaultLocale
        return SFSpeechRecognizer.supportedLocales().contains(Locale(identifier: saved))
            ? saved : defaultLocale
    }

    /// Supported locales for the settings picker, sorted by identifier.
    static var supportedLocales: [Locale] {
        SFSpeechRecognizer.supportedLocales().sorted {
            $0.identifier < $1.identifier
        }
    }

    /// Requests speech + microphone permission. Returns a human-readable
    /// error on failure, nil on success.
    func prepare() async -> String? {
        let speechStatus = await withCheckedContinuation { continuation in
            SFSpeechRecognizer.requestAuthorization { status in
                continuation.resume(returning: status)
            }
        }
        guard speechStatus == .authorized else {
            return "Speech recognition not authorized (system settings)"
        }

        let micGranted: Bool
        if #available(macOS 14.0, *) {
            micGranted = await AVCaptureDevice.requestAccess(for: .audio)
        } else {
            micGranted = await withCheckedContinuation { continuation in
                AVCaptureDevice.requestAccess(for: .audio) { granted in
                    continuation.resume(returning: granted)
                }
            }
        }
        guard micGranted else {
            return "Microphone access not authorized (system settings)"
        }
        return nil
    }

    /// Start (or restart) a dictation session. Transcript is cleared.
    func startRecording() async {
        stopRecording()
        errorMessage = nil
        transcript = ""

        if let error = await prepare() {
            errorMessage = error
            return
        }

        let loc = Locale(identifier: localeIdentifier)
        guard let recognizer = SFSpeechRecognizer(locale: loc), recognizer.isAvailable else {
            errorMessage = "Speech recognizer unavailable for \(localeIdentifier)"
            return
        }
        self.recognizer = recognizer

        let request = SFSpeechAudioBufferRecognitionRequest()
        request.shouldReportPartialResults = true
        request.requiresOnDeviceRecognition = recognizer.supportsOnDeviceRecognition
        self.request = request

        let inputNode = audioEngine.inputNode
        let format = inputNode.outputFormat(forBus: 0)
        inputNode.installTap(onBus: 0, bufferSize: 1024, format: format) { buffer, _ in
            request.append(buffer)
        }

        do {
            audioEngine.prepare()
            try audioEngine.start()
        } catch {
            inputNode.removeTap(onBus: 0)
            errorMessage = "Audio engine failed: \(error.localizedDescription)"
            return
        }

        task = recognizer.recognitionTask(with: request) { [weak self] result, error in
            guard let self else { return }
            Task { @MainActor [weak self] in
                guard let self else { return }
                if let result {
                    self.transcript = result.bestTranscription.formattedString
                    if result.isFinal {
                        self.stopRecording()
                    }
                }
                if error != nil {
                    self.errorMessage = error?.localizedDescription
                    self.stopRecording()
                }
            }
        }
        isRecording = true
    }

    /// Stop dictation, keeping the last transcript for the compose box.
    func stopRecording() {
        if audioEngine.isRunning {
            audioEngine.stop()
            audioEngine.inputNode.removeTap(onBus: 0)
        }
        request?.endAudio()
        task?.cancel()
        request = nil
        task = nil
        isRecording = false
    }

    /// Toggle used by the mic button; returns the transcript when finishing.
    func toggle() async -> String {
        if isRecording {
            stopRecording()
        } else {
            await startRecording()
        }
        return transcript
    }
}
