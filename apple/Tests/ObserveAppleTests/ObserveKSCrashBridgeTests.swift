// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import KSCrashRecording
@testable import ObserveApple
import Testing

@Test("KSCrash monitor resolution respects hang tracking and suppresses under debugger")
func kscrashMonitorResolutionAndDebuggerSuppression() {
    let enabledConfig = ObserveKSCrashConfiguration(
        installPath: "/tmp/observe-test-kscrash",
        nativeCrashCaptureEnabled: true,
        appHangTrackingEnabled: true,
        appHangTimeoutMilliseconds: 5_000,
        suppressUnderDebugger: true
    )

    let productionMonitors = ObserveKSCrashBridge.resolvedMonitorTypes(
        for: enabledConfig,
        isDebuggerAttached: false
    )
    #expect(productionMonitors.contains(.machException))
    #expect(productionMonitors.contains(.signal))
    #expect(productionMonitors.contains(.cppException))
    #expect(productionMonitors.contains(.nsException))
    #expect(productionMonitors.contains(.userReported))
    #expect(productionMonitors.contains(.termination))
    #expect(productionMonitors.contains(.watchdog))

    let debuggedMonitors = ObserveKSCrashBridge.resolvedMonitorTypes(
        for: enabledConfig,
        isDebuggerAttached: true
    )
    #expect(!debuggedMonitors.contains(.machException))
    #expect(!debuggedMonitors.contains(.signal))
    #expect(!debuggedMonitors.contains(.watchdog))
    #expect(debuggedMonitors.contains(.userReported))

    let noHangConfig = ObserveKSCrashConfiguration(
        installPath: "/tmp/observe-test-kscrash",
        nativeCrashCaptureEnabled: true,
        appHangTrackingEnabled: false
    )
    let noHangMonitors = ObserveKSCrashBridge.resolvedMonitorTypes(
        for: noHangConfig,
        isDebuggerAttached: false
    )
    #expect(!noHangMonitors.contains(.watchdog))
    #expect(noHangMonitors.contains(.machException))

    let disabledConfig = ObserveKSCrashConfiguration(
        installPath: "/tmp/observe-test-kscrash",
        nativeCrashCaptureEnabled: false
    )
    #expect(
        ObserveKSCrashBridge.resolvedMonitorTypes(
            for: disabledConfig,
            isDebuggerAttached: false
        ) == []
    )
}

@Test("KSCrash configuration validation rejects invalid paths and hang timeouts")
func kscrashConfigurationValidation() {
    #expect(throws: ObserveKSCrashBridgeError.invalidInstallPath) {
        try ObserveKSCrashBridge.validate(
            configuration: ObserveKSCrashConfiguration(installPath: "   ")
        )
    }
    #expect(throws: ObserveKSCrashBridgeError.invalidHangTimeoutMilliseconds(100)) {
        try ObserveKSCrashBridge.validate(
            configuration: ObserveKSCrashConfiguration(
                installPath: "/tmp/observe-kscrash",
                appHangTimeoutMilliseconds: 100
            )
        )
    }
    #expect(throws: ObserveKSCrashBridgeError.invalidMaxReportCount(0)) {
        try ObserveKSCrashBridge.validate(
            configuration: ObserveKSCrashConfiguration(
                installPath: "/tmp/observe-kscrash",
                maxReportCount: 0
            )
        )
    }
}

private func makeLiveTestFrozenMetadata() -> ObserveAppleFrozenMetadata {
    ObserveAppleFrozenMetadata(
        sessionId: "11111111-2222-4333-8444-555555555555",
        sessionStartedSeconds: 1_765_432_100.25,
        service: "oakhaven-client",
        serverId: "mac-arm64-runner",
        environment: "staging",
        release: "1.4.2",
        distribution: "420",
        osName: "macOS",
        osVersion: "15.2.0",
        architecture: "arm64",
        deviceModel: "Mac15,6",
        processId: String(ProcessInfo.processInfo.processIdentifier)
    )
}

