// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.Objects;

/**
 * Immutable Java 17 recovery evidence models and durable atomic JSON persistence for Android
 * crashes, JVM uncaught exceptions, ANRs, and {@code ApplicationExitInfo} diagnostics.
 *
 * <p>Fatal-context safety: performs zero HTTP I/O, zero Godot object invocation, uses only
 * Android API 24+ compatible file primitives, and strictly bounds exception chains, stack frames,
 * thread dumps, messages, and raw attachment payloads before serialization.
 */
public final class ObserveRecoveryArtifact {
    public static final int SCHEMA_VERSION = 1;
    public static final int MAX_CAUSE_CHAIN_DEPTH = 8;
    public static final int MAX_FRAMES_PER_EXCEPTION = 256;
    public static final int MAX_THREADS_IN_DUMP = 64;
    public static final int MAX_FRAMES_PER_THREAD = 128;
    public static final int MAX_MESSAGE_LENGTH = 4_096;
    public static final int MAX_FIELD_LENGTH = 512;
    public static final int MAX_RAW_ATTACHMENT_BYTES = 1_048_576;
    public static final int MAX_ARTIFACT_JSON_BYTES = 2_097_152;
    public static final String ARTIFACT_FILE_SUFFIX = ".observe-recovery.json";

    private static final char[] HEX_DIGITS = "0123456789abcdef".toCharArray();
    private static final char[] BASE64_ALPHABET =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/".toCharArray();

    private ObserveRecoveryArtifact() {}

    /**
     * Recovery evidence classification aligned with the C++ core recovery contract.
     */
    public enum Kind {
        ANDROID_JVM_EXCEPTION("android_jvm_exception"),
        ANDROID_ANR("android_anr"),
        ANDROID_NATIVE_EXIT("android_native_exit");

        private final String wireName;

        Kind(String wireName) {
            this.wireName = wireName;
        }

        /**
         * Returns the canonical wire string identifying this recovery artifact kind.
         */
        public String wireName() {
            return wireName;
        }
    }

    /**
     * Immutable Java stack frame captured from a throwable or thread dump.
     */
    public record StackFrame(
            String module,
            String filename,
            String function,
            int lineNumber,
            boolean nativeMethod,
            boolean inApp) {
        public StackFrame {
            module = clampText(module, MAX_FIELD_LENGTH);
            filename = clampText(filename, MAX_FIELD_LENGTH);
            function = clampText(function, MAX_FIELD_LENGTH);
            lineNumber = Math.max(0, lineNumber);
        }

        /**
         * Converts a JVM {@link StackTraceElement} into a bounded immutable {@link StackFrame}.
         */
        public static StackFrame fromStackTraceElement(StackTraceElement element) {
            Objects.requireNonNull(element, "element must not be null");
            var className = element.getClassName() == null ? "" : element.getClassName();
            var methodName = element.getMethodName() == null ? "" : element.getMethodName();
            var fileName = element.getFileName() == null ? "" : element.getFileName();
            var lineNumber = Math.max(0, element.getLineNumber());
            var inApp = isLikelyAppClass(className);
            return new StackFrame(
                    className,
                    fileName,
                    methodName,
                    lineNumber,
                    element.isNativeMethod(),
                    inApp);
        }
    }

    /**
     * Immutable exception entry within a bounded cause chain.
     */
    public record ExceptionEntry(
            String type,
            String value,
            String module,
            String mechanismType,
            boolean handled,
            List<StackFrame> frames) {
        public ExceptionEntry {
            type = clampText(type, MAX_FIELD_LENGTH);
            value = clampText(value, MAX_MESSAGE_LENGTH);
            module = clampText(module, MAX_FIELD_LENGTH);
            mechanismType = clampText(mechanismType, MAX_FIELD_LENGTH);
            frames = boundList(frames, MAX_FRAMES_PER_EXCEPTION);
        }
    }

    /**
     * Immutable thread stack snapshot captured during fatal JVM failure or ANR detection.
     */
    public record ThreadDump(
            long threadId,
            String name,
            String state,
            boolean crashed,
            boolean current,
            List<StackFrame> frames) {
        public ThreadDump {
            name = clampText(name, MAX_FIELD_LENGTH);
            state = clampText(state, 64);
            frames = boundList(frames, MAX_FRAMES_PER_THREAD);
        }
    }

