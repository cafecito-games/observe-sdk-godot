// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import KSCrashMonitors
import KSCrashRecording
import KSCrashReportModel
@testable import ObserveApple
import os
import Testing

@Test("Apple bridge exposes expected version, platform capabilities, and embedding contract")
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
    #expect(caps.swiftGodotEmbeddingOwner == "SwiftGodotEmbed")
    #expect(!caps.bundlesSwiftGodotFramework)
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

@Test("Mach-O binary image helper enumerates loaded images with lowercase UUIDs and segment info")
func machOBinaryImages() {
    let images = ObserveAppleBridge.loadedBinaryImages()

    #expect(!images.isEmpty)
    let withUUID = images.filter { image in
        guard let uuid = image.uuid else { return false }
        return ObserveAppleFormatting.isCanonicalUUID(uuid)
            && image.loadAddress != 0
            && !image.path.isEmpty
    }
    #expect(!withUUID.isEmpty)
    #expect(withUUID.contains { $0.imageSize > 0 })
}

@Test("Apple metadata reports OS, architecture, memory, CPU cores, and PID")
func appleDeviceMetadataSnapshot() {
    let metadata = ObserveAppleMetadata.current()

    #expect(metadata.osName == "macOS" || metadata.osName == "iOS")
    #expect(!metadata.osVersion.isEmpty)
    #expect(metadata.architecture == "arm64" || metadata.architecture == "x86_64")
    #expect(!metadata.deviceModel.isEmpty)
    #expect(metadata.physicalMemoryBytes > 0)
    #expect(metadata.processorCount > 0)
    #expect(metadata.activeProcessorCount > 0)
    #expect(metadata.processId > 0)
}

@Test("Single SwiftGodot embedding contract rejects Observe bundling or duplicate embeddings")
func swiftGodotSingleEmbeddingInvariants() {
    #expect(ObserveSwiftGodotEmbeddingContract.soleEmbeddingOwner == "SwiftGodotEmbed")
    #expect(!ObserveSwiftGodotEmbeddingContract.bundlesSwiftGodotFramework)

    let validSingle = ObserveSwiftGodotEmbeddingContract.validateEmbedding(
        bundlePaths: [
            "/Applications/Game.app/Contents/Frameworks/SwiftGodot.framework/SwiftGodot",
            "/Applications/Game.app/Contents/PlugIns/libobserve.dylib",
        ]
    )
    #expect(validSingle.isValid)
    #expect(validSingle.detectedPaths.count == 1)

    let observeBundled = ObserveSwiftGodotEmbeddingContract.validateEmbedding(
        bundlePaths: [
            "/Game/addons/observe/bin/macos/SwiftGodot.framework/SwiftGodot",
        ]
    )
    #expect(!observeBundled.isValid)
    #expect(observeBundled.violationReason.contains("SwiftGodotEmbed"))

    let duplicated = ObserveSwiftGodotEmbeddingContract.validateEmbedding(
        bundlePaths: [
            "/Game.app/Contents/Frameworks/SwiftGodot.framework/SwiftGodot",
            "/Game.app/Contents/PlugIns/Other/SwiftGodot.framework/SwiftGodot",
        ]
    )
    #expect(!duplicated.isValid)
    #expect(duplicated.detectedPaths.count == 2)

    let runtimeCheck = ObserveSwiftGodotEmbeddingContract.validateLoadedRuntimeImages()
    #expect(runtimeCheck.isValid)
}

@Test("Apple lifecycle monitor tracks transitions and invokes registered observers")
func appleLifecycleCallbacks() {
    let center = NotificationCenter()
    let monitor = ObserveAppleLifecycleMonitor(notificationCenter: center)
    let recorded = OSAllocatedUnfairLock(initialState: [ObserveAppleLifecycleEvent]())

    let token = monitor.addObserver { event in
        recorded.withLock { $0.append(event) }
    }

    monitor.start()
    #expect(monitor.isStarted)

    monitor.dispatch(.willResignActive)
    #expect(monitor.currentState == .inactive)
    monitor.dispatch(.didEnterBackground)
    #expect(monitor.currentState == .background)
    monitor.dispatch(.willEnterForeground)
    #expect(monitor.currentState == .active)
    monitor.dispatch(.willTerminate)
    #expect(monitor.currentState == .terminated)

    monitor.removeObserver(token)
    monitor.dispatch(.didBecomeActive)
    monitor.stop()
    #expect(!monitor.isStarted)

    let events = recorded.withLock { $0 }
    #expect(
        events == [
            .willResignActive,
            .didEnterBackground,
            .willEnterForeground,
            .willTerminate,
        ]
    )
}

@Test("UUID normalization handles 32-hex and 36-char strings and rejects malformed values")
func uuidNormalization() {
    let upper = "A1B2C3D4-E5F6-4789-ABCD-0123456789EF"
    let compact = "A1B2C3D4E5F64789ABCD0123456789EF"
    let expected = "a1b2c3d4-e5f6-4789-abcd-0123456789ef"

    #expect(ObserveAppleFormatting.normalizeUUID(upper) == expected)
    #expect(ObserveAppleFormatting.normalizeUUID(compact) == expected)
    #expect(ObserveAppleFormatting.isCanonicalUUID(expected))
    #expect(!ObserveAppleFormatting.isCanonicalUUID(upper))
    #expect(ObserveAppleFormatting.normalizeUUID("not-a-uuid") == nil)
    #expect(ObserveAppleFormatting.normalizeUUID("a1b2c3d4e5f64789abcd0123456789eg") == nil)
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
