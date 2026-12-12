// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.SocketTimeoutException;
import java.net.URI;
import java.net.URL;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;
import java.util.regex.Pattern;
import javax.net.ssl.SSLException;

/**
 * Narrow Android HTTP I/O adapter built directly on {@link HttpURLConnection}.
 *
 * <p>Contract invariants:
 * <ul>
 *   <li>Redirects are strictly disabled ({@code setInstanceFollowRedirects(false)}) so ingest
 *       authentication headers are never forwarded.</li>
 *   <li>System TLS certificate and hostname verification remain strictly enabled with Android
 *       {@code NetworkSecurityConfig}; no custom permissive trust manager is installed.</li>
 *   <li>Response and error body capture is strictly bounded by {@code maxResponseBytes} (default
 *       64 KiB) with immediate disconnect on overflow.</li>
 *   <li>Cancellation polls {@link AtomicBoolean} across I/O boundaries and actively calls
 *       {@link HttpURLConnection#disconnect()} on in-flight requests.</li>
 * </ul>
 *
 * <p>Thread affinity: safe to call concurrently from background worker threads; never call on the
 * Android main thread.
 */
public final class ObserveAndroidHttpAdapter {
    public static final int DEFAULT_TIMEOUT_MS = 10_000;
    public static final int DEFAULT_MAX_RESPONSE_BYTES = 65_536;
    public static final int MAX_ALLOWED_RESPONSE_BYTES = 65_536;

    private static final int READ_CHUNK_BYTES = 4_096;
    private static final Pattern AUTH_KEY_PATTERN =
            Pattern.compile("(?i)([a-z0-9_]*key\\s*=\\s*)([^,\\s;]+)");

    /**
     * Immutable outbound HTTP POST request descriptor.
     */
    public record HttpRequest(
            String url,
            Map<String, String> headers,
            byte[] body,
            int timeoutMs,
            int maxResponseBytes) {
        public HttpRequest {
            url = url == null ? "" : url.trim();
            if (headers == null || headers.isEmpty()) {
                headers = Map.of();
            } else {
                var copy = new LinkedHashMap<String, String>(headers.size());
                for (var entry : headers.entrySet()) {
                    if (entry.getKey() != null && !entry.getKey().isBlank() && entry.getValue() != null) {
                        copy.put(entry.getKey(), entry.getValue());
                    }
                }
                headers = Collections.unmodifiableMap(copy);
            }
            body = body == null ? new byte[0] : Arrays.copyOf(body, body.length);
            timeoutMs = timeoutMs <= 0 ? DEFAULT_TIMEOUT_MS : timeoutMs;
            maxResponseBytes = maxResponseBytes <= 0
                    ? DEFAULT_MAX_RESPONSE_BYTES
                    : Math.min(maxResponseBytes, MAX_ALLOWED_RESPONSE_BYTES);
        }

        @Override
        public byte[] body() {
            return Arrays.copyOf(body, body.length);
        }
    }

    /**
     * Immutable outcome of one blocking HTTP attempt.
     */
    public record HttpResponse(
            int statusCode,
            Map<String, String> headers,
            byte[] body,
            boolean networkError,
            boolean timedOut,
            boolean tlsError,
            boolean cancelled,
            boolean responseTruncated,
            boolean requestTransmitted,
            String diagnostic) {
        public HttpResponse {
            headers = headers == null ? Map.of() : Collections.unmodifiableMap(new LinkedHashMap<>(headers));
            body = body == null ? new byte[0] : Arrays.copyOf(body, body.length);
            diagnostic = diagnostic == null ? "" : diagnostic;
        }

        public HttpResponse(
                int statusCode,
                Map<String, String> headers,
                byte[] body,
                boolean networkError,
                boolean timedOut,
                boolean tlsError,
                boolean cancelled,
                boolean responseTruncated,
                String diagnostic) {
            this(
                    statusCode,
                    headers,
                    body,
                    networkError,
                    timedOut,
                    tlsError,
                    cancelled,
                    responseTruncated,
                    statusCode > 0,
                    diagnostic);
        }

        @Override
        public byte[] body() {
            return Arrays.copyOf(body, body.length);
        }
    }

