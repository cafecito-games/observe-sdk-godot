// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import KSCrashMonitors
import KSCrashRecording
import os

/// Errors returned synchronously by ``ObserveKSCrashBridge``.
public enum ObserveKSCrashBridgeError: Error, Sendable, Equatable {
    case invalidInstallPath
    case invalidHangTimeoutMilliseconds(UInt32)
    case invalidMaxReportCount(Int)
    case reportSizeLimitExceeded(Int)
    case invalidReportPayload(String)
    case hangBelowThreshold(durationMilliseconds: UInt64, thresholdMilliseconds: UInt32)
    case notInstalled
    case installationFailed(String)
}

/// Configuration for the Apple KSCrash 2.6.1 bridge.
public struct ObserveKSCrashConfiguration: Sendable, Equatable {
    public static let minHangTimeoutMilliseconds: UInt32 = 250
    public static let maxHangTimeoutMilliseconds: UInt32 = 300_000
    public static let defaultHangTimeoutMilliseconds: UInt32 = 5_000
    public static let defaultMaxReportBytes = 10 * 1024 * 1024

    public let installPath: String
    public let nativeCrashCaptureEnabled: Bool
    public let appHangTrackingEnabled: Bool
    public let appHangTimeoutMilliseconds: UInt32
    public let metricKitPluginEnabled: Bool
    public let suppressUnderDebugger: Bool
    public let maxReportCount: Int
    public let maxReportBytes: Int

    public init(
        installPath: String,
        nativeCrashCaptureEnabled: Bool = true,
        appHangTrackingEnabled: Bool = true,
        appHangTimeoutMilliseconds: UInt32 = defaultHangTimeoutMilliseconds,
        metricKitPluginEnabled: Bool = false,
        suppressUnderDebugger: Bool = true,
        maxReportCount: Int = 16,
        maxReportBytes: Int = defaultMaxReportBytes
    ) {
        self.installPath = installPath
        self.nativeCrashCaptureEnabled = nativeCrashCaptureEnabled
        self.appHangTrackingEnabled = appHangTrackingEnabled
        self.appHangTimeoutMilliseconds = appHangTimeoutMilliseconds
        self.metricKitPluginEnabled = metricKitPluginEnabled
        self.suppressUnderDebugger = suppressUnderDebugger
        self.maxReportCount = maxReportCount
        self.maxReportBytes = maxReportBytes
    }
}

/// Raw pending KSCrash JSON report paired with its KSCrash store identifier.
public struct ObserveKSCrashRawPendingReport: Codable, Sendable, Equatable {
    public let reportId: Int64
    public let rawReportJson: String

    public init(reportId: Int64, rawReportJson: String) {
        self.reportId = reportId
        self.rawReportJson = rawReportJson
    }

    enum CodingKeys: String, CodingKey {
        case reportId = "report_id"
        case rawReportJson = "raw_report_json"
    }
}

/// Pending report recovered from KSCrash on-disk storage prior to ledger acknowledgement.
public struct ObserveKSCrashPendingReport: Sendable, Equatable {
    public let reportId: Int64
    public let evidence: ObserveAppleCrashEvidence

    public init(reportId: Int64, evidence: ObserveAppleCrashEvidence) {
        self.reportId = reportId
        self.evidence = evidence
    }
}

/// Snapshot of KSCrash bridge installation state.
public struct ObserveKSCrashInstallState: Sendable, Equatable {
    public let isInstalled: Bool
    public let debuggerSuppressed: Bool
    public let watchdogEnabled: Bool
    public let activeMonitorMask: UInt

    public init(
        isInstalled: Bool,
        debuggerSuppressed: Bool,
        watchdogEnabled: Bool,
        activeMonitorMask: UInt
    ) {
        self.isInstalled = isInstalled
        self.debuggerSuppressed = debuggerSuppressed
        self.watchdogEnabled = watchdogEnabled
        self.activeMonitorMask = activeMonitorMask
    }
}

/// Narrow KSCrash 2.6.1 bridge managing crash/hang monitor configuration, mmap userInfo
/// metadata persistence, and KSCrash JSON translation into ``ObserveAppleCrashEvidence``.
///
/// This bridge never constructs wire envelopes, queues, or HTTP requests.
public final class ObserveKSCrashBridge: Sendable {
    /// Keys stored in the mmap-backed `KSCrash+UserInfo` store (zero crash-time cost).
    public enum FrozenUserInfoKey {
        public static let projectIdentity = "observe_project_identity"
        public static let sessionId = "observe_session_id"
        public static let sessionStartedSeconds = "observe_session_started_seconds"
        public static let service = "observe_service"
        public static let serverId = "observe_server_id"
        public static let environment = "observe_environment"
        public static let release = "observe_release"
        public static let distribution = "observe_distribution"
        public static let osName = "observe_os_name"
        public static let osVersion = "observe_os_version"
        public static let architecture = "observe_architecture"
        public static let deviceModel = "observe_device_model"
        public static let processId = "observe_process_id"
    }