    /**
     * Frozen session and platform identity snapshotted before a crash or stall.
     */
    public record FrozenSession(
            String sessionId,
            double sessionStartedSeconds,
            String service,
            String serverId,
            String environment,
            String release,
            String distribution,
            String osName,
            String osVersion,
            String architecture,
            String deviceModel,
            String processId) {
        public static final FrozenSession EMPTY = new FrozenSession(
                "", 0.0, "", "", "", "", "", "Android", "", "", "", "");

        public FrozenSession {
            sessionId = clampText(sessionId, MAX_FIELD_LENGTH);
            sessionStartedSeconds = Double.isFinite(sessionStartedSeconds)
                    ? Math.max(0.0, sessionStartedSeconds)
                    : 0.0;
            service = clampText(service, MAX_FIELD_LENGTH);
            serverId = clampText(serverId, MAX_FIELD_LENGTH);
            environment = clampText(environment, MAX_FIELD_LENGTH);
            release = clampText(release, MAX_FIELD_LENGTH);
            distribution = clampText(distribution, MAX_FIELD_LENGTH);
            osName = clampText(osName, 64);
            osVersion = clampText(osVersion, 128);
            architecture = clampText(architecture, 64);
            deviceModel = clampText(deviceModel, 128);
            processId = clampText(processId, 64);
        }
    }

    /**
     * Closed hierarchy describing kind-specific recovery metadata.
     */
    public sealed interface EvidenceDetail
            permits JvmExceptionDetail, AnrDetail, ExitInfoDetail {}

    /**
     * Additional context for JVM uncaught exceptions.
     */
    public record JvmExceptionDetail(
            String threadName,
            long threadId,
            int droppedCauseCount,
            int droppedFrameCount)
            implements EvidenceDetail {
        public JvmExceptionDetail {
            threadName = clampText(threadName, MAX_FIELD_LENGTH);
            droppedCauseCount = Math.max(0, droppedCauseCount);
            droppedFrameCount = Math.max(0, droppedFrameCount);
        }
    }

    /**
     * Additional context for V1 main-looper or V2 exit-info ANR evidence.
     */
    public record AnrDetail(
            long stallDurationMs,
            boolean threadDumpAttached,
            String detectorSource)
            implements EvidenceDetail {
        public AnrDetail {
            stallDurationMs = Math.max(0L, stallDurationMs);
            detectorSource = clampText(detectorSource, 64);
        }
    }

    /**
     * Additional context for Android API 30+ {@code ApplicationExitInfo} diagnostics.
     */
    public record ExitInfoDetail(
            int reasonCode,
            String reasonName,
            int statusCode,
            int importance,
            long exitTimestampMs,
            String description,
            boolean traceTruncated)
            implements EvidenceDetail {
        public ExitInfoDetail {
            reasonName = clampText(reasonName, 64);
            exitTimestampMs = Math.max(0L, exitTimestampMs);
            description = clampText(description, MAX_MESSAGE_LENGTH);
        }
    }

    /**
     * Complete bounded Android recovery artifact written atomically to disk and consumed by the
     * C++ recovery core on the next healthy launch.
     */
    public record RecoveryEvidence(
            int schemaVersion,
            String recoveryId,
            String frozenEventId,
            String dedupeKey,
            Kind kind,
            double timestampSeconds,
            String signalOrExceptionType,
            String message,
            String mechanismType,
            boolean fatal,
            FrozenSession frozenSession,
            List<ExceptionEntry> exceptions,
            List<ThreadDump> threads,
            EvidenceDetail detail,
            String rawAttachmentFilename,
            String rawAttachmentContentType,
            byte[] rawAttachmentBytes) {
        public RecoveryEvidence {
            if (schemaVersion <= 0) {
                throw new IllegalArgumentException("schemaVersion must be positive");
            }
            recoveryId = sanitizeToken(recoveryId);
            if (recoveryId.isEmpty()) {
                throw new IllegalArgumentException("recoveryId must contain safe token characters");
            }
            frozenEventId = normalizeEventId(frozenEventId);
            dedupeKey = clampText(dedupeKey, MAX_FIELD_LENGTH);
            kind = Objects.requireNonNull(kind, "kind must not be null");
            timestampSeconds = Double.isFinite(timestampSeconds)
                    ? Math.max(0.0, timestampSeconds)
                    : 0.0;
            signalOrExceptionType = clampText(signalOrExceptionType, MAX_FIELD_LENGTH);
            message = clampText(message, MAX_MESSAGE_LENGTH);
            mechanismType = clampText(mechanismType, MAX_FIELD_LENGTH);
            frozenSession = frozenSession == null ? FrozenSession.EMPTY : frozenSession;
            exceptions = boundList(exceptions, MAX_CAUSE_CHAIN_DEPTH);
            threads = boundList(threads, MAX_THREADS_IN_DUMP);
            detail = Objects.requireNonNull(detail, "detail must not be null");
            rawAttachmentFilename = clampText(rawAttachmentFilename, 256);
            rawAttachmentContentType = clampText(rawAttachmentContentType, 128);
            if (rawAttachmentBytes == null || rawAttachmentBytes.length == 0) {
                rawAttachmentBytes = new byte[0];
            } else if (rawAttachmentBytes.length > MAX_RAW_ATTACHMENT_BYTES) {
                rawAttachmentBytes = Arrays.copyOf(rawAttachmentBytes, MAX_RAW_ATTACHMENT_BYTES);
            } else {
                rawAttachmentBytes = Arrays.copyOf(rawAttachmentBytes, rawAttachmentBytes.length);
            }
        }

        /**
         * Returns a defensive copy of the raw attachment bytes owned by the caller.
         */
        @Override
        public byte[] rawAttachmentBytes() {
            return Arrays.copyOf(rawAttachmentBytes, rawAttachmentBytes.length);
        }
    }

