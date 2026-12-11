// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import KSCrashReportModel

private struct KSCrashErrorDescriptor {
    let type: String
    let message: String
    let mechanism: String
}

public extension ObserveKSCrashBridge {
    /// Translates a raw KSCrash JSON report payload into ``ObserveAppleCrashEvidence``.
    ///
    /// Preserves raw `instruction_addr` values verbatim (never pre-subtracting 1),
    /// normalizes Mach-O image UUIDs to 36-character lowercase hyphenated strings,
    /// extracts frozen `user` metadata, and keeps raw JSON bytes as attachment evidence.
    ///
    /// Validation: rejects empty, malformed, or oversize payloads synchronously.
    /// Thread affinity: pure function; safe from any thread.
    /// Failure behavior: throws ``ObserveKSCrashBridgeError`` on invalid or below-threshold reports.
    static func translateReportJSON(
        _ data: Data,
        hangTimeoutMilliseconds: UInt32 = ObserveKSCrashConfiguration
            .defaultHangTimeoutMilliseconds,
        maxBytes: Int = ObserveKSCrashConfiguration.defaultMaxReportBytes
    ) throws -> ObserveAppleCrashEvidence {
        guard !data.isEmpty else {
            throw ObserveKSCrashBridgeError.invalidReportPayload("KSCrash report JSON is empty")
        }
        guard data.count <= maxBytes else {
            throw ObserveKSCrashBridgeError.reportSizeLimitExceeded(data.count)
        }

        let report = try decodeBasicCrashReport(data)
        let rawRoot = try JSONSerialization.jsonObject(with: data) as? [String: Any]
        let rawUser = rawRoot?["user"] as? [String: Any]

        let kind = classifyEvidenceKind(report: report)
        let isFatal = determineFatalStatus(report: report, kind: kind)
        try enforceHangThreshold(
            report: report,
            kind: kind,
            isFatal: isFatal,
            thresholdMilliseconds: hangTimeoutMilliseconds
        )

        return buildCrashEvidence(
            report: report,
            rawUser: rawUser,
            rawBytes: data,
            kind: kind,
            isFatal: isFatal
        )
    }
}

private extension ObserveKSCrashBridge {
    static func decodeBasicCrashReport(_ data: Data) throws -> BasicCrashReport {
        do {
            return try JSONDecoder().decode(BasicCrashReport.self, from: data)
        } catch {
            throw ObserveKSCrashBridgeError.invalidReportPayload(
                "Failed to decode KSCrash report JSON: \(error.localizedDescription)"
            )
        }
    }

    static func enforceHangThreshold(
        report: BasicCrashReport,
        kind: ObserveAppleEvidenceKind,
        isFatal: Bool,
        thresholdMilliseconds: UInt32
    ) throws {
        guard kind == .appleHang, !isFatal, let hang = report.crash.error.hang else {
            return
        }
        let durationNanos = hang.hangEndNanos >= hang.hangStartNanos
            ? (hang.hangEndNanos - hang.hangStartNanos)
            : 0
        let durationMilliseconds = durationNanos / 1_000_000
        if durationMilliseconds < UInt64(thresholdMilliseconds) {
            throw ObserveKSCrashBridgeError.hangBelowThreshold(
                durationMilliseconds: durationMilliseconds,
                thresholdMilliseconds: thresholdMilliseconds
            )
        }
    }

