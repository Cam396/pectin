// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "PectinSetup",
    platforms: [.macOS(.v14)],
    products: [
        .library(name: "PectinSetup", targets: ["PectinSetup"]),
        .executable(name: "pectin-prepare", targets: ["Prepare"])
    ],
    targets: [
        .target(name: "PectinSetup"),
        .executableTarget(name: "Prepare", dependencies: ["PectinSetup"]),
        .testTarget(name: "PectinSetupTests", dependencies: ["PectinSetup"])
    ]
)