    /**
     * Generates a 32-character lowercase hexadecimal UUIDv4 event identifier using the platform
     * CSPRNG.
     */
    public static String generateEventIdHex() {
        var bytes = ObserveAndroidCapabilities.secureRandomBytes(16);
        bytes[6] = (byte) ((bytes[6] & 0x0F) | 0x40);
        bytes[8] = (byte) ((bytes[8] & 0x3F) | 0x80);
        return toLowerHex(bytes);
    }

    /**
     * Generates a 36-character lowercase hyphenated UUIDv4 identifier using the platform CSPRNG.
     */
    public static String generateUuidV4() {
        var hex = generateEventIdHex();
        return hex.substring(0, 8)
                + "-"
                + hex.substring(8, 12)
                + "-"
                + hex.substring(12, 16)
                + "-"
                + hex.substring(16, 20)
                + "-"
                + hex.substring(20, 32);
    }

    /**
     * Serializes a bounded {@link RecoveryEvidence} record to deterministic UTF-8 JSON.
     *
     * <p>Validation: fails closed with {@link IllegalStateException} if serialized size exceeds
     * {@link #MAX_ARTIFACT_JSON_BYTES}.
     * Thread affinity: safe to call from any thread.
     * Ownership: returns a newly allocated string.
     */
    public static String toJson(RecoveryEvidence evidence) {
        Objects.requireNonNull(evidence, "evidence must not be null");
        var out = new StringBuilder(1024);
        out.append('{');
        appendIntField(out, "schema_version", evidence.schemaVersion(), true);
        appendStringField(out, "recovery_id", evidence.recoveryId(), false);
        appendStringField(out, "frozen_event_id", evidence.frozenEventId(), false);
        appendStringField(out, "dedupe_key", evidence.dedupeKey(), false);
        appendStringField(out, "kind", evidence.kind().wireName(), false);
        appendDoubleField(out, "timestamp_seconds", evidence.timestampSeconds(), false);
        appendStringField(
                out, "signal_or_exception_type", evidence.signalOrExceptionType(), false);
        appendStringField(out, "message", evidence.message(), false);
        appendStringField(out, "mechanism_type", evidence.mechanismType(), false);
        appendBooleanField(out, "fatal", evidence.fatal(), false);

        out.append(",\"frozen_metadata\":");
        appendFrozenSession(out, evidence.frozenSession());

        out.append(",\"exceptions\":[");
        for (int index = 0; index < evidence.exceptions().size(); index++) {
            if (index > 0) {
                out.append(',');
            }
            appendException(out, evidence.exceptions().get(index));
        }
        out.append(']');

        out.append(",\"threads\":[");
        for (int index = 0; index < evidence.threads().size(); index++) {
            if (index > 0) {
                out.append(',');
            }
            appendThread(out, evidence.threads().get(index));
        }
        out.append(']');

        out.append(",\"detail\":");
        appendDetail(out, evidence.detail());

        appendStringField(out, "raw_attachment_filename", evidence.rawAttachmentFilename(), false);
        appendStringField(
                out, "raw_attachment_content_type", evidence.rawAttachmentContentType(), false);
        var attachmentBytes = evidence.rawAttachmentBytes();
        var base64Payload = attachmentBytes.length == 0 ? "" : encodeBase64(attachmentBytes);
        appendStringField(out, "raw_attachment_base64", base64Payload, false);
        out.append('}');

        var json = out.toString();
        if (json.getBytes(StandardCharsets.UTF_8).length > MAX_ARTIFACT_JSON_BYTES) {
            throw new IllegalStateException(
                    "Serialized recovery artifact exceeded " + MAX_ARTIFACT_JSON_BYTES + " bytes");
        }
        return json;
    }

