// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import android.os.Debug;
import android.os.Handler;
import android.os.Looper;
import games.cafecito.observe.ObserveRecoveryArtifact.AnrDetail;
import games.cafecito.observe.ObserveRecoveryArtifact.ExceptionEntry;
import games.cafecito.observe.ObserveRecoveryArtifact.FrozenSession;
import games.cafecito.observe.ObserveRecoveryArtifact.Kind;
import games.cafecito.observe.ObserveRecoveryArtifact.RecoveryEvidence;
import games.cafecito.observe.ObserveRecoveryArtifact.StackFrame;
import games.cafecito.observe.ObserveRecoveryArtifact.ThreadDump;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.function.Supplier;

/**
 * V1 main-looper ANR watchdog supporting Android API 24 through 36.
 *
 * <p>The watchdog posts periodic heartbeat pings onto the Android main looper, suppresses reports
 * when a debugger is attached, pauses across background transitions ({@link #onMainPause()} and
 * {@link #onMainStop()}), resets on {@link #onMainResume()}, and emits at most one durable
 * recovery artifact per continuous stall.
 *
 * <p>Thread affinity: lifecycle methods ({@link #start()}, {@link #stop()},
 * {@link #onMainPause()}, {@link #onMainStop()}, {@link #onMainResume()}) are thread-safe.
 * Failure behavior: never performs network I/O or invokes Godot objects.
 */
public final class ObserveAnrWatchdog {
    public static final long DEFAULT_ANR_TIMEOUT_MS = 5_000L;
    public static final long MIN_ANR_TIMEOUT_MS = 10L;
    public static final long MAX_ANR_TIMEOUT_MS = 300_000L;
    public static final String MECHANISM_TYPE = "AndroidAnrWatchdog";
    public static final String DETECTOR_SOURCE_WATCHDOG = "watchdog";

    /**
     * Immutable watchdog configuration.
     */
    public record Config(long anrTimeoutMs, boolean attachThreadDump) {
        public Config {
            if (anrTimeoutMs < MIN_ANR_TIMEOUT_MS || anrTimeoutMs > MAX_ANR_TIMEOUT_MS) {
                throw new IllegalArgumentException(
                        "anrTimeoutMs must be in ["
                                + MIN_ANR_TIMEOUT_MS
                                + ", "
                                + MAX_ANR_TIMEOUT_MS
                                + "], got "
                                + anrTimeoutMs);
            }
        }

        /**
         * Returns the default watchdog configuration (5,000 ms timeout, thread dump disabled).
         */
        public static Config defaults() {
            return new Config(DEFAULT_ANR_TIMEOUT_MS, false);
        }
    }

    /**
     * Abstraction for posting a heartbeat task to the Android main looper.
     */
    @FunctionalInterface
    public interface MainThreadPoster {
        boolean post(Runnable task);
    }

    /**
     * Injectable clock and sleep primitive enabling deterministic unit tests.
     */
    public interface Clock {
        long monotonicMillis();

        long epochMillis();

        void sleepMillis(long durationMillis) throws InterruptedException;

        /**
         * Returns the production system clock backed by monotonic {@link System#nanoTime()} and
         * {@link System#currentTimeMillis()}.
         */
        static Clock system() {
            return new Clock() {
                @Override
                public long monotonicMillis() {
                    return System.nanoTime() / 1_000_000L;
                }

                @Override
                public long epochMillis() {
                    return System.currentTimeMillis();
                }

                @Override
                public void sleepMillis(long durationMillis) throws InterruptedException {
                    Thread.sleep(durationMillis);
                }
            };
        }
    }

    private final Config config;
    private final File recoveryDirectory;
    private final MainThreadPoster mainThreadPoster;
    private final Clock clock;
    private final BooleanSupplier debuggerAttachedCheck;
    private final Supplier<Map<Thread, StackTraceElement[]>> threadDumpSupplier;
    private final Supplier<FrozenSession> frozenSessionSupplier;
    private final Consumer<RecoveryEvidence> onAnrDetected;

