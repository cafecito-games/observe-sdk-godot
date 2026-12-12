// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

package games.cafecito.observe;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import games.cafecito.observe.ObserveAndroidHttpAdapter.CancellationHandle;
import games.cafecito.observe.ObserveAndroidHttpAdapter.HttpRequest;
import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;

public final class ObserveAndroidHttpAdapterTest {
    private ServerSocket serverSocket;
    private ExecutorService serverPool;
    private final AtomicBoolean running = new AtomicBoolean(false);
    private String baseUrl;
    private final AtomicInteger redirectTargetHits = new AtomicInteger(0);
    private final AtomicReference<byte[]> lastPostBody = new AtomicReference<>(new byte[0]);
    private final AtomicReference<String> lastCustomHeader = new AtomicReference<>("");
    private CountDownLatch slowHandlerEntered;

    @Before
    public void setUp() throws IOException {
        redirectTargetHits.set(0);
        lastPostBody.set(new byte[0]);
        lastCustomHeader.set("");
        slowHandlerEntered = new CountDownLatch(1);

        serverSocket = new ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"));
        baseUrl = "http://127.0.0.1:" + serverSocket.getLocalPort();
        running.set(true);
        serverPool = Executors.newCachedThreadPool();
        serverPool.submit(this::acceptLoop);
    }

    @After
    public void tearDown() throws IOException {
        running.set(false);
        if (serverSocket != null) {
            serverSocket.close();
        }
        if (serverPool != null) {
            serverPool.shutdownNow();
        }
    }

    private void acceptLoop() {
        while (running.get()) {
            try {
                var client = serverSocket.accept();
                serverPool.submit(() -> handleClient(client));
            } catch (IOException ignored) {
                if (!running.get()) {
                    break;
                }
            }
        }
    }

    private void handleClient(Socket socket) {
        try (var client = socket) {
            var input = new BufferedInputStream(client.getInputStream());
            var requestLine = readLine(input);
            if (requestLine == null || requestLine.isEmpty()) {
                return;
            }
            var parts = requestLine.split(" ");
            var path = parts.length >= 2 ? parts[1] : "/";

            var headers = new LinkedHashMap<String, String>();
            int contentLength = 0;
            String line;
            while ((line = readLine(input)) != null && !line.isEmpty()) {
                int colon = line.indexOf(':');
                if (colon > 0) {
                    var name = line.substring(0, colon).trim().toLowerCase(Locale.ROOT);
                    var value = line.substring(colon + 1).trim();
                    headers.put(name, value);
                    if ("content-length".equals(name)) {
                        contentLength = Integer.parseInt(value);
                    }
                }
            }

            var body = new byte[Math.max(0, contentLength)];
            int offset = 0;
            while (offset < body.length) {
                int read = input.read(body, offset, body.length - offset);
                if (read < 0) {
                    break;
                }
                offset += read;
            }

            var output = client.getOutputStream();
            switch (path) {
                case "/ok" -> {
                    lastPostBody.set(body);
                    lastCustomHeader.set(headers.getOrDefault("x-observe-test", ""));
                    var reply = "{\"id\":\"accepted\"}".getBytes(StandardCharsets.UTF_8);
                    var header = "HTTP/1.1 200 OK\r\n"
                            + "Content-Type: application/json\r\n"
                            + "Content-Length: " + reply.length + "\r\n"
                            + "Connection: close\r\n\r\n";
                    output.write(header.getBytes(StandardCharsets.US_ASCII));
                    output.write(reply);
                    output.flush();
                }
                case "/redirect" -> {
                    var header = "HTTP/1.1 302 Found\r\n"
                            + "Location: " + baseUrl + "/redirect-target\r\n"
                            + "Content-Length: 0\r\n"
                            + "Connection: close\r\n\r\n";
                    output.write(header.getBytes(StandardCharsets.US_ASCII));
                    output.flush();
                }
                case "/redirect-target" -> {
                    redirectTargetHits.incrementAndGet();
                    var reply = "should-not-follow".getBytes(StandardCharsets.UTF_8);
                    var header = "HTTP/1.1 200 OK\r\n"
                            + "Content-Length: " + reply.length + "\r\n"
                            + "Connection: close\r\n\r\n";
                    output.write(header.getBytes(StandardCharsets.US_ASCII));
                    output.write(reply);
                    output.flush();
                }
                case "/large" -> {
                    var largeBody = new byte[128 * 1024];
                    Arrays.fill(largeBody, (byte) 'A');
                    var header = "HTTP/1.1 200 OK\r\n"
                            + "Content-Length: " + largeBody.length + "\r\n"
                            + "Connection: close\r\n\r\n";
                    output.write(header.getBytes(StandardCharsets.US_ASCII));
                    output.write(largeBody);
                    output.flush();
                }
                case "/slow" -> {
                    slowHandlerEntered.countDown();
                    try {
                        Thread.sleep(3_000L);
                    } catch (InterruptedException ignored) {
                        Thread.currentThread().interrupt();
                        return;
                    }
                    var reply = "late".getBytes(StandardCharsets.UTF_8);
                    var header = "HTTP/1.1 200 OK\r\n"
                            + "Content-Length: " + reply.length + "\r\n"
                            + "Connection: close\r\n\r\n";
                    output.write(header.getBytes(StandardCharsets.US_ASCII));
                    output.write(reply);
                    output.flush();
                }
                default -> {
                    var header = "HTTP/1.1 404 Not Found\r\n"
                            + "Content-Length: 0\r\n"
                            + "Connection: close\r\n\r\n";
                    output.write(header.getBytes(StandardCharsets.US_ASCII));
                    output.flush();
                }
            }
        } catch (IOException ignored) {
            // Expected when client disconnects early on truncation, timeout, or cancellation.
        }
    }