    /**
     * Writes a recovery artifact atomically into {@code recoveryDirectory} using a CSPRNG-named
     * temporary file, {@code fsync}, and atomic rename.
     *
     * <p>Thread affinity: safe to call from any thread, including crash handlers.
     * Ownership: creates and returns the final {@link File} inside {@code recoveryDirectory}.
     * Failure behavior: cleans up any temporary file before rethrowing {@link IOException}; never
     * invokes HTTP or Godot objects.
     */
    public static File writeAtomically(File recoveryDirectory, RecoveryEvidence evidence)
            throws IOException {
        Objects.requireNonNull(recoveryDirectory, "recoveryDirectory must not be null");
        Objects.requireNonNull(evidence, "evidence must not be null");

        if (recoveryDirectory.exists()) {
            if (!recoveryDirectory.isDirectory()) {
                throw new IOException("Recovery path exists and is not a directory");
            }
        } else if (!recoveryDirectory.mkdirs() && !recoveryDirectory.isDirectory()) {
            throw new IOException("Failed to create recovery directory");
        }

        var canonicalDir = recoveryDirectory.getCanonicalFile();
        var fileName = evidence.recoveryId() + ARTIFACT_FILE_SUFFIX;
        var targetFile = new File(canonicalDir, fileName);
        if (!canonicalDir.equals(targetFile.getParentFile())) {
            throw new IOException("Recovery artifact path escaped recovery directory");
        }

        var payload = toJson(evidence).getBytes(StandardCharsets.UTF_8);
        var tempFile = new File(
                canonicalDir,
                ".tmp-" + toLowerHex(ObserveAndroidCapabilities.secureRandomBytes(16)));
        if (!tempFile.createNewFile()) {
            throw new IOException("Failed to exclusively create temporary recovery artifact");
        }

        boolean moved = false;
        try {
            try (var output = new FileOutputStream(tempFile)) {
                output.write(payload);
                output.flush();
                output.getFD().sync();
            }

            if (!tempFile.renameTo(targetFile)) {
                throw new IOException("Failed to atomically rename temporary recovery artifact");
            }
            moved = true;
            return targetFile;
        } finally {
            if (!moved && tempFile.exists()) {
                // Best-effort cleanup of temp file on failure.
                boolean ignored = tempFile.delete();
            }
        }
    }

    /**
     * Escapes a Java string for safe embedding inside a JSON string literal.
     */
    public static String escapeJson(String value) {
        if (value == null || value.isEmpty()) {
            return "";
        }
        var out = new StringBuilder(value.length() + 16);
        for (int index = 0; index < value.length(); index++) {
            char ch = value.charAt(index);
            switch (ch) {
                case '"' -> out.append("\\\"");
                case '\\' -> out.append("\\\\");
                case '\b' -> out.append("\\b");
                case '\f' -> out.append("\\f");
                case '\n' -> out.append("\\n");
                case '\r' -> out.append("\\r");
                case '\t' -> out.append("\\t");
                default -> {
                    if (ch < 0x20) {
                        out.append(String.format(Locale.ROOT, "\\u%04x", (int) ch));
                    } else {
                        out.append(ch);
                    }
                }
            }
        }
        return out.toString();
    }

