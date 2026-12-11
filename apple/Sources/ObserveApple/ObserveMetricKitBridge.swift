// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import os

#if canImport(MetricKit)
import MetricKit
#endif

/// Errors returned synchronously by ``ObserveMetricKitBridge``.
public enum ObserveMetricKitBridgeError: Error, Sendable, Equatable {
    case payloadSizeLimitExceeded(Int)
    case invalidDiagnosticPayload(String)
}

/// Configuration controlling MetricKit diagnostic subscription and deduplication.
public struct ObserveMetricKitConfiguration: Sendable, Equatable {
    /// Maximum raw MetricKit JSON payload size accepted before rejection (10 MiB).
    public static let defaultMaxPayloadBytes = 10 * 1024 * 1024

    /// Whether MetricKit diagnostic subscription is enabled.
    public let enabled: Bool
    /// Whether KSCrash watchdog hang tracking is concurrently active.
    public let watchdogHangTrackingEnabled: Bool
    /// When true and `watchdogHangTrackingEnabled` is also true, MetricKit hang diagnostics
    /// are suppressed to avoid emitting duplicate hang evidence for the same stalls.
    public let deduplicateHangsWithWatchdog: Bool
    /// Maximum accepted diagnostic payload size in bytes.
    public let maxPayloadBytes: Int

    /// Creates a MetricKit bridge configuration.
    public init(
        enabled: Bool = true,
        watchdogHangTrackingEnabled: Bool = true,
        deduplicateHangsWithWatchdog: Bool = true,
        maxPayloadBytes: Int = defaultMaxPayloadBytes
    ) {
        self.enabled = enabled
        self.watchdogHangTrackingEnabled = watchdogHangTrackingEnabled
        self.deduplicateHangsWithWatchdog = deduplicateHangsWithWatchdog
        self.maxPayloadBytes = maxPayloadBytes
    }
}

/// MetricKit diagnostic subscriber (`iOS 17+` / `macOS 14+`) translating Apple diagnostic
/// payloads (crash, hang, CPU exception, disk-write exception) into ``ObserveAppleCrashEvidence``.
///
/// This bridge never encodes wire envelopes or performs network transport.
public final class ObserveMetricKitBridge: NSObject, @unchecked Sendable {
    private struct IngestResult: Sendable {
        let callback: (@Sendable (ObserveAppleCrashEvidence) -> Void)?
        let evidence: [ObserveAppleCrashEvidence]
    }

    private struct State: @unchecked Sendable {
        var isSubscribed = false
        var configuration = ObserveMetricKitConfiguration(enabled: false)
        var seenDiagnosticKeys: Set<String> = []
        var bufferedEvidence: [ObserveAppleCrashEvidence] = []
        var onEvidence: (@Sendable (ObserveAppleCrashEvidence) -> Void)?
    }

    private let lockedState = OSAllocatedUnfairLock(initialState: State())

    /// Shared singleton MetricKit subscriber.
    public static let shared = ObserveMetricKitBridge()

    override public init() {
        super.init()
    }

    deinit {
        stop()
    }

    /// Whether the bridge is actively subscribed to `MXMetricManager`.
    public var isSubscribed: Bool {
        lockedState.withLock { $0.isSubscribed }
    }

    /// Starts observing `MXMetricManager` diagnostic payloads when enabled.
    ///
    /// Thread affinity: safe from any thread; idempotent.
    /// Failure behavior: never throws; if `configuration.enabled` is false, ensures stopped state.
    public func start(
        configuration: ObserveMetricKitConfiguration,
        onEvidence: (@Sendable (ObserveAppleCrashEvidence) -> Void)? = nil
    ) {
        guard configuration.enabled else {
            stop()
            return
        }

        let shouldRegister = lockedState.withLock { state -> Bool in
            state.configuration = configuration
            state.onEvidence = onEvidence
            if state.isSubscribed {
                return false
            }
            state.isSubscribed = true
            return true
        }

        #if canImport(MetricKit)
        if shouldRegister {
            MXMetricManager.shared.add(self)
        }
        #else
        _ = shouldRegister
        #endif
    }

    /// Unregisters from `MXMetricManager` and clears callback state.
    public func stop() {
        let shouldUnregister = lockedState.withLock { state -> Bool in
            state.onEvidence = nil
            guard state.isSubscribed else {
                return false
            }
            state.isSubscribed = false
            return true
        }

        #if canImport(MetricKit)
        if shouldUnregister {
            MXMetricManager.shared.remove(self)
        }
        #else
        _ = shouldUnregister
        #endif
    }

    /// Drains any buffered evidence received before a consumer callback was attached.
    public func drainBufferedEvidence() -> [ObserveAppleCrashEvidence] {
        lockedState.withLock { state in
            let items = state.bufferedEvidence
            state.bufferedEvidence.removeAll()
            return items
        }
    }

    /// Resets the in-memory deduplication cache.
    public func resetDeduplicationCache() {
        lockedState.withLock { state in
            state.seenDiagnosticKeys.removeAll()
        }
    }

    /// Ingests a raw MetricKit diagnostic JSON payload through the bridge's deduplication
    /// state and delivers newly discovered evidence to the registered callback.
    @discardableResult
    public func ingestDiagnosticJSON(_ data: Data) throws -> [ObserveAppleCrashEvidence] {
        let result = try lockedState.withLock { state -> IngestResult in
            let parsed = try Self.parseDiagnosticJSON(
                data,
                configuration: state.configuration,
                seenKeys: &state.seenDiagnosticKeys
            )
            if state.onEvidence == nil {
                state.bufferedEvidence.append(contentsOf: parsed)
            }
            return IngestResult(callback: state.onEvidence, evidence: parsed)
        }

        if let callback = result.callback {
            for item in result.evidence {
                callback(item)
            }
        }
        return result.evidence
    }

    /// Pure stateless parser translating Apple `MXDiagnosticPayload` JSON representation
    /// into ``ObserveAppleCrashEvidence`` items.
    ///
    /// Validation: rejects empty, malformed, or oversize payloads synchronously.
    /// Thread affinity: pure function; safe from any thread.
    /// Failure behavior: throws ``ObserveMetricKitBridgeError`` on invalid JSON or size overflow.
    public static func parseDiagnosticJSON(
        _ data: Data,
        configuration: ObserveMetricKitConfiguration = ObserveMetricKitConfiguration()
    ) throws -> [ObserveAppleCrashEvidence] {
        var seenKeys: Set<String> = []
        return try parseDiagnosticJSON(data, configuration: configuration, seenKeys: &seenKeys)
    }

    /// Pure parser translating `MXDiagnosticPayload` JSON while deduplicating against `seenKeys`.
    public static func parseDiagnosticJSON(
        _ data: Data,
        configuration: ObserveMetricKitConfiguration = ObserveMetricKitConfiguration(),
        seenKeys: inout Set<String>
    ) throws -> [ObserveAppleCrashEvidence] {
        try ObserveMetricKitParser.parse(
            data,
            configuration: configuration,
            seenKeys: &seenKeys
        )
    }
}

#if canImport(MetricKit)
extension ObserveMetricKitBridge: MXMetricManagerSubscriber {
    /// Receives MetricKit diagnostic payloads from Apple's `MXMetricManager` and translates them.
    public func didReceive(_ payloads: [MXDiagnosticPayload]) {
        for payload in payloads {
            let jsonData = payload.jsonRepresentation()
            _ = try? ingestDiagnosticJSON(jsonData)
        }
    }
}
#endif
