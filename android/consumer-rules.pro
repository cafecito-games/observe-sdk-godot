# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
#
# Keep the Godot Android v2 plugin entry point class, JNI bridge methods,
# and narrow HTTP result transfer fields intact under R8/ProGuard.
-keep class games.cafecito.observe.ObserveGodotPlugin { *; }
-keep class games.cafecito.observe.ObserveAndroidHttpAdapter { *; }
-keep class games.cafecito.observe.ObserveAndroidHttpAdapter$NativeHttpResult { *; }
