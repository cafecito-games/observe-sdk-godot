// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;
import games.cafecito.observe.ObserveRecoveryArtifact.ExitInfoDetail;
import games.cafecito.observe.ObserveRecoveryArtifact.FrozenSession;
import games.cafecito.observe.ObserveRecoveryArtifact.Kind;
import games.cafecito.observe.ObserveRecoveryArtifact.RecoveryEvidence;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Objects;
import java.util.Optional;
import java.util.Set;
import java.util.regex.Pattern;

/**
 * Android API 30+ {@code ApplicationExitInfo} collector and process-state-summary codec.
 *
 * <p>Stores a compact frozen session/PID identity via
 * {@link ActivityManager#setProcessStateSummary(byte[])} (strictly {@code <= 128} bytes), reads
 * bounded historical exit traces (strictly capped at {@code 1 MiB}), and deduplicates exit records
 * against previously recorded V1 ANR watchdog and C++ native crash recovery IDs.
 */
public final class ObserveExitInfoCollector {
    public static final int MAX_STATE_SUMMARY_BYTES = 128;
    public static final int MAX_TRACE_BYTES = 1_048_576;
    public static final int STATE_SUMMARY_VERSION = 1;
    public static final int DEFAULT_MAX_EXIT_RECORDS = 16;

    public static final int REASON_SIGNALED = 2;
    public static final int REASON_CRASH_NATIVE = 5;
    public static final int REASON_ANR = 6;

    private static final String STATE_SUMMARY_PREFIX = "v1|";
    private static final Pattern DEDUPE_KEY_PATTERN =
            Pattern.compile("\"dedupe_key\"\\s*:\\s*\"([^\"]*)\"");
    private static final Pattern RECOVERY_ID_PATTERN =
            Pattern.compile("\"recovery_id\"\\s*:\\s*\"([^\"]*)\"");

    private ObserveExitInfoCollector() {}

    /**
     * Compact frozen process identity stored in Android's {@code setProcessStateSummary(byte[])}
     * slot (maximum 128 UTF-8 bytes).
     */
    public record ProcessStateSummary(
            int version,
            String sessionId,
            int processId,
            String release,
            String environment) {
        public ProcessStateSummary {
            if (version != STATE_SUMMARY_VERSION) {
                throw new IllegalArgumentException("Unsupported state summary version: " + version);
            }
            sessionId = sanitizeSummaryField(sessionId);
            processId = Math.max(0, processId);
            release = sanitizeSummaryField(release);
            environment = sanitizeSummaryField(environment);
        }

        /**
         * Encodes this process state summary into a UTF-8 byte array guaranteed to be at most
         * {@link #MAX_STATE_SUMMARY_BYTES} bytes long.
         *
         * <p>Ownership: returns a newly allocated byte array.
         */
        public byte[] encode() {
            var pidText = Integer.toString(processId);
            var prefix = STATE_SUMMARY_PREFIX;
            var fixedDelimiters = 3;
            var prefixBytes = prefix.getBytes(StandardCharsets.UTF_8);
            var pidBytes = pidText.getBytes(StandardCharsets.UTF_8);

            int remaining = MAX_STATE_SUMMARY_BYTES
                    - prefixBytes.length
                    - pidBytes.length
                    - fixedDelimiters;
            if (remaining < 0) {
                var minimal = truncateUtf8(prefix + "|" + pidText + "||", MAX_STATE_SUMMARY_BYTES);
                return minimal.getBytes(StandardCharsets.UTF_8);
            }

            var sessionBudget = Math.min(remaining, 48);
            var safeSession = truncateUtf8(sessionId, sessionBudget);
            remaining -= utf8Length(safeSession);

            var releaseBudget =
                    Math.min(remaining, Math.max(0, remaining - Math.min(remaining, 16)));
            var safeRelease = truncateUtf8(release, releaseBudget);
            remaining -= utf8Length(safeRelease);

            var safeEnv = truncateUtf8(environment, remaining);
            var encoded = prefix + safeSession + "|" + pidText + "|" + safeRelease + "|" + safeEnv;
            var bytes = encoded.getBytes(StandardCharsets.UTF_8);
            if (bytes.length > MAX_STATE_SUMMARY_BYTES) {
                return truncateUtf8(encoded, MAX_STATE_SUMMARY_BYTES)
                        .getBytes(StandardCharsets.UTF_8);
            }
            return bytes;
        }

        /**
         * Decodes a process state summary byte array previously produced by {@link #encode()}.
         */
        public static Optional<ProcessStateSummary> decode(byte[] raw) {
            if (raw == null || raw.length == 0 || raw.length > MAX_STATE_SUMMARY_BYTES) {
                return Optional.empty();
            }
            var text = new String(raw, StandardCharsets.UTF_8);
            if (!text.startsWith(STATE_SUMMARY_PREFIX)) {
                return Optional.empty();
            }
            var parts = text.split("\\|", -1);
            if (parts.length != 5 || !"v1".equals(parts[0])) {
                return Optional.empty();
            }
            int pid;
            try {
                pid = Integer.parseInt(parts[2]);
            } catch (NumberFormatException ignored) {
                return Optional.empty();
            }
            if (pid < 0) {
                return Optional.empty();
            }
            return Optional.of(new ProcessStateSummary(
                    STATE_SUMMARY_VERSION, parts[1], pid, parts[3], parts[4]));
        }
    }

