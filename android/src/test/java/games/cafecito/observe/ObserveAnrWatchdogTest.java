// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import games.cafecito.observe.ObserveRecoveryArtifact.AnrDetail;
import games.cafecito.observe.ObserveRecoveryArtifact.FrozenSession;
import games.cafecito.observe.ObserveRecoveryArtifact.Kind;
import games.cafecito.observe.ObserveRecoveryArtifact.RecoveryEvidence;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Queue;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

public final class ObserveAnrWatchdogTest {
    @Rule
    public final TemporaryFolder temporaryFolder = new TemporaryFolder();

    private static final class FakeClock implements ObserveAnrWatchdog.Clock {
        private final AtomicLong monotonicMs = new AtomicLong(1_000L);
        private final AtomicLong epochMs = new AtomicLong(1_700_000_000_000L);

        void advance(long deltaMs) {
            monotonicMs.addAndGet(deltaMs);
            epochMs.addAndGet(deltaMs);
        }

        @Override
        public long monotonicMillis() {
            return monotonicMs.get();
        }

        @Override
        public long epochMillis() {
            return epochMs.get();
        }

        @Override
        public void sleepMillis(long durationMillis) {
            advance(durationMillis);
        }
    }

    private static Map<Thread, StackTraceElement[]> sampleThreads() {
        var mainThread = new Thread(() -> {}, "main");
        var workerThread = new Thread(() -> {}, "AudioWorker");
        var traces = new LinkedHashMap<Thread, StackTraceElement[]>();
        traces.put(
                mainThread,
                new StackTraceElement[] {
                    new StackTraceElement(
                            "games.cafecito.demo.SceneLoader",
                            "loadBlocking",
                            "SceneLoader.java",
                            88)
                });
        traces.put(
                workerThread,
                new StackTraceElement[] {
                    new StackTraceElement(
                            "games.cafecito.demo.AudioMixer", "mix", "AudioMixer.java", 42)
                });
        return traces;
    }

    @Test
    public void stallTriggersExactlyOnceUntilMainThreadRecovers() throws IOException {
        var recoveryDir = temporaryFolder.newFolder("anr");
        var clock = new FakeClock();
        Queue<Runnable> mainQueue = new ArrayDeque<>();
        var detected = new ArrayList<RecoveryEvidence>();
        var session = new FrozenSession(
                "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
                1_700_000_000.0,
                "game",
                "",
                "prod",
                "1.0.0",
                "",
                "Android",
                "15",
                "arm64-v8a",
                "Pixel",
                "9001");

        var watchdog = new ObserveAnrWatchdog(
                new ObserveAnrWatchdog.Config(5_000L, false),
                recoveryDir,
                mainQueue::add,
                clock,
                () -> false,
                ObserveAnrWatchdogTest::sampleThreads,
                () -> session,
                detected::add);

        // First poll posts heartbeat tick onto main looper.
        assertFalse(watchdog.pollOnce());
        assertEquals(1, mainQueue.size());

        // Advance below threshold: no ANR yet.
        clock.advance(4_999L);
        assertFalse(watchdog.pollOnce());
        assertEquals(0, detected.size());

        // Cross threshold: emits exactly one ANR.
        clock.advance(1L);
        assertTrue(watchdog.pollOnce());
        assertEquals(1, detected.size());

        // Subsequent polls during the same continuous stall do NOT emit duplicates.
        clock.advance(10_000L);
        assertFalse(watchdog.pollOnce());
        clock.advance(20_000L);
        assertFalse(watchdog.pollOnce());
        assertEquals(1, detected.size());

        var evidence = detected.get(0);
        assertEquals(Kind.ANDROID_ANR, evidence.kind());
        assertEquals("anr:aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee:9001", evidence.dedupeKey());
        assertEquals(1, evidence.threads().size());
        assertEquals("main", evidence.threads().get(0).name());
        assertTrue(evidence.detail() instanceof AnrDetail);
        assertFalse(((AnrDetail) evidence.detail()).threadDumpAttached());

        try (var files = Files.list(recoveryDir.toPath())) {
            assertEquals(1L, files.count());
        }

        // Main thread finally runs the stalled heartbeat, then stalls a second time.
        mainQueue.poll().run();
        assertFalse(watchdog.pollOnce());
        clock.advance(5_000L);
        assertTrue(watchdog.pollOnce());
        assertEquals(2, detected.size());
    }

