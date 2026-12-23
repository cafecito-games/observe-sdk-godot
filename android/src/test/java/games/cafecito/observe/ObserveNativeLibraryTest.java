// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import java.util.ArrayList;
import java.util.List;
import org.junit.Test;

public final class ObserveNativeLibraryTest {
    @Test
    public void loadsOnlyThePackagedLibraryByLogicalName() {
        for (String variant : List.of("debug", "release")) {
            for (String arch : List.of("arm64", "x86_64")) {
                String installed = "observe.android.template_" + variant + "." + arch;
                var loaded = new ArrayList<String>();
                assertTrue(ObserveNativeLibrary.load(installed::equals, loaded::add));
                assertEquals(List.of(installed), loaded);
            }
        }
    }

    @Test
    public void missingOrAmbiguousLibraryDoesNotLoadAnUnrelatedRuntime() {
        var loaded = new ArrayList<String>();
        assertFalse(ObserveNativeLibrary.load(name -> false, loaded::add));
        assertFalse(ObserveNativeLibrary.load(name -> true, loaded::add));
        assertTrue(loaded.isEmpty());
    }

    @Test
    public void linkFailureLeavesTheJavaPluginUsableWithoutJni() {
        assertFalse(ObserveNativeLibrary.load(
                "observe.android.template_release.arm64"::equals,
                name -> { throw new UnsatisfiedLinkError(); }));
    }
}
