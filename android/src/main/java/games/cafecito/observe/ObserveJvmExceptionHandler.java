// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import games.cafecito.observe.ObserveRecoveryArtifact.ExceptionEntry;
import games.cafecito.observe.ObserveRecoveryArtifact.FrozenSession;
import games.cafecito.observe.ObserveRecoveryArtifact.JvmExceptionDetail;
import games.cafecito.observe.ObserveRecoveryArtifact.Kind;
import games.cafecito.observe.ObserveRecoveryArtifact.RecoveryEvidence;
import games.cafecito.observe.ObserveRecoveryArtifact.StackFrame;
import games.cafecito.observe.ObserveRecoveryArtifact.ThreadDump;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Consumer;
import java.util.function.LongSupplier;
import java.util.function.Supplier;

/**
 * Uncaught JVM exception handler that records bounded atomic recovery evidence and strictly chains
 * to the previously registered {@link Thread.UncaughtExceptionHandler}.
 *
 * <p>Fatal-context safety: installs once, protects against recursive faults, performs zero HTTP
 * I/O, invokes zero Godot objects, and always forwards to the previous handler in a {@code finally}
 * block.
 */
public final class ObserveJvmExceptionHandler implements Thread.UncaughtExceptionHandler {
    public static final String MECHANISM_TYPE = "UncaughtExceptionHandler";

    private static final Object INSTALL_LOCK = new Object();
    private static volatile ObserveJvmExceptionHandler activeHandler;

    private final File recoveryDirectory;
    private final Supplier<FrozenSession> frozenSessionSupplier;
    private final LongSupplier epochMillisClock;
    private final Consumer<File> onArtifactWritten;
    private final Thread.UncaughtExceptionHandler previousHandler;
    private final AtomicBoolean handlingCrash = new AtomicBoolean(false);

    /**
     * Creates a handler bound to the provided recovery directory and previous handler.
     *
     * <p>Thread affinity: safe to construct from any thread.
     * Ownership: copies supplier references only; writes new files beneath
     * {@code recoveryDirectory}.
     */
    public ObserveJvmExceptionHandler(
            File recoveryDirectory,
            Supplier<FrozenSession> frozenSessionSupplier,
            LongSupplier epochMillisClock,
            Consumer<File> onArtifactWritten,
            Thread.UncaughtExceptionHandler previousHandler) {
        this.recoveryDirectory =
                Objects.requireNonNull(recoveryDirectory, "recoveryDirectory must not be null");
        this.frozenSessionSupplier = frozenSessionSupplier == null
                ? () -> FrozenSession.EMPTY
                : frozenSessionSupplier;
        this.epochMillisClock = epochMillisClock == null
                ? System::currentTimeMillis
                : epochMillisClock;
        this.onArtifactWritten = onArtifactWritten;
        this.previousHandler = previousHandler;
    }

    /**
     * Installs the default uncaught exception handler at most once, capturing and chaining to the
     * currently registered system or application handler.
     *
     * <p>Thread affinity: safe to call from any thread; synchronized internally.
     * Ownership: returns the active installed handler instance.
     */
    public static ObserveJvmExceptionHandler installOnce(
            File recoveryDirectory,
            Supplier<FrozenSession> frozenSessionSupplier,
            LongSupplier epochMillisClock,
            Consumer<File> onArtifactWritten) {
        synchronized (INSTALL_LOCK) {
            if (activeHandler != null) {
                return activeHandler;
            }
            var previous = Thread.getDefaultUncaughtExceptionHandler();
            if (previous instanceof ObserveJvmExceptionHandler existing) {
                activeHandler = existing;
                return existing;
            }
            var handler = new ObserveJvmExceptionHandler(
                    recoveryDirectory,
                    frozenSessionSupplier,
                    epochMillisClock,
                    onArtifactWritten,
                    previous);
            Thread.setDefaultUncaughtExceptionHandler(handler);
            activeHandler = handler;
            return handler;
        }
    }

    /**
     * Restores the previously installed default uncaught exception handler when this handler is
     * currently active.
     */
    public static void uninstall() {
        synchronized (INSTALL_LOCK) {
            var current = activeHandler;
            if (current == null) {
                return;
            }
            if (Thread.getDefaultUncaughtExceptionHandler() == current) {
                Thread.setDefaultUncaughtExceptionHandler(current.previousHandler);
            }
            activeHandler = null;
        }
    }

    /**
     * Returns the previously registered handler chained after Observe persistence completes.
     */
    public Thread.UncaughtExceptionHandler getPreviousHandler() {
        return previousHandler;
    }

