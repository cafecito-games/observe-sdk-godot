// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import android.app.ActivityManager;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Process;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * Immutable snapshot of Android operating system, hardware, memory, and application metadata.
 *
 * <p>Thread affinity: safe to read from any thread once constructed; {@link #collect(Context)} is
 * safe from any thread with a valid Android {@link Context}.
 * Ownership: all collections are defensively copied into unmodifiable lists.
 * Failure behavior: degrades gracefully to empty/zero defaults when Android framework APIs are
 * unavailable or restricted.
 */
public record ObserveAndroidMetadata(
        String osName,
        String osVersion,
        int apiLevel,
        String primaryAbi,
        List<String> supportedAbis,
        String manufacturer,
        String deviceModel,
        String deviceBrand,
        String buildFingerprint,
        long totalMemoryBytes,
        long availableMemoryBytes,
        int cpuCoreCount,
        int processId,
        String packageName,
        String appVersionName,
        long appVersionCode) {
    public static final String DEFAULT_OS_NAME = "Android";

    public ObserveAndroidMetadata {
        osName = normalizeText(osName, DEFAULT_OS_NAME);
        osVersion = normalizeText(osVersion, "");
        apiLevel = Math.max(0, apiLevel);
        supportedAbis = sanitizeAbiList(supportedAbis);
        primaryAbi = normalizeText(
                primaryAbi,
                supportedAbis.isEmpty() ? "" : supportedAbis.get(0));
        manufacturer = normalizeText(manufacturer, "");
        deviceModel = normalizeText(deviceModel, "");
        deviceBrand = normalizeText(deviceBrand, "");
        buildFingerprint = normalizeText(buildFingerprint, "");
        totalMemoryBytes = Math.max(0L, totalMemoryBytes);
        availableMemoryBytes = Math.max(0L, availableMemoryBytes);
        cpuCoreCount = Math.max(1, cpuCoreCount);
        processId = Math.max(0, processId);
        packageName = normalizeText(packageName, "");
        appVersionName = normalizeText(appVersionName, "");
        appVersionCode = Math.max(0L, appVersionCode);
    }

    /**
     * Collects a live Android device and process metadata snapshot.
     *
     * <p>Thread affinity: safe to call from any thread.
     * Ownership: returns an immutable value record.
     * Failure behavior: never throws; unavailable fields fall back to empty strings or zero.
     */
    public static ObserveAndroidMetadata collect(Context context) {
        var abis = readSupportedAbis();
        var primary = abis.isEmpty() ? "" : abis.get(0);
        var osRelease = safeString(Build.VERSION.RELEASE);
        var apiLevel = Math.max(0, Build.VERSION.SDK_INT);
        var manufacturer = safeString(Build.MANUFACTURER);
        var model = safeString(Build.MODEL);
        var brand = safeString(Build.BRAND);
        var fingerprint = safeString(Build.FINGERPRINT);
        var cpuCores = Math.max(1, Runtime.getRuntime().availableProcessors());
        var pid = safeProcessId();

        var totalMemory = 0L;
        var availableMemory = 0L;
        var packageName = "";
        var versionName = "";
        var versionCode = 0L;

        if (context != null) {
            try {
                var rawPackage = context.getPackageName();
                packageName = safeString(rawPackage);
            } catch (RuntimeException ignored) {
                packageName = "";
            }

            try {
                var service = context.getSystemService(Context.ACTIVITY_SERVICE);
                if (service instanceof ActivityManager activityManager) {
                    var memoryInfo = new ActivityManager.MemoryInfo();
                    activityManager.getMemoryInfo(memoryInfo);
                    totalMemory = Math.max(0L, memoryInfo.totalMem);
                    availableMemory = Math.max(0L, memoryInfo.availMem);
                }
            } catch (RuntimeException ignored) {
                totalMemory = 0L;
                availableMemory = 0L;
            }

            if (!packageName.isEmpty()) {
                var packageVersion = readPackageVersion(context, packageName);
                versionName = packageVersion.versionName();
                versionCode = packageVersion.versionCode();
            }
        }

        return new ObserveAndroidMetadata(
                DEFAULT_OS_NAME,
                osRelease,
                apiLevel,
                primary,
                abis,
                manufacturer,
                model,
                brand,
                fingerprint,
                totalMemory,
                availableMemory,
                cpuCores,
                pid,
                packageName,
                versionName,
                versionCode);
    }

    /**
     * Serializes this metadata snapshot into a deterministic JSON object suitable for JNI
     * transfer or recovery metadata persistence.
     *
     * <p>Thread affinity: safe to call from any thread.
     * Ownership: returns a newly allocated UTF-8 JSON string.
     */
    public String toJson() {
        var abisJson = new StringBuilder("[");
        for (int index = 0; index < supportedAbis.size(); index++) {
            if (index > 0) {
                abisJson.append(',');
            }
            abisJson.append('"')
                    .append(ObserveRecoveryArtifact.escapeJson(supportedAbis.get(index)))
                    .append('"');
        }
        abisJson.append(']');

        var template = """
                {"os_name":"%s","os_version":"%s","api_level":%d,"primary_abi":"%s","supported_abis":%s,"manufacturer":"%s","device_model":"%s","device_brand":"%s","build_fingerprint":"%s","total_memory_bytes":%d,"available_memory_bytes":%d,"cpu_core_count":%d,"process_id":%d,"package_name":"%s","app_version_name":"%s","app_version_code":%d}""";
        return String.format(
                Locale.ROOT,
                template,
                ObserveRecoveryArtifact.escapeJson(osName),
                ObserveRecoveryArtifact.escapeJson(osVersion),
                apiLevel,
                ObserveRecoveryArtifact.escapeJson(primaryAbi),
                abisJson.toString(),
                ObserveRecoveryArtifact.escapeJson(manufacturer),
                ObserveRecoveryArtifact.escapeJson(deviceModel),
                ObserveRecoveryArtifact.escapeJson(deviceBrand),
                ObserveRecoveryArtifact.escapeJson(buildFingerprint),
                totalMemoryBytes,
                availableMemoryBytes,
                cpuCoreCount,
                processId,
                ObserveRecoveryArtifact.escapeJson(packageName),
                ObserveRecoveryArtifact.escapeJson(appVersionName),
                appVersionCode);
    }

    private record PackageVersion(String versionName, long versionCode) {}

    private static List<String> sanitizeAbiList(List<String> input) {
        if (input == null || input.isEmpty()) {
            return Collections.emptyList();
        }
        var copy = new ArrayList<String>(input.size());
        for (var abi : input) {
            if (abi == null) {
                continue;
            }
            var trimmed = abi.trim();
            if (!trimmed.isEmpty()) {
                copy.add(trimmed);
            }
        }
        return Collections.unmodifiableList(copy);
    }

    private static List<String> readSupportedAbis() {
        try {
            var rawAbis = Build.SUPPORTED_ABIS;
            if (rawAbis == null || rawAbis.length == 0) {
                return Collections.emptyList();
            }
            var list = new ArrayList<String>(rawAbis.length);
            for (var abi : rawAbis) {
                if (abi != null) {
                    var trimmed = abi.trim();
                    if (!trimmed.isEmpty()) {
                        list.add(trimmed);
                    }
                }
            }
            return Collections.unmodifiableList(list);
        } catch (RuntimeException ignored) {
            return Collections.emptyList();
        }
    }

    private static int safeProcessId() {
        try {
            return Math.max(0, Process.myPid());
        } catch (RuntimeException ignored) {
            return 0;
        }
    }

    @SuppressWarnings("deprecation")
    private static PackageVersion readPackageVersion(Context context, String packageName) {
        try {
            var packageManager = context.getPackageManager();
            if (packageManager == null) {
                return new PackageVersion("", 0L);
            }
            PackageInfo info;
            if (Build.VERSION.SDK_INT >= 33) {
                info = packageManager.getPackageInfo(
                        packageName, PackageManager.PackageInfoFlags.of(0L));
            } else {
                info = packageManager.getPackageInfo(packageName, 0);
            }
            if (info == null) {
                return new PackageVersion("", 0L);
            }
            var name = safeString(info.versionName);
            long code = Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode;
            return new PackageVersion(name, Math.max(0L, code));
        } catch (PackageManager.NameNotFoundException | RuntimeException ignored) {
            return new PackageVersion("", 0L);
        }
    }

    private static String safeString(String value) {
        return value == null ? "" : value;
    }

    private static String normalizeText(String value, String fallback) {
        if (value == null || value.isBlank()) {
            return fallback;
        }
        return value;
    }
}
