// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import java.util.concurrent.atomic.AtomicReference;
import org.godotengine.godot.Godot;
import org.godotengine.godot.plugin.GodotPlugin;

/**
 * Narrow Godot Android v2 plugin bridge for Observe.
 *
 * <p>This plugin forwards Android lifecycle notifications and capability inspection without
 * implementing wire encoding, queueing, transport, or public telemetry models.
 */
public final class ObserveGodotPlugin extends GodotPlugin {
    /**
     * Lifecycle states tracked across Android main-thread callbacks.
     */
    public enum LifecycleState {
        CREATED,
        RESUMED,
        PAUSED,
        TERMINATING
    }

    private final AtomicReference<LifecycleState> lifecycleState =
            new AtomicReference<>(LifecycleState.CREATED);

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
     * Records foreground resume on the Android UI thread.
     *
     * <p>Thread affinity: invoked on the Android main thread by Godot.
     * Failure behavior: never throws or performs blocking I/O.
     */
    @Override
    public void onMainResume() {
        super.onMainResume();
        lifecycleState.set(LifecycleState.RESUMED);
    }

    /**
     * Records background pause on the Android UI thread.
     *
     * <p>Thread affinity: invoked on the Android main thread by Godot.
     * Failure behavior: never throws or performs blocking I/O.
     */
    @Override
    public void onMainPause() {
        lifecycleState.set(LifecycleState.PAUSED);
        super.onMainPause();
    }

    /**
     * Records Godot engine teardown.
     *
     * <p>Thread affinity: invoked by Godot during engine termination.
     * Failure behavior: never throws or performs blocking I/O.
     */
    @Override
    public void onGodotTerminating() {
        lifecycleState.set(LifecycleState.TERMINATING);
        super.onGodotTerminating();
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
}