    /**
     * Pure Java RFC 4648 Base64 encoder compatible with Android API 24 and JVM 17 tests.
     */
    public static String encodeBase64(byte[] input) {
        if (input == null || input.length == 0) {
            return "";
        }
        var out = new StringBuilder(((input.length + 2) / 3) * 4);
        int index = 0;
        while (index < input.length) {
            int b0 = input[index++] & 0xFF;
            int b1 = index < input.length ? (input[index++] & 0xFF) : -1;
            int b2 = index < input.length ? (input[index++] & 0xFF) : -1;

            out.append(BASE64_ALPHABET[b0 >>> 2]);
            if (b1 < 0) {
                out.append(BASE64_ALPHABET[(b0 & 0x03) << 4]);
                out.append('=');
                out.append('=');
            } else if (b2 < 0) {
                out.append(BASE64_ALPHABET[((b0 & 0x03) << 4) | (b1 >>> 4)]);
                out.append(BASE64_ALPHABET[(b1 & 0x0F) << 2]);
                out.append('=');
            } else {
                out.append(BASE64_ALPHABET[((b0 & 0x03) << 4) | (b1 >>> 4)]);
                out.append(BASE64_ALPHABET[((b1 & 0x0F) << 2) | (b2 >>> 6)]);
                out.append(BASE64_ALPHABET[b2 & 0x3F]);
            }
        }
        return out.toString();
    }

    static String sanitizeToken(String raw) {
        if (raw == null || raw.isEmpty()) {
            return "";
        }
        var out = new StringBuilder(Math.min(raw.length(), 128));
        for (int index = 0; index < raw.length() && out.length() < 128; index++) {
            char ch = raw.charAt(index);
            if ((ch >= 'a' && ch <= 'z')
                    || (ch >= 'A' && ch <= 'Z')
                    || (ch >= '0' && ch <= '9')
                    || ch == '-'
                    || ch == '_') {
                out.append(ch);
            }
        }
        return out.toString();
    }

    static String clampText(String raw, int maxLength) {
        if (raw == null) {
            return "";
        }
        if (raw.length() <= maxLength) {
            return raw;
        }
        return raw.substring(0, maxLength);
    }

    static String toLowerHex(byte[] bytes) {
        var chars = new char[bytes.length * 2];
        for (int index = 0; index < bytes.length; index++) {
            int value = bytes[index] & 0xFF;
            chars[index * 2] = HEX_DIGITS[value >>> 4];
            chars[index * 2 + 1] = HEX_DIGITS[value & 0x0F];
        }
        return new String(chars);
    }

    private static String normalizeEventId(String raw) {
        if (raw != null && raw.length() == 32 && isLowerHex(raw)) {
            return raw;
        }
        return generateEventIdHex();
    }

    private static boolean isLowerHex(String text) {
        boolean anyNonZero = false;
        for (int index = 0; index < text.length(); index++) {
            char ch = text.charAt(index);
            boolean hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            if (!hex) {
                return false;
            }
            if (ch != '0') {
                anyNonZero = true;
            }
        }
        return anyNonZero;
    }

    private static boolean isLikelyAppClass(String className) {
        return !(className.startsWith("java.")
                || className.startsWith("javax.")
                || className.startsWith("android.")
                || className.startsWith("androidx.")
                || className.startsWith("dalvik.")
                || className.startsWith("com.android.")
                || className.startsWith("sun.")
                || className.startsWith("jdk."));
    }

    private static <T> List<T> boundList(List<T> input, int maxSize) {
        if (input == null || input.isEmpty()) {
            return Collections.emptyList();
        }
        var copy = new java.util.ArrayList<T>(Math.min(input.size(), maxSize));
        for (var item : input) {
            if (item == null) {
                continue;
            }
            copy.add(item);
            if (copy.size() >= maxSize) {
                break;
            }
        }
        return Collections.unmodifiableList(copy);
    }

    private static void appendFrozenSession(StringBuilder out, FrozenSession session) {
        out.append('{');
        appendStringField(out, "session_id", session.sessionId(), true);
        appendDoubleField(out, "session_started_seconds", session.sessionStartedSeconds(), false);
        appendStringField(out, "service", session.service(), false);
        appendStringField(out, "server_id", session.serverId(), false);
        appendStringField(out, "environment", session.environment(), false);
        appendStringField(out, "release", session.release(), false);
        appendStringField(out, "distribution", session.distribution(), false);
        appendStringField(out, "os_name", session.osName(), false);
        appendStringField(out, "os_version", session.osVersion(), false);
        appendStringField(out, "architecture", session.architecture(), false);
        appendStringField(out, "device_model", session.deviceModel(), false);
        appendStringField(out, "process_id", session.processId(), false);
        out.append('}');
    }

