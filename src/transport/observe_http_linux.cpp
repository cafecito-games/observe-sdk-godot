// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_http.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <chrono>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <string_view>

namespace observe::transport {
namespace {

// Stable libcurl ABI types and constants used via dynamic loading of libcurl.so.4.
using CurlEasy = void;
using CurlMulti = void;
struct CurlSlist {
	char *data;
	CurlSlist *next;
};

struct CurlMsg {
	int msg;
	CurlEasy *easy_handle;
	union {
		void *whatever;
		int result;
	} data;
};

constexpr int kCurlGlobalDefault = 3;
constexpr int kCurlMsgDone = 1;

constexpr int kCurlOptUrl = 10002;
constexpr int kCurlOptWriteData = 10001;
constexpr int kCurlOptPostFields = 10015;
constexpr int kCurlOptHttpHeader = 10023;
constexpr int kCurlOptHeaderData = 10029;
constexpr int kCurlOptPost = 47;
constexpr int kCurlOptFollowLocation = 52;
constexpr int kCurlOptSslVerifyPeer = 64;
constexpr int kCurlOptSslVerifyHost = 81;
constexpr int kCurlOptNoSignal = 99;
constexpr int kCurlOptTimeoutMs = 155;
constexpr int kCurlOptPostFieldSizeLarge = 30120;
constexpr int kCurlOptWriteFunction = 20011;
constexpr int kCurlOptHeaderFunction = 20079;

constexpr int kCurlInfoResponseCode = 0x200002;
constexpr int kCurlInfoSizeUploadT = 0x600007;

constexpr int kCurleOk = 0;
constexpr int kCurleWriteError = 23;
constexpr int kCurleOperationTimedOut = 28;
constexpr int kCurleSslConnectError = 35;
constexpr int kCurleSslCertProblem = 58;
constexpr int kCurleSslCipher = 59;
constexpr int kCurlePeerFailedVerification = 60;
constexpr int kCurleSslCacertBadFile = 77;
constexpr int kCurleSslIssuerError = 83;
constexpr int kCurleSslPinnedPubKeyNotMatch = 90;
constexpr int kCurleSslInvalidCertStatus = 91;

using CurlWriteCallback = std::size_t (*)(char *, std::size_t, std::size_t, void *);

struct LibCurlApi {
	void *handle = nullptr;
	int (*global_init)(long) = nullptr;
	CurlEasy *(*easy_init)() = nullptr;
	void (*easy_cleanup)(CurlEasy *) = nullptr;
	int (*easy_setopt)(CurlEasy *, int, ...) = nullptr;
	int (*easy_getinfo)(CurlEasy *, int, ...) = nullptr;
	CurlSlist *(*slist_append)(CurlSlist *, const char *) = nullptr;
	void (*slist_free_all)(CurlSlist *) = nullptr;
	CurlMulti *(*multi_init)() = nullptr;
	int (*multi_cleanup)(CurlMulti *) = nullptr;
	int (*multi_add_handle)(CurlMulti *, CurlEasy *) = nullptr;
	int (*multi_remove_handle)(CurlMulti *, CurlEasy *) = nullptr;
	int (*multi_perform)(CurlMulti *, int *) = nullptr;
	int (*multi_wait)(CurlMulti *, void *, unsigned int, int, int *) = nullptr;
	int (*multi_wakeup)(CurlMulti *) = nullptr;
	CurlMsg *(*multi_info_read)(CurlMulti *, int *) = nullptr;