    /**
     * Records bounded recovery evidence for an uncaught JVM exception and chains unconditionally to
     * the previous handler.
     *
     * <p>Thread affinity: invoked by the JVM on whichever thread terminated with an uncaught
     * throwable.
     * Failure behavior: swallows local persistence errors so chaining to the previous handler is
     * never interrupted.
     */
    @Override
    public void uncaughtException(Thread thread, Throwable throwable) {
        try {
            if (throwable != null && handlingCrash.compareAndSet(false, true)) {
                try {
                    var evidence = buildEvidence(thread, throwable);
                    var writtenPath =
                            ObserveRecoveryArtifact.writeAtomically(recoveryDirectory, evidence);
                    if (onArtifactWritten != null) {
                        onArtifactWritten.accept(writtenPath);
                    }
                } catch (IOException | RuntimeException ignored) {
                    // Never block or replace the chained system crash handler.
                } finally {
                    handlingCrash.set(false);
                }
            }
        } finally {
            if (previousHandler != null && previousHandler != this) {
                previousHandler.uncaughtException(thread, throwable);
            }
        }
    }

    /**
     * Builds a bounded immutable {@link RecoveryEvidence} record from the crashing thread and
     * throwable cause chain.
     */
    public RecoveryEvidence buildEvidence(Thread thread, Throwable throwable) {
        Objects.requireNonNull(throwable, "throwable must not be null");

        var visited = Collections.newSetFromMap(new IdentityHashMap<Throwable, Boolean>());
        var exceptions = new ArrayList<ExceptionEntry>(ObserveRecoveryArtifact.MAX_CAUSE_CHAIN_DEPTH);
        var droppedCauses = 0;
        var droppedFrames = 0;

        Throwable cursor = throwable;
        while (cursor != null && visited.add(cursor)) {
            if (exceptions.size() >= ObserveRecoveryArtifact.MAX_CAUSE_CHAIN_DEPTH) {
                droppedCauses++;
                cursor = cursor.getCause();
                continue;
            }

            var rawFrames = cursor.getStackTrace();
            var frames = new ArrayList<StackFrame>();
            if (rawFrames != null) {
                int limit = Math.min(
                        rawFrames.length, ObserveRecoveryArtifact.MAX_FRAMES_PER_EXCEPTION);
                if (rawFrames.length > limit) {
                    droppedFrames += rawFrames.length - limit;
                }
                for (int index = 0; index < limit; index++) {
                    if (rawFrames[index] != null) {
                        frames.add(StackFrame.fromStackTraceElement(rawFrames[index]));
                    }
                }
            }

            var exceptionClass = cursor.getClass();
            var packageObj = exceptionClass.getPackage();
            var moduleName = packageObj == null ? "" : packageObj.getName();
            var message = cursor.getMessage() == null ? "" : cursor.getMessage();

            exceptions.add(new ExceptionEntry(
                    exceptionClass.getName(),
                    message,
                    moduleName,
                    MECHANISM_TYPE,
                    false,
                    frames));

            cursor = cursor.getCause();
        }

        var threadName = thread == null ? "unknown" : thread.getName();
        var threadId = thread == null ? 0L : readThreadId(thread);
        var threadState = thread == null ? "TERMINATED" : thread.getState().name();
        var primaryFrames = exceptions.isEmpty() ? List.<StackFrame>of() : exceptions.get(0).frames();
        var crashedThread = new ThreadDump(
                threadId, threadName, threadState, true, true, primaryFrames);

        var session = safeFrozenSession();
        var recoveryId = ObserveRecoveryArtifact.generateUuidV4();
        var eventId = ObserveRecoveryArtifact.generateEventIdHex();
        var dedupeKey = buildDedupeKey(session, recoveryId);
        var timestampSeconds = epochMillisClock.getAsLong() / 1000.0;

        var primaryType = throwable.getClass().getName();
        var primaryMessage = throwable.getMessage() == null ? "" : throwable.getMessage();
        var detail = new JvmExceptionDetail(
                threadName, threadId, droppedCauses, droppedFrames);

        return new RecoveryEvidence(
                ObserveRecoveryArtifact.SCHEMA_VERSION,
                recoveryId,
                eventId,
                dedupeKey,
                Kind.ANDROID_JVM_EXCEPTION,
                timestampSeconds,
                primaryType,
                primaryMessage,
                MECHANISM_TYPE,
                true,
                session,
                exceptions,
                List.of(crashedThread),
                detail,
                "",
                "",
                new byte[0]);
    }

    private FrozenSession safeFrozenSession() {
        try {
            var session = frozenSessionSupplier.get();
            return session == null ? FrozenSession.EMPTY : session;
        } catch (RuntimeException ignored) {
            return FrozenSession.EMPTY;
        }
    }

    private static String buildDedupeKey(FrozenSession session, String recoveryId) {
        if (!session.sessionId().isEmpty() && !session.processId().isEmpty()) {
            return "jvm:" + session.sessionId() + ":" + session.processId() + ":" + recoveryId;
        }
        return "jvm:" + recoveryId;
    }

    @SuppressWarnings("deprecation")
    private static long readThreadId(Thread thread) {
        return thread.getId();
    }
}
