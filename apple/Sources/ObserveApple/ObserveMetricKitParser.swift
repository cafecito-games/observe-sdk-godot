// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation

enum ObserveMetricKitParser {
    private struct DiagnosticDescriptor {
        let category: String
        let typeName: String
        let message: String
        let mechanismType: String
        let fatal: Bool
        let filenamePrefix: String
    }

    private struct DiagnosticSource {
        let meta: MetricKitMetadataJSON?
        let applicationVersion: String?
        let tree: MetricKitCallStackTreeJSON?
        let index: Int
    }

    private struct PayloadContext {
        let timestampSeconds: Double
        let rawPayload: Data
    }

    static func parse(
        _ data: Data,
        configuration: ObserveMetricKitConfiguration,
        seenKeys: inout Set<String>
    ) throws -> [ObserveAppleCrashEvidence] {
        guard !data.isEmpty else {
            throw ObserveMetricKitBridgeError.invalidDiagnosticPayload(
                "MetricKit diagnostic JSON is empty"
            )
        }
        guard data.count <= configuration.maxPayloadBytes else {
            throw ObserveMetricKitBridgeError.payloadSizeLimitExceeded(data.count)
        }

        let payload: MetricKitPayloadJSON
        do {
            payload = try JSONDecoder().decode(MetricKitPayloadJSON.self, from: data)
        } catch {
            throw ObserveMetricKitBridgeError.invalidDiagnosticPayload(
                "Failed to decode MetricKit diagnostic JSON: \(error.localizedDescription)"
            )
        }

        let timestampSeconds = parseTimestamp(payload.timeStampEnd)
            ?? parseTimestamp(payload.timeStampBegin)
            ?? 0.0
        let context = PayloadContext(timestampSeconds: timestampSeconds, rawPayload: data)

        var candidates: [ObserveAppleCrashEvidence] = []
        appendCrashDiagnostics(payload.crashDiagnostics ?? [], context: context, into: &candidates)

        let suppressHangs = configuration.watchdogHangTrackingEnabled
            && configuration.deduplicateHangsWithWatchdog
        if !suppressHangs {
            appendHangDiagnostics(
                payload.hangDiagnostics ?? [],
                context: context,
                into: &candidates
            )
        }
        appendCPUDiagnostics(
            payload.cpuExceptionDiagnostics ?? [],
            context: context,
            into: &candidates
        )
        appendDiskWriteDiagnostics(
            payload.diskWriteExceptionDiagnostics ?? [],
            context: context,
            into: &candidates
        )

        return candidates.filter { seenKeys.insert($0.recoveryId).inserted }
    }

    private static func appendCrashDiagnostics(
        _ items: [MetricKitCrashDiagnosticJSON],
        context: PayloadContext,
        into results: inout [ObserveAppleCrashEvidence]
    ) {
        for (index, diag) in items.enumerated() {
            let signalValue = diag.signal ?? diag.diagnosticData?.signal
            let exceptionType = diag.exceptionType ?? diag.diagnosticData?.exceptionType
            let reason = diag.terminationReason ?? diag.diagnosticData?.terminationReason

            let typeName: String
            if let signalValue {
                typeName = "MetricKitCrash(SIG\(signalValue))"
            } else if let exceptionType {
                typeName = "MetricKitCrash(EXC_\(exceptionType))"
            } else {
                typeName = "MetricKitCrash"
            }

            let descriptor = DiagnosticDescriptor(
                category: "crash",
                typeName: typeName,
                message: reason ?? "Apple MetricKit crash diagnostic",
                mechanismType: "apple_metrickit_crash",
                fatal: true,
                filenamePrefix: "metrickit-crash"
            )
            let source = DiagnosticSource(
                meta: diag.diagnosticMetaData,
                applicationVersion: diag.applicationVersion,
                tree: diag.callStackTree,
                index: index
            )
            results.append(buildEvidence(descriptor: descriptor, source: source, context: context))
        }
    }

    private static func appendHangDiagnostics(
        _ items: [MetricKitHangDiagnosticJSON],
        context: PayloadContext,
        into results: inout [ObserveAppleCrashEvidence]
    ) {
        for (index, diag) in items.enumerated() {
            let durationDetail = diag.hangDuration.map { " (\($0))" } ?? ""
            let descriptor = DiagnosticDescriptor(
                category: "hang",
                typeName: "MetricKitHang",
                message: "Apple MetricKit hang diagnostic\(durationDetail)",
                mechanismType: "apple_metrickit_hang",
                fatal: false,
                filenamePrefix: "metrickit-hang"
            )
            let source = DiagnosticSource(
                meta: diag.diagnosticMetaData,
                applicationVersion: diag.applicationVersion,
                tree: diag.callStackTree,
                index: index
            )
            results.append(buildEvidence(descriptor: descriptor, source: source, context: context))
        }
    }