    private final Object stateLock = new Object();
    private final AtomicBoolean running = new AtomicBoolean(false);
    private boolean paused = false;
    private long tickSequence = 0L;
    private long pendingTickId = 0L;
    private long pendingTickStartMs = 0L;
    private boolean stallReportedForPendingTick = false;
    private Thread watchdogThread;

    /**
     * Constructs an ANR watchdog with injectable collaborators for runtime or unit testing.
     */
    public ObserveAnrWatchdog(
            Config config,
            File recoveryDirectory,
            MainThreadPoster mainThreadPoster,
            Clock clock,
            BooleanSupplier debuggerAttachedCheck,
            Supplier<Map<Thread, StackTraceElement[]>> threadDumpSupplier,
            Supplier<FrozenSession> frozenSessionSupplier,
            Consumer<RecoveryEvidence> onAnrDetected) {
        this.config = Objects.requireNonNull(config, "config must not be null");
        this.recoveryDirectory = recoveryDirectory;
        this.mainThreadPoster =
                Objects.requireNonNull(mainThreadPoster, "mainThreadPoster must not be null");
        this.clock = clock == null ? Clock.system() : clock;
        this.debuggerAttachedCheck = debuggerAttachedCheck == null
                ? ObserveAnrWatchdog::isAndroidDebuggerAttached
                : debuggerAttachedCheck;
        this.threadDumpSupplier =
                threadDumpSupplier == null ? Thread::getAllStackTraces : threadDumpSupplier;
        this.frozenSessionSupplier = frozenSessionSupplier == null
                ? () -> FrozenSession.EMPTY
                : frozenSessionSupplier;
        this.onAnrDetected = onAnrDetected;
    }

    /**
     * Creates a production Android watchdog wired to the Android main looper and debugger APIs.
     */
    public static ObserveAnrWatchdog createForAndroid(
            Config config,
            File recoveryDirectory,
            Supplier<FrozenSession> frozenSessionSupplier,
            Consumer<RecoveryEvidence> onAnrDetected) {
        var mainHandler = new Handler(Looper.getMainLooper());
        return new ObserveAnrWatchdog(
                config,
                recoveryDirectory,
                mainHandler::post,
                Clock.system(),
                ObserveAnrWatchdog::isAndroidDebuggerAttached,
                Thread::getAllStackTraces,
                frozenSessionSupplier,
                onAnrDetected);
    }

    /**
     * Starts the background watchdog daemon thread if not already running.
     */
    public void start() {
        synchronized (stateLock) {
            if (!running.compareAndSet(false, true)) {
                return;
            }
            var worker = new Thread(this::runLoop, "Observe-ANR-Watchdog");
            worker.setDaemon(true);
            watchdogThread = worker;
            worker.start();
        }
    }

    /**
     * Stops the watchdog thread and clears any pending stall window.
     */
    public void stop() {
        Thread worker;
        synchronized (stateLock) {
            running.set(false);
            resetPendingTickLocked();
            worker = watchdogThread;
            watchdogThread = null;
        }
        if (worker != null) {
            worker.interrupt();
        }
    }

    /**
     * Pauses ANR detection when the host Activity leaves the foreground.
     */
    public void onMainPause() {
        synchronized (stateLock) {
            paused = true;
            resetPendingTickLocked();
        }
    }

    /**
     * Pauses ANR detection when the host Activity stops.
     */
    public void onMainStop() {
        synchronized (stateLock) {
            paused = true;
            resetPendingTickLocked();
        }
    }

    /**
     * Resumes ANR detection and resets the stall timer cleanly when the Activity returns to the
     * foreground.
     */
    public void onMainResume() {
        synchronized (stateLock) {
            paused = false;
            resetPendingTickLocked();
        }
    }

