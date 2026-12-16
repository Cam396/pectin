import Foundation
import PectinSetup

let usage = """
Usage: ./pectin-prepare [options]
       ./pectin-prepare build [options]
       ./pectin-prepare releases | drives
       ./pectin-prepare remove-installer-volumes [--disk diskN]

  --build 26B131                Choose an exact supported Apple build
  --ipsw PATH                   Use a local restore image
  --downloads DIR               Download or reuse a verified IPSW here
  --runtime DIR                 Reuse a verified installer runtime
  --account NAME                Create a local admin and prompt for its password
  --auto-login                  Automatically sign in the --account user at startup
  --ssh                         Enable Remote Login on the Pi
  --disk diskN                  Select a whole drive or SD card
  --skip-verify                 Skip drive read-back after writing and syncing
  --help                        Show this message

No arguments starts guided setup. The build command prepares files only.
The installer requires a typed confirmation before erasing a drive.
"""

func ask(_ text: String) throws -> String {
    print(text, terminator: " ")
    fflush(stdout)
    guard let line = readLine() else { throw SetupError("Cancelled.") }
    return line.trimmingCharacters(in: .whitespacesAndNewlines)
}

func pick(_ title: String, _ items: [String], defaultFirst: Bool = true) throws -> Int {
    guard !items.isEmpty else { throw SetupError("No eligible drive or SD card. Connect a writable drive of at least 32 GB with 512-byte logical sectors.") }
    print("\n" + title)
    for (i, label) in items.enumerated() { print("  \(i+1). \(label)") }
    while true {
        let entry = try ask(defaultFirst ? "Selection [1]" : "Selection")
        if entry.isEmpty && defaultFirst { return 0 }
        if let index = Int(entry), (1...items.count).contains(index) { return index-1 }
        print("Enter a number from the list.")
    }
}

func file(_ string: String) -> URL {
    URL(fileURLWithPath: (string as NSString).expandingTildeInPath).standardizedFileURL
}

func confirm(_ phrase: String, _ drive: Drive) throws {
    print("\n\(drive.label)")
    print("Current partitions: " + (drive.volumes.isEmpty ? "none listed" : drive.volumes.joined(separator: ", ")))
    let cancelled = SetupError("Cancelled. No partitions were changed.")
    guard isatty(STDIN_FILENO) == 1 else { throw cancelled }
    print("\nType the text below to continue. Leave it blank to cancel.")
    while true {
        print("\n    \(phrase)\n")
        let answer = try ask("Confirmation >")
        if answer == phrase { return }
        if answer.isEmpty || answer.lowercased() == "cancel" { throw cancelled }
        print("That didn’t match. No changes made. Try again or press Return to cancel.")
    }
}