    /**
     * Supplier interface for reading a trace {@link InputStream} from an exit record.
     */
    @FunctionalInterface
    public interface TraceStreamSupplier {
        InputStream open() throws IOException;
    }

    /**
     * Pure Java 17 representation of an Android {@code ApplicationExitInfo} entry.
     */
    public record ExitRecord(
            int pid,
            int reason,
            int status,
            int importance,
            long timestampMs,
            String processName,
            String description,
            byte[] processStateSummary,
            TraceStreamSupplier traceStreamSupplier) {
        public ExitRecord {
            processName = processName == null ? "" : processName;
            description = description == null ? "" : description;
            processStateSummary = processStateSummary == null
                    ? new byte[0]
                    : Arrays.copyOf(processStateSummary, processStateSummary.length);
        }

        @Override
        public byte[] processStateSummary() {
            return Arrays.copyOf(processStateSummary, processStateSummary.length);
        }
    }

    /**
     * Result of reading a bounded trace stream.
     */
    public record TraceReadResult(byte[] bytes, boolean truncated) {
        public TraceReadResult {
            bytes = bytes == null ? new byte[0] : Arrays.copyOf(bytes, bytes.length);
        }

        @Override
        public byte[] bytes() {
            return Arrays.copyOf(bytes, bytes.length);
        }
    }

    /**
     * Summary returned after processing a batch of historical exit records.
     */
    public record CollectionResult(
            List<RecoveryEvidence> written,
            List<String> deduplicatedKeys,
            int ignoredCount) {
        public CollectionResult {
            written = written == null
                    ? Collections.emptyList()
                    : Collections.unmodifiableList(new ArrayList<>(written));
            deduplicatedKeys = deduplicatedKeys == null
                    ? Collections.emptyList()
                    : Collections.unmodifiableList(new ArrayList<>(deduplicatedKeys));
            ignoredCount = Math.max(0, ignoredCount);
        }
    }

    /**
     * Registers or updates the OS-persisted process state summary on Android API 30+.
     *
     * <p>Thread affinity: safe to call from any thread.
     * Failure behavior: returns {@code false} silently on API < 30 or when unavailable.
     */
    public static boolean updateProcessStateSummary(Context context, ProcessStateSummary summary) {
        if (context == null || summary == null) {
            return false;
        }
        if (Build.VERSION.SDK_INT < ObserveAndroidCapabilities.APPLICATION_EXIT_INFO_MIN_API) {
            return false;
        }
        try {
            var service = context.getSystemService(Context.ACTIVITY_SERVICE);
            if (service instanceof ActivityManager activityManager) {
                activityManager.setProcessStateSummary(summary.encode());
                return true;
            }
            return false;
        } catch (RuntimeException ignored) {
            return false;
        }
    }

