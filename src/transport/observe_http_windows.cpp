// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_http.h"

#if defined(_WIN32)

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>

namespace observe::transport {
namespace {

using Clock = std::chrono::steady_clock;
using InternetHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

bool has_control_character(std::string_view text) {
	return std::any_of(text.begin(), text.end(),
					   [](unsigned char byte) { return byte < 0x20 || byte == 0x7f; });
}

std::wstring to_wide(std::string_view text) {
	if (text.size() > INT_MAX || has_control_character(text)) {
		return {};
	}
	const int size = static_cast<int>(text.size());
	std::wstring result(size, L'\0');
	result.resize(
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), size));
	return result;
}

std::string to_utf8(std::wstring_view text) {
	const auto size = static_cast<int>(text.size());
	std::string result(
		WideCharToMultiByte(CP_UTF8, 0, text.data(), size, nullptr, 0, nullptr, nullptr), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.data(), size, result.data(),
						static_cast<int>(result.size()), nullptr, nullptr);
	return result;
}

std::string_view project_key(const HttpRequest &request) {
	constexpr std::string_view prefix = "sentry_key=";
	for (const auto &[name, value] : request.headers) {
		if (_stricmp(name.c_str(), "X-Sentry-Auth") == 0) {
			const auto offset = value.find(prefix);
			if (offset != std::string::npos) {
				const auto key = std::string_view(value).substr(offset + prefix.size());
				return key.substr(0, key.find_first_of(", \t"));
			}
		}
	}
	return {};
}

void set_failure(HttpResponse &response, const HttpRequest &request, const char *phase,
				 DWORD code) {
	switch (code) {
	case ERROR_WINHTTP_OPERATION_CANCELLED:
		response.cancelled = true;
		break;
	case ERROR_WINHTTP_TIMEOUT:
		response.timed_out = true;
		break;
	case ERROR_WINHTTP_SECURE_FAILURE:
	case ERROR_WINHTTP_SECURE_FAILURE_PROXY:
	case ERROR_WINHTTP_SECURE_CHANNEL_ERROR:
	case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
	case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
	case ERROR_WINHTTP_SECURE_CERT_REV_FAILED:
	case ERROR_WINHTTP_SECURE_CERT_REVOKED:
	case ERROR_WINHTTP_SECURE_CERT_WRONG_USAGE:
	case ERROR_WINHTTP_SECURE_INVALID_CA:
	case ERROR_WINHTTP_SECURE_INVALID_CERT:
	case ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED:
	case ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED_PROXY:
	case ERROR_WINHTTP_CLIENT_CERT_NO_PRIVATE_KEY:
	case ERROR_WINHTTP_CLIENT_CERT_NO_ACCESS_PRIVATE_KEY:
		response.tls_error = true;
		break;
	default:
		response.network_error = true;
	}
	response.diagnostic = redact_diagnostic_message(
		std::string("WinHTTP ") + phase + " (" + std::to_string(code) + ")", project_key(request));
}

