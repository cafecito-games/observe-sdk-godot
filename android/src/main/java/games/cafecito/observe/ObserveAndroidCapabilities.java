// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import java.security.SecureRandom;
import java.util.List;

/**
 * Immutable capability snapshot and platform primitives for the Android bridge.
 *
 * <p>All methods are pure Java, thread-safe, return caller-owned copies, and perform no network
 * I/O or Godot object access.
 */
public final class ObserveAndroidCapabilities {
    public static final String PLUGIN_NAME = "ObserveAndroidPlugin";
    public static final String BRIDGE_VERSION = "0.1.0";
    public static final int MIN_SDK_FLOOR = 24;
    public static final int TARGET_SDK = 36;
    public static final int APPLICATION_EXIT_INFO_MIN_API = 30;
    public static final int MAX_SECURE_RANDOM_BYTE_COUNT = 65_536;

    private static final List<String> SUPPORTED_ABIS = List.of("arm64-v8a", "x86_64");
    private static final SecureRandom SECURE_RANDOM = new SecureRandom();

    private final String pluginName;
    private final String bridgeVersion;
    private final int minSdkFloor;
    private final int targetSdk;
    private final List<String> supportedAbis;
    private final boolean jvmExceptionHandlerAvailable;
    private final boolean anrDetectorAvailable;
    private final boolean secureRandomAvailable;

    private ObserveAndroidCapabilities(
            String pluginName,
            String bridgeVersion,
            int minSdkFloor,
            int targetSdk,
            List<String> supportedAbis,
            boolean jvmExceptionHandlerAvailable,
            boolean anrDetectorAvailable,
            boolean secureRandomAvailable) {
        this.pluginName = pluginName;
        this.bridgeVersion = bridgeVersion;
        this.minSdkFloor = minSdkFloor;
        this.targetSdk = targetSdk;
        this.supportedAbis = List.copyOf(supportedAbis);
        this.jvmExceptionHandlerAvailable = jvmExceptionHandlerAvailable;
        this.anrDetectorAvailable = anrDetectorAvailable;
        this.secureRandomAvailable = secureRandomAvailable;
    }

    /**
     * Returns the immutable default capability snapshot for the Android plugin bridge.
     *
     * <p>Thread affinity: safe to call from any thread.
     * Ownership: returns an immutable value object.
     * Failure behavior: never throws.
     */
    public static ObserveAndroidCapabilities snapshot() {
        return new ObserveAndroidCapabilities(
                PLUGIN_NAME,
                BRIDGE_VERSION,
                MIN_SDK_FLOOR,
                TARGET_SDK,
                SUPPORTED_ABIS,
                true,
                true,
                true);
    }

    /**
     * Reports whether Android {@code ApplicationExitInfo} correlation is supported at the given
     * Android API level.
     *
     * <p>Validation: returns {@code false} for any API level below 30.
     * Thread affinity: safe to call from any thread.
     */
    public static boolean isApplicationExitInfoSupported(int apiLevel) {
        return apiLevel >= APPLICATION_EXIT_INFO_MIN_API;
    }

    /**
     * Generates {@code count} cryptographically secure random bytes using {@link SecureRandom}.
     *
     * <p>Validation: rejects {@code count <= 0} or {@code count > MAX_SECURE_RANDOM_BYTE_COUNT}.
     * Thread affinity: safe to call from any thread.
     * Ownership: returns a newly allocated byte array owned by the caller.
     * Failure behavior: throws {@link IllegalArgumentException} synchronously; never falls back
     * to weak randomness.
     */
    public static byte[] secureRandomBytes(int count) {
        if (count <= 0 || count > MAX_SECURE_RANDOM_BYTE_COUNT) {
            throw new IllegalArgumentException(
                    "count must be in [1, " + MAX_SECURE_RANDOM_BYTE_COUNT + "], got " + count);
        }
        byte[] bytes = new byte[count];
        SECURE_RANDOM.nextBytes(bytes);
        return bytes;
    }

    public String getPluginName() {
        return pluginName;
    }

    public String getBridgeVersion() {
        return bridgeVersion;
    }

    public int getMinSdkFloor() {
        return minSdkFloor;
    }

    public int getTargetSdk() {
        return targetSdk;
    }

    public List<String> getSupportedAbis() {
        return supportedAbis;
    }

    public boolean isJvmExceptionHandlerAvailable() {
        return jvmExceptionHandlerAvailable;
    }

    public boolean isAnrDetectorAvailable() {
        return anrDetectorAvailable;
    }

    public boolean isSecureRandomAvailable() {
        return secureRandomAvailable;
    }
}