    private static String readLine(InputStream input) throws IOException {
        var buffer = new ByteArrayOutputStream(64);
        int prev = -1;
        int current;
        while ((current = input.read()) != -1) {
            if (current == '\n') {
                byte[] raw = buffer.toByteArray();
                int len = (prev == '\r' && raw.length > 0) ? raw.length - 1 : raw.length;
                return new String(raw, 0, len, StandardCharsets.US_ASCII);
            }
            buffer.write(current);
            prev = current;
        }
        return buffer.size() == 0 ? null : buffer.toString(StandardCharsets.US_ASCII.name());
    }

    @Test
    public void postsBodyAndReturns200Response() {
        var adapter = new ObserveAndroidHttpAdapter();
        var payload = "envelope-bytes".getBytes(StandardCharsets.UTF_8);
        var request = new HttpRequest(
                baseUrl + "/ok",
                Map.of("Content-Type", "application/octet-stream", "X-Observe-Test", "yes"),
                payload,
                5_000,
                ObserveAndroidHttpAdapter.DEFAULT_MAX_RESPONSE_BYTES);

        var response = adapter.send(request, (CancellationHandle) null);

        assertEquals(200, response.statusCode());
        assertFalse(response.networkError());
        assertFalse(response.timedOut());
        assertFalse(response.tlsError());
        assertFalse(response.cancelled());
        assertFalse(response.responseTruncated());
        assertEquals("{\"id\":\"accepted\"}", new String(response.body(), StandardCharsets.UTF_8));
        assertArrayEquals(payload, lastPostBody.get());
        assertEquals("yes", lastCustomHeader.get());
    }

    @Test
    public void doesNotFollow302Redirects() {
        var adapter = new ObserveAndroidHttpAdapter();
        var request = new HttpRequest(
                baseUrl + "/redirect",
                Map.of("Authorization", "Bearer secret"),
                "payload".getBytes(StandardCharsets.UTF_8),
                5_000,
                ObserveAndroidHttpAdapter.DEFAULT_MAX_RESPONSE_BYTES);

        var response = adapter.send(request, (CancellationHandle) null);

        assertEquals(302, response.statusCode());
        assertFalse(response.networkError());
        assertEquals(0, redirectTargetHits.get());
    }

    @Test
    public void caps128KiBResponseBodyAt64KiB() {
        var adapter = new ObserveAndroidHttpAdapter();
        var request = new HttpRequest(
                baseUrl + "/large",
                Map.of(),
                "ping".getBytes(StandardCharsets.UTF_8),
                5_000,
                ObserveAndroidHttpAdapter.DEFAULT_MAX_RESPONSE_BYTES);

        var response = adapter.send(request, (CancellationHandle) null);

        assertEquals(200, response.statusCode());
        assertEquals(ObserveAndroidHttpAdapter.DEFAULT_MAX_RESPONSE_BYTES, response.body().length);
        assertTrue(response.responseTruncated());
    }

    @Test
    public void reportsReadTimeoutPromptly() {
        var adapter = new ObserveAndroidHttpAdapter();
        var request = new HttpRequest(
                baseUrl + "/slow",
                Map.of(),
                "ping".getBytes(StandardCharsets.UTF_8),
                200,
                ObserveAndroidHttpAdapter.DEFAULT_MAX_RESPONSE_BYTES);

        var response = adapter.send(request, (CancellationHandle) null);

        assertEquals(0, response.statusCode());
        assertTrue(response.timedOut());
        assertTrue(response.requestTransmitted());
        assertFalse(response.cancelled());
    }

    @Test
    public void cancelsInFlightRequestViaDisconnect() throws InterruptedException {
        var adapter = new ObserveAndroidHttpAdapter();
        var handle = new CancellationHandle();
        var request = new HttpRequest(
                baseUrl + "/slow",
                Map.of(),
                "ping".getBytes(StandardCharsets.UTF_8),
                10_000,
                ObserveAndroidHttpAdapter.DEFAULT_MAX_RESPONSE_BYTES);

        var responseRef = new AtomicReference<ObserveAndroidHttpAdapter.HttpResponse>();
        var done = new CountDownLatch(1);
        var worker = new Thread(() -> {
            responseRef.set(adapter.send(request, handle));
            done.countDown();
        });
        worker.start();

        assertTrue(slowHandlerEntered.await(2, TimeUnit.SECONDS));
        long cancelStart = System.nanoTime();
        handle.cancel();

        assertTrue(done.await(2, TimeUnit.SECONDS));
        long cancelElapsedMs = TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - cancelStart);
        assertTrue(
                "Cancellation should return promptly, took " + cancelElapsedMs + " ms",
                cancelElapsedMs < 1_500L);
        assertTrue(responseRef.get().cancelled());
    }
}
