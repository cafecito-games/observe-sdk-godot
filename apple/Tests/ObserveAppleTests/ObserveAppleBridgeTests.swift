// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import KSCrashMonitors
import KSCrashRecording
import KSCrashReportModel
@testable import ObserveApple
import Testing

@Test("Apple bridge exposes expected version and platform capabilities")
func capabilitiesSnapshot() {
    let caps = ObserveAppleBridge.capabilities()

    #expect(caps.bridgeVersion == ObserveAppleBridge.bridgeVersion)
    #expect(!caps.bridgeVersion.isEmpty)
    #expect(caps.platformName == "macOS" || caps.platformName == "iOS")
    #expect(caps.architecture == "arm64" || caps.architecture == "x86_64")
    #expect(caps.crashBackend == "KSCrash")
    #expect(caps.crashBackendVersion == "2.6.1")
    #expect(caps.isKSCrashAvailable)
    #expect(caps.isSecureRandomAvailable)
    #expect(caps.isBinaryImageEnumerationAvailable)
    #expect(caps.isMetricKitAvailable)
}

@Test("Secure random generator produces non-trivial bytes and rejects invalid counts")
func secureRandomBytesValidationAndEntropy() throws {
    #expect(throws: ObserveAppleBridgeError.invalidByteCount(0)) {
        _ = try ObserveAppleBridge.secureRandomBytes(count: 0)
    }
    #expect(throws: ObserveAppleBridgeError.invalidByteCount(-4)) {
        _ = try ObserveAppleBridge.secureRandomBytes(count: -4)
    }
    #expect(
        throws: ObserveAppleBridgeError.invalidByteCount(
            ObserveAppleBridge.maxSecureRandomByteCount + 1
        )
    ) {
        _ = try ObserveAppleBridge.secureRandomBytes(
            count: ObserveAppleBridge.maxSecureRandomByteCount + 1
        )
    }

    let first = try ObserveAppleBridge.secureRandomBytes(count: 32)
    let second = try ObserveAppleBridge.secureRandomBytes(count: 32)

    #expect(first.count == 32)
    #expect(second.count == 32)
    #expect(first != second)
    #expect(first != Data(repeating: 0, count: 32))
}

@Test("Mach-O binary image helper enumerates loaded images with lowercase UUIDs")
func machOBinaryImages() {
    let images = ObserveAppleBridge.loadedBinaryImages()

    #expect(!images.isEmpty)
    let withUUID = images.filter { image in
        guard let uuid = image.uuid else { return false }
        return uuid.count == 36
            && uuid == uuid.lowercased()
            && UUID(uuidString: uuid) != nil
            && image.loadAddress != 0
            && !image.path.isEmpty
    }
    #expect(!withUUID.isEmpty)
}

@Test("KSCrash Recording, Report, and Monitors modules link under Swift 6")
func kscrashModuleLinkage() {
    #expect(ObserveAppleBridge.isKSCrashAvailable)

    let config = KSCrashConfiguration()
    config.monitors = [.machException, .signal, .cppException, .nsException, .watchdog]
    config.plugins = [Monitors.metricKit]

    #expect(config.monitors.contains(.machException))
    #expect(config.monitors.contains(.signal))
    #expect(config.monitors.contains(.watchdog))
    #expect(config.plugins?.count == 1)
    #expect(BasicCrashReport.self == BasicCrashReport.self)
}
