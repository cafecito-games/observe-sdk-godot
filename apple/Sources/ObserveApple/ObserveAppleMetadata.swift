// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Darwin
import Foundation

/// Immutable snapshot of host OS, hardware, and process metadata on Apple platforms.
public struct ObserveAppleDeviceMetadata: Codable, Sendable, Equatable {
    /// Apple OS family (`macOS` or `iOS`).
    public let osName: String
    /// Semantic OS version string (`major.minor.patch`).
    public let osVersion: String
    /// Darwin OS build identifier from `kern.osversion`.
    public let osBuild: String
    /// CPU architecture (`arm64` or `x86_64`).
    public let architecture: String
    /// Hardware model identifier (`hw.model` on macOS, `hw.machine` or simulator model on iOS).
    public let deviceModel: String
    /// Total physical RAM in bytes.
    public let physicalMemoryBytes: UInt64
    /// Logical CPU core count.
    public let processorCount: Int
    /// Currently active logical CPU core count.
    public let activeProcessorCount: Int
    /// Current POSIX process ID.
    public let processId: Int32
    /// Main bundle identifier, or empty if unavailable.
    public let bundleIdentifier: String
    /// Main bundle build version (`CFBundleVersion`).
    public let bundleVersion: String
    /// Main bundle marketing version (`CFBundleShortVersionString`).
    public let bundleShortVersion: String
    /// Whether a debugger is attached via `P_TRACED`.
    public let isDebuggerAttached: Bool

    /// Creates an immutable Apple host metadata snapshot.
    public init(
        osName: String,
        osVersion: String,
        osBuild: String,
        architecture: String,
        deviceModel: String,
        physicalMemoryBytes: UInt64,
        processorCount: Int,
        activeProcessorCount: Int,
        processId: Int32,
        bundleIdentifier: String,
        bundleVersion: String,
        bundleShortVersion: String,
        isDebuggerAttached: Bool
    ) {
        self.osName = osName
        self.osVersion = osVersion
        self.osBuild = osBuild
        self.architecture = architecture
        self.deviceModel = deviceModel
        self.physicalMemoryBytes = physicalMemoryBytes
        self.processorCount = processorCount
        self.activeProcessorCount = activeProcessorCount
        self.processId = processId
        self.bundleIdentifier = bundleIdentifier
        self.bundleVersion = bundleVersion
        self.bundleShortVersion = bundleShortVersion
        self.isDebuggerAttached = isDebuggerAttached
    }

    enum CodingKeys: String, CodingKey {
        case osName = "os_name"
        case osVersion = "os_version"
        case osBuild = "os_build"
        case architecture
        case deviceModel = "device_model"
        case physicalMemoryBytes = "physical_memory_bytes"
        case processorCount = "processor_count"
        case activeProcessorCount = "active_processor_count"
        case processId = "process_id"
        case bundleIdentifier = "bundle_identifier"
        case bundleVersion = "bundle_version"
        case bundleShortVersion = "bundle_short_version"
        case isDebuggerAttached = "is_debugger_attached"
    }
}

/// Result of validating the single-embedding contract for `SwiftGodot.framework`.
public struct ObserveSwiftGodotEmbeddingCheckResult: Codable, Sendable, Equatable {
    /// Expected sole owner of `SwiftGodot.framework` embedding in exported Apple apps.
    public let expectedOwner: String
    /// Whether the inspected paths satisfy the single-embedding contract.
    public let isValid: Bool
    /// Matching `SwiftGodot` paths discovered during inspection.
    public let detectedPaths: [String]
    /// Diagnostic explanation when `isValid` is `false`.
    public let violationReason: String

    /// Creates an immutable single-embedding validation result.
    public init(
        expectedOwner: String,
        isValid: Bool,
        detectedPaths: [String],
        violationReason: String = ""
    ) {
        self.expectedOwner = expectedOwner
        self.isValid = isValid
        self.detectedPaths = detectedPaths
        self.violationReason = violationReason
    }

    enum CodingKeys: String, CodingKey {
        case expectedOwner = "expected_owner"
        case isValid = "is_valid"
        case detectedPaths = "detected_paths"
        case violationReason = "violation_reason"
    }
}

/// Documents and validates the explicit single-embedding contract for `SwiftGodot.framework`.
///
/// `SwiftGodotEmbed` is the sole embedding owner of `SwiftGodot.framework` across Apple
/// exports. The Observe Apple bridge never bundles `SwiftGodot.framework` and never adds
/// a duplicate dependency entry for it.
public enum ObserveSwiftGodotEmbeddingContract {
    /// Sole owner permitted to embed `SwiftGodot.framework` into exported Apple applications.
    public static let soleEmbeddingOwner = "SwiftGodotEmbed"

    /// Framework bundle name that Observe must never embed or redistribute.
    public static let forbiddenBundledFrameworkName = "SwiftGodot.framework"

    /// Always `false`: ObserveApple never embeds `SwiftGodot.framework`.
    public static let bundlesSwiftGodotFramework = false

