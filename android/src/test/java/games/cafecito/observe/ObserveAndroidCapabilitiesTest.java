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
        ObserveAndroidCapabilities capabilities = ObserveAndroidCapabilities.snapshot();

        assertEquals("ObserveAndroidPlugin", capabilities.getPluginName());
        assertEquals(ObserveAndroidCapabilities.BRIDGE_VERSION, capabilities.getBridgeVersion());
        assertEquals(24, capabilities.getMinSdkFloor());
        assertEquals(36, capabilities.getTargetSdk());
        assertEquals(List.of("arm64-v8a", "x86_64"), capabilities.getSupportedAbis());
        assertTrue(capabilities.isJvmExceptionHandlerAvailable());
        assertTrue(capabilities.isAnrDetectorAvailable());
        assertTrue(capabilities.isSecureRandomAvailable());
    }

    @Test
    public void supportedAbisListIsUnmodifiable() {
        ObserveAndroidCapabilities capabilities = ObserveAndroidCapabilities.snapshot();
        assertThrows(
                UnsupportedOperationException.class,
                () -> capabilities.getSupportedAbis().add("armeabi-v7a"));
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

        byte[] first = ObserveAndroidCapabilities.secureRandomBytes(32);
        byte[] second = ObserveAndroidCapabilities.secureRandomBytes(32);
        byte[] zeros = new byte[32];

        assertEquals(32, first.length);
        assertEquals(32, second.length);
        assertFalse(Arrays.equals(first, second));
        assertFalse(Arrays.equals(first, zeros));
        assertArrayEquals(first, Arrays.copyOf(first, first.length));
    }
}