	[[nodiscard]] bool valid() const noexcept {
		return handle != nullptr && global_init != nullptr && easy_init != nullptr &&
			   easy_cleanup != nullptr && easy_setopt != nullptr && easy_getinfo != nullptr &&
			   slist_append != nullptr && slist_free_all != nullptr && multi_init != nullptr &&
			   multi_cleanup != nullptr && multi_add_handle != nullptr &&
			   multi_remove_handle != nullptr && multi_perform != nullptr &&
			   multi_wait != nullptr && multi_info_read != nullptr;
	}
};

template <typename Fn> [[nodiscard]] Fn load_symbol(void *handle, const char *name) noexcept {
	Fn fn = nullptr;
	void *raw = ::dlsym(handle, name);
	std::memcpy(&fn, &raw, sizeof(fn));
	return fn;
}

const LibCurlApi *get_libcurl_api() {
	static std::once_flag init_once;
	static LibCurlApi api;
	std::call_once(init_once, []() {
		api.handle = ::dlopen("libcurl.so.4", RTLD_LAZY | RTLD_LOCAL);
		if (api.handle == nullptr) {
			api.handle = ::dlopen("libcurl.so", RTLD_LAZY | RTLD_LOCAL);
		}
		if (api.handle == nullptr) {
			return;
		}
		api.global_init = load_symbol<decltype(api.global_init)>(api.handle, "curl_global_init");
		api.easy_init = load_symbol<decltype(api.easy_init)>(api.handle, "curl_easy_init");
		api.easy_cleanup = load_symbol<decltype(api.easy_cleanup)>(api.handle, "curl_easy_cleanup");
		api.easy_setopt = load_symbol<decltype(api.easy_setopt)>(api.handle, "curl_easy_setopt");
		api.easy_getinfo = load_symbol<decltype(api.easy_getinfo)>(api.handle, "curl_easy_getinfo");
		api.slist_append = load_symbol<decltype(api.slist_append)>(api.handle, "curl_slist_append");
		api.slist_free_all =
			load_symbol<decltype(api.slist_free_all)>(api.handle, "curl_slist_free_all");
		api.multi_init = load_symbol<decltype(api.multi_init)>(api.handle, "curl_multi_init");
		api.multi_cleanup =
			load_symbol<decltype(api.multi_cleanup)>(api.handle, "curl_multi_cleanup");
		api.multi_add_handle =
			load_symbol<decltype(api.multi_add_handle)>(api.handle, "curl_multi_add_handle");
		api.multi_remove_handle =
			load_symbol<decltype(api.multi_remove_handle)>(api.handle, "curl_multi_remove_handle");
		api.multi_perform =
			load_symbol<decltype(api.multi_perform)>(api.handle, "curl_multi_perform");
		api.multi_wait = load_symbol<decltype(api.multi_wait)>(api.handle, "curl_multi_wait");
		api.multi_wakeup = load_symbol<decltype(api.multi_wakeup)>(api.handle, "curl_multi_wakeup");
		api.multi_info_read =
			load_symbol<decltype(api.multi_info_read)>(api.handle, "curl_multi_info_read");

		if (api.valid()) {
			(void)api.global_init(kCurlGlobalDefault);
		}
	});
	return api.valid() ? &api : nullptr;
}

[[nodiscard]] bool is_curl_tls_error(int code) noexcept {
	switch (code) {
	case kCurleSslConnectError:
	case kCurleSslCertProblem:
	case kCurleSslCipher:
	case kCurlePeerFailedVerification:
	case kCurleSslCacertBadFile:
	case kCurleSslIssuerError:
	case kCurleSslPinnedPubKeyNotMatch:
	case kCurleSslInvalidCertStatus:
		return true;
	default:
		return false;
	}
}

[[nodiscard]] std::string_view trim_http_ws(std::string_view value) noexcept {
	std::size_t start = 0U;
	while (start < value.size() && (value[start] == ' ' || value[start] == '\t' ||
									value[start] == '\r' || value[start] == '\n')) {
		++start;
	}
	std::size_t end = value.size();
	while (end > start && (value[end - 1U] == ' ' || value[end - 1U] == '\t' ||
						   value[end - 1U] == '\r' || value[end - 1U] == '\n')) {
		--end;
	}
	return value.substr(start, end - start);
}

struct LinuxTransferContext {
	HttpResponse *response = nullptr;
	std::size_t max_response_bytes = 0U;
	bool overflowed = false;
};

std::size_t linux_write_callback(char *ptr, std::size_t size, std::size_t nmemb, void *userdata) {
	auto *ctx = static_cast<LinuxTransferContext *>(userdata);
	if (ctx == nullptr || ctx->response == nullptr) {
		return 0U;
	}
	const std::size_t total = size * nmemb;
	if (ctx->response->body.size() + total > ctx->max_response_bytes) {
		const std::size_t remaining = ctx->max_response_bytes > ctx->response->body.size()
										  ? ctx->max_response_bytes - ctx->response->body.size()
										  : 0U;
		if (remaining > 0U && ptr != nullptr) {
			const auto *raw = reinterpret_cast<const uint8_t *>(ptr);
			ctx->response->body.insert(ctx->response->body.end(), raw, raw + remaining);
		}
		ctx->overflowed = true;
		ctx->response->response_truncated = true;
		return 0U;
	}
	if (total > 0U && ptr != nullptr) {
		const auto *raw = reinterpret_cast<const uint8_t *>(ptr);
		ctx->response->body.insert(ctx->response->body.end(), raw, raw + total);
	}
	return total;
}

std::size_t linux_header_callback(char *buffer, std::size_t size, std::size_t nitems,
								  void *userdata) {
	auto *ctx = static_cast<LinuxTransferContext *>(userdata);
	const std::size_t total = size * nitems;
	if (ctx == nullptr || ctx->response == nullptr || buffer == nullptr || total == 0U) {
		return total;
	}
	const std::string_view line(buffer, total);
	const std::size_t colon = line.find(':');
	if (colon != std::string_view::npos && colon > 0U) {
		const std::string_view name = trim_http_ws(line.substr(0U, colon));
		const std::string_view val = trim_http_ws(line.substr(colon + 1U));
		if (!name.empty()) {
			ctx->response->headers.emplace_back(std::string(name), std::string(val));
		}
	}
	return total;
}

class LinuxCurlHttpTransportAdapter final : public HttpTransportAdapter {
public:
	explicit LinuxCurlHttpTransportAdapter(const LibCurlApi *api) noexcept : api_(api) {}