// The caller may return before a cancelled operation completes. Everything WinHTTP can
// still reference, including pending read and write buffers, lives here.
struct RequestState {
    std::atomic<DWORD> receiving{}, received{}, sending{}; std::atomic<DWORD> samples[6]{}; std::atomic<DWORD> sent_bytes{}, sent_count{}, written{}, async_result{};
	std::unique_ptr<void, decltype(&CloseHandle)> event{
		CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
	std::array<uint8_t, 8192> buffer{};
	DWORD count = 0;
	DWORD error = ERROR_SUCCESS;

	static void CALLBACK notify(HINTERNET, DWORD_PTR context, DWORD status, void *info,
								DWORD size) noexcept {
		auto *state = reinterpret_cast<RequestState *>(context);
		switch (status) {
		case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
			// WinHTTP guarantees this is the final notification for the request.
			delete state;
			return;
		case WINHTTP_CALLBACK_STATUS_SENDING_REQUEST: state->sending++; return;
        case WINHTTP_CALLBACK_STATUS_RECEIVING_RESPONSE: state->receiving++; return;
        case WINHTTP_CALLBACK_STATUS_RESPONSE_RECEIVED: state->received++; return;
        case WINHTTP_CALLBACK_STATUS_REQUEST_SENT: {
            state->sent_bytes += *static_cast<DWORD *>(info);
            auto i=state->sent_count++; if(i<6) state->samples[i]=*static_cast<DWORD *>(info);
            return;
        } case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            state->async_result = static_cast<WINHTTP_ASYNC_RESULT *>(info)->dwResult;
			state->error = static_cast<WINHTTP_ASYNC_RESULT *>(info)->dwError;
			break;
		case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
		case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE:
            if(status == WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE) state->written += *static_cast<DWORD *>(info);
			state->count = *static_cast<DWORD *>(info);
			break;
		case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
			state->count = size;
			break;
		case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
		case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
			break;
		default:
			return;
		}
		SetEvent(state->event.get());
	}

	bool attach(HINTERNET handle) {
		DWORD_PTR context = reinterpret_cast<DWORD_PTR>(this);
		constexpr DWORD notifications =
			WINHTTP_CALLBACK_FLAG_HANDLES | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR |
			WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
			WINHTTP_CALLBACK_FLAG_DATA_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE |
			WINHTTP_CALLBACK_FLAG_WRITE_COMPLETE | WINHTTP_CALLBACK_STATUS_REQUEST_SENT | WINHTTP_CALLBACK_STATUS_SENDING_REQUEST | WINHTTP_CALLBACK_STATUS_RECEIVING_RESPONSE | WINHTTP_CALLBACK_STATUS_RESPONSE_RECEIVED;
		return event &&
			   WinHttpSetOption(handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) &&
			   WinHttpSetStatusCallback(handle, notify, notifications, 0) !=
				   WINHTTP_INVALID_STATUS_CALLBACK;
	}
};

// Only the calling thread uses this object. No callback can reach the caller's cancellation
// flag, response, or input bytes after send returns.
struct Transfer {
	HINTERNET handle;
	RequestState &state;
	const std::atomic<bool> &cancel;
	Clock::time_point deadline;

	// Exactly one operation is outstanding. The auto-reset event publishes its completion.
	template <typename Operation> DWORD run(Operation start) const {
		if (cancel.load()) {
			return ERROR_WINHTTP_OPERATION_CANCELLED;
		}
		if (Clock::now() >= deadline) {
			return ERROR_WINHTTP_TIMEOUT;
		}
		if (!start()) {
			return GetLastError();
		}
		for (;;) {
			if (cancel.load()) {
				return ERROR_WINHTTP_OPERATION_CANCELLED;
			}
			const auto remaining =
				std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
			if (remaining.count() <= 0) {
				return ERROR_WINHTTP_TIMEOUT;
			}
			const DWORD slice =
				static_cast<DWORD>(std::min(remaining, std::chrono::milliseconds(20)).count());
			switch (WaitForSingleObject(state.event.get(), slice)) {
			case WAIT_OBJECT_0:
				return state.error;
			case WAIT_TIMEOUT:
				break;
			default:
				return GetLastError();
			}
		}
	}

	DWORD upload(const std::vector<uint8_t> &body) const {
		const DWORD sent = run([&] {
			return WinHttpSendRequest(handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
									  WINHTTP_NO_REQUEST_DATA, 0, static_cast<DWORD>(body.size()),
									  reinterpret_cast<DWORD_PTR>(&state));
		});
		if (sent != ERROR_SUCCESS) {
			return sent;
		}
		for (std::size_t offset = 0; offset < body.size();) {
			const auto chunk = std::min(body.size() - offset, state.buffer.size());
			std::copy_n(body.data() + offset, chunk, state.buffer.data());
			const DWORD wrote = run([&] {
				return WinHttpWriteData(handle, state.buffer.data(), static_cast<DWORD>(chunk),
										nullptr);
			});
			if (wrote != ERROR_SUCCESS) {
				return wrote;
			}
			if (!state.count || state.count > chunk) {
				return ERROR_INVALID_DATA;
			}
			offset += state.count;
		}
		return ERROR_SUCCESS;
	}

