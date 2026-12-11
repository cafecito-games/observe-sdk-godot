// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import KSCrashMonitors
import KSCrashRecording
import KSCrashReportModel

public struct UnwoundEvidence: Sendable {
    public let frameCount: Int
    public let binaryImageCount: Int
    public let matchedApplicationFrame: Bool
    public let sampleInstructionAddr: UInt64
    public let sampleImageUUID: String
    public let sampleImageName: String
}

public enum KSCrashSpike {
    public static func verifyInstallAndLocalUnwind(installPath: String) throws -> UnwoundEvidence {
        let config = KSCrashConfiguration()
        config.installPath = installPath
        config.monitors = [
            .machException,
            .signal,
            .cppException,
            .nsException,
            .userReported,
            .termination,
            .watchdog,
        ]
        config.plugins = [Monitors.metricKit]

        let crash = KSCrash.shared
        try crash.install(with: config)

        crash.reportUserException(
            "ObserveSpikeProbe",
            reason: "Verify local arm64 unwind and Mach-O binary images",
            language: "swift",
            lineOfCode: "41",
            stackTrace: nil,
            logAllThreads: false,
            terminateProgram: false
        )

        guard let store = crash.reportStore else {
            throw NSError(domain: "KSCrashSpike", code: 1, userInfo: [NSLocalizedDescriptionKey: "Missing reportStore"])
        }

        let reportIDs = store.reportIDs
        guard let latestID = reportIDs.last else {
            throw NSError(domain: "KSCrashSpike", code: 2, userInfo: [NSLocalizedDescriptionKey: "No report written"])
        }

        guard let rawReport = store.report(for: latestID.int64Value) else {
            throw NSError(domain: "KSCrashSpike", code: 3, userInfo: [NSLocalizedDescriptionKey: "Report unreadable"])
        }

        let jsonData = try JSONSerialization.data(withJSONObject: rawReport.value)
        let decoded = try JSONDecoder().decode(BasicCrashReport.self, from: jsonData)

        let frames = decoded.crash.threads?.first(where: { $0.crashed })?.backtrace?.contents
            ?? decoded.crash.threads?.first?.backtrace?.contents
            ?? []
        let images = decoded.binaryImages ?? []

        var matched = false
        var sampleAddr: UInt64 = 0
        var sampleUUID = ""
        var sampleName = ""

        for frame in frames {
            if let img = images.first(where: {
                frame.instructionAddr >= $0.imageAddr && frame.instructionAddr < ($0.imageAddr &+ $0.imageSize)
            }), let uuid = img.uuid, !uuid.isEmpty {
                matched = true
                sampleAddr = frame.instructionAddr
                sampleUUID = uuid
                sampleName = img.name
                break
            }
        }

        store.deleteAllReports()

        return UnwoundEvidence(
            frameCount: frames.count,
            binaryImageCount: images.count,
            matchedApplicationFrame: matched,
            sampleInstructionAddr: sampleAddr,
            sampleImageUUID: sampleUUID,
            sampleImageName: sampleName
        )
    }
}
