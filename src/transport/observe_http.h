// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace observe::transport {

using HttpHeaderList = std::vector<std::pair<std::string, std::string>>;

struct HttpRequest {
	std::string url;
	HttpHeaderList headers;
	std::vector<uint8_t> body;
	uint32_t timeout_ms = core::kDefaultAttemptTimeoutMs;
	std::size_t max_response_bytes = core::kDefaultMaxErrorResponseBytes;
};

struct HttpResponse {
	int status_code = 0;
	HttpHeaderList headers;
	std::vector<uint8_t> body;
	bool network_error = false;
	bool timed_out = false;
	bool tls_error = false;
	bool cancelled = false;
	bool response_truncated = false;
	bool request_transmitted = false;
	std::string diagnostic;
};

// Narrow platform HTTP transport interface.
// Implementations own only blocking network I/O for one POST attempt:
// - Redirects must be disabled (3xx returned directly without forwarding auth headers).
// - TLS certificate and hostname verification must remain strictly enabled.
// - Response body capture must be bounded by `request.max_response_bytes`.
// - `cancel_flag` must abort in-flight I/O promptly.
// - `diagnostic` must never expose project keys or raw auth headers.
class HttpTransportAdapter {
public:
	virtual ~HttpTransportAdapter() = default;

	[[nodiscard]] virtual HttpResponse send(const HttpRequest &request,
											const std::atomic<bool> &cancel_flag) = 0;
};

// Redacts any private auth key segments and exact occurrences of `project_key` from diagnostics.
[[nodiscard]] std::string redact_diagnostic_message(std::string_view message,
													std::string_view project_key);

// Registers an explicit platform HTTP adapter (for example, the Android JNI HttpURLConnection
// bridge). Passing nullptr clears the override and restores OS default adapter selection.
// Thread safety: internally synchronized.
void set_platform_http_adapter(std::shared_ptr<HttpTransportAdapter> adapter);

// Returns the registered platform adapter if set, or the default native OS adapter (NSURLSession
// on Apple, dynamically loaded libcurl on Linux, WinHTTP on Windows), or nullptr if unavailable.
[[nodiscard]] std::shared_ptr<HttpTransportAdapter> get_default_http_adapter();

#if defined(__APPLE__)
[[nodiscard]] std::shared_ptr<HttpTransportAdapter> create_apple_http_adapter();
#endif

#if defined(__linux__) && !defined(__ANDROID__)
[[nodiscard]] std::shared_ptr<HttpTransportAdapter> create_linux_http_adapter();
#endif

#if defined(_WIN32)
[[nodiscard]] std::shared_ptr<HttpTransportAdapter> create_windows_http_adapter();
#endif

} // namespace observe::transport