private func verifyLiveEvidence(
    _ evidence: ObserveAppleCrashEvidence,
    expectedMetadata frozen: ObserveAppleFrozenMetadata
) {
    #expect(evidence.kind == .nativeCrash)
    #expect(evidence.signalOrExceptionType == "ObserveLiveUnwindProbe")
    #expect(!evidence.threads.isEmpty)
    #expect(!evidence.debugImages.isEmpty)
    #expect(!evidence.rawAttachmentData.isEmpty)
    #expect(evidence.rawAttachmentContentType == "application/json")

    for image in evidence.debugImages {
        #expect(image.type == "macho")
        #expect(ObserveAppleFormatting.isCanonicalUUID(image.debugId))
        #expect(image.imageAddress != 0)
    }

    let primaryFrames = evidence.exceptions.first?.frames ?? []
    #expect(!primaryFrames.isEmpty)
    let matchedImage = primaryFrames.contains { frame in
        evidence.debugImages.contains { image in
            frame.instructionAddress >= image.imageAddress
                && frame.instructionAddress < (image.imageAddress &+ image.imageSize)
        }
    }
    #expect(matchedImage)

    #expect(evidence.frozenMetadata.sessionId == frozen.sessionId)
    #expect(evidence.frozenMetadata.service == frozen.service)
    #expect(evidence.frozenMetadata.environment == frozen.environment)
    #expect(evidence.frozenMetadata.release == frozen.release)
    #expect(evidence.frozenMetadata.distribution == frozen.distribution)
}

@Test("KSCrash 2.6.1 installs, writes mmap userInfo, unwinds local arm64 stack, and translates")
func kscrashLiveInstallUnwindAndTranslation() throws {
    let tempDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("observe-kscrash-\(UUID().uuidString)", isDirectory: true)
    defer { try? FileManager.default.removeItem(at: tempDir) }

    let frozen = makeLiveTestFrozenMetadata()
    let config = ObserveKSCrashConfiguration(
        installPath: tempDir.path,
        nativeCrashCaptureEnabled: true,
        appHangTrackingEnabled: true,
        appHangTimeoutMilliseconds: 4_000,
        suppressUnderDebugger: false
    )

    let bridge = ObserveKSCrashBridge.shared
    let installState = try bridge.install(
        configuration: config,
        frozenMetadata: frozen,
        isDebuggerAttached: false
    )
    #expect(installState.isInstalled)
    #expect(installState.watchdogEnabled)

    KSCrash.shared.reportUserException(
        "ObserveLiveUnwindProbe",
        reason: "Verify local arm64 unwinding and Mach-O UUID extraction",
        language: "swift",
        lineOfCode: "120",
        stackTrace: nil,
        logAllThreads: false,
        terminateProgram: false
    )

    let pending = try bridge.discoverPendingReports()
    defer { bridge.deleteAllReports() }

    let latest = try #require(pending.last)
    verifyLiveEvidence(latest.evidence, expectedMetadata: frozen)

    bridge.detach()
    #expect(!bridge.installState.isInstalled)

    let incompatibleConfig = ObserveKSCrashConfiguration(
        installPath: tempDir.path,
        nativeCrashCaptureEnabled: true,
        appHangTrackingEnabled: false,
        appHangTimeoutMilliseconds: 4_000,
        suppressUnderDebugger: false
    )
    #expect(throws: ObserveKSCrashBridgeError.self) {
        _ = try bridge.install(
            configuration: incompatibleConfig,
            frozenMetadata: frozen,
            isDebuggerAttached: false
        )
    }
    #expect(!bridge.installState.isInstalled)

    let reattachedState = try bridge.install(
        configuration: config,
        frozenMetadata: frozen,
        isDebuggerAttached: false
    )
    #expect(reattachedState.isInstalled)
    #expect(reattachedState.watchdogEnabled)
}

private let sampleMachCrashTemplate = """
{
  "report": {
    "id": "report-mach-001",
    "timestamp": "2026-12-11T10:00:00.500Z",
    "type": "standard"
  },
  "system": {
    "CFBundleIdentifier": "games.cafecito.oakhaven",
    "CFBundleShortVersionString": "2.0.0",
    "CFBundleVersion": "99",
    "cpu_arch": "arm64",
    "machine": "iPhone16,2",
    "process_id": 4321,
    "system_name": "iOS",
    "system_version": "17.4"
  },
  "user": {
    "observe_session_id": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "observe_session_started_seconds": 1765447100.0,
    "observe_service": "oakhaven",
    "observe_environment": "production",
    "observe_release": "2.0.0"
  },
  "binary_images": [
    {
      "cpu_type": 16777228,
      "cpu_subtype": 0,
      "image_addr": 4362076160,
      "image_vmaddr": 4294967296,
      "image_size": 2097152,
      "name": "/var/containers/Bundle/Application/Oakhaven.app/Oakhaven",
      "uuid": "A1B2C3D4-E5F6-4789-ABCD-0123456789EF"
    }
  ],
  "crash": {
    "error": {
      "type": "mach",
      "reason": "KERN_INVALID_ADDRESS at 0x0",
      "is_fatal": true,
      "mach": {
        "exception": 1,
        "exception_name": "EXC_BAD_ACCESS",
        "code": 1,
        "code_name": "KERN_INVALID_ADDRESS"
      }
    },
    "threads": [
      {
        "index": 0,
        "name": "main",
        "crashed": true,
        "current_thread": true,
        "backtrace": {
          "contents": [
            {
              "instruction_addr": __RAW_ADDRESS__,
              "object_addr": 4362076160,
              "object_name": "Oakhaven",
              "object_uuid": "A1B2C3D4-E5F6-4789-ABCD-0123456789EF"
            }
          ],
          "skipped": 0
        }
      }
    ]
  }
}
"""

