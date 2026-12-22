# ADR 0005: Core Delivery Policy Over Narrow Native HTTP and POSIX Primitives

- Status: accepted, amended for Windows by [ADR 0014](0014-windows-runtime.md)
- Date: 2026-12-11

## Context

The SDK requires asynchronous background HTTPS delivery with disabled redirects, strict TLS
verification, bounded response bodies (64 KiB), prompt cancellation, and deterministic shutdown
while Godot is dismantling engine subsystems. `docs/dependencies.md` Open Gate #2 asked whether a
shared Godot `HTTPClient` transport can satisfy this contract or whether only the HTTP I/O adapter
should use native OS networking.

## Evidence

Inspection of `cafecito-games/godot` (`core/io/http_client_tcp.cpp`, `core/io/ip.cpp`,
`modules/mbedtls/stream_peer_mbedtls.cpp`) and empirical prototypes in
`spikes/platforms/platform_feasibility.cpp` established:

- Godot `HTTPClient` depends on engine singletons (`IP`, `OS`, `ObjectDB`) and bundled mbedTLS,
  creating teardown use-after-free hazards during shutdown, lacking cross-thread socket cancel
  wakeups, bypassing Apple ATS and Android `NetworkSecurityConfig`/proxy stores, and preventing
  Godot-free C++ unit/sanitizer testing of `src/transport`.
- Native platform HTTP adapters pass the full matrix (background thread, disabled 302 redirects,
  64 KiB bounded body abort, timeout, prompt cancellation) cleanly without Godot dependencies.
- On Android `minSdk 24`, bionic `<sys/random.h>` marks `getrandom()` as `__INTRODUCED_IN(28)`.
  Using `syscall(SYS_getrandom, ...)` with an `ENOSYS`-only fallback to `/dev/urandom` compiles and
  links cleanly on both Android API 24 and Linux x86_64 while remaining fail-closed.

## Decision

1. `src/transport` (100% Godot-free C++20) owns all delivery policy: bounded queue, FIFO batching,
   atomic persistent spool, priority classes, quarantine, retries, `Retry-After` and
   `X-Sentry-Rate-Limits` parsing, exponential backoff with jitter, watermarks, shutdown,
   statistics, client reports, and auth header construction.
2. Network I/O sits behind a narrow `HttpTransportAdapter` interface implemented per platform:
   - **macOS arm64 & iOS arm64**: `NSURLSession` (`ephemeral` configuration, delegate returns `nil`
     for redirects, streaming data delegate cancels at 64 KiB, `task.cancel()` on cancellation).
   - **Android arm64-v8a & x86_64**: `HttpURLConnection`/`HttpsURLConnection` via JNI
     (`setInstanceFollowRedirects(false)`, connect/read timeouts, bounded 64 KiB read loop,
     `disconnect()` on cancellation).
   - **Linux x86_64**: `libcurl` using `curl_multi` (`curl_multi_wait` + `curl_multi_wakeup` for
     sub-millisecond cancellation, `CURLOPT_FOLLOWLOCATION=0`, `CURLOPT_SSL_VERIFYPEER=1`,
     `CURLOPT_SSL_VERIFYHOST=2`, `CURLOPT_NOSIGNAL=1`, 64 KiB write cap).
   - **Unit tests**: Deterministic `FakeHttpTransportAdapter` and local loopback HTTP test server.
3. Secure randomness uses `SecRandomCopyBytes` on Apple and `syscall(SYS_getrandom)` with
   `ENOSYS`-only `/dev/urandom` fallback on Linux and Android. Atomic file replacement uses
   CSPRNG-named temp files (`O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC`, mode `0600`),
   `F_FULLFSYNC` (Apple) / `fsync` (Linux/Android), `rename`, and directory `fsync`.

## Consequences

- `src/transport` can be verified under ASan, TSan, and UBSan without starting Godot.
- Mobile networking automatically honors OS trust stores, ATS, `NetworkSecurityConfig`, and system
  proxies.
- Platform bridges remain narrow I/O/lifecycle adapters and never construct envelopes or own queues.
