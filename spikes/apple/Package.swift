// swift-tools-version: 6.0
// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import PackageDescription

let package = Package(
    name: "AppleCrashSpike",
    platforms: [
        .macOS(.v14),
        .iOS(.v17),
    ],
    products: [
        .library(name: "AppleCrashSpike", targets: ["AppleCrashSpike"]),
    ],
    dependencies: [
        .package(url: "https://github.com/kstenerud/KSCrash.git", exact: "2.6.1"),
    ],
    targets: [
        .target(
            name: "AppleCrashSpike",
            dependencies: [
                .product(name: "Recording", package: "KSCrash"),
                .product(name: "Report", package: "KSCrash"),
                .product(name: "Monitors", package: "KSCrash"),
            ],
            swiftSettings: [
                .swiftLanguageMode(.v6),
            ]
        ),
        .testTarget(
            name: "AppleCrashSpikeTests",
            dependencies: ["AppleCrashSpike"],
            swiftSettings: [
                .swiftLanguageMode(.v6),
            ]
        ),
    ]
)
