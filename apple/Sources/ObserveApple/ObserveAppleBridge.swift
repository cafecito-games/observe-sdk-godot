// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import KSCrashMonitors
import KSCrashRecording
import KSCrashReportModel
import MachO
import Security

/// Errors returned synchronously by Apple platform bridge primitives.
public enum ObserveAppleBridgeError: Error, Sendable, Equatable {
    /// Requested byte count is outside the permitted range.
    case invalidByteCount(Int)
    /// `SecRandomCopyBytes` returned a non-success `OSStatus`.
    case secureRandomFailed(Int32)
}

/// Immutable capability snapshot exposed by the Apple platform bridge.
public struct ObserveAppleCapabilities: Codable, Sendable, Equatable {
    /// Semantic version of the Apple platform bridge module.
    public let bridgeVersion: String
    /// Operating system target (`macOS` or `iOS`).
    public let platformName: String
    /// Runtime CPU architecture (`arm64` or `x86_64`).
    public let architecture: String
    /// Name of the linked native crash backend.
    public let crashBackend: String
    /// Pinned version of the linked native crash backend.
    public let crashBackendVersion: String
    /// Whether the KSCrash recording, report, and monitor modules are linked and available.
    public let isKSCrashAvailable: Bool
    /// Whether cryptographically secure randomness via `SecRandomCopyBytes` is available.
    public let isSecureRandomAvailable: Bool
    /// Whether dyld Mach-O binary image inspection is available.
    public let isBinaryImageEnumerationAvailable: Bool
    /// Whether MetricKit monitoring support is available on the current Apple platform.
    public let isMetricKitAvailable: Bool
    /// Sole owner permitted to embed `SwiftGodot.framework`.
    public let swiftGodotEmbeddingOwner: String
    /// Always `false`; ObserveApple never bundles `SwiftGodot.framework`.
    public let bundlesSwiftGodotFramework: Bool

    /// Creates an immutable capability snapshot.
    public init(
        bridgeVersion: String,
        platformName: String,
        architecture: String,
        crashBackend: String,
        crashBackendVersion: String,
        isKSCrashAvailable: Bool,
        isSecureRandomAvailable: Bool,
        isBinaryImageEnumerationAvailable: Bool,
        isMetricKitAvailable: Bool,
        swiftGodotEmbeddingOwner: String = ObserveSwiftGodotEmbeddingContract.soleEmbeddingOwner,
        bundlesSwiftGodotFramework: Bool = ObserveSwiftGodotEmbeddingContract
            .bundlesSwiftGodotFramework
    ) {
        self.bridgeVersion = bridgeVersion
        self.platformName = platformName
        self.architecture = architecture
        self.crashBackend = crashBackend
        self.crashBackendVersion = crashBackendVersion
        self.isKSCrashAvailable = isKSCrashAvailable
        self.isSecureRandomAvailable = isSecureRandomAvailable
        self.isBinaryImageEnumerationAvailable = isBinaryImageEnumerationAvailable
        self.isMetricKitAvailable = isMetricKitAvailable
        self.swiftGodotEmbeddingOwner = swiftGodotEmbeddingOwner
        self.bundlesSwiftGodotFramework = bundlesSwiftGodotFramework
    }

    enum CodingKeys: String, CodingKey {
        case bridgeVersion = "bridge_version"
        case platformName = "platform_name"
        case architecture
        case crashBackend = "crash_backend"
        case crashBackendVersion = "crash_backend_version"
        case isKSCrashAvailable = "is_kscrash_available"
        case isSecureRandomAvailable = "is_secure_random_available"
        case isBinaryImageEnumerationAvailable = "is_binary_image_enumeration_available"
        case isMetricKitAvailable = "is_metrickit_available"
        case swiftGodotEmbeddingOwner = "swiftgodot_embedding_owner"
        case bundlesSwiftGodotFramework = "bundles_swiftgodot_framework"
    }
}