private func makeSampleMachCrashJSON(rawAddress: UInt64) -> String {
    sampleMachCrashTemplate.replacingOccurrences(of: "__RAW_ADDRESS__", with: String(rawAddress))
}

@Test("KSCrash JSON translation preserves raw instruction_addr without subtracting 1")
func kscrashJsonPreservesRawInstructionAddressAndNormalizesUUID() throws {
    let rawAddress: UInt64 = 0x104008ABC
    let data = Data(makeSampleMachCrashJSON(rawAddress: rawAddress).utf8)
    let evidence = try ObserveKSCrashBridge.translateReportJSON(data)

    #expect(evidence.recoveryId == "report-mach-001")
    #expect(evidence.kind == .nativeCrash)
    #expect(evidence.fatal)
    #expect(evidence.signalOrExceptionType == "EXC_BAD_ACCESS")
    #expect(evidence.mechanismType == "mach")
    #expect(evidence.debugImages.count == 1)
    #expect(evidence.debugImages[0].debugId == "a1b2c3d4-e5f6-4789-abcd-0123456789ef")
    #expect(evidence.debugImages[0].imageAddress == 4_362_076_160)
    #expect(evidence.debugImages[0].imageVmAddress == 4_294_967_296)
    #expect(evidence.debugImages[0].imageSize == 2_097_152)

    let frame = try #require(evidence.threads.first?.frames.first)
    #expect(frame.instructionAddress == rawAddress)
    #expect(frame.instructionAddressHex == "0x104008abc")
    #expect(frame.objectUUID == "a1b2c3d4-e5f6-4789-abcd-0123456789ef")

    #expect(evidence.frozenMetadata.sessionId == "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee")
    #expect(evidence.frozenMetadata.service == "oakhaven")
    #expect(evidence.frozenMetadata.environment == "production")
    #expect(evidence.rawAttachmentData == data)
}

@Test("KSCrash hang translation enforces apple_app_hang_timeout_ms for non-fatal hangs")
func kscrashHangTimeoutThreshold() throws {
    let shortHangJSON = """
    {
      "report": { "id": "hang-short-1", "timestamp": 1765447200000000 },
      "crash": {
        "error": {
          "type": "hang",
          "is_fatal": false,
          "hang": {
            "hang_start_nanos": 1000000000,
            "hang_start_role": "TASK_FOREGROUND_APPLICATION",
            "hang_end_nanos": 2200000000,
            "hang_end_role": "TASK_FOREGROUND_APPLICATION",
            "hang_recovered": true
          }
        },
        "threads": []
      }
    }
    """

    #expect(
        throws: ObserveKSCrashBridgeError.hangBelowThreshold(
            durationMilliseconds: 1_200,
            thresholdMilliseconds: 5_000
        )
    ) {
        _ = try ObserveKSCrashBridge.translateReportJSON(
            Data(shortHangJSON.utf8),
            hangTimeoutMilliseconds: 5_000
        )
    }

    let accepted = try ObserveKSCrashBridge.translateReportJSON(
        Data(shortHangJSON.utf8),
        hangTimeoutMilliseconds: 1_000
    )
    #expect(accepted.kind == .appleHang)
    #expect(!accepted.fatal)
    #expect(accepted.mechanismType == "apple_watchdog")
}

@Test("KSCrash translator rejects empty, malformed, and oversize payloads")
func kscrashNegativePayloadValidation() {
    #expect(throws: ObserveKSCrashBridgeError.self) {
        _ = try ObserveKSCrashBridge.translateReportJSON(Data())
    }
    #expect(throws: ObserveKSCrashBridgeError.self) {
        _ = try ObserveKSCrashBridge.translateReportJSON(Data("{not json".utf8))
    }
    #expect(throws: ObserveKSCrashBridgeError.reportSizeLimitExceeded(64)) {
        _ = try ObserveKSCrashBridge.translateReportJSON(
            Data(repeating: 0x20, count: 64),
            maxBytes: 32
        )
    }
}
