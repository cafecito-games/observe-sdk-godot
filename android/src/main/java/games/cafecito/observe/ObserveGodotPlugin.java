// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import android.app.Activity;
import android.content.Context;
import android.util.Log;
import android.view.View;
import games.cafecito.observe.ObserveExitInfoCollector.ProcessStateSummary;
import games.cafecito.observe.ObserveRecoveryArtifact.FrozenSession;
import games.cafecito.observe.ObserveRecoveryArtifact.RecoveryEvidence;
import java.io.File;
import java.util.Collections;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;
import org.godotengine.godot.Godot;
import org.godotengine.godot.plugin.GodotPlugin;

/**
 * Narrow Godot Android v2 plugin bridge for Observe.
 *
 * <p>Wires Android lifecycle callbacks, platform metadata collection, JVM uncaught exception
 * capture, main-looper ANR detection, API 30+ {@code ApplicationExitInfo} correlation, and narrow
 * {@link ObserveAndroidHttpAdapter} network I/O into the C++ Observe core over JNI.
 *
 * <p>This class does not encode envelopes, manage telemetry queues, or own retry/spool policy.
 */
public final class ObserveGodotPlugin extends GodotPlugin {
    public static final String RECOVERY_SUBDIRECTORY = "observe_recovery";

    /**
     * Lifecycle states tracked across Android main-thread and Godot engine callbacks.
     */
    public enum LifecycleState {
        CREATED(0),
        MAIN_LOOP_STARTED(1),
        RESUMED(2),
        PAUSED(3),
        STOPPED(4),
        DESTROYED(5),
        TERMINATING(6);

        private final int nativeCode;

        LifecycleState(int nativeCode) {
            this.nativeCode = nativeCode;
        }

        /**
         * Returns the integer code passed across JNI to C++ {@code AndroidLifecycleState}.
         */
        public int nativeCode() {
            return nativeCode;
        }
    }

    private static final ObserveAndroidHttpAdapter SHARED_HTTP_ADAPTER =
            new ObserveAndroidHttpAdapter();

    private final AtomicReference<LifecycleState> lifecycleState =
            new AtomicReference<>(LifecycleState.CREATED);
    private final AtomicReference<ObserveAndroidMetadata> cachedMetadata =
            new AtomicReference<>(null);
    private final AtomicReference<FrozenSession> frozenSession =
            new AtomicReference<>(FrozenSession.EMPTY);
    private final AtomicReference<File> recoveryDirectory = new AtomicReference<>(null);
    private final Object anrWatchdogLock = new Object();
    private final AtomicReference<ObserveAnrWatchdog> anrWatchdog = new AtomicReference<>(null);
    private final AtomicBoolean nativeBridgeAvailable = new AtomicBoolean(false);
    private final AtomicBoolean bridgeRegistered = new AtomicBoolean(false);
    private final AtomicBoolean anrDetectionEnabled = new AtomicBoolean(true);
    private final AtomicBoolean anrAttachThreadDump = new AtomicBoolean(false);
    private volatile long anrTimeoutMs = ObserveAnrWatchdog.DEFAULT_ANR_TIMEOUT_MS;

    /**
     * Constructs the Godot Android v2 plugin instance.
     *
     * <p>Thread affinity: invoked by the Godot Android plugin registry during engine startup.
     */
    public ObserveGodotPlugin(Godot godot) {
        super(godot);
    }

    /**
     * Returns the Godot Android v2 plugin name matching {@code AndroidManifest.xml}.
     *
     * <p>Thread affinity: safe to call from any thread.
     */
    @Override
    public String getPluginName() {
        return ObserveAndroidCapabilities.PLUGIN_NAME;
    }

    /**
     * Initializes Android metadata, durable recovery storage, JVM exception chaining, and
     * {@code ApplicationExitInfo} collection when the host Activity is created.
     */
    @Override
    public View onMainCreate(Activity activity) {
        var view = super.onMainCreate(activity);
        synchronized (anrWatchdogLock) {
            lifecycleState.set(LifecycleState.CREATED);
        }

        // Recovery collection can notify native code before the first lifecycle event.
        nativeBridgeAvailable.set(ObserveNativeLibrary.load());
        if (!nativeBridgeAvailable.get()) {
            Log.w(ObserveAndroidCapabilities.PLUGIN_NAME, "Observe native library unavailable");
        }
        var context = resolveContext(activity);
        var metadata = ObserveAndroidMetadata.collect(context);
        cachedMetadata.set(metadata);

        var recoveryDir = resolveRecoveryDirectory(context);
        if (recoveryDir != null) {
            recoveryDirectory.set(recoveryDir);
            ObserveJvmExceptionHandler.installOnce(
                    recoveryDir,
                    frozenSession::get,
                    System::currentTimeMillis,
                    this::notifyRecoveryArtifactPath);
            collectPendingExitInfo(context, recoveryDir, metadata);
        }

        registerNativeBridge();
        notifyNativeMetadata(metadata);
        if (recoveryDir != null) {
            notifyNativeRecoveryDirectory(recoveryDir.getAbsolutePath());
        }
        notifyNativeLifecycle(LifecycleState.CREATED);
        updateProcessStateSummaryInternal(context, frozenSession.get(), metadata);
        return view;
    }