	HttpResponse send(const HttpRequest &request, const std::atomic<bool> &cancel_flag) override {
		HttpResponse response;
		if (cancel_flag.load(std::memory_order_acquire)) {
			response.cancelled = true;
			response.diagnostic = "http request cancelled";
			return response;
		}
		if (api_ == nullptr) {
			response.network_error = true;
			response.diagnostic = "libcurl runtime unavailable";
			return response;
		}

		CurlMulti *multi = api_->multi_init();
		CurlEasy *easy = api_->easy_init();
		if (multi == nullptr || easy == nullptr) {
			if (easy != nullptr) {
				api_->easy_cleanup(easy);
			}
			if (multi != nullptr) {
				api_->multi_cleanup(multi);
			}
			response.network_error = true;
			response.diagnostic = "failed to initialize libcurl handles";
			return response;
		}

		CurlSlist *headers = nullptr;
		for (const auto &[name, value] : request.headers) {
			const std::string line = name + ": " + value;
			headers = api_->slist_append(headers, line.c_str());
		}

		LinuxTransferContext ctx{
			.response = &response,
			.max_response_bytes = request.max_response_bytes,
			.overflowed = false,
		};

		api_->easy_setopt(easy, kCurlOptUrl, request.url.c_str());
		api_->easy_setopt(easy, kCurlOptPost, 1L);
		api_->easy_setopt(easy, kCurlOptHttpHeader, headers);
		api_->easy_setopt(
			easy, kCurlOptPostFields,
			request.body.empty() ? "" : reinterpret_cast<const char *>(request.body.data()));
		api_->easy_setopt(easy, kCurlOptPostFieldSizeLarge,
						  static_cast<int64_t>(request.body.size()));
		api_->easy_setopt(easy, kCurlOptFollowLocation, 0L);
		api_->easy_setopt(easy, kCurlOptSslVerifyPeer, 1L);
		api_->easy_setopt(easy, kCurlOptSslVerifyHost, 2L);
		api_->easy_setopt(easy, kCurlOptNoSignal, 1L);
		api_->easy_setopt(easy, kCurlOptTimeoutMs,
						  static_cast<long>(request.timeout_ms > 0U ? request.timeout_ms : 1U));
		api_->easy_setopt(easy, kCurlOptWriteFunction,
						  static_cast<CurlWriteCallback>(linux_write_callback));
		api_->easy_setopt(easy, kCurlOptWriteData, &ctx);
		api_->easy_setopt(easy, kCurlOptHeaderFunction,
						  static_cast<CurlWriteCallback>(linux_header_callback));
		api_->easy_setopt(easy, kCurlOptHeaderData, &ctx);

		api_->multi_add_handle(multi, easy);

		int still_running = 0;
		bool cancelled = false;
		bool timed_out = false;
		const auto deadline =
			std::chrono::steady_clock::now() +
			std::chrono::milliseconds(request.timeout_ms > 0U ? request.timeout_ms : 1U);

		api_->multi_perform(multi, &still_running);
		while (still_running > 0) {
			if (cancel_flag.load(std::memory_order_acquire)) {
				cancelled = true;
				break;
			}
			const auto now = std::chrono::steady_clock::now();
			if (now >= deadline) {
				timed_out = true;
				break;
			}
			int numfds = 0;
			(void)api_->multi_wait(multi, nullptr, 0U, 10, &numfds);
			if (cancel_flag.load(std::memory_order_acquire)) {
				cancelled = true;
				break;
			}
			api_->multi_perform(multi, &still_running);
		}

		long http_code = 0;
		api_->easy_getinfo(easy, kCurlInfoResponseCode, &http_code);
		response.status_code = static_cast<int>(http_code);

		int64_t uploaded_bytes = 0;
		(void)api_->easy_getinfo(easy, kCurlInfoSizeUploadT, &uploaded_bytes);
		response.request_transmitted = (response.status_code > 0) || (uploaded_bytes > 0);

		int transfer_result = kCurleOk;
		int msgs_left = 0;
		while (CurlMsg *msg = api_->multi_info_read(multi, &msgs_left)) {
			if (msg->msg == kCurlMsgDone && msg->easy_handle == easy) {
				transfer_result = msg->data.result;
			}
		}

		api_->multi_remove_handle(multi, easy);
		api_->slist_free_all(headers);
		api_->easy_cleanup(easy);
		api_->multi_cleanup(multi);

		if (ctx.overflowed) {
			response.response_truncated = true;
		} else if (cancelled) {
			response.cancelled = true;
			response.diagnostic = "http request cancelled";
		} else if (timed_out || transfer_result == kCurleOperationTimedOut) {
			response.timed_out = true;
			response.diagnostic = "http request timed out";
		} else if (transfer_result != kCurleOk) {
			if (is_curl_tls_error(transfer_result)) {
				response.tls_error = true;
				response.diagnostic =
					"tls validation failed (curl code " + std::to_string(transfer_result) + ")";
			} else if (transfer_result == kCurleWriteError && ctx.overflowed) {
				response.response_truncated = true;
			} else {
				response.network_error = true;
				response.diagnostic =
					"network transport error (curl code " + std::to_string(transfer_result) + ")";
			}
		}

		return response;
	}

private:
	const LibCurlApi *api_ = nullptr;
};

} // namespace

std::shared_ptr<HttpTransportAdapter> create_linux_http_adapter() {
	const LibCurlApi *api = get_libcurl_api();
	if (api == nullptr) {
		return nullptr;
	}
	return std::make_shared<LinuxCurlHttpTransportAdapter>(api);
}

} // namespace observe::transport

#endif // defined(__linux__) && !defined(__ANDROID__)