    /**
     * Queries Android API 30+ {@code ActivityManager.getHistoricalProcessExitReasons} and converts
     * relevant ANR/native-crash exits into deduplicated durable recovery artifacts.
     */
    public static CollectionResult collectFromAndroid(
            Context context,
            File recoveryDirectory,
            Set<String> knownRecoveryKeys,
            ObserveAndroidMetadata metadata) {
        if (context == null
                || recoveryDirectory == null
                || Build.VERSION.SDK_INT < ObserveAndroidCapabilities.APPLICATION_EXIT_INFO_MIN_API) {
            return new CollectionResult(Collections.emptyList(), Collections.emptyList(), 0);
        }
        try {
            var service = context.getSystemService(Context.ACTIVITY_SERVICE);
            if (!(service instanceof ActivityManager activityManager)) {
                return new CollectionResult(Collections.emptyList(), Collections.emptyList(), 0);
            }
            List<ApplicationExitInfo> reasons = activityManager.getHistoricalProcessExitReasons(
                    context.getPackageName(), 0, DEFAULT_MAX_EXIT_RECORDS);
            if (reasons == null || reasons.isEmpty()) {
                return new CollectionResult(Collections.emptyList(), Collections.emptyList(), 0);
            }
            var records = new ArrayList<ExitRecord>(reasons.size());
            for (var info : reasons) {
                if (info == null) {
                    continue;
                }
                records.add(new ExitRecord(
                        info.getPid(),
                        info.getReason(),
                        info.getStatus(),
                        info.getImportance(),
                        info.getTimestamp(),
                        info.getProcessName(),
                        info.getDescription(),
                        info.getProcessStateSummary(),
                        info::getTraceInputStream));
            }
            return collectExitRecords(records, recoveryDirectory, knownRecoveryKeys, metadata);
        } catch (RuntimeException ignored) {
            return new CollectionResult(Collections.emptyList(), Collections.emptyList(), 0);
        }
    }

    /**
     * Processes historical exit records, deduplicating against previously persisted V1 ANR and
     * C++ native crash recovery keys, and writes bounded recovery artifacts atomically.
     */
    public static CollectionResult collectExitRecords(
            List<ExitRecord> records,
            File recoveryDirectory,
            Set<String> knownRecoveryKeys,
            ObserveAndroidMetadata metadata) {
        if (records == null || records.isEmpty()) {
            return new CollectionResult(Collections.emptyList(), Collections.emptyList(), 0);
        }

        var seenKeys = new HashSet<String>();
        if (knownRecoveryKeys != null) {
            seenKeys.addAll(knownRecoveryKeys);
        }
        if (recoveryDirectory != null) {
            seenKeys.addAll(scanExistingRecoveryKeys(recoveryDirectory));
        }

        var written = new ArrayList<RecoveryEvidence>();
        var deduplicated = new ArrayList<String>();
        int ignored = 0;

        for (var record : records) {
            if (record == null) {
                ignored++;
                continue;
            }
            var classification = classifyReason(record.reason());
            if (classification == null) {
                ignored++;
                continue;
            }

            var summaryOpt = ProcessStateSummary.decode(record.processStateSummary());
            var sessionId = summaryOpt.map(ProcessStateSummary::sessionId).orElse("");
            var effectivePid = summaryOpt
                    .filter(summary -> summary.processId() > 0)
                    .map(ProcessStateSummary::processId)
                    .orElse(record.pid());

            var correlationKey = buildCorrelationKey(
                    classification.kind(),
                    sessionId,
                    effectivePid,
                    record.reason(),
                    record.timestampMs());
            var exitUniqueKey =
                    buildExitUniqueKey(record.pid(), record.reason(), record.timestampMs());

            if (seenKeys.contains(correlationKey) || seenKeys.contains(exitUniqueKey)) {
                deduplicated.add(correlationKey);
                continue;
            }

            var trace = readBoundedTrace(record.traceStreamSupplier(), MAX_TRACE_BYTES);
            var frozenSession = buildFrozenSession(summaryOpt, record, metadata);
            var recoveryId = buildRecoveryId(record.pid(), record.reason(), record.timestampMs());
            var eventId = ObserveRecoveryArtifact.generateEventIdHex();

            var description = record.description().isEmpty()
                    ? classification.reasonName()
                            + " (pid="
                            + record.pid()
                            + ", status="
                            + record.status()
                            + ")"
                    : record.description();

            var attachmentFilename = switch (classification.kind()) {
                case ANDROID_ANR -> "android-anr-trace.txt";
                case ANDROID_NATIVE_EXIT -> "android-tombstone.bin";
                case ANDROID_JVM_EXCEPTION -> "android-exit-trace.bin";
            };
            var attachmentContentType = switch (classification.kind()) {
                case ANDROID_ANR -> "text/plain";
                case ANDROID_NATIVE_EXIT -> "application/octet-stream";
                case ANDROID_JVM_EXCEPTION -> "application/octet-stream";
            };

            var detail = new ExitInfoDetail(
                    record.reason(),
                    classification.reasonName(),
                    record.status(),
                    record.importance(),
                    record.timestampMs(),
                    record.description(),
                    trace.truncated());

            var evidence = new RecoveryEvidence(
                    ObserveRecoveryArtifact.SCHEMA_VERSION,
                    recoveryId,
                    eventId,
                    correlationKey,
                    classification.kind(),
                    record.timestampMs() / 1000.0,
                    classification.signalType(),
                    description,
                    classification.mechanismType(),
                    true,
                    frozenSession,
                    Collections.emptyList(),
                    Collections.emptyList(),
                    detail,
                    trace.bytes().length > 0 ? attachmentFilename : "",
                    trace.bytes().length > 0 ? attachmentContentType : "",
                    trace.bytes());

            if (recoveryDirectory != null) {
                try {
                    ObserveRecoveryArtifact.writeAtomically(recoveryDirectory, evidence);
                } catch (IOException | RuntimeException ignoredIo) {
                    continue;
                }
            }

            seenKeys.add(correlationKey);
            seenKeys.add(exitUniqueKey);
            seenKeys.add(recoveryId);
            written.add(evidence);
        }

        return new CollectionResult(written, deduplicated, ignored);
    }