    /**
     * Starts or resumes foreground monitoring once the Godot main loop has started.
     */
    @Override
    public void onGodotMainLoopStarted() {
        super.onGodotMainLoopStarted();
        synchronized (anrWatchdogLock) {
            lifecycleState.set(LifecycleState.MAIN_LOOP_STARTED);
        }
        registerNativeBridge();
        notifyNativeLifecycle(LifecycleState.MAIN_LOOP_STARTED);
        ensureAnrWatchdogConfigured();
    }

    /**
     * Records foreground resume on the Android UI thread and resets the ANR watchdog window.
     */
    @Override
    public void onMainResume() {
        super.onMainResume();
        synchronized (anrWatchdogLock) {
            lifecycleState.set(LifecycleState.RESUMED);
            var watchdog = anrWatchdog.get();
            if (watchdog != null) {
                watchdog.onMainResume();
            }
            notifyNativeAnrWatchdogState(isAnrWatchdogActiveLocked());
        }
        notifyNativeLifecycle(LifecycleState.RESUMED);
    }

    /**
     * Records background pause on the Android UI thread and suspends ANR detection.
     */
    @Override
    public void onMainPause() {
        synchronized (anrWatchdogLock) {
            lifecycleState.set(LifecycleState.PAUSED);
            var watchdog = anrWatchdog.get();
            if (watchdog != null) {
                watchdog.onMainPause();
            }
            notifyNativeAnrWatchdogState(false);
        }
        notifyNativeLifecycle(LifecycleState.PAUSED);
        super.onMainPause();
    }

    /**
     * Records Activity stop on the Android UI thread and keeps ANR detection suspended.
     */
    @Override
    public void onMainStop() {
        synchronized (anrWatchdogLock) {
            lifecycleState.set(LifecycleState.STOPPED);
            var watchdog = anrWatchdog.get();
            if (watchdog != null) {
                watchdog.onMainStop();
            }
            notifyNativeAnrWatchdogState(false);
        }
        notifyNativeLifecycle(LifecycleState.STOPPED);
        super.onMainStop();
    }

    /**
     * Stops the ANR watchdog and unregisters the native bridge on Activity destruction.
     */
    @Override
    public void onMainDestroy() {
        synchronized (anrWatchdogLock) {
            lifecycleState.set(LifecycleState.DESTROYED);
            stopAnrWatchdogLocked();
        }
        notifyNativeLifecycle(LifecycleState.DESTROYED);
        unregisterNativeBridge();
        super.onMainDestroy();
    }

    /**
     * Stops foreground monitors and notifies the C++ core during Godot engine termination.
     */
    @Override
    public void onGodotTerminating() {
        synchronized (anrWatchdogLock) {
            lifecycleState.set(LifecycleState.TERMINATING);
            stopAnrWatchdogLocked();
        }
        notifyNativeLifecycle(LifecycleState.TERMINATING);
        unregisterNativeBridge();
        super.onGodotTerminating();
    }

    /**
     * Configures ANR watchdog parameters (for example after the C++ SDK initializes options).
     *
     * <p>Thread affinity: safe to call from any thread.
     */
    public void configureAnrWatchdog(boolean enabled, long timeoutMs, boolean attachThreadDump) {
        synchronized (anrWatchdogLock) {
            anrDetectionEnabled.set(enabled);
            anrAttachThreadDump.set(attachThreadDump);
            if (timeoutMs >= ObserveAnrWatchdog.MIN_ANR_TIMEOUT_MS
                    && timeoutMs <= ObserveAnrWatchdog.MAX_ANR_TIMEOUT_MS) {
                anrTimeoutMs = timeoutMs;
            }
            stopAnrWatchdogLocked();
            if (enabled) {
                ensureAnrWatchdogConfiguredLocked();
            }
        }
    }

    /**
     * Updates frozen session metadata used by JVM crash capture, ANR detection, and Android API
     * 30+ {@code ActivityManager.setProcessStateSummary(byte[])}.
     *
     * <p>Thread affinity: safe to call from any thread.
     */
    public void updateFrozenSession(FrozenSession session) {
        var effective = session == null ? FrozenSession.EMPTY : session;
        frozenSession.set(effective);
        var metadata = getMetadata();
        updateProcessStateSummaryInternal(resolveContext(null), effective, metadata);
    }