    /**
     * Cancellation token allowing another thread to abort an active {@link HttpURLConnection}
     * promptly via {@link HttpURLConnection#disconnect()}.
     */
    public static final class CancellationHandle {
        private final AtomicBoolean cancelled = new AtomicBoolean(false);
        private final AtomicReference<HttpURLConnection> activeConnection =
                new AtomicReference<>(null);

        /**
         * Returns whether cancellation has been requested for this attempt.
         */
        public boolean isCancelled() {
            return cancelled.get();
        }

        /**
         * Requests cancellation and immediately calls {@link HttpURLConnection#disconnect()} on any
         * bound active connection.
         */
        public void cancel() {
            cancelled.set(true);
            var connection = activeConnection.getAndSet(null);
            if (connection != null) {
                try {
                    connection.disconnect();
                } catch (RuntimeException ignored) {
                    // Best-effort abort.
                }
            }
        }

        void bind(HttpURLConnection connection) {
            activeConnection.set(connection);
            if (cancelled.get()) {
                var active = activeConnection.getAndSet(null);
                if (active != null) {
                    try {
                        active.disconnect();
                    } catch (RuntimeException ignored) {
                        // Best-effort abort.
                    }
                }
            }
        }

        void clear() {
            activeConnection.set(null);
        }
    }

    /**
     * Flat JNI-friendly transfer result consumed by the C++ JNI transport bridge.
     */
    public static final class NativeHttpResult {
        public final int statusCode;
        public final String[] headerKeys;
        public final String[] headerValues;
        public final byte[] body;
        public final boolean networkError;
        public final boolean timedOut;
        public final boolean tlsError;
        public final boolean cancelled;
        public final boolean responseTruncated;
        public final boolean requestTransmitted;
        public final String diagnostic;

        NativeHttpResult(HttpResponse response) {
            this.statusCode = response.statusCode();
            var keys = new ArrayList<String>(response.headers().size());
            var values = new ArrayList<String>(response.headers().size());
            for (var entry : response.headers().entrySet()) {
                keys.add(entry.getKey());
                values.add(entry.getValue());
            }
            this.headerKeys = keys.toArray(new String[0]);
            this.headerValues = values.toArray(new String[0]);
            this.body = response.body();
            this.networkError = response.networkError();
            this.timedOut = response.timedOut();
            this.tlsError = response.tlsError();
            this.cancelled = response.cancelled();
            this.responseTruncated = response.responseTruncated();
            this.requestTransmitted = response.requestTransmitted();
            this.diagnostic = response.diagnostic();
        }
    }

    private final ConcurrentHashMap<Long, CancellationHandle> inFlightNativeHandles =
            new ConcurrentHashMap<>();