func run(_ args: [String]) throws {
    if args.first == "write-confirmed" { return try Drive.writeConfirmed(Array(args.dropFirst())) }
    if args.contains("--help") || args.contains("-h") { print(usage); return }
    guard geteuid() != 0 else { throw SetupError("Run as your regular user. The disk writer will request permission separately.") }
    var rest = args[...]
    let action = rest.first?.hasPrefix("--") == false ? rest.removeFirst() : "prepare"
    var options = [String:String]()
    let allowed: [String]
    switch action {
    case "releases" where rest.isEmpty: Catalog.releases.forEach { print($0.label) }; return
    case "drives" where rest.isEmpty:
        let drives = try Drive.list(protecting: [file(".")])
        if drives.isEmpty { print("No eligible drives or SD cards.") }
        drives.forEach { print($0.label) }
        return
    case "remove-installer-volumes": allowed = ["--disk"]
    case "build", "prepare":
        allowed = ["--build", "--ipsw", "--downloads", "--runtime"]
            + (action == "prepare" ? ["--account", "--disk"] : [])
    default: throw SetupError(usage)
    }
    var verify = true
    var autoLogin = false
    var ssh = false
    while let key = rest.popFirst() {
        if action == "prepare", key == "--skip-verify", verify {
            verify = false
            continue
        }
        if action == "prepare", key == "--auto-login", !autoLogin {
            autoLogin = true
            continue
        }
        if action == "prepare", key == "--ssh", !ssh {
            ssh = true
            continue
        }
        guard allowed.contains(key), options[key] == nil, let value = rest.popFirst(),
              !value.hasPrefix("--"), !value.isEmpty else { throw SetupError("Invalid option \(key).\n" + usage) }
        options[key] = value
    }
    if autoLogin && options["--account"] == nil {
        throw SetupError("--auto-login requires --account NAME.")
    }
    if options["--ipsw"] != nil && options["--downloads"] != nil { throw SetupError("Choose one IPSW source.") }

    func selectDrive(_ sources: [URL]) throws -> Drive {
        print("Looking for drives and SD cards…")
        let drives = try Drive.list(protecting: sources + [file(".")])
        if let name = options["--disk"] {
            guard let match = drives.first(where: { $0.name == name }) else { throw SetupError("Ineligible destination \(name).") }
            return match
        }
        return try drives[pick("Choose a drive or SD card", drives.map(\.label), defaultFirst: false)]
    }

    if action == "remove-installer-volumes" {
        let drive = try selectDrive([])
        let id = try drive.completedSetup()
        print("Remove Pectin Setup and expand the adjacent macOS container.")
        try confirm("REMOVE SETUP \(drive.name)", drive)
        try drive.removeSetup(matching: id)
        print("Setup volume removed. The IPSW was left in place.")
        return
    }

    print("Welcome to pectin")
    guard FileManager.default.isExecutableFile(atPath: "/opt/homebrew/bin/brew") else {
        throw SetupError("Install Homebrew from https://brew.sh and run this command again.")
    }
    let runtime = options["--runtime"].map(file)
    let tools = Requirements.missing(prebuilt: runtime != nil)
    if !tools.isEmpty {
        print("Required tools: brew install " + tools.joined(separator: " "))
        guard try ask("Install these tools now? [y/N]").lowercased() == "y" else { throw SetupError("Cancelled.") }
        try Requirements.install(prebuilt: runtime != nil)
    }
    let releases = Catalog.releases
    var selected: Release?
    var local = options["--ipsw"]
    if let build = options["--build"] {
        selected = try Catalog.resolve(build)
    } else if local == nil && options["--downloads"] == nil {
        let index = try pick("Choose macOS", releases.map(\.label) + ["Use a local IPSW"])
        if index == releases.count { local = try ask("IPSW path:") }
        else { selected = releases[index] }
    }
    let release: Release
    let archive: URL
    if let local {
        archive = file(local)
        print("Verifying the local Apple restore image…")
        release = try Catalog.identify(archive)
        if let selected, selected.build != release.build { throw SetupError("IPSW does not match the requested build.") }
    } else {
        guard let choice = selected ?? releases.first else { throw SetupError("No supported releases.") }
        release = choice
        let path = try options["--downloads"] ?? ask("Download directory [~/Downloads]:")
        print("Downloading or verifying \(release.label)…")
        archive = try release.download(to: file(path.isEmpty ? "~/Downloads" : path))
    }
    let request = Preparation(release: release, archive: archive, runtime: runtime)
    if action == "build" {
        try request.assemble(for: nil, account: nil) { _ in }
        return
    }
    let sources = [archive] + [runtime].compactMap { $0 }
    let drive = try selectDrive(sources)
    var account = options["--account"]
    if account == nil && isatty(STDIN_FILENO) == 1 {
        if try pick("Account setup", ["Apple Setup Assistant on first boot", "Create an administrator now"]) == 1 {
            account = try ask("Short account name:")
            guard account?.isEmpty == false else { throw SetupError("An account name is required.") }
            autoLogin = try pick("Sign in at startup", [
                "Require a password",
                "Sign in automatically (anyone with the drive can access the account and recover its password)"
            ]) == 1
        }
        if !ssh {
            ssh = try pick("Remote Login on the Pi", ["Keep SSH off", "Enable SSH over the network"]) == 1
        }
    }
    if autoLogin { print("Automatic login stores a recoverable password on the drive. Use a unique password.") }
    if ssh { print("Remote Login will accept SSH connections on the Pi.") }
    print("Preparing \(release.label) for Raspberry Pi. The drive hasn't been changed.")
    try request.assemble(for: drive, account: account, autoLogin: autoLogin, ssh: ssh) { plan in
        guard try Drive.list(protecting: sources + [file(".")]).contains(drive) else {
            throw SetupError("The destination changed. Start over.")
        }
        if !verify { print("Drive verification is off. Write errors may go undetected.") }
        print("All data on the selected drive will be erased.")
        try confirm("ERASE", drive)
        try drive.write(plan, verify: verify)
    }
    print("Connect the drive to your Raspberry Pi and power it on.")
    print("First sign-in can pause halfway for several minutes while macOS prepares your account.")
    if let account {
        print("If the login screen appears, enter \(account) and the password you chose for the Pi.")
    }
}

do { try run(Array(CommandLine.arguments.dropFirst())) }
catch { FileHandle.standardError.write(Data("pectin-prepare: \(error.localizedDescription)\n".utf8)); exit(1) }
