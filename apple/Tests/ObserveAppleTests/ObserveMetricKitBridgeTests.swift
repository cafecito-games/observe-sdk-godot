// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
@testable import ObserveApple
import os
import Testing

private let sampleMetricKitDiagnosticJSON = """
{
  "timeStampBegin": "2026-12-10 10:00:00 +0000",
  "timeStampEnd": "2026-12-11 10:00:00 +0000",
  "crashDiagnostics": [
    {
      "applicationVersion": "1.5.0",
      "diagnosticMetaData": {
        "appBuildVersion": "512",
        "deviceType": "iPhone16,1",
        "osVersion": "iPhone OS 17.5 (21F79)",
        "platformArchitecture": "arm64",
        "pid": 8842,
        "bundleIdentifier": "games.cafecito.oakhaven"
      },
      "signal": 11,
      "exceptionType": 1,
      "terminationReason": "Namespace SIGNAL, Code 11 Segmentation fault: 11",
      "callStackTree": {
        "callStacks": [
          {
            "threadAttributed": true,
            "callStackRootFrames": [
              {
                "address": 4362080400,
                "binaryUUID": "F0E1D2C3-B4A5-4678-9ABC-DEF012345678",
                "binaryName": "Oakhaven",
                "offsetIntoBinaryTextSegment": 4240,
                "subFrames": [
                  {
                    "address": 4362084500,
                    "binaryUUID": "F0E1D2C3-B4A5-4678-9ABC-DEF012345678",
                    "binaryName": "Oakhaven",
                    "offsetIntoBinaryTextSegment": 8340
                  }
                ]
              }
            ]
          }
        ]
      }
    }
  ],
  "hangDiagnostics": [
    {
      "applicationVersion": "1.5.0",
      "hangDuration": "6.2 sec",
      "diagnosticMetaData": {
        "appBuildVersion": "512",
        "deviceType": "iPhone16,1",
        "osVersion": "iPhone OS 17.5 (21F79)",
        "platformArchitecture": "arm64",
        "pid": 8842
      },
      "callStackTree": {
        "callStacks": [
          {
            "threadAttributed": true,
            "callStackRootFrames": [
              {
                "address": 4362090000,
                "binaryUUID": "F0E1D2C3-B4A5-4678-9ABC-DEF012345678",
                "binaryName": "Oakhaven",
                "offsetIntoBinaryTextSegment": 13840
              }
            ]
          }
        ]
      }
    }
  ],
  "cpuExceptionDiagnostics": [
    {
      "applicationVersion": "1.5.0",
      "totalCPUTime": "95 sec",
      "diagnosticMetaData": {
        "appBuildVersion": "512",
        "deviceType": "iPhone16,1",
        "osVersion": "iPhone OS 17.5 (21F79)",
        "platformArchitecture": "arm64",
        "pid": 8842
      },
      "callStackTree": {
        "callStacks": []
      }
    }
  ],
  "diskWriteExceptionDiagnostics": [
    {
      "applicationVersion": "1.5.0",
      "totalWritesCaused": "1200 MB",
      "diagnosticMetaData": {
        "appBuildVersion": "512",
        "deviceType": "iPhone16,1",
        "osVersion": "iPhone OS 17.5 (21F79)",
        "platformArchitecture": "arm64",
        "pid": 8842
      },
      "callStackTree": {
        "callStacks": []
      }
    }
  ]
}
"""