    static func buildCrashEvidence(
        report: BasicCrashReport,
        rawUser: [String: Any]?,
        rawBytes: Data,
        kind: ObserveAppleEvidenceKind,
        isFatal: Bool
    ) -> ObserveAppleCrashEvidence {
        let debugImages = translateBinaryImages(report.binaryImages ?? [])
        let threads = translateThreads(report.crash.threads ?? [])
        let descriptor = extractErrorDescriptor(report: report, kind: kind)
        let primaryFrames = selectPrimaryFrames(threads: threads)

        let exception = ObserveAppleExceptionEvidence(
            type: descriptor.type,
            value: descriptor.message,
            module: report.system?.cfBundleIdentifier ?? "",
            mechanismType: descriptor.mechanism,
            handled: !isFatal,
            frames: primaryFrames
        )

        let frozenMetadata = extractFrozenMetadata(rawUser: rawUser, system: report.system)
        let timestampSeconds = report.report.timestamp?.timeIntervalSince1970 ?? 0.0
        let recoveryId = report.report.id.isEmpty ? UUID().uuidString.lowercased() : report.report.id

        return ObserveAppleCrashEvidence(
            recoveryId: recoveryId,
            frozenEventId: "",
            kind: kind,
            timestampSeconds: timestampSeconds,
            signalOrExceptionType: descriptor.type,
            message: descriptor.message,
            mechanismType: descriptor.mechanism,
            fatal: isFatal,
            frozenMetadata: frozenMetadata,
            exceptions: [exception],
            threads: threads,
            debugImages: debugImages,
            rawAttachmentFilename: "kscrash-report.json",
            rawAttachmentContentType: "application/json",
            rawAttachmentType: "observe.apple.kscrash",
            rawAttachmentData: rawBytes
        )
    }

    static func classifyEvidenceKind(report: BasicCrashReport) -> ObserveAppleEvidenceKind {
        if let monitorId = report.report.monitorId?.lowercased(), monitorId.contains("metrickit") {
            return .appleMetricKit
        }
        switch report.crash.error.type {
        case .hang, .deadlock:
            return .appleHang
        default:
            return .nativeCrash
        }
    }

    static func determineFatalStatus(
        report: BasicCrashReport,
        kind: ObserveAppleEvidenceKind
    ) -> Bool {
        if let explicitFatal = report.crash.error.isFatal {
            return explicitFatal
        }
        if kind == .appleHang, let hang = report.crash.error.hang {
            return !(hang.hangRecovered ?? false)
        }
        return report.crash.error.type != .user
    }

    static func translateBinaryImages(
        _ images: [BinaryImage]
    ) -> [ObserveAppleBinaryImageEvidence] {
        var result: [ObserveAppleBinaryImageEvidence] = []
        result.reserveCapacity(images.count)

        for image in images {
            guard let normalizedUUID = ObserveAppleFormatting.normalizeUUID(image.uuid) else {
                continue
            }
            let compactCodeId = normalizedUUID.replacingOccurrences(of: "-", with: "")
            result.append(
                ObserveAppleBinaryImageEvidence(
                    type: "macho",
                    debugId: normalizedUUID,
                    codeId: compactCodeId,
                    codeFile: image.name,
                    imageAddress: image.imageAddr,
                    imageSize: image.imageSize,
                    imageVmAddress: image.imageVmAddr ?? 0
                )
            )
        }
        return result
    }

    static func translateThreads(
        _ threads: [BasicCrashReport.Thread]
    ) -> [ObserveAppleThreadEvidence] {
        threads.map { thread in
            let frames = (thread.backtrace?.contents ?? []).map { frame in
                // Raw unwound instruction_addr preserved without subtracting 1.
                ObserveAppleStackFrameEvidence(
                    instructionAddress: frame.instructionAddr,
                    symbolAddress: frame.symbolAddr,
                    symbolName: frame.symbolName ?? "",
                    objectName: frame.objectName ?? "",
                    objectUUID: frame.objectUUID ?? ""
                )
            }
            let threadName = thread.name ?? thread.dispatchQueue ?? ""
            return ObserveAppleThreadEvidence(
                id: String(thread.index),
                name: threadName,
                crashed: thread.crashed,
                current: thread.currentThread,
                frames: frames
            )
        }
    }

    static func selectPrimaryFrames(
        threads: [ObserveAppleThreadEvidence]
    ) -> [ObserveAppleStackFrameEvidence] {
        if let crashed = threads.first(where: { $0.crashed }) {
            return crashed.frames
        }
        if let current = threads.first(where: { $0.current }) {
            return current.frames
        }
        return threads.first?.frames ?? []
    }

