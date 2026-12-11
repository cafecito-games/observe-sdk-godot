// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertThrows;
import static org.junit.Assert.assertTrue;

import java.util.Arrays;
import java.util.List;
import org.junit.Test;

public final class ObserveAndroidCapabilitiesTest {
    @Test
    public void snapshotExposesExpectedPluginAndPlatformFloors() {
        var capabilities = ObserveAndroidCapabilities.snapshot();

        assertEquals("ObserveAndroidPlugin", capabilities.pluginName());
        assertEquals(ObserveAndroidCapabilities.BRIDGE_VERSION, capabilities.bridgeVersion());
        assertEquals(24, capabilities.minSdkFloor());
        assertEquals(36, capabilities.targetSdk());
        assertEquals(List.of("arm64-v8a", "x86_64"), capabilities.supportedAbis());
        assertTrue(capabilities.jvmExceptionHandlerAvailable());
        assertTrue(capabilities.anrDetectorAvailable());
        assertTrue(capabilities.secureRandomAvailable());
        assertEquals(capabilities, ObserveAndroidCapabilities.snapshot());
    }

    @Test
    public void supportedAbisListIsUnmodifiable() {
        var capabilities = ObserveAndroidCapabilities.snapshot();
        assertThrows(
                UnsupportedOperationException.class,
                () -> capabilities.supportedAbis().add("armeabi-v7a"));
    }

    @Test
    public void applicationExitInfoRequiresApi30OrHigher() {
        assertFalse(ObserveAndroidCapabilities.isApplicationExitInfoSupported(24));
        assertFalse(ObserveAndroidCapabilities.isApplicationExitInfoSupported(29));
        assertTrue(ObserveAndroidCapabilities.isApplicationExitInfoSupported(30));
        assertTrue(ObserveAndroidCapabilities.isApplicationExitInfoSupported(36));
    }

    @Test
    public void secureRandomBytesValidatesCountAndProducesEntropy() {
        assertThrows(
                IllegalArgumentException.class,
                () -> ObserveAndroidCapabilities.secureRandomBytes(0));
        assertThrows(
                IllegalArgumentException.class,
                () -> ObserveAndroidCapabilities.secureRandomBytes(-1));
        assertThrows(
                IllegalArgumentException.class,
                () -> ObserveAndroidCapabilities.secureRandomBytes(
                        ObserveAndroidCapabilities.MAX_SECURE_RANDOM_BYTE_COUNT + 1));

        var first = ObserveAndroidCapabilities.secureRandomBytes(32);
        var second = ObserveAndroidCapabilities.secureRandomBytes(32);
        var zeros = new byte[32];

        assertEquals(32, first.length);
        assertEquals(32, second.length);
        assertFalse(Arrays.equals(first, second));
        assertFalse(Arrays.equals(first, zeros));
        assertArrayEquals(first, Arrays.copyOf(first, first.length));
    }
}