/// Immutable snapshot of a loaded Mach-O binary image in the current process.
public struct ObserveMachOBinaryImage: Codable, Sendable, Equatable {
    /// Image path reported by dyld.
    public let path: String
    /// Runtime load address of the Mach-O header.
    public let loadAddress: UInt64
    /// Size of the `__TEXT` segment in bytes when present.
    public let imageSize: UInt64
    /// Static virtual memory base address of the `__TEXT` segment when present.
    public let vmAddress: UInt64
    /// Virtual memory slide applied by dyld.
    public let vmAddressSlide: Int64
    /// Lowercase hyphenated 36-character UUID from `LC_UUID`, when present.
    public let uuid: String?

    /// Creates an immutable Mach-O binary image snapshot.
    public init(
        path: String,
        loadAddress: UInt64,
        vmAddressSlide: Int64,
        uuid: String?,
        imageSize: UInt64 = 0,
        vmAddress: UInt64 = 0
    ) {
        self.path = path
        self.loadAddress = loadAddress
        self.imageSize = imageSize
        self.vmAddress = vmAddress
        self.vmAddressSlide = vmAddressSlide
        self.uuid = uuid
    }

    enum CodingKeys: String, CodingKey {
        case path
        case loadAddress = "load_address"
        case imageSize = "image_size"
        case vmAddress = "vm_address"
        case vmAddressSlide = "vm_address_slide"
        case uuid
    }
}

/// Narrow Apple platform bridge providing capability inspection, CSPRNG bytes,
/// Mach-O binary image enumeration, and KSCrash module linkage hooks.
///
/// All methods are thread-safe, return owned immutable values, and perform no
/// network I/O or Godot object access.
public enum ObserveAppleBridge {
    /// Current version string of the Apple platform bridge module.
    public static let bridgeVersion = "0.1.0"

    /// Maximum byte count accepted by a single ``secureRandomBytes(count:)`` call.
    public static let maxSecureRandomByteCount = 65_536

    /// Returns whether KSCrash recording, report model, and monitors are linked.
    ///
    /// Thread affinity: safe to call from any thread.
    /// Failure behavior: never fails; verifies module linkage without installing handlers.
    public static var isKSCrashAvailable: Bool {
        let configuration = KSCrashConfiguration()
        let reportModelType = BasicCrashReport.self
        let metricKitPlugin = Monitors.metricKit
        return configuration.monitors.rawValue >= 0
            && reportModelType == BasicCrashReport.self
            && type(of: metricKitPlugin) == type(of: Monitors.metricKit)
    }

    /// Returns an immutable snapshot of Apple platform bridge capabilities.
    ///
    /// Thread affinity: safe to call from any thread.
    /// Ownership: returns a value-copied ``ObserveAppleCapabilities`` struct.
    /// Failure behavior: never fails.
    public static func capabilities() -> ObserveAppleCapabilities {
        #if os(iOS)
        let platform = "iOS"
        let metricKitSupported = true
        #elseif os(macOS)
        let platform = "macOS"
        let metricKitSupported = true
        #else
        let platform = "unknown"
        let metricKitSupported = false
        #endif

        #if arch(arm64)
        let arch = "arm64"
        #elseif arch(x86_64)
        let arch = "x86_64"
        #else
        let arch = "unknown"
        #endif

        return ObserveAppleCapabilities(
            bridgeVersion: bridgeVersion,
            platformName: platform,
            architecture: arch,
            crashBackend: "KSCrash",
            crashBackendVersion: "2.6.1",
            isKSCrashAvailable: isKSCrashAvailable,
            isSecureRandomAvailable: true,
            isBinaryImageEnumerationAvailable: true,
            isMetricKitAvailable: metricKitSupported && isKSCrashAvailable
        )
    }

    /// Generates `count` cryptographically secure random bytes using `SecRandomCopyBytes`.
    ///
    /// Validation: rejects `count <= 0` or `count > maxSecureRandomByteCount` synchronously.
    /// Thread affinity: safe to call from any thread.
    /// Ownership: returns a newly allocated `Data` buffer owned by the caller.
    /// Failure behavior: throws ``ObserveAppleBridgeError`` synchronously; never falls back to weak RNG.
    public static func secureRandomBytes(count: Int) throws -> Data {
        guard count > 0, count <= maxSecureRandomByteCount else {
            throw ObserveAppleBridgeError.invalidByteCount(count)
        }

        var buffer = [UInt8](repeating: 0, count: count)
        let status = SecRandomCopyBytes(kSecRandomDefault, count, &buffer)
        guard status == errSecSuccess else {
            throw ObserveAppleBridgeError.secureRandomFailed(status)
        }

        return Data(buffer)
    }

