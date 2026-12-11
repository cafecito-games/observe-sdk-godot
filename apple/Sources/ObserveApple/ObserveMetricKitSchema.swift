// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation

struct MetricKitPayloadJSON: Decodable {
    let timeStampBegin: String?
    let timeStampEnd: String?
    let crashDiagnostics: [MetricKitCrashDiagnosticJSON]?
    let hangDiagnostics: [MetricKitHangDiagnosticJSON]?
    let cpuExceptionDiagnostics: [MetricKitCPUExceptionJSON]?
    let diskWriteExceptionDiagnostics: [MetricKitDiskWriteExceptionJSON]?
}

struct MetricKitMetadataJSON: Decodable {
    let appBuildVersion: String?
    let deviceType: String?
    let osVersion: String?
    let platformArchitecture: String?
    let pid: Int32?
    let bundleIdentifier: String?
}

struct MetricKitCallStackTreeJSON: Decodable {
    let callStacks: [MetricKitCallStackJSON]?
}

struct MetricKitCallStackJSON: Decodable {
    let threadAttributed: Bool?
    let callStackRootFrames: [MetricKitFrameJSON]?
}

struct MetricKitFrameJSON: Decodable {
    let address: UInt64
    let binaryUUID: String?
    let binaryName: String?
    let offsetIntoBinaryTextSegment: UInt64?
    let subFrames: [MetricKitFrameJSON]?
}

struct MetricKitCrashDataJSON: Decodable {
    let exceptionType: Int?
    let exceptionCode: Int?
    let signal: Int?
    let terminationReason: String?
}

struct MetricKitCrashDiagnosticJSON: Decodable {
    let applicationVersion: String?
    let diagnosticMetaData: MetricKitMetadataJSON?
    let callStackTree: MetricKitCallStackTreeJSON?
    let exceptionType: Int?
    let signal: Int?
    let terminationReason: String?
    let diagnosticData: MetricKitCrashDataJSON?
}

struct MetricKitHangDiagnosticJSON: Decodable {
    let applicationVersion: String?
    let diagnosticMetaData: MetricKitMetadataJSON?
    let callStackTree: MetricKitCallStackTreeJSON?
    let hangDuration: String?
}

struct MetricKitCPUExceptionJSON: Decodable {
    let applicationVersion: String?
    let diagnosticMetaData: MetricKitMetadataJSON?
    let callStackTree: MetricKitCallStackTreeJSON?
    let totalCPUTime: String?
}

struct MetricKitDiskWriteExceptionJSON: Decodable {
    let applicationVersion: String?
    let diagnosticMetaData: MetricKitMetadataJSON?
    let callStackTree: MetricKitCallStackTreeJSON?
    let totalWritesCaused: String?
}