    private static void appendException(StringBuilder out, ExceptionEntry entry) {
        out.append('{');
        appendStringField(out, "type", entry.type(), true);
        appendStringField(out, "value", entry.value(), false);
        appendStringField(out, "module", entry.module(), false);
        appendStringField(out, "mechanism_type", entry.mechanismType(), false);
        appendBooleanField(out, "handled", entry.handled(), false);
        out.append(",\"frames\":[");
        appendFrames(out, entry.frames());
        out.append("]}");
    }

    private static void appendThread(StringBuilder out, ThreadDump thread) {
        out.append('{');
        appendLongField(out, "id", thread.threadId(), true);
        appendStringField(out, "name", thread.name(), false);
        appendStringField(out, "state", thread.state(), false);
        appendBooleanField(out, "crashed", thread.crashed(), false);
        appendBooleanField(out, "current", thread.current(), false);
        out.append(",\"frames\":[");
        appendFrames(out, thread.frames());
        out.append("]}");
    }

    private static void appendFrames(StringBuilder out, List<StackFrame> frames) {
        for (int index = 0; index < frames.size(); index++) {
            if (index > 0) {
                out.append(',');
            }
            var frame = frames.get(index);
            out.append('{');
            appendStringField(out, "module", frame.module(), true);
            appendStringField(out, "filename", frame.filename(), false);
            appendStringField(out, "function", frame.function(), false);
            appendIntField(out, "line_number", frame.lineNumber(), false);
            appendBooleanField(out, "native_method", frame.nativeMethod(), false);
            appendBooleanField(out, "in_app", frame.inApp(), false);
            out.append('}');
        }
    }

    private static void appendDetail(StringBuilder out, EvidenceDetail detail) {
        out.append('{');
        if (detail instanceof JvmExceptionDetail jvm) {
            appendStringField(out, "type", "jvm_exception", true);
            appendStringField(out, "thread_name", jvm.threadName(), false);
            appendLongField(out, "thread_id", jvm.threadId(), false);
            appendIntField(out, "dropped_cause_count", jvm.droppedCauseCount(), false);
            appendIntField(out, "dropped_frame_count", jvm.droppedFrameCount(), false);
        } else if (detail instanceof AnrDetail anr) {
            appendStringField(out, "type", "anr", true);
            appendLongField(out, "stall_duration_ms", anr.stallDurationMs(), false);
            appendBooleanField(out, "thread_dump_attached", anr.threadDumpAttached(), false);
            appendStringField(out, "detector_source", anr.detectorSource(), false);
        } else if (detail instanceof ExitInfoDetail exitInfo) {
            appendStringField(out, "type", "application_exit_info", true);
            appendIntField(out, "reason_code", exitInfo.reasonCode(), false);
            appendStringField(out, "reason_name", exitInfo.reasonName(), false);
            appendIntField(out, "status_code", exitInfo.statusCode(), false);
            appendIntField(out, "importance", exitInfo.importance(), false);
            appendLongField(out, "exit_timestamp_ms", exitInfo.exitTimestampMs(), false);
            appendStringField(out, "description", exitInfo.description(), false);
            appendBooleanField(out, "trace_truncated", exitInfo.traceTruncated(), false);
        }
        out.append('}');
    }

    private static void appendStringField(
            StringBuilder out, String key, String value, boolean first) {
        if (!first) {
            out.append(',');
        }
        out.append('"')
                .append(key)
                .append("\":\"")
                .append(escapeJson(value))
                .append('"');
    }

    private static void appendIntField(StringBuilder out, String key, int value, boolean first) {
        if (!first) {
            out.append(',');
        }
        out.append('"').append(key).append("\":").append(value);
    }

    private static void appendLongField(StringBuilder out, String key, long value, boolean first) {
        if (!first) {
            out.append(',');
        }
        out.append('"').append(key).append("\":").append(value);
    }

    private static void appendDoubleField(
            StringBuilder out, String key, double value, boolean first) {
        if (!first) {
            out.append(',');
        }
        var safeValue = Double.isFinite(value) ? value : 0.0;
        out.append('"')
                .append(key)
                .append("\":")
                .append(String.format(Locale.ROOT, "%.6f", safeValue));
    }

    private static void appendBooleanField(
            StringBuilder out, String key, boolean value, boolean first) {
        if (!first) {
            out.append(',');
        }
        out.append('"').append(key).append("\":").append(value);
    }
}