    private struct State: @unchecked Sendable {
        var installState = ObserveKSCrashInstallState(
            isInstalled: false,
            debuggerSuppressed: false,
            watchdogEnabled: false,
            activeMonitorMask: 0
        )
        var configuration: ObserveKSCrashConfiguration?
        var backendConfiguration: ObserveKSCrashConfiguration?
        var backendMonitorMask: UInt = 0
    }

    private let lockedState = OSAllocatedUnfairLock(initialState: State())

    /// Shared singleton bridge bound to `KSCrash.shared`.
    public static let shared = ObserveKSCrashBridge()

    public init() {}

    /// Current installation state snapshot.
    public var installState: ObserveKSCrashInstallState {
        lockedState.withLock { $0.installState }
    }

    /// Validates a KSCrash bridge configuration fail-closed.
    ///
    /// Thread affinity: safe from any thread.
    /// Failure behavior: throws ``ObserveKSCrashBridgeError`` on invalid settings.
    public static func validate(configuration: ObserveKSCrashConfiguration) throws {
        let trimmedPath = configuration.installPath.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedPath.isEmpty else {
            throw ObserveKSCrashBridgeError.invalidInstallPath
        }
        guard configuration.appHangTimeoutMilliseconds
            >= ObserveKSCrashConfiguration.minHangTimeoutMilliseconds,
            configuration.appHangTimeoutMilliseconds
            <= ObserveKSCrashConfiguration.maxHangTimeoutMilliseconds
        else {
            throw ObserveKSCrashBridgeError.invalidHangTimeoutMilliseconds(
                configuration.appHangTimeoutMilliseconds
            )
        }
        guard configuration.maxReportCount > 0, configuration.maxReportCount <= 128 else {
            throw ObserveKSCrashBridgeError.invalidMaxReportCount(configuration.maxReportCount)
        }
        guard configuration.maxReportBytes > 0 else {
            throw ObserveKSCrashBridgeError.reportSizeLimitExceeded(configuration.maxReportBytes)
        }
    }

    /// Resolves the exact KSCrash monitor bitmask for `configuration`, automatically
    /// suppressing crash and watchdog monitors when running under a debugger.
    ///
    /// Thread affinity: safe from any thread.
    /// Failure behavior: never fails.
    public static func resolvedMonitorTypes(
        for configuration: ObserveKSCrashConfiguration,
        isDebuggerAttached: Bool
    ) -> MonitorType {
        guard configuration.nativeCrashCaptureEnabled else {
            return []
        }

        if isDebuggerAttached && configuration.suppressUnderDebugger {
            return [.userReported]
        }

        var monitors: MonitorType = [
            .machException,
            .signal,
            .cppException,
            .nsException,
            .userReported,
            .termination,
        ]
        if configuration.appHangTrackingEnabled {
            monitors.insert(.watchdog)
        }
        return monitors
    }

    /// Builds a `KSCrashConfiguration` from `configuration` without installing it.
    ///
    /// Thread affinity: safe from any thread.
    /// Failure behavior: throws ``ObserveKSCrashBridgeError`` if `configuration` is invalid.
    public static func makeKSCrashConfiguration(
        from configuration: ObserveKSCrashConfiguration,
        frozenMetadata: ObserveAppleFrozenMetadata? = nil,
        isDebuggerAttached: Bool = ObserveAppleMetadata.isDebuggerAttached()
    ) throws -> KSCrashConfiguration {
        try validate(configuration: configuration)

        let monitors = resolvedMonitorTypes(
            for: configuration,
            isDebuggerAttached: isDebuggerAttached
        )
        let watchdogActive = monitors.contains(.watchdog)

        let ksConfig = KSCrashConfiguration()
        ksConfig.installPath = configuration.installPath
        ksConfig.monitors = monitors
        ksConfig.enableHangReporting = watchdogActive
        ksConfig.enableMemoryIntrospection = false
        ksConfig.enableQueueNameSearch = false
        ksConfig.reportStoreConfiguration.maxReportCount = configuration.maxReportCount
        ksConfig.reportStoreConfiguration.reportCleanupPolicy = .never

        if configuration.metricKitPluginEnabled {
            ksConfig.plugins = [Monitors.metricKit]
        }

        if let frozenMetadata {
            ksConfig.userInfoJSON = encodeUserInfoDictionary(frozenMetadata)
        }

        return ksConfig
    }

