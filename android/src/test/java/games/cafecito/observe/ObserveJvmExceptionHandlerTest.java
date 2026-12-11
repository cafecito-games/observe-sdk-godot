// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertSame;
import static org.junit.Assert.assertTrue;

import games.cafecito.observe.ObserveRecoveryArtifact.FrozenSession;
import games.cafecito.observe.ObserveRecoveryArtifact.JvmExceptionDetail;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

public final class ObserveJvmExceptionHandlerTest {
    @Rule
    public final TemporaryFolder temporaryFolder = new TemporaryFolder();

    @Test
    public void chainsToPreviousHandlerAndWritesAtomicEvidenceFile() throws IOException {
        var recoveryDir = temporaryFolder.newFolder("recovery");
        var chainedThread = new AtomicReference<Thread>();
        var chainedThrowable = new AtomicReference<Throwable>();
        var writtenFiles = new ArrayList<File>();

        Thread.UncaughtExceptionHandler previous = (thread, throwable) -> {
            chainedThread.set(thread);
            chainedThrowable.set(throwable);
        };

        var session = new FrozenSession(
                "11111111-2222-4333-8444-555555555555",
                1700000000.0,
                "game-client",
                "android-node",
                "production",
                "1.2.3",
                "42",
                "Android",
                "15",
                "arm64-v8a",
                "Pixel 9",
                "4321");

        var handler = new ObserveJvmExceptionHandler(
                recoveryDir,
                () -> session,
                () -> 1_700_000_123_456L,
                writtenFiles::add,
                previous);

        var rootCause = new IllegalStateException("root failure");
        var topLevel = new RuntimeException("top crash", rootCause);
        var crashingThread = new Thread(() -> {}, "GameWorker");

        handler.uncaughtException(crashingThread, topLevel);

        assertSame(crashingThread, chainedThread.get());
        assertSame(topLevel, chainedThrowable.get());
        assertEquals(1, writtenFiles.size());

        var artifactFile = writtenFiles.get(0);
        assertTrue(artifactFile.isFile());
        assertTrue(artifactFile.getName().endsWith(ObserveRecoveryArtifact.ARTIFACT_FILE_SUFFIX));

        // Verify no orphan temp files remain in the recovery directory.
        try (var entries = Files.list(recoveryDir.toPath())) {
            List<String> names = entries.map(path -> path.getFileName().toString()).toList();
            assertEquals(1, names.size());
            assertFalse(names.get(0).startsWith(".tmp-"));
        }

        var json = new String(Files.readAllBytes(artifactFile.toPath()), StandardCharsets.UTF_8);
        assertTrue(json.contains("\"kind\":\"android_jvm_exception\""));
        assertTrue(json.contains("\"mechanism_type\":\"UncaughtExceptionHandler\""));
        assertTrue(json.contains("\"session_id\":\"11111111-2222-4333-8444-555555555555\""));
        assertTrue(json.contains("\"type\":\"java.lang.RuntimeException\""));
        assertTrue(json.contains("\"type\":\"java.lang.IllegalStateException\""));
        assertTrue(json.contains("\"value\":\"top crash\""));
        assertTrue(json.contains("\"value\":\"root failure\""));
    }

    @Test
    public void boundsCauseChainAtEightAndStackFramesAtTwoHundredFiftySix() throws IOException {
        var recoveryDir = temporaryFolder.newFolder("bounded");
        var handler = new ObserveJvmExceptionHandler(
                recoveryDir,
                () -> FrozenSession.EMPTY,
                () -> 1_700_000_000_000L,
                null,
                null);

        // Build a 12-deep cause chain where each throwable has 320 stack frames.
        var bigStack = new StackTraceElement[320];
        for (int index = 0; index < bigStack.length; index++) {
            bigStack[index] = new StackTraceElement(
                    "games.cafecito.demo.Gameplay",
                    "step" + index,
                    "Gameplay.java",
                    index + 1);
        }

        Throwable chain = null;
        for (int depth = 11; depth >= 0; depth--) {
            var current = new RuntimeException("cause-" + depth, chain);
            current.setStackTrace(bigStack);
            chain = current;
        }

        var evidence = handler.buildEvidence(Thread.currentThread(), chain);
        assertEquals(ObserveRecoveryArtifact.MAX_CAUSE_CHAIN_DEPTH, evidence.exceptions().size());
        for (var entry : evidence.exceptions()) {
            assertEquals(ObserveRecoveryArtifact.MAX_FRAMES_PER_EXCEPTION, entry.frames().size());
            assertTrue(entry.frames().get(0).inApp());
        }

        assertTrue(evidence.detail() instanceof JvmExceptionDetail);
        var detail = (JvmExceptionDetail) evidence.detail();
        assertEquals(4, detail.droppedCauseCount());
        assertEquals(8 * (320 - 256), detail.droppedFrameCount());
        assertNotNull(ObserveRecoveryArtifact.toJson(evidence));
    }

    @Test
    public void stillChainsToPreviousHandlerEvenWhenPersistenceFails() throws IOException {
        // Point recoveryDirectory at a regular file so Files.createDirectories fails with IOException.
        var blockingFile = temporaryFolder.newFile("not-a-dir");
        var previousInvoked = new AtomicReference<>(Boolean.FALSE);

        var handler = new ObserveJvmExceptionHandler(
                blockingFile,
                () -> FrozenSession.EMPTY,
                () -> 1_700_000_000_000L,
                null,
                (thread, throwable) -> previousInvoked.set(Boolean.TRUE));

        handler.uncaughtException(Thread.currentThread(), new IllegalArgumentException("boom"));
        assertEquals(Boolean.TRUE, previousInvoked.get());
    }
}
