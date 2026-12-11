// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import games.cafecito.observe.ObserveExitInfoCollector.ExitRecord;
import games.cafecito.observe.ObserveExitInfoCollector.ProcessStateSummary;
import games.cafecito.observe.ObserveRecoveryArtifact.ExitInfoDetail;
import games.cafecito.observe.ObserveRecoveryArtifact.Kind;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.Set;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

public final class ObserveExitInfoCollectorTest {
    @Rule
    public final TemporaryFolder temporaryFolder = new TemporaryFolder();

    @Test
    public void processStateSummaryEncodesAndDecodesWithin128ByteCap() {
        var normal = new ProcessStateSummary(
                1,
                "12345678-1234-4123-8123-123456789abc",
                4242,
                "2.4.1+build.99",
                "production");
        var encoded = normal.encode();
        assertTrue(encoded.length <= ObserveExitInfoCollector.MAX_STATE_SUMMARY_BYTES);

        var decoded = ProcessStateSummary.decode(encoded);
        assertTrue(decoded.isPresent());
        assertEquals(normal, decoded.get());

        // Oversized release/environment values must truncate cleanly at UTF-8 boundaries <= 128 B.
        var huge = new ProcessStateSummary(
                1,
                "12345678-1234-4123-8123-123456789abc",
                98765,
                "release-" + "x".repeat(200),
                "env-" + "y".repeat(200));
        var hugeEncoded = huge.encode();
        assertTrue(hugeEncoded.length <= ObserveExitInfoCollector.MAX_STATE_SUMMARY_BYTES);

        var hugeDecoded = ProcessStateSummary.decode(hugeEncoded);
        assertTrue(hugeDecoded.isPresent());
        assertEquals("12345678-1234-4123-8123-123456789abc", hugeDecoded.get().sessionId());
        assertEquals(98765, hugeDecoded.get().processId());

        // Malformed or oversized payloads fail closed to Optional.empty().
        assertTrue(ProcessStateSummary.decode(null).isEmpty());
        assertTrue(ProcessStateSummary.decode(new byte[129]).isEmpty());
        assertTrue(ProcessStateSummary.decode("bad|payload".getBytes(StandardCharsets.UTF_8)).isEmpty());
    }

    @Test
    public void deduplicatesAgainstV1AnrAndNativeCrashRecoveryKeys() throws IOException {
        var recoveryDir = temporaryFolder.newFolder("exit-dedupe");
        var anrSummary = new ProcessStateSummary(
                1, "sess-anr-1", 1001, "1.0.0", "prod").encode();
        var nativeSummary = new ProcessStateSummary(
                1, "sess-native-2", 1002, "1.0.0", "prod").encode();
        var freshNativeSummary = new ProcessStateSummary(
                1, "sess-native-3", 1003, "1.0.0", "prod").encode();

        var records = List.of(
                new ExitRecord(
                        1001,
                        ObserveExitInfoCollector.REASON_ANR,
                        0,
                        100,
                        1_700_000_001_000L,
                        "games.cafecito.demo",
                        "Input dispatching timed out",
                        anrSummary,
                        () -> new ByteArrayInputStream("ANR trace".getBytes(StandardCharsets.UTF_8))),
                new ExitRecord(
                        1002,
                        ObserveExitInfoCollector.REASON_CRASH_NATIVE,
                        11,
                        100,
                        1_700_000_002_000L,
                        "games.cafecito.demo",
                        "SIGSEGV",
                        nativeSummary,
                        () -> new ByteArrayInputStream(new byte[] {1, 2, 3, 4})),
                new ExitRecord(
                        1003,
                        ObserveExitInfoCollector.REASON_SIGNALED,
                        9,
                        100,
                        1_700_000_003_000L,
                        "games.cafecito.demo",
                        "killed by signal 9",
                        freshNativeSummary,
                        () -> new ByteArrayInputStream(new byte[] {9, 8, 7})),
                new ExitRecord(
                        1004,
                        1, // REASON_EXIT_SELF -> ignored
                        0,
                        100,
                        1_700_000_004_000L,
                        "games.cafecito.demo",
                        "normal exit",
                        new byte[0],
                        null));

        // Known keys simulate an already persisted V1 ANR and an already persisted C++ native crash.
        var knownKeys = Set.of("anr:sess-anr-1:1001", "native:sess-native-2:1002");
        var metadata = new ObserveAndroidMetadata(
                "Android", "15", 35, "arm64-v8a", List.of("arm64-v8a", "x86_64"),
                "Google", "Pixel 9", "google", "fp", 0L, 0L, 8, 2000,
                "games.cafecito.demo", "1.0.0", 1L);

        var firstPass = ObserveExitInfoCollector.collectExitRecords(
                records, recoveryDir, knownKeys, metadata);

        assertEquals(1, firstPass.written().size());
        assertEquals(2, firstPass.deduplicatedKeys().size());
        assertEquals(1, firstPass.ignoredCount());
        assertEquals(Kind.ANDROID_NATIVE_EXIT, firstPass.written().get(0).kind());
        assertEquals("sess-native-3", firstPass.written().get(0).frozenSession().sessionId());

        // Re-running collection against the same recoveryDirectory deduplicates the newly written file too.
        var secondPass = ObserveExitInfoCollector.collectExitRecords(
                records, recoveryDir, knownKeys, metadata);
        assertEquals(0, secondPass.written().size());
        assertEquals(3, secondPass.deduplicatedKeys().size());
        assertEquals(1, secondPass.ignoredCount());
    }

    @Test
    public void capsTraceInputStreamAtOneMiBAndFlagsTruncation() throws IOException {
        var recoveryDir = temporaryFolder.newFolder("trace-cap");
        var oversizedTrace = new byte[ObserveExitInfoCollector.MAX_TRACE_BYTES + 4_096];
        for (int index = 0; index < oversizedTrace.length; index++) {
            oversizedTrace[index] = (byte) (index & 0x7F);
        }

        var record = new ExitRecord(
                5555,
                ObserveExitInfoCollector.REASON_ANR,
                0,
                100,
                1_700_000_050_000L,
                "games.cafecito.demo",
                "Main thread ANR",
                new ProcessStateSummary(1, "sess-big-trace", 5555, "1.0.0", "prod").encode(),
                () -> new ByteArrayInputStream(oversizedTrace));

        var result = ObserveExitInfoCollector.collectExitRecords(
                List.of(record), recoveryDir, Set.of(), null);

        assertEquals(1, result.written().size());
        var evidence = result.written().get(0);
        assertEquals(ObserveExitInfoCollector.MAX_TRACE_BYTES, evidence.rawAttachmentBytes().length);
        assertTrue(evidence.detail() instanceof ExitInfoDetail);
        assertTrue(((ExitInfoDetail) evidence.detail()).traceTruncated());

        var smallResult = ObserveExitInfoCollector.readBoundedTrace(
                () -> new ByteArrayInputStream("small".getBytes(StandardCharsets.UTF_8)), 64);
        assertEquals(5, smallResult.bytes().length);
        assertFalse(smallResult.truncated());
    }
}