    /// Installs KSCrash 2.6.1 and seeds the mmap-backed `KSCrash+UserInfo` store.
    ///
    /// Validation: validates `configuration` synchronously before touching KSCrash.
    /// Thread affinity: call during startup before spawning crash-producing work.
    /// Failure behavior: throws ``ObserveKSCrashBridgeError`` on configuration or install failure.
    @discardableResult
    public func install(
        configuration: ObserveKSCrashConfiguration,
        frozenMetadata: ObserveAppleFrozenMetadata = ObserveAppleFrozenMetadata(),
        isDebuggerAttached: Bool = ObserveAppleMetadata.isDebuggerAttached()
    ) throws -> ObserveKSCrashInstallState {
        let ksConfig = try Self.makeKSCrashConfiguration(
            from: configuration,
            frozenMetadata: frozenMetadata,
            isDebuggerAttached: isDebuggerAttached
        )
        let monitorMask = ksConfig.monitors.rawValue

        let existingBackend = lockedState.withLock { state in
            (state.backendConfiguration, state.backendMonitorMask)
        }
        let crash = KSCrash.shared
        if let activeBackend = existingBackend.0 {
            let compatible = activeBackend.installPath == configuration.installPath
                && existingBackend.1 == monitorMask
                && activeBackend.metricKitPluginEnabled == configuration.metricKitPluginEnabled
                && activeBackend.maxReportCount == configuration.maxReportCount
            guard compatible else {
                throw ObserveKSCrashBridgeError.installationFailed(
                    "KSCrash 2.6.1 cannot change installPath or monitors after initial install"
                )
            }
        } else {
            do {
                try crash.install(with: ksConfig)
            } catch {
                throw ObserveKSCrashBridgeError.installationFailed(error.localizedDescription)
            }
        }

        updateFrozenMetadata(frozenMetadata)

        let debuggerSuppressed = isDebuggerAttached && configuration.suppressUnderDebugger
        let watchdogActive = ksConfig.monitors.contains(.watchdog)
        let newState = ObserveKSCrashInstallState(
            isInstalled: true,
            debuggerSuppressed: debuggerSuppressed,
            watchdogEnabled: watchdogActive,
            activeMonitorMask: monitorMask
        )

        lockedState.withLock { state in
            state.installState = newState
            state.configuration = configuration
            if state.backendConfiguration == nil {
                state.backendConfiguration = configuration
                state.backendMonitorMask = monitorMask
            }
        }

        return newState
    }

    /// Updates the frozen project identity key in KSCrash's mmap-backed `userInfo` store.
    ///
    /// Thread affinity: safe from any thread after installation.
    /// Failure behavior: never throws; removes the key when empty.
    public func updateProjectIdentity(_ projectIdentity: String) {
        let crash = KSCrash.shared
        if projectIdentity.isEmpty {
            crash.removeUserInfoValue(forKey: FrozenUserInfoKey.projectIdentity)
        } else {
            crash.setUserInfo(projectIdentity, forKey: FrozenUserInfoKey.projectIdentity)
        }
    }

    /// Detaches runtime metadata tracking for shutdown without discarding pending crash reports.
    ///
    /// Thread affinity: safe from any thread.
    /// Failure behavior: never throws.
    public func detach() {
        updateFrozenMetadata(ObserveAppleFrozenMetadata())
        updateProjectIdentity("")
        lockedState.withLock { state in
            state.installState = ObserveKSCrashInstallState(
                isInstalled: false,
                debuggerSuppressed: false,
                watchdogEnabled: false,
                activeMonitorMask: 0
            )
            state.configuration = nil
        }
    }

    /// Updates frozen session, release, environment, and device metadata in KSCrash's
    /// mmap-backed `KSCrash+UserInfo` store with zero crash-time serialization overhead.
    ///
    /// Thread affinity: safe from any thread after installation.
    /// Failure behavior: never throws; writes only non-empty values and clears empty keys.
    public func updateFrozenMetadata(_ metadata: ObserveAppleFrozenMetadata) {
        let crash = KSCrash.shared
        if metadata.sessionStartedSeconds > 0.0, metadata.sessionStartedSeconds.isFinite {
            crash.setUserInfo(
                metadata.sessionStartedSeconds,
                forKey: FrozenUserInfoKey.sessionStartedSeconds
            )
        } else {
            crash.removeUserInfoValue(forKey: FrozenUserInfoKey.sessionStartedSeconds)
        }

        for (key, value) in Self.frozenStringEntries(metadata) {
            if value.isEmpty {
                crash.removeUserInfoValue(forKey: key)
            } else {
                crash.setUserInfo(value, forKey: key)
            }
        }
    }

