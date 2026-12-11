// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation

/// Canonical classification for recovered Apple crash, hang, or diagnostic evidence.
public enum ObserveAppleEvidenceKind: String, Codable, Sendable, Equatable {
    case nativeCrash = "native_crash"
    case appleHang = "apple_hang"
    case appleMetricKit = "apple_metrickit"
}

/// Frozen session, release, environment, and device metadata captured before failure.
public struct ObserveAppleFrozenMetadata: Codable, Sendable, Equatable {
    public let sessionId: String
    public let sessionStartedSeconds: Double
    public let service: String
    public let serverId: String
    public let environment: String
    public let release: String
    public let distribution: String
    public let osName: String
    public let osVersion: String
    public let architecture: String
    public let deviceModel: String
    public let processId: String

    public init(
        sessionId: String = "",
        sessionStartedSeconds: Double = 0.0,
        service: String = "",
        serverId: String = "",
        environment: String = "",
        release: String = "",
        distribution: String = "",
        osName: String = "",
        osVersion: String = "",
        architecture: String = "",
        deviceModel: String = "",
        processId: String = ""
    ) {
        self.sessionId = sessionId
        self.sessionStartedSeconds = sessionStartedSeconds
        self.service = service
        self.serverId = serverId
        self.environment = environment
        self.release = release
        self.distribution = distribution
        self.osName = osName
        self.osVersion = osVersion
        self.architecture = architecture
        self.deviceModel = deviceModel
        self.processId = processId
    }

    enum CodingKeys: String, CodingKey {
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
}

/// Single raw stack frame recovered from an Apple crash, hang, or MetricKit call stack.
///
/// `instructionAddress` is always preserved verbatim as unwound; Observe symbolication
/// performs any non-leaf frame adjustment server-side.
public struct ObserveAppleStackFrameEvidence: Codable, Sendable, Equatable {
    public let instructionAddress: UInt64
    public let instructionAddressHex: String
    public let symbolAddressHex: String
    public let symbolName: String
    public let objectName: String
    public let objectUUID: String
    public let inApp: Bool

    public init(
        instructionAddress: UInt64,
        symbolAddress: UInt64? = nil,
        symbolName: String = "",
        objectName: String = "",
        objectUUID: String = "",
        inApp: Bool = false
    ) {
        self.instructionAddress = instructionAddress
        instructionAddressHex = ObserveAppleFormatting.hexAddress(instructionAddress)
        if let symbolAddress, symbolAddress != 0 {
            symbolAddressHex = ObserveAppleFormatting.hexAddress(symbolAddress)
        } else {
            symbolAddressHex = ""
        }
        self.symbolName = symbolName
        self.objectName = objectName
        self.objectUUID = ObserveAppleFormatting.normalizeUUID(objectUUID) ?? ""
        self.inApp = inApp
    }

    enum CodingKeys: String, CodingKey {
        case instructionAddress = "instruction_address"
        case instructionAddressHex = "instruction_address_hex"
        case symbolAddressHex = "symbol_address_hex"
        case symbolName = "symbol_name"
        case objectName = "object_name"
        case objectUUID = "object_uuid"
        case inApp = "in_app"
    }
}

/// Thread snapshot recovered from an Apple crash or diagnostic payload.
public struct ObserveAppleThreadEvidence: Codable, Sendable, Equatable {
    public let id: String
    public let name: String
    public let crashed: Bool
    public let current: Bool
    public let frames: [ObserveAppleStackFrameEvidence]

    public init(
        id: String,
        name: String = "",
        crashed: Bool,
        current: Bool,
        frames: [ObserveAppleStackFrameEvidence]
    ) {
        self.id = id
        self.name = name
        self.crashed = crashed
        self.current = current
        self.frames = frames
    }
}

/// Exception record extracted from an Apple crash, hang, or MetricKit diagnostic.
public struct ObserveAppleExceptionEvidence: Codable, Sendable, Equatable {
    public let type: String
    public let value: String
    public let module: String
    public let mechanismType: String
    public let handled: Bool
    public let frames: [ObserveAppleStackFrameEvidence]

    public init(
        type: String,
        value: String,
        module: String = "",
        mechanismType: String,
        handled: Bool,
        frames: [ObserveAppleStackFrameEvidence]
    ) {
        self.type = type
        self.value = value
        self.module = module
        self.mechanismType = mechanismType
        self.handled = handled
        self.frames = frames
    }

    enum CodingKeys: String, CodingKey {
        case type
        case value
        case module
        case mechanismType = "mechanism_type"
        case handled
        case frames
    }
}

/// Loaded Mach-O binary image metadata normalized for Observe symbolication.
public struct ObserveAppleBinaryImageEvidence: Codable, Sendable, Equatable {
    public let type: String
    public let debugId: String
    public let codeId: String
    public let codeFile: String
    public let imageAddress: UInt64
    public let imageSize: UInt64
    public let imageVmAddress: UInt64

    public init(
        type: String = "macho",
        debugId: String,
        codeId: String = "",
        codeFile: String,
        imageAddress: UInt64,
        imageSize: UInt64,
        imageVmAddress: UInt64 = 0
    ) {
        self.type = type
        self.debugId = debugId
        self.codeId = codeId
        self.codeFile = codeFile
        self.imageAddress = imageAddress
        self.imageSize = imageSize
        self.imageVmAddress = imageVmAddress
    }

