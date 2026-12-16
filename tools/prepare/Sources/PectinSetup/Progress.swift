import Foundation

// Each pass has its own clock. Count only the ranges in the write plan,
// including the ones at the far end of an otherwise empty drive.
struct ByteProgress {
    let label: String
    let total: Int64
    private let started = ProcessInfo.processInfo.systemUptime
    private let terminal = isatty(STDERR_FILENO) == 1
    private var last: TimeInterval = 0
    private var done: Int64 = 0

    init(_ label: String, total: Int64) {
        self.label = label
        self.total = total
        if total > 0 { render() }
    }

    mutating func advance(_ bytes: Int) {
        done += Int64(bytes)
        let elapsed = ProcessInfo.processInfo.systemUptime - started
        guard done == total || elapsed - last >= (terminal ? 0.5 : 10) else { return }
        last = elapsed
        render()
    }

    private func render() {
        let line = Self.description(label, done: done, total: total, elapsed: last)
        let text = (terminal ? "\r\u{1b}[K" : "") + line + (terminal && done != total ? "" : "\n")
        FileHandle.standardError.write(Data(text.utf8))
    }

    static func description(_ label: String, done: Int64, total: Int64, elapsed: TimeInterval) -> String {
        let percent = Int(100 * Double(done) / Double(total))
        var line = String(format: "%@ %3d%%  %.2f/%.2f GB", label, percent, Double(done)/1e9, Double(total)/1e9)
        if elapsed > 0 && done > 0 {
            let rate = Double(done) / elapsed
            line += String(format: "  %.1f MB/s", rate / 1e6)
            if done < total {
                let seconds = Int(ceil(Double(total - done) / rate))
                line += String(format: "  ETA %02d:%02d", seconds / 60, seconds % 60)
            }
        }
        return line
    }
}
