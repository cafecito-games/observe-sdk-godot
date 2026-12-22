// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_http.h"

#include "wire/observe_envelope.h"

#include <mutex>

namespace observe::transport {
namespace {

std::mutex &platform_adapter_mutex() {
	static std::mutex mutex;
	return mutex;
}

std::shared_ptr<HttpTransportAdapter> &platform_adapter_slot() {
	static std::shared_ptr<HttpTransportAdapter> adapter;
	return adapter;
}

} // namespace

std::string redact_diagnostic_message(std::string_view message, std::string_view project_key) {
	std::string redacted = wire::redact_auth_header(message);
	if (project_key.empty()) {
		return redacted;
	}

	constexpr std::string_view kReplacement = "[REDACTED]";
	std::size_t pos = 0U;
	while ((pos = redacted.find(project_key, pos)) != std::string::npos) {
		redacted.replace(pos, project_key.size(), kReplacement);
		pos += kReplacement.size();
	}
	return redacted;
}

void set_platform_http_adapter(std::shared_ptr<HttpTransportAdapter> adapter) {
	std::lock_guard<std::mutex> lock(platform_adapter_mutex());
	platform_adapter_slot() = std::move(adapter);
}

std::shared_ptr<HttpTransportAdapter> get_default_http_adapter() {
	{
		std::lock_guard<std::mutex> lock(platform_adapter_mutex());
		if (platform_adapter_slot() != nullptr) {
			return platform_adapter_slot();
		}
	}

#if defined(__APPLE__)
	return create_apple_http_adapter();
#elif defined(__linux__) && !defined(__ANDROID__)
	return create_linux_http_adapter();
#elif defined(_WIN32)
	return create_windows_http_adapter();
#else
	return nullptr;
#endif
}

} // namespace observe::transport
