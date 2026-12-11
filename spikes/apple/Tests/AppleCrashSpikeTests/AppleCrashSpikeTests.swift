// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import Testing
@testable import AppleCrashSpike

@Test("KSCrash 2.6.1 compiles in Swift 6 and captures local arm64 frames + Mach-O images")
func kscrashLocalUnwindAndImages() throws {
    let tempDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("observe-kscrash-spike-\(UUID().uuidString)", isDirectory: true)
    defer { try? FileManager.default.removeItem(at: tempDir) }

    let evidence = try KSCrashSpike.verifyInstallAndLocalUnwind(installPath: tempDir.path)

    #expect(evidence.frameCount > 0)
    #expect(evidence.binaryImageCount > 0)
    #expect(evidence.matchedApplicationFrame)
    #expect(evidence.sampleInstructionAddr != 0)
    #expect(!evidence.sampleImageUUID.isEmpty)
    #expect(!evidence.sampleImageName.isEmpty)
}