    private static func appendCPUDiagnostics(
        _ items: [MetricKitCPUExceptionJSON],
        context: PayloadContext,
        into results: inout [ObserveAppleCrashEvidence]
    ) {
        for (index, diag) in items.enumerated() {
            let cpuDetail = diag.totalCPUTime.map { " (cpu=\($0))" } ?? ""
            let descriptor = DiagnosticDescriptor(
                category: "cpu",
                typeName: "MetricKitCPUException",
                message: "Apple MetricKit CPU exception diagnostic\(cpuDetail)",
                mechanismType: "apple_metrickit_cpu",
                fatal: false,
                filenamePrefix: "metrickit-cpu"
            )
            let source = DiagnosticSource(
                meta: diag.diagnosticMetaData,
                applicationVersion: diag.applicationVersion,
                tree: diag.callStackTree,
                index: index
            )
            results.append(buildEvidence(descriptor: descriptor, source: source, context: context))
        }
    }

    private static func appendDiskWriteDiagnostics(
        _ items: [MetricKitDiskWriteExceptionJSON],
        context: PayloadContext,
        into results: inout [ObserveAppleCrashEvidence]
    ) {
        for (index, diag) in items.enumerated() {
            let writeDetail = diag.totalWritesCaused.map { " (writes=\($0))" } ?? ""
            let descriptor = DiagnosticDescriptor(
                category: "disk_write",
                typeName: "MetricKitDiskWriteException",
                message: "Apple MetricKit disk write exception diagnostic\(writeDetail)",
                mechanismType: "apple_metrickit_disk_write",
                fatal: false,
                filenamePrefix: "metrickit-disk-write"
            )
            let source = DiagnosticSource(
                meta: diag.diagnosticMetaData,
                applicationVersion: diag.applicationVersion,
                tree: diag.callStackTree,
                index: index
            )
            results.append(buildEvidence(descriptor: descriptor, source: source, context: context))
        }
    }

    private static func buildEvidence(
        descriptor: DiagnosticDescriptor,
        source: DiagnosticSource,
        context: PayloadContext
    ) -> ObserveAppleCrashEvidence {
        let (threads, images) = extractCallStack(source.tree)
        let primaryFrames = selectPrimaryFrames(threads: threads)
        let metadata = buildMetadata(
            meta: source.meta,
            applicationVersion: source.applicationVersion
        )
        let recoveryId = buildRecoveryId(
            category: descriptor.category,
            timestampSeconds: context.timestampSeconds,
            index: source.index,
            primaryAddress: primaryFrames.first?.instructionAddress ?? 0,
            pid: metadata.processId
        )

        let exception = ObserveAppleExceptionEvidence(
            type: descriptor.typeName,
            value: descriptor.message,
            module: source.meta?.bundleIdentifier ?? "",
            mechanismType: descriptor.mechanismType,
            handled: !descriptor.fatal,
            frames: primaryFrames
        )

        return ObserveAppleCrashEvidence(
            recoveryId: recoveryId,
            kind: .appleMetricKit,
            timestampSeconds: context.timestampSeconds,
            signalOrExceptionType: descriptor.typeName,
            message: descriptor.message,
            mechanismType: descriptor.mechanismType,
            fatal: descriptor.fatal,
            frozenMetadata: metadata,
            exceptions: [exception],
            threads: threads,
            debugImages: images,
            rawAttachmentFilename: "\(descriptor.filenamePrefix)-\(source.index).json",
            rawAttachmentContentType: "application/json",
            rawAttachmentType: "observe.apple.metrickit",
            rawAttachmentData: context.rawPayload
        )
    }
}

private extension ObserveMetricKitParser {
    static func extractCallStack(
        _ tree: MetricKitCallStackTreeJSON?
    ) -> ([ObserveAppleThreadEvidence], [ObserveAppleBinaryImageEvidence]) {
        guard let callStacks = tree?.callStacks else {
            return ([], [])
        }

        var threads: [ObserveAppleThreadEvidence] = []
        var images: [ObserveAppleBinaryImageEvidence] = []
        var seenUUIDs: Set<String> = []

        for (index, stack) in callStacks.enumerated() {
            let flatFrames = flattenFrames(stack.callStackRootFrames ?? [])
            let translatedFrames = flatFrames.map { frame -> ObserveAppleStackFrameEvidence in
                let normalizedUUID = ObserveAppleFormatting.normalizeUUID(frame.binaryUUID) ?? ""
                return ObserveAppleStackFrameEvidence(
                    instructionAddress: frame.address,
                    objectName: frame.binaryName ?? "",
                    objectUUID: normalizedUUID
                )
            }

            collectBinaryImages(from: flatFrames, seenUUIDs: &seenUUIDs, into: &images)

            let attributed = stack.threadAttributed ?? false
            threads.append(
                ObserveAppleThreadEvidence(
                    id: String(index),
                    crashed: attributed,
                    current: attributed,
                    frames: translatedFrames
                )
            )
        }

        return (threads, images)
    }