    /**
     * Reads at most {@code maxBytes} from the supplied {@link InputStream} without allocating
     * unbounded memory, and reports whether additional unread bytes existed.
     */
    public static TraceReadResult readBoundedTrace(TraceStreamSupplier supplier, int maxBytes) {
        if (supplier == null || maxBytes <= 0) {
            return new TraceReadResult(new byte[0], false);
        }
        int effectiveCap = Math.min(maxBytes, MAX_TRACE_BYTES);
        try (var stream = supplier.open()) {
            if (stream == null) {
                return new TraceReadResult(new byte[0], false);
            }
            var buffer = new ByteArrayOutputStream(Math.min(effectiveCap, 16_384));
            var chunk = new byte[8_192];
            int remaining = effectiveCap;
            boolean truncated = false;

            while (remaining > 0) {
                int toRead = Math.min(chunk.length, remaining);
                int read = stream.read(chunk, 0, toRead);
                if (read < 0) {
                    break;
                }
                if (read > 0) {
                    buffer.write(chunk, 0, read);
                    remaining -= read;
                }
            }

            if (remaining == 0) {
                int probe = stream.read();
                if (probe != -1) {
                    truncated = true;
                }
            }

            return new TraceReadResult(buffer.toByteArray(), truncated);
        } catch (IOException | RuntimeException ignored) {
            return new TraceReadResult(new byte[0], false);
        }
    }

    /**
     * Builds the canonical correlation key shared between V1 ANR / C++ native crash artifacts and
     * API 30+ {@code ApplicationExitInfo} records.
     */
    public static String buildCorrelationKey(
            Kind kind, String sessionId, int pid, int reason, long timestampMs) {
        if (sessionId != null && !sessionId.isEmpty() && pid > 0) {
            return switch (kind) {
                case ANDROID_ANR -> "anr:" + sessionId + ":" + pid;
                case ANDROID_NATIVE_EXIT -> "native:" + sessionId + ":" + pid;
                case ANDROID_JVM_EXCEPTION -> "jvm:" + sessionId + ":" + pid;
            };
        }
        return buildExitUniqueKey(pid, reason, timestampMs);
    }

    private record ReasonClassification(
            Kind kind, String reasonName, String signalType, String mechanismType) {}

    private static ReasonClassification classifyReason(int reason) {
        return switch (reason) {
            case REASON_ANR -> new ReasonClassification(
                    Kind.ANDROID_ANR,
                    "REASON_ANR",
                    "ApplicationNotResponding",
                    "ApplicationExitInfo.REASON_ANR");
            case REASON_CRASH_NATIVE -> new ReasonClassification(
                    Kind.ANDROID_NATIVE_EXIT,
                    "REASON_CRASH_NATIVE",
                    "NativeCrashExit",
                    "ApplicationExitInfo.REASON_CRASH_NATIVE");
            case REASON_SIGNALED -> new ReasonClassification(
                    Kind.ANDROID_NATIVE_EXIT,
                    "REASON_SIGNALED",
                    "SignaledExit",
                    "ApplicationExitInfo.REASON_SIGNALED");
            default -> null;
        };
    }

    private static String buildExitUniqueKey(int pid, int reason, long timestampMs) {
        return "exit:" + pid + ":" + reason + ":" + timestampMs;
    }

    private static String buildRecoveryId(int pid, int reason, long timestampMs) {
        return "exit-"
                + Math.max(0, pid)
                + "-"
                + Math.max(0, reason)
                + "-"
                + Math.max(0L, timestampMs);
    }

