// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Darwin
import Foundation

/// C ABI entry points exposing narrow Apple bridge capabilities, metadata, Mach-O image
/// enumeration, and KSCrash/MetricKit JSON translation to the C++ core without crossing
/// Swift exceptions across the ABI boundary.
///
/// Ownership contract: every non-null `UnsafeMutablePointer<CChar>` returned by these
/// entry points is heap-allocated UTF-8 and must be released with `observe_apple_free_string`.
public enum ObserveAppleCAbi {
    fileprivate static func duplicateUTF8(_ string: String) -> UnsafeMutablePointer<CChar>? {
        string.withCString { pointer in
            strdup(pointer)
        }
    }

    fileprivate static func encodeJSONString<T: Encodable>(
        _ value: T
    ) -> UnsafeMutablePointer<CChar>? {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        guard let data = try? encoder.encode(value),
              let text = String(data: data, encoding: .utf8)
        else {
            return nil
        }
        return duplicateUTF8(text)
    }

    fileprivate static func readInputData(
        pointer: UnsafePointer<CChar>?,
        length: Int
    ) -> Data? {
        guard let pointer, length > 0 else {
            return nil
        }
        return Data(bytes: pointer, count: length)
    }
}

/// Releases a heap-allocated C string previously returned by an `observe_apple_*` C ABI function.
@_cdecl("observe_apple_free_string")
public func observe_apple_free_string(_ pointer: UnsafeMutablePointer<CChar>?) {
    if let pointer {
        free(pointer)
    }
}

/// Returns a newly allocated UTF-8 bridge version string. Caller must free via `observe_apple_free_string`.
@_cdecl("observe_apple_bridge_version")
public func observe_apple_bridge_version() -> UnsafeMutablePointer<CChar>? {
    ObserveAppleCAbi.duplicateUTF8(ObserveAppleBridge.bridgeVersion)
}

/// Returns JSON-encoded ``ObserveAppleCapabilities``. Caller must free via `observe_apple_free_string`.
@_cdecl("observe_apple_capabilities_json")
public func observe_apple_capabilities_json() -> UnsafeMutablePointer<CChar>? {
    ObserveAppleCAbi.encodeJSONString(ObserveAppleBridge.capabilities())
}

/// Returns JSON-encoded ``ObserveAppleDeviceMetadata``. Caller must free via `observe_apple_free_string`.
@_cdecl("observe_apple_metadata_json")
public func observe_apple_metadata_json() -> UnsafeMutablePointer<CChar>? {
    ObserveAppleCAbi.encodeJSONString(ObserveAppleMetadata.current())
}

/// Returns JSON-encoded array of ``ObserveMachOBinaryImage`` currently loaded via dyld.
/// Caller must free via `observe_apple_free_string`.
@_cdecl("observe_apple_binary_images_json")
public func observe_apple_binary_images_json() -> UnsafeMutablePointer<CChar>? {
    ObserveAppleCAbi.encodeJSONString(ObserveAppleBridge.loadedBinaryImages())
}

/// Translates a KSCrash JSON buffer into JSON-encoded ``ObserveAppleCrashEvidence``.
/// Returns `nil` if input is null, empty, malformed, oversize, or filtered below hang threshold.
/// Caller must free non-null return values via `observe_apple_free_string`.
@_cdecl("observe_apple_translate_kscrash_json")
public func observe_apple_translate_kscrash_json(
    _ utf8Data: UnsafePointer<CChar>?,
    _ byteLength: Int,
    _ hangTimeoutMilliseconds: UInt32
) -> UnsafeMutablePointer<CChar>? {
    guard let data = ObserveAppleCAbi.readInputData(pointer: utf8Data, length: byteLength) else {
        return nil
    }
    guard let evidence = try? ObserveKSCrashBridge.translateReportJSON(
        data,
        hangTimeoutMilliseconds: hangTimeoutMilliseconds
    ) else {
        return nil
    }
    return ObserveAppleCAbi.encodeJSONString(evidence)
}

/// Translates an Apple MetricKit diagnostic JSON buffer into a JSON-encoded array of
/// ``ObserveAppleCrashEvidence``.
/// Returns `nil` if input is null, empty, malformed, or oversize.
/// Caller must free non-null return values via `observe_apple_free_string`.
@_cdecl("observe_apple_translate_metrickit_json")
public func observe_apple_translate_metrickit_json(
    _ utf8Data: UnsafePointer<CChar>?,
    _ byteLength: Int,
    _ watchdogHangTrackingEnabled: Bool
) -> UnsafeMutablePointer<CChar>? {
    guard let data = ObserveAppleCAbi.readInputData(pointer: utf8Data, length: byteLength) else {
        return nil
    }
    let config = ObserveMetricKitConfiguration(
        enabled: true,
        watchdogHangTrackingEnabled: watchdogHangTrackingEnabled,
        deduplicateHangsWithWatchdog: true
    )
    guard let items = try? ObserveMetricKitBridge.parseDiagnosticJSON(
        data,
        configuration: config
    ) else {
        return nil
    }
    return ObserveAppleCAbi.encodeJSONString(items)
}

/// Verifies the loaded runtime images satisfy the single `SwiftGodot.framework` embedding contract.
/// Returns `1` when valid and `0` if a contract violation is detected.
@_cdecl("observe_apple_verify_single_swiftgodot_embedding")
public func observe_apple_verify_single_swiftgodot_embedding() -> Int32 {
    ObserveSwiftGodotEmbeddingContract.validateLoadedRuntimeImages().isValid ? 1 : 0
}