    static func extractErrorDescriptor(
        report: BasicCrashReport,
        kind: ObserveAppleEvidenceKind
    ) -> KSCrashErrorDescriptor {
        let error = report.crash.error
        switch error.type {
        case .mach:
            let name = error.mach?.exceptionName ?? error.signal?.name ?? "EXC_BAD_ACCESS"
            let detail = error.reason ?? error.mach?.codeName ?? "Mach exception \(name)"
            return KSCrashErrorDescriptor(type: name, message: detail, mechanism: "mach")
        case .signal:
            let name = error.signal?.name ?? "SIGABRT"
            let detail = error.reason ?? error.signal?.codeName ?? "Fatal signal \(name)"
            return KSCrashErrorDescriptor(type: name, message: detail, mechanism: "signal")
        case .nsexception:
            let name = error.nsexception?.name ?? "NSException"
            let detail = error.nsexception?.reason ?? error.reason ?? name
            return KSCrashErrorDescriptor(type: name, message: detail, mechanism: "nsexception")
        case .cppException:
            let name = error.cppException?.name ?? "C++Exception"
            let detail = error.reason ?? name
            return KSCrashErrorDescriptor(type: name, message: detail, mechanism: "cpp_exception")
        case .user:
            let name = error.userReported?.name ?? "UserException"
            let detail = error.reason ?? name
            return KSCrashErrorDescriptor(type: name, message: detail, mechanism: "user_reported")
        case .hang, .deadlock:
            let detail = error.reason ?? "Main thread app hang detected"
            return KSCrashErrorDescriptor(
                type: "AppHang",
                message: detail,
                mechanism: "apple_watchdog"
            )
        case .termination:
            let detail = error.reason ?? "OS termination detected"
            return KSCrashErrorDescriptor(
                type: "OSTermination",
                message: detail,
                mechanism: "apple_termination"
            )
        case .profile:
            return KSCrashErrorDescriptor(
                type: "ProfileEvent",
                message: error.reason ?? "Profile event",
                mechanism: "apple_profile"
            )
        case .unknown(let raw):
            let mechanism = kind == .appleMetricKit ? "apple_metrickit" : "apple_kscrash"
            return KSCrashErrorDescriptor(
                type: raw.isEmpty ? "UnknownCrash" : raw,
                message: error.reason ?? raw,
                mechanism: mechanism
            )
        }
    }

    static func extractFrozenMetadata(
        rawUser: [String: Any]?,
        system: SystemInfo?
    ) -> ObserveAppleFrozenMetadata {
        func stringField(_ key: String, fallback: String = "") -> String {
            if let value = rawUser?[key] as? String, !value.isEmpty {
                return value
            }
            return fallback
        }

        let startedSeconds: Double
        if let number = rawUser?[FrozenUserInfoKey.sessionStartedSeconds] as? NSNumber {
            startedSeconds = number.doubleValue
        } else {
            startedSeconds = 0.0
        }

        let defaultRelease = system?.cfBundleShortVersionString ?? ""
        let defaultPid = system?.processID.map(String.init) ?? ""

        return ObserveAppleFrozenMetadata(
            sessionId: stringField(FrozenUserInfoKey.sessionId),
            sessionStartedSeconds: startedSeconds,
            service: stringField(FrozenUserInfoKey.service),
            serverId: stringField(FrozenUserInfoKey.serverId),
            environment: stringField(FrozenUserInfoKey.environment),
            release: stringField(FrozenUserInfoKey.release, fallback: defaultRelease),
            distribution: stringField(
                FrozenUserInfoKey.distribution,
                fallback: system?.cfBundleVersion ?? ""
            ),
            osName: stringField(FrozenUserInfoKey.osName, fallback: system?.systemName ?? ""),
            osVersion: stringField(
                FrozenUserInfoKey.osVersion,
                fallback: system?.systemVersion ?? ""
            ),
            architecture: stringField(
                FrozenUserInfoKey.architecture,
                fallback: system?.cpuArch ?? ""
            ),
            deviceModel: stringField(
                FrozenUserInfoKey.deviceModel,
                fallback: system?.machine ?? system?.model ?? ""
            ),
            processId: stringField(FrozenUserInfoKey.processId, fallback: defaultPid)
        )
    }
}
