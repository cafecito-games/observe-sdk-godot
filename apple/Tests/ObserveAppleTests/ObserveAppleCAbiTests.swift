// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
@testable import ObserveApple
import Testing

@Test("C ABI exposes version, capabilities, metadata, images, and embedding check")
func cAbiMetadataAndCapabilitiesRoundTrip() throws {
    let versionPtr = try #require(observe_apple_bridge_version())
    defer { observe_apple_free_string(versionPtr) }
    #expect(String(cString: versionPtr) == ObserveAppleBridge.bridgeVersion)

    let capsPtr = try #require(observe_apple_capabilities_json())
    defer { observe_apple_free_string(capsPtr) }
    let caps = try JSONDecoder().decode(
        ObserveAppleCapabilities.self,
        from: Data(String(cString: capsPtr).utf8)
    )
    #expect(caps.crashBackend == "KSCrash")
    #expect(caps.crashBackendVersion == "2.6.1")
    #expect(!caps.bundlesSwiftGodotFramework)

    let metaPtr = try #require(observe_apple_metadata_json())
    defer { observe_apple_free_string(metaPtr) }
    let meta = try JSONDecoder().decode(
        ObserveAppleDeviceMetadata.self,
        from: Data(String(cString: metaPtr).utf8)
    )
    #expect(meta.physicalMemoryBytes > 0)
    #expect(meta.processorCount > 0)

    let imagesPtr = try #require(observe_apple_binary_images_json())
    defer { observe_apple_free_string(imagesPtr) }
    let images = try JSONDecoder().decode(
        [ObserveMachOBinaryImage].self,
        from: Data(String(cString: imagesPtr).utf8)
    )
    #expect(!images.isEmpty)

    #expect(observe_apple_verify_single_swiftgodot_embedding() == 1)
}

@Test("C ABI translates valid KSCrash and MetricKit JSON and returns nil for invalid inputs")
func cAbiTranslationRoundTripAndNegativePaths() throws {
    #expect(observe_apple_translate_kscrash_json(nil, 0, 5_000) == nil)
    #expect(observe_apple_translate_metrickit_json(nil, 0, true) == nil)

    let badInput = "{broken"
    badInput.withCString { cStr in
        #expect(observe_apple_translate_kscrash_json(cStr, badInput.utf8.count, 5_000) == nil)
        #expect(observe_apple_translate_metrickit_json(cStr, badInput.utf8.count, true) == nil)
    }

    let validKSCrash = """
    {
      "report": { "id": "cabi-kscrash-1", "timestamp": 1765447200000000 },
      "crash": {
        "error": { "type": "signal", "signal": { "code": 0, "signal": 6, "name": "SIGABRT" } },
        "threads": []
      }
    }
    """
    let translatedKS = validKSCrash.withCString { cStr in
        observe_apple_translate_kscrash_json(cStr, validKSCrash.utf8.count, 5_000)
    }
    let ksPtr = try #require(translatedKS)
    defer { observe_apple_free_string(ksPtr) }

    let ksEvidence = try JSONDecoder().decode(
        ObserveAppleCrashEvidence.self,
        from: Data(String(cString: ksPtr).utf8)
    )
    #expect(ksEvidence.recoveryId == "cabi-kscrash-1")
    #expect(ksEvidence.signalOrExceptionType == "SIGABRT")

    let validMetricKit = """
    {
      "timeStampEnd": "2026-12-11 10:00:00 +0000",
      "crashDiagnostics": [
        { "applicationVersion": "1.0.0", "signal": 11 }
      ]
    }
    """
    let translatedMK = validMetricKit.withCString { cStr in
        observe_apple_translate_metrickit_json(cStr, validMetricKit.utf8.count, true)
    }
    let mkPtr = try #require(translatedMK)
    defer { observe_apple_free_string(mkPtr) }

    let mkEvidence = try JSONDecoder().decode(
        [ObserveAppleCrashEvidence].self,
        from: Data(String(cString: mkPtr).utf8)
    )
    #expect(mkEvidence.count == 1)
    #expect(mkEvidence[0].kind == .appleMetricKit)
}