    /// Reads raw pending KSCrash JSON reports from the installed report store without deleting
    /// them.
    ///
    /// Reports remain on disk until ``deleteReport(reportId:)`` is called after durable
    /// recovery ledger acknowledgement.
    public func discoverRawPendingReports() throws -> [ObserveKSCrashRawPendingReport] {
        guard let store = KSCrash.shared.reportStore else {
            throw ObserveKSCrashBridgeError.notInstalled
        }

        let maxBytes = lockedState.withLock { $0.configuration?.maxReportBytes }
            ?? ObserveKSCrashConfiguration.defaultMaxReportBytes

        var results: [ObserveKSCrashRawPendingReport] = []
        for reportIdNumber in store.reportIDs {
            let reportId = reportIdNumber.int64Value
            guard let rawReport = store.report(for: reportId),
                  JSONSerialization.isValidJSONObject(rawReport.value)
            else {
                continue
            }
            let jsonData = try JSONSerialization.data(
                withJSONObject: rawReport.value,
                options: [.sortedKeys]
            )
            guard jsonData.count <= maxBytes,
                  let jsonText = String(data: jsonData, encoding: .utf8)
            else {
                continue
            }
            results.append(
                ObserveKSCrashRawPendingReport(reportId: reportId, rawReportJson: jsonText)
            )
        }
        return results
    }

    /// Reads and translates all pending KSCrash reports from the installed report store.
    ///
    /// Reports are NOT deleted automatically; call ``deleteReport(reportId:)`` after the
    /// recovery ledger acknowledges durable delivery.
    public func discoverPendingReports() throws -> [ObserveKSCrashPendingReport] {
        guard let store = KSCrash.shared.reportStore else {
            throw ObserveKSCrashBridgeError.notInstalled
        }

        let config = lockedState.withLock { $0.configuration }
        let hangTimeout = config?.appHangTimeoutMilliseconds
            ?? ObserveKSCrashConfiguration.defaultHangTimeoutMilliseconds
        let maxBytes = config?.maxReportBytes
            ?? ObserveKSCrashConfiguration.defaultMaxReportBytes

        var results: [ObserveKSCrashPendingReport] = []
        for reportIdNumber in store.reportIDs {
            let reportId = reportIdNumber.int64Value
            guard let rawReport = store.report(for: reportId),
                  JSONSerialization.isValidJSONObject(rawReport.value)
            else {
                continue
            }
            let jsonData = try JSONSerialization.data(
                withJSONObject: rawReport.value,
                options: [.sortedKeys]
            )
            do {
                let evidence = try Self.translateReportJSON(
                    jsonData,
                    hangTimeoutMilliseconds: hangTimeout,
                    maxBytes: maxBytes
                )
                results.append(ObserveKSCrashPendingReport(reportId: reportId, evidence: evidence))
            } catch ObserveKSCrashBridgeError.hangBelowThreshold {
                continue
            }
        }
        return results
    }

    /// Deletes a single report from KSCrash's store after ledger acknowledgement.
    public func deleteReport(reportId: Int64) {
        KSCrash.shared.reportStore?.deleteReport(with: reportId)
    }

    /// Deletes all reports from KSCrash's store.
    public func deleteAllReports() {
        KSCrash.shared.reportStore?.deleteAllReports()
    }

    private static func frozenStringEntries(
        _ metadata: ObserveAppleFrozenMetadata
    ) -> [(String, String)] {
        [
            (FrozenUserInfoKey.sessionId, metadata.sessionId),
            (FrozenUserInfoKey.service, metadata.service),
            (FrozenUserInfoKey.serverId, metadata.serverId),
            (FrozenUserInfoKey.environment, metadata.environment),
            (FrozenUserInfoKey.release, metadata.release),
            (FrozenUserInfoKey.distribution, metadata.distribution),
            (FrozenUserInfoKey.osName, metadata.osName),
            (FrozenUserInfoKey.osVersion, metadata.osVersion),
            (FrozenUserInfoKey.architecture, metadata.architecture),
            (FrozenUserInfoKey.deviceModel, metadata.deviceModel),
            (FrozenUserInfoKey.processId, metadata.processId),
        ]
    }

    private static func encodeUserInfoDictionary(
        _ metadata: ObserveAppleFrozenMetadata
    ) -> [String: Any] {
        var result: [String: Any] = [:]
        for (key, value) in frozenStringEntries(metadata) where !value.isEmpty {
            result[key] = value
        }
        if metadata.sessionStartedSeconds > 0.0, metadata.sessionStartedSeconds.isFinite {
            result[FrozenUserInfoKey.sessionStartedSeconds] = metadata.sessionStartedSeconds
        }
        return result
    }
}