    /**
     * Returns whether monitoring is currently paused due to background lifecycle transitions.
     */
    public boolean isPaused() {
        synchronized (stateLock) {
            return paused;
        }
    }

    /**
     * Executes a single deterministic watchdog poll cycle.
     *
     * <p>Returns {@code true} when this poll emitted a new ANR recovery artifact, or {@code false}
     * otherwise.
     */
    public boolean pollOnce() {
        if (safeDebuggerAttached()) {
            synchronized (stateLock) {
                resetPendingTickLocked();
            }
            return false;
        }

        long nowMs = clock.monotonicMillis();
        long postedTickId = 0L;
        long stallDurationMs = -1L;

        synchronized (stateLock) {
            if (paused) {
                resetPendingTickLocked();
                return false;
            }
            if (pendingTickId == 0L) {
                tickSequence++;
                pendingTickId = tickSequence;
                pendingTickStartMs = nowMs;
                stallReportedForPendingTick = false;
                postedTickId = pendingTickId;
            } else {
                long elapsed = Math.max(0L, nowMs - pendingTickStartMs);
                if (elapsed >= config.anrTimeoutMs() && !stallReportedForPendingTick) {
                    stallReportedForPendingTick = true;
                    stallDurationMs = elapsed;
                }
            }
        }

        if (postedTickId != 0L) {
            final long expectedTick = postedTickId;
            boolean accepted = false;
            try {
                accepted = mainThreadPoster.post(() -> acknowledgeTick(expectedTick));
            } catch (RuntimeException ignored) {
                accepted = false;
            }
            if (!accepted) {
                synchronized (stateLock) {
                    if (pendingTickId == expectedTick) {
                        resetPendingTickLocked();
                    }
                }
            }
            return false;
        }

        if (stallDurationMs >= 0L) {
            emitAnrEvidence(stallDurationMs);
            return true;
        }
        return false;
    }

    private void runLoop() {
        long pollIntervalMs = Math.max(10L, Math.min(config.anrTimeoutMs() / 4L, 500L));
        while (running.get()) {
            try {
                pollOnce();
                clock.sleepMillis(pollIntervalMs);
            } catch (InterruptedException ignored) {
                if (!running.get()) {
                    Thread.currentThread().interrupt();
                    break;
                }
            }
        }
    }

    private void acknowledgeTick(long completedTickId) {
        synchronized (stateLock) {
            if (pendingTickId == completedTickId) {
                resetPendingTickLocked();
            }
        }
    }

    private void resetPendingTickLocked() {
        pendingTickId = 0L;
        pendingTickStartMs = 0L;
        stallReportedForPendingTick = false;
    }

    private void emitAnrEvidence(long stallDurationMs) {
        var session = safeFrozenSession();
        var recoveryId = ObserveRecoveryArtifact.generateUuidV4();
        var eventId = ObserveRecoveryArtifact.generateEventIdHex();
        var dedupeKey = buildAnrDedupeKey(session, recoveryId);
        var timestampSeconds = clock.epochMillis() / 1000.0;

        var threads = collectThreadDumps();
        var mainFrames = findMainThreadFrames(threads);
        var message = "Application Not Responding: main thread blocked for at least "
                + stallDurationMs
                + " ms";

        var exception = new ExceptionEntry(
                "ApplicationNotResponding",
                message,
                "games.cafecito.observe",
                MECHANISM_TYPE,
                false,
                mainFrames);

        var detail = new AnrDetail(
                stallDurationMs,
                config.attachThreadDump(),
                DETECTOR_SOURCE_WATCHDOG);

        var evidence = new RecoveryEvidence(
                ObserveRecoveryArtifact.SCHEMA_VERSION,
                recoveryId,
                eventId,
                dedupeKey,
                Kind.ANDROID_ANR,
                timestampSeconds,
                "ApplicationNotResponding",
                message,
                MECHANISM_TYPE,
                true,
                session,
                List.of(exception),
                threads,
                detail,
                "",
                "",
                new byte[0]);

        if (recoveryDirectory != null) {
            try {
                ObserveRecoveryArtifact.writeAtomically(recoveryDirectory, evidence);
            } catch (IOException | RuntimeException ignored) {
                // Best-effort durable persistence without disturbing the host process.
            }
        }
        if (onAnrDetected != null) {
            onAnrDetected.accept(evidence);
        }
    }