    /**
     * Sends a single blocking HTTP POST request honoring timeouts, redirect prohibition, strict
     * TLS, bounded response capture, and cooperative/active cancellation.
     */
    public HttpResponse send(HttpRequest request, CancellationHandle cancellation) {
        Objects.requireNonNull(request, "request must not be null");
        var cancel = cancellation == null ? new CancellationHandle() : cancellation;

        if (cancel.isCancelled()) {
            return cancelledResponse();
        }

        URL targetUrl;
        try {
            var uri = URI.create(request.url());
            var scheme = uri.getScheme();
            if (scheme == null
                    || (!"http".equalsIgnoreCase(scheme) && !"https".equalsIgnoreCase(scheme))) {
                return errorResponse(false, false, "Unsupported HTTP URL scheme");
            }
            targetUrl = uri.toURL();
        } catch (IllegalArgumentException | IOException exc) {
            return errorResponse(false, false, "Invalid request URL: " + redactDiagnostic(exc.getMessage()));
        }

        boolean requestTransmitted = false;
        int receivedStatusCode = 0;
        Map<String, String> receivedHeaders = Map.of();
        HttpURLConnection connection = null;
        try {
            var rawConnection = targetUrl.openConnection();
            if (!(rawConnection instanceof HttpURLConnection httpConnection)) {
                return errorResponse(false, false, false, "URL did not open an HTTP connection");
            }
            connection = httpConnection;
            connection.setInstanceFollowRedirects(false);
            connection.setRequestMethod("POST");
            connection.setUseCaches(false);
            connection.setDoInput(true);
            connection.setDoOutput(true);
            connection.setConnectTimeout(request.timeoutMs());
            connection.setReadTimeout(request.timeoutMs());

            for (var header : request.headers().entrySet()) {
                connection.setRequestProperty(header.getKey(), header.getValue());
            }

            var payload = request.body();
            connection.setFixedLengthStreamingMode(payload.length);

            cancel.bind(connection);
            if (cancel.isCancelled()) {
                return cancelledResponse(false);
            }

            try (var output = connection.getOutputStream()) {
                if (payload.length > 0) {
                    output.write(payload);
                }
                output.flush();
                requestTransmitted = true;
            }

            if (cancel.isCancelled()) {
                return cancelledResponse(requestTransmitted);
            }

            receivedStatusCode = connection.getResponseCode();
            requestTransmitted = true;
            receivedHeaders = extractHeaders(connection);
            var stream = selectResponseStream(connection, receivedStatusCode);
            var readOutcome = readBoundedBody(stream, request.maxResponseBytes(), cancel, connection);

            if (cancel.isCancelled()) {
                return cancelledResponse(requestTransmitted);
            }

            return new HttpResponse(
                    receivedStatusCode,
                    receivedHeaders,
                    readOutcome.bytes(),
                    false,
                    false,
                    false,
                    false,
                    readOutcome.truncated(),
                    true,
                    "");
        } catch (SocketTimeoutException exc) {
            if (cancel.isCancelled()) {
                return cancelledResponse(requestTransmitted);
            }
            return errorResponse(
                    receivedStatusCode,
                    receivedHeaders,
                    true,
                    false,
                    requestTransmitted,
                    "HTTP request timed out: " + redactDiagnostic(exc.getMessage()));
        } catch (SSLException exc) {
            if (cancel.isCancelled()) {
                return cancelledResponse(requestTransmitted);
            }
            return errorResponse(
                    receivedStatusCode,
                    receivedHeaders,
                    false,
                    true,
                    requestTransmitted,
                    "TLS handshake or verification failed: " + redactDiagnostic(exc.getMessage()));
        } catch (IOException exc) {
            if (cancel.isCancelled()) {
                return cancelledResponse(requestTransmitted);
            }
            return errorResponse(
                    receivedStatusCode,
                    receivedHeaders,
                    false,
                    false,
                    requestTransmitted,
                    "HTTP transport error: " + redactDiagnostic(exc.getMessage()));
        } finally {
            cancel.clear();
            if (connection != null) {
                try {
                    connection.disconnect();
                } catch (RuntimeException ignored) {
                    // Best-effort cleanup.
                }
            }
        }
    }

    /**
     * Convenience overload accepting a plain {@link AtomicBoolean} cancellation flag.
     */
    public HttpResponse send(HttpRequest request, AtomicBoolean cancelFlag) {
        if (cancelFlag == null) {
            return send(request, (CancellationHandle) null);
        }
        var handle = new CancellationHandle();
        if (cancelFlag.get()) {
            handle.cancel();
            return cancelledResponse();
        }
        return sendWithAtomicFlag(request, cancelFlag, handle);
    }

    /**
     * JNI entry point called by the C++ Android HTTP transport adapter.
     */
    public NativeHttpResult sendFromNative(
            long requestId,
            String url,
            String[] headerKeys,
            String[] headerValues,
            byte[] body,
            int timeoutMs,
            int maxResponseBytes) {
        var headers = new LinkedHashMap<String, String>();
        if (headerKeys != null && headerValues != null) {
            int count = Math.min(headerKeys.length, headerValues.length);
            for (int index = 0; index < count; index++) {
                if (headerKeys[index] != null && headerValues[index] != null) {
                    headers.put(headerKeys[index], headerValues[index]);
                }
            }
        }
        var handle = new CancellationHandle();
        inFlightNativeHandles.put(requestId, handle);
        try {
            var request = new HttpRequest(url, headers, body, timeoutMs, maxResponseBytes);
            return new NativeHttpResult(send(request, handle));
        } finally {
            inFlightNativeHandles.remove(requestId, handle);
        }
    }

    /**
     * Cancels an active native-initiated HTTP request by disconnecting its underlying socket.
     */
    public void cancelNativeRequest(long requestId) {
        var handle = inFlightNativeHandles.get(requestId);
        if (handle != null) {
            handle.cancel();
        }
    }

    /**
     * Redacts credential key fragments from transport diagnostics.
     */
    public static String redactDiagnostic(String message) {
        if (message == null || message.isEmpty()) {
            return "";
        }
        return AUTH_KEY_PATTERN.matcher(message).replaceAll("$1[REDACTED]");
    }