    /**
     * Returns the most recently observed Android lifecycle state.
     *
     * <p>Thread affinity: safe to call from any thread.
     */
    public LifecycleState getLifecycleState() {
        return lifecycleState.get();
    }

    /**
     * Returns the immutable Android bridge capability snapshot.
     *
     * <p>Thread affinity: safe to call from any thread.
     */
    public ObserveAndroidCapabilities getCapabilities() {
        return ObserveAndroidCapabilities.snapshot();
    }

    /**
     * Returns the cached or freshly collected Android metadata snapshot.
     *
     * <p>Thread affinity: safe to call from any thread.
     */
    public ObserveAndroidMetadata getMetadata() {
        var current = cachedMetadata.get();
        if (current != null) {
            return current;
        }
        var collected = ObserveAndroidMetadata.collect(resolveContext(null));
        cachedMetadata.compareAndSet(null, collected);
        return cachedMetadata.get();
    }

    /**
     * Returns the shared narrow HTTP adapter used by the C++ JNI transport bridge.
     */
    public static ObserveAndroidHttpAdapter getSharedHttpAdapter() {
        return SHARED_HTTP_ADAPTER;
    }

    /**
     * Static JNI target invoked by the C++ Android HTTP transport adapter to execute one POST
     * attempt on a C++ worker thread.
     */
    public static ObserveAndroidHttpAdapter.NativeHttpResult executeHttpRequest(
            long requestId,
            String url,
            String[] headerKeys,
            String[] headerValues,
            byte[] body,
            int timeoutMs,
            int maxResponseBytes) {
        return SHARED_HTTP_ADAPTER.sendFromNative(
                requestId, url, headerKeys, headerValues, body, timeoutMs, maxResponseBytes);
    }

    /**
     * Static JNI target invoked by the C++ Android HTTP transport adapter to cancel an in-flight
     * request immediately via {@code HttpURLConnection.disconnect()}.
     */
    public static void cancelHttpRequest(long requestId) {
        SHARED_HTTP_ADAPTER.cancelNativeRequest(requestId);
    }

    private Context resolveContext(Activity explicitActivity) {
        if (explicitActivity != null) {
            var appContext = explicitActivity.getApplicationContext();
            return appContext != null ? appContext : explicitActivity;
        }
        try {
            var activity = getActivity();
            if (activity != null) {
                var appContext = activity.getApplicationContext();
                return appContext != null ? appContext : activity;
            }
            return getContext();
        } catch (RuntimeException ignored) {
            return null;
        }
    }

    private static File resolveRecoveryDirectory(Context context) {
        if (context == null) {
            return null;
        }
        try {
            File baseDir = context.getFilesDir();
            if (baseDir == null) {
                return null;
            }
            return new File(baseDir, RECOVERY_SUBDIRECTORY);
        } catch (RuntimeException ignored) {
            return null;
        }
    }

    private void collectPendingExitInfo(
            Context context, File recoveryDir, ObserveAndroidMetadata metadata) {
        var result = ObserveExitInfoCollector.collectFromAndroid(
                context, recoveryDir, Collections.emptySet(), metadata);
        for (RecoveryEvidence evidence : result.written()) {
            var artifactFile = new File(
                    recoveryDir,
                    evidence.recoveryId() + ObserveRecoveryArtifact.ARTIFACT_FILE_SUFFIX);
            notifyRecoveryArtifactPath(artifactFile);
        }
    }

    private boolean isAnrWatchdogActiveLocked() {
        if (anrWatchdog.get() == null) {
            return false;
        }
        var currentState = lifecycleState.get();
        return currentState != LifecycleState.PAUSED
                && currentState != LifecycleState.STOPPED
                && currentState != LifecycleState.DESTROYED
                && currentState != LifecycleState.TERMINATING;
    }

    private void ensureAnrWatchdogConfigured() {
        synchronized (anrWatchdogLock) {
            ensureAnrWatchdogConfiguredLocked();
        }
    }