    @Test
    public void debuggerAttachmentSuppressesAnrDetection() {
        var clock = new FakeClock();
        Queue<Runnable> mainQueue = new ArrayDeque<>();
        var debuggerAttached = new AtomicBoolean(true);
        var detected = new ArrayList<RecoveryEvidence>();

        var watchdog = new ObserveAnrWatchdog(
                new ObserveAnrWatchdog.Config(1_000L, false),
                null,
                mainQueue::add,
                clock,
                debuggerAttached::get,
                ObserveAnrWatchdogTest::sampleThreads,
                () -> FrozenSession.EMPTY,
                detected::add);

        assertFalse(watchdog.pollOnce());
        clock.advance(10_000L);
        assertFalse(watchdog.pollOnce());
        assertTrue(detected.isEmpty());
        assertTrue(mainQueue.isEmpty());

        // Once debugger detaches, a genuine stall is detected cleanly.
        debuggerAttached.set(false);
        assertFalse(watchdog.pollOnce());
        clock.advance(1_000L);
        assertTrue(watchdog.pollOnce());
        assertEquals(1, detected.size());
    }

    @Test
    public void pauseStopAndResumeResetStallTimer() {
        var clock = new FakeClock();
        Queue<Runnable> mainQueue = new ArrayDeque<>();
        var detected = new ArrayList<RecoveryEvidence>();

        var watchdog = new ObserveAnrWatchdog(
                new ObserveAnrWatchdog.Config(5_000L, false),
                null,
                mainQueue::add,
                clock,
                () -> false,
                ObserveAnrWatchdogTest::sampleThreads,
                () -> FrozenSession.EMPTY,
                detected::add);

        // Start a pending tick and advance 4 seconds.
        assertFalse(watchdog.pollOnce());
        clock.advance(4_000L);

        // App backgrounds (pause + stop) for 60 seconds; must never fire ANR.
        watchdog.onMainPause();
        assertTrue(watchdog.isPaused());
        clock.advance(30_000L);
        assertFalse(watchdog.pollOnce());
        watchdog.onMainStop();
        clock.advance(30_000L);
        assertFalse(watchdog.pollOnce());
        assertTrue(detected.isEmpty());

        // Resume resets timer: 4 seconds after resume still must NOT fire.
        watchdog.onMainResume();
        assertFalse(watchdog.isPaused());
        assertFalse(watchdog.pollOnce());
        clock.advance(4_000L);
        assertFalse(watchdog.pollOnce());
        assertTrue(detected.isEmpty());

        // Crossing full 5 seconds after resume fires cleanly.
        clock.advance(1_000L);
        assertTrue(watchdog.pollOnce());
        assertEquals(1, detected.size());
    }

    @Test
    public void attachThreadDumpIncludesAllBoundedThreads() {
        var clock = new FakeClock();
        Queue<Runnable> mainQueue = new ArrayDeque<>();
        var detected = new ArrayList<RecoveryEvidence>();

        var watchdog = new ObserveAnrWatchdog(
                new ObserveAnrWatchdog.Config(500L, true),
                null,
                mainQueue::add,
                clock,
                () -> false,
                ObserveAnrWatchdogTest::sampleThreads,
                () -> FrozenSession.EMPTY,
                detected::add);

        assertFalse(watchdog.pollOnce());
        clock.advance(500L);
        assertTrue(watchdog.pollOnce());
        assertEquals(1, detected.size());

        var evidence = detected.get(0);
        assertEquals(2, evidence.threads().size());
        assertEquals("main", evidence.threads().get(0).name());
        assertTrue(evidence.threads().get(0).crashed());
        assertEquals("AudioWorker", evidence.threads().get(1).name());
        assertFalse(evidence.threads().get(1).crashed());
        assertTrue(((AnrDetail) evidence.detail()).threadDumpAttached());
    }
}