    private HttpResponse sendWithAtomicFlag(
            HttpRequest request, AtomicBoolean cancelFlag, CancellationHandle handle) {
        // Poll the atomic flag on a lightweight watcher only if the caller passed a raw flag.
        var completed = new AtomicBoolean(false);
        var watcher = new Thread(
                () -> {
                    while (!completed.get()) {
                        if (cancelFlag.get()) {
                            handle.cancel();
                            return;
                        }
                        try {
                            Thread.sleep(10L);
                        } catch (InterruptedException ignored) {
                            return;
                        }
                    }
                },
                "Observe-HTTP-CancelWatcher");
        watcher.setDaemon(true);
        watcher.start();
        try {
            return send(request, handle);
        } finally {
            completed.set(true);
            watcher.interrupt();
        }
    }

    private record BoundedRead(byte[] bytes, boolean truncated) {}

    private static BoundedRead readBoundedBody(
            InputStream stream,
            int maxResponseBytes,
            CancellationHandle cancel,
            HttpURLConnection connection)
            throws IOException {
        if (stream == null) {
            return new BoundedRead(new byte[0], false);
        }
        try (var input = stream) {
            var output = new ByteArrayOutputStream(Math.min(maxResponseBytes, 4_096));
            var chunk = new byte[READ_CHUNK_BYTES];
            int remaining = maxResponseBytes;
            boolean truncated = false;

            while (remaining > 0) {
                if (cancel.isCancelled()) {
                    connection.disconnect();
                    return new BoundedRead(new byte[0], false);
                }
                int toRead = Math.min(chunk.length, remaining);
                int read = input.read(chunk, 0, toRead);
                if (read < 0) {
                    break;
                }
                if (read > 0) {
                    output.write(chunk, 0, read);
                    remaining -= read;
                }
            }

            if (remaining == 0 && !cancel.isCancelled()) {
                int extraByte = input.read();
                if (extraByte != -1) {
                    truncated = true;
                    connection.disconnect();
                }
            }

            return new BoundedRead(output.toByteArray(), truncated);
        }
    }

    private static InputStream selectResponseStream(HttpURLConnection connection, int statusCode) {
        try {
            if (statusCode >= 200 && statusCode < 400) {
                return connection.getInputStream();
            }
            return connection.getErrorStream();
        } catch (IOException ignored) {
            return connection.getErrorStream();
        }
    }

    private static Map<String, String> extractHeaders(HttpURLConnection connection) {
        var result = new LinkedHashMap<String, String>();
        var rawHeaders = connection.getHeaderFields();
        if (rawHeaders == null) {
            return Map.of();
        }
        for (var entry : rawHeaders.entrySet()) {
            var name = entry.getKey();
            var values = entry.getValue();
            if (name == null || name.isBlank() || values == null || values.isEmpty()) {
                continue;
            }
            var joined = String.join(", ", values);
            result.put(name.toLowerCase(Locale.ROOT), joined);
        }
        return result;
    }

    private static HttpResponse cancelledResponse() {
        return cancelledResponse(false);
    }

    private static HttpResponse cancelledResponse(boolean requestTransmitted) {
        return new HttpResponse(
                0,
                Map.of(),
                new byte[0],
                false,
                false,
                false,
                true,
                false,
                requestTransmitted,
                "Request cancelled");
    }

    private static HttpResponse errorResponse(boolean timedOut, boolean tlsError, String diagnostic) {
        return errorResponse(timedOut, tlsError, false, diagnostic);
    }

    private static HttpResponse errorResponse(
            boolean timedOut, boolean tlsError, boolean requestTransmitted, String diagnostic) {
        return errorResponse(0, Map.of(), timedOut, tlsError, requestTransmitted, diagnostic);
    }

    private static HttpResponse errorResponse(
            int statusCode,
            Map<String, String> headers,
            boolean timedOut,
            boolean tlsError,
            boolean requestTransmitted,
            String diagnostic) {
        return new HttpResponse(
                statusCode,
                headers,
                new byte[0],
                !timedOut && !tlsError,
                timedOut,
                tlsError,
                false,
                statusCode > 0,
                requestTransmitted || statusCode > 0,
                diagnostic);
    }
}