    private void ensureAnrWatchdogConfiguredLocked() {
        if (!anrDetectionEnabled.get() || anrWatchdog.get() != null) {
            return;
        }
        var currentState = lifecycleState.get();
        if (currentState == LifecycleState.DESTROYED
                || currentState == LifecycleState.TERMINATING) {
            return;
        }
        try {
            var config = new ObserveAnrWatchdog.Config(anrTimeoutMs, anrAttachThreadDump.get());
            var created = ObserveAnrWatchdog.createForAndroid(
                    config,
                    recoveryDirectory.get(),
                    frozenSession::get,
                    evidence -> {
                        var dir = recoveryDirectory.get();
                        if (dir != null) {
                            notifyRecoveryArtifactPath(
                                    new File(
                                            dir,
                                            evidence.recoveryId()
                                                    + ObserveRecoveryArtifact.ARTIFACT_FILE_SUFFIX));
                        }
                    });
            boolean suspended =
                    currentState == LifecycleState.PAUSED
                            || currentState == LifecycleState.STOPPED;
            if (suspended) {
                created.onMainPause();
            }
            created.start();
            anrWatchdog.set(created);
            notifyNativeAnrWatchdogState(isAnrWatchdogActiveLocked());
        } catch (RuntimeException ignored) {
            // Pure JVM tests or environments without an initialized Android main Looper skip
            // starting the background Looper watchdog cleanly.
        }
    }

    private void stopAnrWatchdogLocked() {
        var existing = anrWatchdog.getAndSet(null);
        if (existing != null) {
            existing.stop();
        }
        notifyNativeAnrWatchdogState(false);
    }

    private static void updateProcessStateSummaryInternal(
            Context context, FrozenSession session, ObserveAndroidMetadata metadata) {
        if (context == null) {
            return;
        }
        int pid = metadata == null ? 0 : metadata.processId();
        var effectiveSession = session == null ? FrozenSession.EMPTY : session;
        var summary = new ProcessStateSummary(
                ObserveExitInfoCollector.STATE_SUMMARY_VERSION,
                effectiveSession.sessionId(),
                pid,
                effectiveSession.release(),
                effectiveSession.environment());
        ObserveExitInfoCollector.updateProcessStateSummary(context, summary);
    }

    private void registerNativeBridge() {
        if (!nativeBridgeAvailable.get() || !bridgeRegistered.compareAndSet(false, true)) {
            return;
        }
        try {
            nativeRegisterBridge();
        } catch (UnsatisfiedLinkError ignored) {
            nativeBridgeAvailable.set(false);
            bridgeRegistered.set(false);
        }
    }

    private void unregisterNativeBridge() {
        if (!bridgeRegistered.compareAndSet(true, false) || !nativeBridgeAvailable.get()) {
            return;
        }
        try {
            nativeUnregisterBridge();
        } catch (UnsatisfiedLinkError ignored) {
            nativeBridgeAvailable.set(false);
        }
    }

    private void notifyNativeLifecycle(LifecycleState state) {
        if (!nativeBridgeAvailable.get()) {
            return;
        }
        try {
            nativeOnLifecycleStateChanged(state.nativeCode());
        } catch (UnsatisfiedLinkError ignored) {
            nativeBridgeAvailable.set(false);
        }
    }

    private void notifyNativeMetadata(ObserveAndroidMetadata metadata) {
        if (!nativeBridgeAvailable.get() || metadata == null) {
            return;
        }
        try {
            nativeOnMetadataUpdated(metadata.toJson());
        } catch (UnsatisfiedLinkError ignored) {
            nativeBridgeAvailable.set(false);
        }
    }

    private void notifyNativeRecoveryDirectory(String directoryPath) {
        if (!nativeBridgeAvailable.get() || directoryPath == null || directoryPath.isEmpty()) {
            return;
        }
        try {
            nativeOnRecoveryDirectoryReady(directoryPath);
        } catch (UnsatisfiedLinkError ignored) {
            nativeBridgeAvailable.set(false);
        }
    }

    private void notifyRecoveryArtifactPath(File artifactFile) {
        if (!nativeBridgeAvailable.get() || artifactFile == null) {
            return;
        }
        try {
            nativeOnRecoveryArtifactDiscovered(artifactFile.getAbsolutePath());
        } catch (UnsatisfiedLinkError ignored) {
            nativeBridgeAvailable.set(false);
        }
    }

    private void notifyNativeAnrWatchdogState(boolean active) {
        if (!nativeBridgeAvailable.get()) {
            return;
        }
        try {
            nativeOnAnrWatchdogStateChanged(active);
        } catch (UnsatisfiedLinkError ignored) {
            // Leave the rest of the JNI bridge enabled and fail ANR capability closed.
        }
    }

    private static native void nativeRegisterBridge();

    private static native void nativeUnregisterBridge();

    private static native void nativeOnLifecycleStateChanged(int lifecycleState);

    private static native void nativeOnAnrWatchdogStateChanged(boolean active);

    private static native void nativeOnMetadataUpdated(String metadataJson);

    private static native void nativeOnRecoveryDirectoryReady(String recoveryDirectory);

    private static native void nativeOnRecoveryArtifactDiscovered(String artifactPath);
}