@Test("MetricKit parser translates crash, hang, CPU, and disk-write diagnostics cleanly")
func metricKitAllDiagnosticCategories() throws {
    let config = ObserveMetricKitConfiguration(
        enabled: true,
        watchdogHangTrackingEnabled: false,
        deduplicateHangsWithWatchdog: true
    )
    let data = Data(sampleMetricKitDiagnosticJSON.utf8)
    let items = try ObserveMetricKitBridge.parseDiagnosticJSON(data, configuration: config)

    #expect(items.count == 4)
    #expect(items.allSatisfy { $0.kind == .appleMetricKit })

    let crash = try #require(items.first { $0.mechanismType == "apple_metrickit_crash" })
    #expect(crash.fatal)
    #expect(crash.signalOrExceptionType == "MetricKitCrash(SIG11)")
    #expect(crash.frozenMetadata.osName == "iOS")
    #expect(crash.frozenMetadata.osVersion == "17.5")
    #expect(crash.frozenMetadata.architecture == "arm64")
    #expect(crash.frozenMetadata.deviceModel == "iPhone16,1")
    #expect(crash.frozenMetadata.release == "1.5.0")
    #expect(crash.frozenMetadata.distribution == "512")

    // Verify call stack flattening preserved raw instruction addresses (without -1) and base addr.
    let frames = crash.threads.first?.frames ?? []
    #expect(frames.count == 2)
    #expect(frames[0].instructionAddress == 4_362_080_400)
    #expect(frames[1].instructionAddress == 4_362_084_500)

    let image = try #require(crash.debugImages.first)
    #expect(image.debugId == "f0e1d2c3-b4a5-4678-9abc-def012345678")
    #expect(image.imageAddress == 4_362_076_160)
    #expect(image.codeFile == "Oakhaven")

    #expect(items.contains { $0.mechanismType == "apple_metrickit_hang" && !$0.fatal })
    #expect(items.contains { $0.mechanismType == "apple_metrickit_cpu" && !$0.fatal })
    #expect(items.contains { $0.mechanismType == "apple_metrickit_disk_write" && !$0.fatal })
}

@Test("MetricKit deduplicates hangs when KSCrash watchdog hang tracking is active")
func metricKitWatchdogDeduplication() throws {
    let config = ObserveMetricKitConfiguration(
        enabled: true,
        watchdogHangTrackingEnabled: true,
        deduplicateHangsWithWatchdog: true
    )
    let data = Data(sampleMetricKitDiagnosticJSON.utf8)
    let items = try ObserveMetricKitBridge.parseDiagnosticJSON(data, configuration: config)

    #expect(items.count == 3)
    #expect(!items.contains { $0.mechanismType == "apple_metrickit_hang" })
    #expect(items.contains { $0.mechanismType == "apple_metrickit_crash" })
    #expect(items.contains { $0.mechanismType == "apple_metrickit_cpu" })
    #expect(items.contains { $0.mechanismType == "apple_metrickit_disk_write" })
}

@Test("MetricKit bridge deduplicates repeated payload deliveries and invokes callback")
func metricKitBridgeIngestDeduplication() throws {
    let bridge = ObserveMetricKitBridge()
    let delivered = OSAllocatedUnfairLock(initialState: [ObserveAppleCrashEvidence]())

    bridge.start(
        configuration: ObserveMetricKitConfiguration(
            enabled: true,
            watchdogHangTrackingEnabled: true,
            deduplicateHangsWithWatchdog: true
        )
    ) { item in
        delivered.withLock { $0.append(item) }
    }
    defer { bridge.stop() }

    let data = Data(sampleMetricKitDiagnosticJSON.utf8)
    let firstPass = try bridge.ingestDiagnosticJSON(data)
    let secondPass = try bridge.ingestDiagnosticJSON(data)

    #expect(firstPass.count == 3)
    #expect(secondPass.isEmpty)
    #expect(delivered.withLock { $0.count } == 3)

    bridge.resetDeduplicationCache()
    let thirdPass = try bridge.ingestDiagnosticJSON(data)
    #expect(thirdPass.count == 3)
}

@Test("MetricKit parser rejects empty, malformed, and oversize diagnostic payloads")
func metricKitNegativeValidation() {
    #expect(throws: ObserveMetricKitBridgeError.self) {
        _ = try ObserveMetricKitBridge.parseDiagnosticJSON(Data())
    }
    #expect(throws: ObserveMetricKitBridgeError.self) {
        _ = try ObserveMetricKitBridge.parseDiagnosticJSON(Data("not json".utf8))
    }
    let smallLimit = ObserveMetricKitConfiguration(maxPayloadBytes: 16)
    #expect(throws: ObserveMetricKitBridgeError.payloadSizeLimitExceeded(32)) {
        _ = try ObserveMetricKitBridge.parseDiagnosticJSON(
            Data(repeating: 0x20, count: 32),
            configuration: smallLimit
        )
    }
}
