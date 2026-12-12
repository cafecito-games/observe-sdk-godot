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

    fileprivate struct FrozenMetadataPayload: Decodable {
        let projectIdentity: String?
        let sessionId: String?
        let sessionStartedSeconds: Double?
        let service: String?
        let serverId: String?
        let environment: String?
        let release: String?
        let distribution: String?
        let osName: String?
        let osVersion: String?
        let architecture: String?
        let deviceModel: String?
        let processId: String?

        enum CodingKeys: String, CodingKey {
            case projectIdentity = "project_identity"
            case sessionId = "session_id"
            case sessionStartedSeconds = "session_started_seconds"
            case service
            case serverId = "server_id"
            case environment
            case release
            case distribution
            case osName = "os_name"
            case osVersion = "os_version"
            case architecture
            case deviceModel = "device_model"
            case processId = "process_id"
        }

        func toFrozenMetadata() -> ObserveAppleFrozenMetadata {
            ObserveAppleFrozenMetadata(
                sessionId: sessionId ?? "",
                sessionStartedSeconds: sessionStartedSeconds ?? 0.0,
                service: service ?? "",
                serverId: serverId ?? "",
                environment: environment ?? "",
                release: release ?? "",
                distribution: distribution ?? "",
                osName: osName ?? "",
                osVersion: osVersion ?? "",
                architecture: architecture ?? "",
                deviceModel: deviceModel ?? "",
                processId: processId ?? ""
            )
        }
    }

    fileprivate static func decodeFrozenMetadata(
        pointer: UnsafePointer<CChar>?,
        length: Int
    ) -> (ObserveAppleFrozenMetadata, String)? {
        guard let data = readInputData(pointer: pointer, length: length),
              let payload = try? JSONDecoder().decode(FrozenMetadataPayload.self, from: data)
        else {
            return nil
        }
        return (payload.toFrozenMetadata(), payload.projectIdentity ?? "")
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

/// Installs the Apple KSCrash 2.6.1 bridge and seeds frozen session metadata.
/// Returns `0` on active installation, `1` when suppressed under a debugger, or `-1` on failure.
@_cdecl("observe_apple_install_kscrash")
public func observe_apple_install_kscrash(
    _ installPath: UnsafePointer<CChar>?,
    _ nativeCrashCaptureEnabled: Bool,
    _ appHangTrackingEnabled: Bool,
    _ appHangTimeoutMilliseconds: UInt32,
    _ suppressUnderDebugger: Bool,
    _ metadataJson: UnsafePointer<CChar>?,
    _ metadataLength: Int
) -> Int32 {
    guard let installPath else {
        return -1
    }
    let pathString = String(cString: installPath)
    let config = ObserveKSCrashConfiguration(
        installPath: pathString,
        nativeCrashCaptureEnabled: nativeCrashCaptureEnabled,
        appHangTrackingEnabled: appHangTrackingEnabled,
        appHangTimeoutMilliseconds: appHangTimeoutMilliseconds,
        metricKitPluginEnabled: false,
        suppressUnderDebugger: suppressUnderDebugger
    )
    let decoded = ObserveAppleCAbi.decodeFrozenMetadata(
        pointer: metadataJson,
        length: metadataLength
    )
    let frozenMetadata = decoded?.0 ?? ObserveAppleFrozenMetadata()
    let projectIdentity = decoded?.1 ?? ""
    do {
        let state = try ObserveKSCrashBridge.shared.install(
            configuration: config,
            frozenMetadata: frozenMetadata
        )
        ObserveKSCrashBridge.shared.updateProjectIdentity(projectIdentity)
        return state.debuggerSuppressed ? 1 : 0
    } catch {
        return -1
    }
}

/// Updates frozen session and project metadata in KSCrash's mmap-backed `userInfo` store.
/// Returns `0` on success and `-1` on malformed input.
@_cdecl("observe_apple_update_frozen_metadata")
public func observe_apple_update_frozen_metadata(
    _ metadataJson: UnsafePointer<CChar>?,
    _ metadataLength: Int
) -> Int32 {
    guard let (metadata, projectIdentity) = ObserveAppleCAbi.decodeFrozenMetadata(
        pointer: metadataJson,
        length: metadataLength
    ) else {
        return -1
    }
    ObserveKSCrashBridge.shared.updateFrozenMetadata(metadata)
    ObserveKSCrashBridge.shared.updateProjectIdentity(projectIdentity)
    return 0
}

/// Detaches runtime metadata updates for KSCrash during SDK shutdown.
@_cdecl("observe_apple_detach_kscrash")
public func observe_apple_detach_kscrash() -> Int32 {
    ObserveKSCrashBridge.shared.detach()
    return 0
}

/// Returns JSON-encoded array of ``ObserveKSCrashRawPendingReport`` entries currently stored by
/// KSCrash without deleting them. Caller must free via `observe_apple_free_string`.
@_cdecl("observe_apple_discover_pending_kscrash_reports_json")
public func observe_apple_discover_pending_kscrash_reports_json() -> UnsafeMutablePointer<CChar>? {
    guard let reports = try? ObserveKSCrashBridge.shared.discoverRawPendingReports() else {
        return nil
    }
    return ObserveAppleCAbi.encodeJSONString(reports)
}

/// Deletes a single KSCrash report by identifier after recovery ledger acknowledgement.
@_cdecl("observe_apple_delete_kscrash_report")
public func observe_apple_delete_kscrash_report(_ reportId: Int64) -> Int32 {
    ObserveKSCrashBridge.shared.deleteReport(reportId: reportId)
    return 0
}
