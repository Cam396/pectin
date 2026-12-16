import Foundation

public struct SetupError: LocalizedError {
    public let errorDescription: String?
    public init(_ message: String) { errorDescription = message }
}

public struct Release: Sendable {
    public let version: String
    public let build: String
    public let url: URL
    public let downloadBytes: Int64
    let archiveHash: String
    public var label: String { "macOS \(version) (\(build))" }
}

public enum Catalog {
    // Order is presentation only. Selection is always an exact build ID.
    public static let releases: [Release] = [
        Release(version: "27.2.1", build: "26B131",
                url: URL(string: "https://updates.cdn-apple.com/2026FallFCS/c202a724-db7e-4d56-917b-110aa0226507/UniversalMac_27.2.1_26B131_Restore.ipsw")!,
                downloadBytes: 25_595_954_706,
                archiveHash: "233e85a09887579d47d0b195e7db72be7f204261059c6946f719acf6b300814f")
    ]

    public static func identify(_ file: URL) throws -> Release {
        let size = try file.resourceValues(forKeys: [.fileSizeKey]).fileSize
        let candidates = releases.filter { Int($0.downloadBytes) == size }
        guard !candidates.isEmpty else { throw SetupError("This file is incomplete or unsupported. Run pectin-prepare releases.") }
        let hash = try Release.checksum(file)
        guard let release = candidates.first(where: { $0.archiveHash == hash }) else {
            throw SetupError("No matching Apple IPSW checksum. File left untouched.")
        }
        return release
    }

    public static func resolve(_ build: String) throws -> Release {
        let matches = releases.filter { $0.build == build }
        guard matches.count == 1 else {
            throw SetupError("No matching pectin runtime for build \(build). Run pectin-prepare releases.")
        }
        return matches[0]
    }
}
