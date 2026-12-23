// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import dalvik.system.BaseDexClassLoader;
import java.util.function.Consumer;
import java.util.function.Predicate;

/** Associates Godot's packaged Observe library with the plugin's Java class loader. */
final class ObserveNativeLibrary {
    private ObserveNativeLibrary() {}

    static boolean load() {
        // Godot opens the GDExtension with dlopen. ART also needs the library
        // registered with this class loader to resolve the plugin's JNI methods.
        if (!(ObserveNativeLibrary.class.getClassLoader() instanceof BaseDexClassLoader loader)) {
            return false;
        }
        return load(name -> loader.findLibrary(name) != null, System::loadLibrary);
    }

    static boolean load(Predicate<String> installed, Consumer<String> loadLibrary) {
        // A single release AAR serves both templates. The loader searches only
        // the running process's ABI, including libraries in split APKs.
        String selected = null;
        for (String name : new String[] {
                "observe.android.template_release.arm64",
                "observe.android.template_debug.arm64",
                "observe.android.template_release.x86_64",
                "observe.android.template_debug.x86_64"
        }) {
            if (installed.test(name)) {
                if (selected != null) {
                    return false;
                }
                selected = name;
            }
        }
        if (selected == null) {
            return false;
        }
        try {
            loadLibrary.accept(selected);
            return true;
        } catch (UnsatisfiedLinkError ignored) {
            return false;
        }
    }
}