	DWORD read_body(HttpResponse &response, std::size_t limit) const {
		for (;;) {
			const auto remaining = limit - response.body.size();
			if (remaining == 0) {
				// More data proves truncation immediately, even when a chunked response
				// stalls before the next chunk header. Only a zero-byte read proves EOF.
				const DWORD queried =
					run([&] { return WinHttpQueryDataAvailable(handle, nullptr); });
				if (queried != ERROR_SUCCESS) {
					return queried;
				}
				if (state.count > 0) {
					response.response_truncated = true;
					return ERROR_SUCCESS;
				}
			}
			const auto wanted = remaining ? std::min(remaining, state.buffer.size()) : 1;
			const DWORD read = run([&] {
				return WinHttpReadData(handle, state.buffer.data(), static_cast<DWORD>(wanted),
									   nullptr);
			});
			if (read != ERROR_SUCCESS || state.count == 0) {
				return read;
			}
			if (state.count > wanted) {
				return ERROR_INVALID_DATA;
			}
			if (state.count > remaining) {
				response.response_truncated = true;
				return ERROR_SUCCESS;
			}
			response.body.insert(response.body.end(), state.buffer.begin(),
								 state.buffer.begin() + state.count);
		}
	}
};

bool read_headers(HINTERNET handle, HttpResponse &response) {
	DWORD status = 0;
	DWORD size = sizeof(status);
	if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
							 &status, &size, nullptr)) {
		return false;
	}
	response.status_code = static_cast<int>(status);

	size = 0;
	if (WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, nullptr, &size,
							nullptr) ||
		GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
		return false;
	}
	std::wstring raw(size / sizeof(wchar_t), L'\0');
	if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, raw.data(), &size,
							 nullptr)) {
		return false;
	}
	// Skip the HTTP status line and preserve individual occurrences of repeated headers.
	std::wstring_view lines(raw.data(), size / sizeof(wchar_t));
	auto end = lines.find(L"\r\n");
	while (end != std::wstring_view::npos) {
		lines.remove_prefix(end + 2);
		end = lines.find(L"\r\n");
		const auto line = lines.substr(0, end);
		const auto colon = line.find(L':');
		if (colon != std::wstring_view::npos && colon != 0) {
			const auto value = line.substr(colon + 1);
			const auto start = value.find_first_not_of(L" \t");
			const auto trimmed =
				start == std::wstring_view::npos
					? std::wstring_view{}
					: value.substr(start, value.find_last_not_of(L" \t") + 1 - start);
			response.headers.emplace_back(to_utf8(line.substr(0, colon)), to_utf8(trimmed));
		}
	}
	return true;
}

class WindowsHttpTransportAdapter final : public HttpTransportAdapter {
public:
	explicit WindowsHttpTransportAdapter(InternetHandle session) : session_(std::move(session)) {}