    private List<ThreadDump> collectThreadDumps() {
        Map<Thread, StackTraceElement[]> traces;
        try {
            traces = threadDumpSupplier.get();
        } catch (RuntimeException ignored) {
            traces = Map.of();
        }
        if (traces == null || traces.isEmpty()) {
            return List.of();
        }

        var entries = new ArrayList<>(traces.entrySet());
        entries.sort(Comparator.comparing(
                entry -> !isMainThread(entry.getKey())));

        var dumps = new ArrayList<ThreadDump>();
        for (var entry : entries) {
            var thread = entry.getKey();
            if (thread == null) {
                continue;
            }
            boolean isMain = isMainThread(thread);
            if (!config.attachThreadDump() && !isMain) {
                continue;
            }
            if (dumps.size() >= ObserveRecoveryArtifact.MAX_THREADS_IN_DUMP) {
                break;
            }

            var rawFrames = entry.getValue();
            var frames = new ArrayList<StackFrame>();
            if (rawFrames != null) {
                int limit = Math.min(rawFrames.length, ObserveRecoveryArtifact.MAX_FRAMES_PER_THREAD);
                for (int index = 0; index < limit; index++) {
                    if (rawFrames[index] != null) {
                        frames.add(StackFrame.fromStackTraceElement(rawFrames[index]));
                    }
                }
            }

            dumps.add(new ThreadDump(
                    readThreadId(thread),
                    thread.getName(),
                    thread.getState().name(),
                    isMain,
                    isMain,
                    frames));
        }
        return dumps;
    }

    private static List<StackFrame> findMainThreadFrames(List<ThreadDump> threads) {
        for (var thread : threads) {
            if (thread.crashed() || "main".equals(thread.name())) {
                return thread.frames();
            }
        }
        return List.of();
    }

    private static boolean isMainThread(Thread thread) {
        if (thread == null) {
            return false;
        }
        if ("main".equals(thread.getName())) {
            return true;
        }
        try {
            var mainLooper = Looper.getMainLooper();
            return mainLooper != null && mainLooper.getThread() == thread;
        } catch (RuntimeException ignored) {
            return false;
        }
    }

    private boolean safeDebuggerAttached() {
        try {
            return debuggerAttachedCheck.getAsBoolean();
        } catch (RuntimeException ignored) {
            return false;
        }
    }

    private FrozenSession safeFrozenSession() {
        try {
            var session = frozenSessionSupplier.get();
            return session == null ? FrozenSession.EMPTY : session;
        } catch (RuntimeException ignored) {
            return FrozenSession.EMPTY;
        }
    }

    private static boolean isAndroidDebuggerAttached() {
        try {
            return Debug.isDebuggerConnected() || Debug.waitingForDebugger();
        } catch (RuntimeException ignored) {
            return false;
        }
    }

    @SuppressWarnings("deprecation")
    private static long readThreadId(Thread thread) {
        return thread.getId();
    }

    /**
     * Computes the shared deduplication key used to correlate V1 ANR watchdog artifacts with
     * Android API 30+ {@code ApplicationExitInfo.REASON_ANR} records.
     */
    public static String buildAnrDedupeKey(FrozenSession session, String fallbackId) {
        if (session != null && !session.sessionId().isEmpty() && !session.processId().isEmpty()) {
            return "anr:" + session.sessionId() + ":" + session.processId();
        }
        return "anr:" + ObserveRecoveryArtifact.sanitizeToken(fallbackId);
    }
}
