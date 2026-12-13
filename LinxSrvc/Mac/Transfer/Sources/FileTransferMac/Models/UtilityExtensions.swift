import Foundation

// MARK: - Byte formatting

func formatBytes(_ bytes: UInt64) -> String {
    if bytes >= 1_073_741_824 {
        String(format: "%.1f GB", Double(bytes) / 1_073_741_824.0)
    } else if bytes >= 1_048_576 {
        String(format: "%.1f MB", Double(bytes) / 1_048_576.0)
    } else if bytes >= 1_024 {
        String(format: "%.1f KB", Double(bytes) / 1_024.0)
    } else {
        "\(bytes) B"
    }
}

/// Transfer rate readout, e.g. "12.3 MB/s"; empty when idle.
func formatSpeed(_ bytesPerSecond: Double) -> String {
    guard bytesPerSecond > 0 else { return "" }
    return formatBytes(UInt64(bytesPerSecond)) + "/s"
}

// MARK: - Date formatter

let timeFormatter: DateFormatter = {
    let fmt = DateFormatter()
    fmt.dateStyle = .none
    fmt.timeStyle = .short
    return fmt
}()

/// Chat bubbles show seconds; keep the short formatter for logs and device lists.
let chatTimeFormatter: DateFormatter = {
    let fmt = DateFormatter()
    fmt.dateStyle = .none
    fmt.timeStyle = .medium
    return fmt
}()