    /// Enumerates loaded 64-bit Mach-O binary images in the current process via dyld.
    ///
    /// Validation: skips null headers or unparseable image indices safely.
    /// Thread affinity: safe to call from any thread outside async-signal context.
    /// Ownership: returns an owned array of immutable ``ObserveMachOBinaryImage`` values.
    /// Failure behavior: never throws; images without an `LC_UUID` command report `uuid == nil`.
    public static func loadedBinaryImages() -> [ObserveMachOBinaryImage] {
        let imageCount = _dyld_image_count()
        var images: [ObserveMachOBinaryImage] = []
        images.reserveCapacity(Int(imageCount))

        for index in 0..<imageCount {
            guard let headerPointer = _dyld_get_image_header(index) else {
                continue
            }
            let imageName: String
            if let cName = _dyld_get_image_name(index) {
                imageName = String(cString: cName)
            } else {
                imageName = ""
            }

            let slide = Int64(_dyld_get_image_vmaddr_slide(index))
            let loadAddress = UInt64(bitPattern: Int64(Int(bitPattern: headerPointer)))
            let details = inspectMachOHeader(headerPointer)

            images.append(
                ObserveMachOBinaryImage(
                    path: imageName,
                    loadAddress: loadAddress,
                    vmAddressSlide: slide,
                    uuid: details.uuid,
                    imageSize: details.textSegmentSize,
                    vmAddress: details.textSegmentVmAddress
                )
            )
        }

        return images
    }

    private struct MachOHeaderDetails {
        var uuid: String?
        var textSegmentSize: UInt64 = 0
        var textSegmentVmAddress: UInt64 = 0
    }

    private static func inspectMachOHeader(
        _ headerPointer: UnsafePointer<mach_header>
    ) -> MachOHeaderDetails {
        let magic = headerPointer.pointee.magic
        guard magic == MH_MAGIC_64 || magic == MH_CIGAM_64 else {
            return MachOHeaderDetails()
        }

        let header64 = UnsafeRawPointer(headerPointer)
            .assumingMemoryBound(to: mach_header_64.self)
        let commandCount = header64.pointee.ncmds
        var commandPointer = UnsafeRawPointer(header64)
            .advanced(by: MemoryLayout<mach_header_64>.size)

        var details = MachOHeaderDetails()
        for _ in 0..<commandCount {
            let loadCommand = commandPointer
                .assumingMemoryBound(to: load_command.self)
                .pointee
            guard loadCommand.cmdsize >= UInt32(MemoryLayout<load_command>.size) else {
                break
            }

            if loadCommand.cmd == LC_UUID,
               loadCommand.cmdsize >= UInt32(MemoryLayout<uuid_command>.size) {
                let uuidCommand = commandPointer
                    .assumingMemoryBound(to: uuid_command.self)
                    .pointee
                let uuid = UUID(uuid: uuidCommand.uuid)
                details.uuid = uuid.uuidString.lowercased()
            } else if loadCommand.cmd == UInt32(LC_SEGMENT_64),
                      loadCommand.cmdsize >= UInt32(MemoryLayout<segment_command_64>.size) {
                let segment = commandPointer
                    .assumingMemoryBound(to: segment_command_64.self)
                    .pointee
                let segName = withUnsafeBytes(of: segment.segname) { rawBuffer -> String in
                    let bytes = Array(rawBuffer.prefix { $0 != 0 })
                    return String(bytes: bytes, encoding: .utf8) ?? ""
                }
                if segName == "__TEXT" {
                    details.textSegmentSize = segment.vmsize
                    details.textSegmentVmAddress = segment.vmaddr
                }
            }

            commandPointer = commandPointer.advanced(by: Int(loadCommand.cmdsize))
        }

        return details
    }
}