    /// Inspects a list of bundled or loaded paths and confirms `SwiftGodot.framework` is not
    /// embedded inside Observe's own bundle paths and is never duplicated across locations.
    ///
    /// Thread affinity: safe from any thread.
    /// Failure behavior: never throws; returns a structured result describing any violation.
    public static func validateEmbedding(
        bundlePaths: [String]
    ) -> ObserveSwiftGodotEmbeddingCheckResult {
        let swiftGodotPaths = bundlePaths.filter { path in
            let lowered = path.lowercased()
            return lowered.contains("swiftgodot.framework")
                || lowered.contains("swiftgodot.xcframework")
                || lowered.hasSuffix("/libswiftgodot.dylib")
        }

        let observeBundled = swiftGodotPaths.filter { path in
            let lowered = path.lowercased()
            return lowered.contains("addons/observe") || lowered.contains("observeapple")
        }
        if !observeBundled.isEmpty {
            return ObserveSwiftGodotEmbeddingCheckResult(
                expectedOwner: soleEmbeddingOwner,
                isValid: false,
                detectedPaths: swiftGodotPaths,
                violationReason: "Observe artifact must never bundle SwiftGodot.framework; "
                    + "sole owner is \(soleEmbeddingOwner)."
            )
        }

        let uniqueNormalized = Set(
            swiftGodotPaths.map { path in
                URL(fileURLWithPath: path).standardizedFileURL.path.lowercased()
            }
        )
        if uniqueNormalized.count > 1 {
            return ObserveSwiftGodotEmbeddingCheckResult(
                expectedOwner: soleEmbeddingOwner,
                isValid: false,
                detectedPaths: swiftGodotPaths,
                violationReason: "Detected multiple SwiftGodot.framework embeddings; "
                    + "sole owner must be \(soleEmbeddingOwner)."
            )
        }

        return ObserveSwiftGodotEmbeddingCheckResult(
            expectedOwner: soleEmbeddingOwner,
            isValid: true,
            detectedPaths: swiftGodotPaths
        )
    }

    /// Validates currently loaded Mach-O binary images in the running process.
    public static func validateLoadedRuntimeImages(
        _ images: [ObserveMachOBinaryImage] = ObserveAppleBridge.loadedBinaryImages()
    ) -> ObserveSwiftGodotEmbeddingCheckResult {
        validateEmbedding(bundlePaths: images.map(\.path))
    }
}

/// Collects Apple OS, hardware, process, and debugger metadata without network or Godot access.
public enum ObserveAppleMetadata {
    /// Captures an immutable snapshot of current Apple host metadata.
    ///
    /// Thread affinity: safe to call from any thread.
    /// Ownership: returns an owned immutable ``ObserveAppleDeviceMetadata`` value.
    /// Failure behavior: never fails; missing sysctl/bundle values fall back to empty strings.
    public static func current() -> ObserveAppleDeviceMetadata {
        let processInfo = ProcessInfo.processInfo
        let version = processInfo.operatingSystemVersion
        let osVersionString =
            "\(version.majorVersion).\(version.minorVersion).\(version.patchVersion)"

        #if os(iOS)
        let osName = "iOS"
        #elseif os(macOS)
        let osName = "macOS"
        #else
        let osName = "Apple"
        #endif

        #if arch(arm64)
        let architecture = "arm64"
        #elseif arch(x86_64)
        let architecture = "x86_64"
        #else
        let architecture = "unknown"
        #endif

        let osBuild = sysctlString("kern.osversion") ?? ""
        let deviceModel = detectDeviceModel()

        let bundle = Bundle.main
        let info = bundle.infoDictionary ?? [:]
        let bundleId = bundle.bundleIdentifier ?? ""
        let bundleVersion = info["CFBundleVersion"] as? String ?? ""
        let bundleShortVersion = info["CFBundleShortVersionString"] as? String ?? ""

        return ObserveAppleDeviceMetadata(
            osName: osName,
            osVersion: osVersionString,
            osBuild: osBuild,
            architecture: architecture,
            deviceModel: deviceModel,
            physicalMemoryBytes: processInfo.physicalMemory,
            processorCount: processInfo.processorCount,
            activeProcessorCount: processInfo.activeProcessorCount,
            processId: processInfo.processIdentifier,
            bundleIdentifier: bundleId,
            bundleVersion: bundleVersion,
            bundleShortVersion: bundleShortVersion,
            isDebuggerAttached: isDebuggerAttached()
        )
    }

    /// Returns whether a debugger is currently attached to this process via `P_TRACED`.
    ///
    /// Thread affinity: safe to call from any thread.
    /// Failure behavior: returns `false` if `sysctl` fails.
    public static func isDebuggerAttached() -> Bool {
        var info = kinfo_proc()
        var mib: [Int32] = [CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()]
        var size = MemoryLayout<kinfo_proc>.stride
        let result = sysctl(&mib, UInt32(mib.count), &info, &size, nil, 0)
        guard result == 0 else {
            return false
        }
        return (info.kp_proc.p_flag & P_TRACED) != 0
    }

    private static func detectDeviceModel() -> String {
        #if targetEnvironment(simulator)
        if let simModel = ProcessInfo.processInfo.environment["SIMULATOR_MODEL_IDENTIFIER"],
           !simModel.isEmpty {
            return simModel
        }
        #endif
        #if os(macOS)
        if let model = sysctlString("hw.model"), !model.isEmpty {
            return model
        }
        #endif
        if let machine = sysctlString("hw.machine"), !machine.isEmpty {
            return machine
        }
        return ""
    }

    private static func sysctlString(_ name: String) -> String? {
        var length = 0
        guard sysctlbyname(name, nil, &length, nil, 0) == 0, length > 1 else {
            return nil
        }
        var buffer = [CChar](repeating: 0, count: length)
        guard sysctlbyname(name, &buffer, &length, nil, 0) == 0 else {
            return nil
        }
        let utf8Bytes = buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }
        return String(bytes: utf8Bytes, encoding: .utf8)
    }
}