    enum CodingKeys: String, CodingKey {
        case type
        case debugId = "debug_id"
        case codeId = "code_id"
        case codeFile = "code_file"
        case imageAddress = "image_address"
        case imageSize = "image_size"
        case imageVmAddress = "image_vm_address"
    }
}

/// Translated Apple crash, hang, or MetricKit evidence aligned with the C++ core recovery model.
///
/// This type carries raw evidence only; envelope encoding, queueing, and transport belong
/// strictly to the C++ core.
public struct ObserveAppleCrashEvidence: Codable, Sendable, Equatable {
    public let recoveryId: String
    public let frozenEventId: String
    public let kind: ObserveAppleEvidenceKind
    public let timestampSeconds: Double
    public let signalOrExceptionType: String
    public let message: String
    public let mechanismType: String
    public let fatal: Bool
    public let frozenMetadata: ObserveAppleFrozenMetadata
    public let exceptions: [ObserveAppleExceptionEvidence]
    public let threads: [ObserveAppleThreadEvidence]
    public let debugImages: [ObserveAppleBinaryImageEvidence]
    public let rawAttachmentFilename: String
    public let rawAttachmentContentType: String
    public let rawAttachmentType: String
    public let rawAttachmentData: Data

    public init(
        recoveryId: String,
        frozenEventId: String = "",
        kind: ObserveAppleEvidenceKind,
        timestampSeconds: Double,
        signalOrExceptionType: String,
        message: String,
        mechanismType: String,
        fatal: Bool,
        frozenMetadata: ObserveAppleFrozenMetadata,
        exceptions: [ObserveAppleExceptionEvidence],
        threads: [ObserveAppleThreadEvidence],
        debugImages: [ObserveAppleBinaryImageEvidence],
        rawAttachmentFilename: String,
        rawAttachmentContentType: String,
        rawAttachmentType: String,
        rawAttachmentData: Data
    ) {
        self.recoveryId = recoveryId
        self.frozenEventId = frozenEventId
        self.kind = kind
        self.timestampSeconds = timestampSeconds
        self.signalOrExceptionType = signalOrExceptionType
        self.message = message
        self.mechanismType = mechanismType
        self.fatal = fatal
        self.frozenMetadata = frozenMetadata
        self.exceptions = exceptions
        self.threads = threads
        self.debugImages = debugImages
        self.rawAttachmentFilename = rawAttachmentFilename
        self.rawAttachmentContentType = rawAttachmentContentType
        self.rawAttachmentType = rawAttachmentType
        self.rawAttachmentData = rawAttachmentData
    }

    enum CodingKeys: String, CodingKey {
        case recoveryId = "recovery_id"
        case frozenEventId = "frozen_event_id"
        case kind
        case timestampSeconds = "timestamp_seconds"
        case signalOrExceptionType = "signal_or_exception_type"
        case message
        case mechanismType = "mechanism_type"
        case fatal
        case frozenMetadata = "frozen_metadata"
        case exceptions
        case threads
        case debugImages = "debug_images"
        case rawAttachmentFilename = "raw_attachment_filename"
        case rawAttachmentContentType = "raw_attachment_content_type"
        case rawAttachmentType = "raw_attachment_type"
        case rawAttachmentData = "raw_attachment_base64"
    }
}

/// Shared UUID normalization and address formatting utilities for Apple evidence.
public enum ObserveAppleFormatting {
    /// Formats a 64-bit runtime address as lowercase `0x`-prefixed hexadecimal.
    ///
    /// Thread affinity: safe from any thread.
    /// Failure behavior: never fails.
    public static func hexAddress(_ address: UInt64) -> String {
        "0x" + String(address, radix: 16, uppercase: false)
    }

    /// Normalizes a 32-hex or hyphenated 36-character UUID string into the canonical
    /// 36-character lowercase hyphenated UUID required for Observe symbolication.
    ///
    /// Validation: rejects any string whose stripped hex payload is not exactly 32
    /// ASCII hex digits or has misplaced hyphens.
    /// Thread affinity: safe from any thread.
    /// Failure behavior: returns `nil` for invalid input.
    public static func normalizeUUID(_ raw: String?) -> String? {
        guard let raw else {
            return nil
        }

        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.count == 36 {
            return normalizeHyphenatedUUID(Array(trimmed.utf8))
        }
        if trimmed.count == 32 {
            return normalizeCompactUUID(Array(trimmed.utf8))
        }
        return nil
    }

    private static func normalizeHyphenatedUUID(_ bytes: [UInt8]) -> String? {
        let hyphenIndices: Set<Int> = [8, 13, 18, 23]
        var normalized = [UInt8]()
        normalized.reserveCapacity(36)
        for (index, byte) in bytes.enumerated() {
            if hyphenIndices.contains(index) {
                guard byte == 45 else {
                    return nil
                }
                normalized.append(45)
            } else if let lower = lowercaseHexByte(byte) {
                normalized.append(lower)
            } else {
                return nil
            }
        }
        return String(bytes: normalized, encoding: .utf8)
    }

    private static func normalizeCompactUUID(_ bytes: [UInt8]) -> String? {
        let insertHyphenBefore: Set<Int> = [8, 12, 16, 20]
        var formatted = [UInt8]()
        formatted.reserveCapacity(36)
        for (index, byte) in bytes.enumerated() {
            guard let lower = lowercaseHexByte(byte) else {
                return nil
            }
            if insertHyphenBefore.contains(index) {
                formatted.append(45)
            }
            formatted.append(lower)
        }
        return String(bytes: formatted, encoding: .utf8)
    }

    /// Returns whether `uuid` is already a canonical 36-character lowercase hyphenated UUID.
    public static func isCanonicalUUID(_ uuid: String) -> Bool {
        normalizeUUID(uuid) == uuid && uuid.count == 36
    }

    private static func lowercaseHexByte(_ byte: UInt8) -> UInt8? {
        if byte >= 48 && byte <= 57 {
            return byte
        }
        if byte >= 97 && byte <= 102 {
            return byte
        }
        if byte >= 65 && byte <= 70 {
            return byte + 32
        }
        return nil
    }
}