    private static FrozenSession buildFrozenSession(
            Optional<ProcessStateSummary> summaryOpt,
            ExitRecord record,
            ObserveAndroidMetadata metadata) {
        var sessionId = summaryOpt.map(ProcessStateSummary::sessionId).orElse("");
        var release = summaryOpt.map(ProcessStateSummary::release).orElse("");
        var environment = summaryOpt.map(ProcessStateSummary::environment).orElse("");
        var osName = metadata == null ? ObserveAndroidMetadata.DEFAULT_OS_NAME : metadata.osName();
        var osVersion = metadata == null ? "" : metadata.osVersion();
        var arch = metadata == null ? "" : metadata.primaryAbi();
        var model = metadata == null ? "" : metadata.deviceModel();

        return new FrozenSession(
                sessionId,
                0.0,
                "",
                "",
                environment,
                release,
                "",
                osName,
                osVersion,
                arch,
                model,
                Integer.toString(record.pid()));
    }

    private static Set<String> scanExistingRecoveryKeys(File recoveryDirectory) {
        var keys = new HashSet<String>();
        if (!recoveryDirectory.isDirectory()) {
            return keys;
        }
        var files = recoveryDirectory.listFiles();
        if (files == null) {
            return keys;
        }
        for (var file : files) {
            if (file != null
                    && file.isFile()
                    && file.getName().endsWith(ObserveRecoveryArtifact.ARTIFACT_FILE_SUFFIX)) {
                extractKeysFromFile(file, keys);
            }
        }
        return keys;
    }

    private static void extractKeysFromFile(File file, Set<String> keys) {
        long size = file.length();
        if (size <= 0L || size > ObserveRecoveryArtifact.MAX_ARTIFACT_JSON_BYTES) {
            return;
        }
        try (var input = new FileInputStream(file)) {
            var buffer = new ByteArrayOutputStream((int) Math.min(size, 65_536L));
            var chunk = new byte[4_096];
            int total = 0;
            int read;
            while ((read = input.read(chunk)) >= 0) {
                total += read;
                if (total > ObserveRecoveryArtifact.MAX_ARTIFACT_JSON_BYTES) {
                    return;
                }
                buffer.write(chunk, 0, read);
            }
            var content = buffer.toString(StandardCharsets.UTF_8.name());
            var dedupeMatcher = DEDUPE_KEY_PATTERN.matcher(content);
            if (dedupeMatcher.find() && !dedupeMatcher.group(1).isEmpty()) {
                keys.add(dedupeMatcher.group(1));
            }
            var idMatcher = RECOVERY_ID_PATTERN.matcher(content);
            if (idMatcher.find() && !idMatcher.group(1).isEmpty()) {
                keys.add(idMatcher.group(1));
            }
        } catch (IOException | RuntimeException ignored) {
            // Skip unreadable or malformed existing files; C++ recovery ledger quarantines them.
        }
    }

    private static String sanitizeSummaryField(String raw) {
        if (raw == null || raw.isEmpty()) {
            return "";
        }
        var out = new StringBuilder(raw.length());
        for (int index = 0; index < raw.length(); index++) {
            char ch = raw.charAt(index);
            if (ch == '|' || ch < 0x20 || ch == 0x7F) {
                continue;
            }
            out.append(ch);
        }
        return out.toString();
    }

    private static int utf8Length(String value) {
        return value.getBytes(StandardCharsets.UTF_8).length;
    }

    private static String truncateUtf8(String value, int maxBytes) {
        Objects.requireNonNull(value, "value must not be null");
        if (maxBytes <= 0 || value.isEmpty()) {
            return "";
        }
        if (utf8Length(value) <= maxBytes) {
            return value;
        }
        var out = new StringBuilder(Math.min(value.length(), maxBytes));
        int usedBytes = 0;
        int index = 0;
        while (index < value.length()) {
            int codePoint = value.codePointAt(index);
            int charCount = Character.charCount(codePoint);
            int encodedLen = utf8CodePointLength(codePoint);
            if (usedBytes + encodedLen > maxBytes) {
                break;
            }
            out.appendCodePoint(codePoint);
            usedBytes += encodedLen;
            index += charCount;
        }
        return out.toString();
    }

    private static int utf8CodePointLength(int codePoint) {
        if (codePoint <= 0x7F) {
            return 1;
        }
        if (codePoint <= 0x7FF) {
            return 2;
        }
        if (codePoint <= 0xFFFF) {
            return 3;
        }
        return 4;
    }
}
