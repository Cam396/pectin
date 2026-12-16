import Darwin
import Foundation

enum Command {
    // Foundation.Process creates a separate process group. Terminal clients
    // such as getpass and sudo need to stay in the launcher's foreground group.
    static func run(_ tool: String, _ arguments: [String]) throws {
        var argv = ([tool] + arguments).map { strdup($0) }
        defer { for arg in argv { free(arg) } }
        guard !argv.contains(nil) else { throw POSIXError(.ENOMEM) }
        argv.append(nil)

        var pid: pid_t = 0
        let error = posix_spawn(&pid, tool, nil, nil, &argv, environ)
        guard error == 0 else { throw SetupError("Could not start \(tool): \(String(cString: strerror(error)))") }
        var status: Int32 = 0
        while waitpid(pid, &status, 0) == -1 {
            if errno == EINTR { continue }
            throw SetupError("Could not wait for \(tool): \(String(cString: strerror(errno)))")
        }
        // Darwin's WTERMSIG and WEXITSTATUS macros are unavailable in Swift.
        let signal = status & 0x7f
        if signal != 0 { throw SetupError("\(tool) stopped by signal \(signal).") }
        let exitCode = (status >> 8) & 0xff
        if exitCode != 0 { throw SetupError("\(tool) failed (exit \(exitCode)).") }
    }

    // Drain stdout while the child runs. Never interpolate a path into a shell.
    static func read(_ tool: String, _ arguments: [String], limit: Int = 8 << 20) throws -> Data {
        let process = Process(), pipe = Pipe()
        process.executableURL = URL(fileURLWithPath: tool)
        process.arguments = arguments
        process.standardOutput = pipe
        process.standardError = FileHandle.nullDevice
        process.standardInput = FileHandle.nullDevice
        try process.run()
        defer {
            try? pipe.fileHandleForReading.close()
            if process.isRunning { process.terminate() }
            process.waitUntilExit()
        }
        var result = Data()
        while let chunk = try pipe.fileHandleForReading.read(upToCount: 128 << 10), !chunk.isEmpty {
            guard chunk.count <= limit - result.count else {
                throw SetupError("The response from \(tool) exceeded the expected size.")
            }
            result.append(chunk)
        }
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            throw SetupError("\(tool) failed (exit \(process.terminationStatus)).")
        }
        return result
    }
}