	HttpResponse send(const HttpRequest &request, const std::atomic<bool> &cancel_flag) override {
		HttpResponse response;
		auto fail = [&](const char *phase, DWORD error) {
			set_failure(response, request, phase, error);
			return std::move(response);
		};
		if (cancel_flag.load()) {
			return fail("start", ERROR_WINHTTP_OPERATION_CANCELLED);
		}
		const int timeout = static_cast<int>(std::clamp<uint32_t>(request.timeout_ms, 1, INT_MAX));
		const auto deadline = Clock::now() + std::chrono::milliseconds(timeout);
		// Validate just the authority against the configured endpoint rules. The generated
		// envelope path may extend a valid endpoint beyond its original length limit.
		const auto scheme = request.url.find("://");
		if (scheme == std::string::npos ||
			!core::validate_endpoint(
				 std::string_view(request.url).substr(0, request.url.find('/', scheme + 3)))
				 .ok()) {
			return fail("URL", ERROR_WINHTTP_INVALID_URL);
		}
		const auto url = to_wide(request.url);
		URL_COMPONENTS parts{};
		parts.dwStructSize = sizeof(parts);
		parts.dwHostNameLength = parts.dwUrlPathLength = static_cast<DWORD>(-1);
		if (url.empty() || url.find_first_of(L" #\\") != std::wstring::npos ||
			url.find(L"/../") != std::wstring::npos || url.ends_with(L"/..") ||
			!WinHttpCrackUrl(url.c_str(), 0, ICU_REJECT_USERPWD, &parts) ||
			!parts.dwHostNameLength ||
			(parts.nScheme != INTERNET_SCHEME_HTTPS && parts.nScheme != INTERNET_SCHEME_HTTP)) {
			return fail("URL", ERROR_WINHTTP_INVALID_URL);
		}

		const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
		const std::wstring path =
			parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
		InternetHandle connection(WinHttpConnect(session_.get(), host.c_str(), parts.nPort, 0),
								  WinHttpCloseHandle);
		if (!connection) {
			return fail("connect", GetLastError());
		}
		const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
		InternetHandle handle(WinHttpOpenRequest(connection.get(), L"POST", path.c_str(), nullptr,
												 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
												 flags),
							  WinHttpCloseHandle);
		if (!handle) {
			return fail("open", GetLastError());
		}
		DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
		DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
		if (!WinHttpSetOption(handle.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy,
							  sizeof(policy)) ||
			!WinHttpSetOption(handle.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled,
							  sizeof(disabled)) ||
			!WinHttpSetTimeouts(handle.get(), timeout, timeout, timeout, timeout)) {
			return fail("configure", GetLastError());
		}
		for (const auto &[name, value] : request.headers) {
			const auto line = to_wide(name + ": " + value);
			if (line.empty() || name.empty() || name.find_first_of(": ") != std::string::npos ||
				!WinHttpAddRequestHeaders(handle.get(), line.c_str(),
										  static_cast<DWORD>(line.size()),
										  WINHTTP_ADDREQ_FLAG_ADD)) {
				return fail("headers", ERROR_WINHTTP_INVALID_HEADER);
			}
		}
		if (request.body.size() > std::numeric_limits<DWORD>::max()) {
			return fail("body", ERROR_INVALID_PARAMETER);
		}
		auto pending = std::make_unique<RequestState>();
		if (!pending->attach(handle.get())) {
			return fail("callback", GetLastError());
		}
		// The request now owns the state. Closing it on every exit cancels pending I/O.
		const Transfer transfer{handle.get(), *pending.release(), cancel_flag, deadline};
		const DWORD sent = transfer.upload(request.body);
		static int diagnostics=0; if (sent != ERROR_SUCCESS || ++diagnostics < 15) {
			WINHTTP_REQUEST_TIMES times{}; times.cTimes=WinHttpRequestTimeLast;
            DWORD bytes=sizeof times;
            auto ok=WinHttpQueryOption(handle.get(),WINHTTP_OPTION_REQUEST_TIMES,&times,&bytes);
            auto &st=transfer.state;
            fprintf(stderr,"ERROR %lu req_sent=%lu calls=%lu written=%lu result=%lu times=%d end=%llu\n",sent,st.sent_bytes.load(),st.sent_count.load(),st.written.load(),st.async_result.load(),ok,times.rgullTimes[WinHttpSendRequestEnd]);
            fprintf(stderr,"recv=%lu received=%lu sending=%lu",st.receiving.load(),st.received.load(),st.sending.load()); fprintf(stderr,"\n"); if(sent!=ERROR_SUCCESS)return fail("send", sent);
		}
		response.request_transmitted = true;
		const DWORD received =
			transfer.run([&] { return WinHttpReceiveResponse(handle.get(), nullptr); });
		if (received != ERROR_SUCCESS) {
			return fail("receive", received);
		}
		if (!read_headers(handle.get(), response)) {
			return fail("response headers", GetLastError());
		}
		const DWORD read = transfer.read_body(response, request.max_response_bytes);
		if (read != ERROR_SUCCESS) {
			return fail("read", read);
		}
		return response;
	}

private:
	InternetHandle session_;
};

} // namespace

std::shared_ptr<HttpTransportAdapter> create_windows_http_adapter() {
	InternetHandle session(WinHttpOpen(nullptr, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
									   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
									   WINHTTP_FLAG_ASYNC),
						   WinHttpCloseHandle);
	if (!session) {
		return nullptr;
	}
    
	return std::make_shared<WindowsHttpTransportAdapter>(std::move(session));
}

} // namespace observe::transport

#endif // defined(_WIN32)