    static func collectBinaryImages(
        from frames: [MetricKitFrameJSON],
        seenUUIDs: inout Set<String>,
        into images: inout [ObserveAppleBinaryImageEvidence]
    ) {
        for frame in frames {
            guard let normalizedUUID = ObserveAppleFormatting.normalizeUUID(frame.binaryUUID),
                  seenUUIDs.insert(normalizedUUID).inserted
            else {
                continue
            }
            let offset = frame.offsetIntoBinaryTextSegment ?? 0
            let baseAddress = frame.address >= offset ? (frame.address - offset) : 0
            let compactCodeId = normalizedUUID.replacingOccurrences(of: "-", with: "")
            images.append(
                ObserveAppleBinaryImageEvidence(
                    type: "macho",
                    debugId: normalizedUUID,
                    codeId: compactCodeId,
                    codeFile: frame.binaryName ?? "unknown",
                    imageAddress: baseAddress,
                    imageSize: 0,
                    imageVmAddress: 0
                )
            )
        }
    }

    static func flattenFrames(_ frames: [MetricKitFrameJSON]) -> [MetricKitFrameJSON] {
        var flattened: [MetricKitFrameJSON] = []
        for frame in frames {
            flattened.append(frame)
            if let subFrames = frame.subFrames {
                flattened.append(contentsOf: flattenFrames(subFrames))
            }
        }
        return flattened
    }

    static func selectPrimaryFrames(
        threads: [ObserveAppleThreadEvidence]
    ) -> [ObserveAppleStackFrameEvidence] {
        if let attributed = threads.first(where: { $0.crashed }) {
            return attributed.frames
        }
        return threads.first?.frames ?? []
    }

    static func buildMetadata(
        meta: MetricKitMetadataJSON?,
        applicationVersion: String?
    ) -> ObserveAppleFrozenMetadata {
        let (osName, osVersion) = parseMetricKitOSVersion(meta?.osVersion ?? "")
        return ObserveAppleFrozenMetadata(
            release: applicationVersion ?? "",
            distribution: meta?.appBuildVersion ?? "",
            osName: osName,
            osVersion: osVersion,
            architecture: meta?.platformArchitecture ?? "",
            deviceModel: meta?.deviceType ?? "",
            processId: meta?.pid.map(String.init) ?? ""
        )
    }

    static func parseMetricKitOSVersion(_ raw: String) -> (name: String, version: String) {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            return ("", "")
        }
        let parts = trimmed.split(separator: " ")
        guard parts.count >= 2 else {
            return ("", trimmed)
        }
        let first = String(parts[0])
        if first == "iPhone" || first == "iPad", parts.count >= 3, parts[1] == "OS" {
            return ("iOS", String(parts[2]))
        }
        return (first, String(parts[1]))
    }

    static func parseTimestamp(_ value: String?) -> Double? {
        guard let value, !value.isEmpty else {
            return nil
        }

        let iso = ISO8601DateFormatter()
        iso.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
        if let date = iso.date(from: value) {
            return date.timeIntervalSince1970
        }
        iso.formatOptions = [.withInternetDateTime]
        if let date = iso.date(from: value) {
            return date.timeIntervalSince1970
        }

        let dateFormatter = DateFormatter()
        dateFormatter.locale = Locale(identifier: "en_US_POSIX")
        dateFormatter.timeZone = TimeZone(secondsFromGMT: 0)
        dateFormatter.dateFormat = "yyyy-MM-dd HH:mm:ss Z"
        return dateFormatter.date(from: value)?.timeIntervalSince1970
    }

    static func buildRecoveryId(
        category: String,
        timestampSeconds: Double,
        index: Int,
        primaryAddress: UInt64,
        pid: String
    ) -> String {
        let millis = Int64((timestampSeconds * 1000.0).rounded())
        let hexAddr = ObserveAppleFormatting.hexAddress(primaryAddress)
        return "metrickit-\(category)-\(millis)-\(index)-\(pid)-\(hexAddr)"
    }
}
