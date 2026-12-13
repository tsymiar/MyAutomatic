// scripts/utils/vision_ocr.swift
// macOS Vision 文字识别：输出每行文本及其归一化坐标（JSONL）
// 用法: vision_ocr <image> [lang1,lang2]
// 坐标原点在左下角，x/y/w/h 均为相对图片宽高的比例。
import Foundation
import Vision
import AppKit

let args = CommandLine.arguments
guard args.count >= 2 else {
    FileHandle.standardError.write("usage: vision_ocr <image> [langs]\n".data(using: .utf8)!)
    exit(64)
}

let langs = args.count >= 3 ? args[2].split(separator: ",").map(String.init) : ["zh-Hans", "en-US"]

guard let image = NSImage(contentsOfFile: args[1]),
      let tiff = image.tiffRepresentation,
      let bitmap = NSBitmapImageRep(data: tiff),
      let cgImage = bitmap.cgImage else {
    FileHandle.standardError.write("failed to load image\n".data(using: .utf8)!)
    exit(2)
}

let request = VNRecognizeTextRequest()
request.recognitionLevel = .accurate
request.recognitionLanguages = langs
request.usesLanguageCorrection = true

let handler = VNImageRequestHandler(cgImage: cgImage, options: [:])
do {
    try handler.perform([request])
} catch {
    FileHandle.standardError.write("vision failed: \(error)\n".data(using: .utf8)!)
    exit(3)
}

for observation in request.results ?? [] {
    guard let candidate = observation.topCandidates(1).first else { continue }
    let box = observation.boundingBox
    let payload: [String: Any] = [
        "text": candidate.string,
        "x": box.origin.x,
        "y": box.origin.y,
        "w": box.width,
        "h": box.height,
        "conf": candidate.confidence,
    ]
    if let data = try? JSONSerialization.data(withJSONObject: payload),
       let line = String(data: data, encoding: .utf8) {
        print(line)
    }
}
