// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_version.h"
#include "platform/observe_platform.h"
#include "transport/observe_transport.h"
#include "wire/observe_wire.h"

#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {

int g_failures = 0;

void expect_true(bool condition, const char *expression, int line) {
	if (!condition) {
		std::fprintf(stderr, "FAIL (line %d): %s\n", line, expression);
		++g_failures;
	}
}

#define EXPECT_TRUE(expr) expect_true((expr), #expr, __LINE__)

void test_version_constants() {
	EXPECT_TRUE(observe::core::get_sdk_name() == "observe-godot");
	EXPECT_TRUE(observe::core::get_sdk_version() == "0.1.0-dev");
	EXPECT_TRUE(!observe::core::get_sdk_version().empty());
}

void test_core_runtime_lifecycle() {
	observe::core::CoreRuntime runtime;
	EXPECT_TRUE(!runtime.is_initialized());
	EXPECT_TRUE(runtime.initialize());
	EXPECT_TRUE(runtime.is_initialized());
	EXPECT_TRUE(!runtime.initialize());
	runtime.shutdown();
	EXPECT_TRUE(!runtime.is_initialized());
	runtime.shutdown();
	EXPECT_TRUE(!runtime.is_initialized());
	EXPECT_TRUE(runtime.initialize());
	EXPECT_TRUE(runtime.is_initialized());
}

void test_wire_limits() {
	EXPECT_TRUE(observe::wire::wire_module_name() == "observe-wire");
	EXPECT_TRUE(observe::wire::validate_envelope_size_limit(0U));
	EXPECT_TRUE(
		observe::wire::validate_envelope_size_limit(observe::wire::kDefaultEnvelopeCapBytes));
	EXPECT_TRUE(
		!observe::wire::validate_envelope_size_limit(observe::wire::kDefaultEnvelopeCapBytes + 1U));
	EXPECT_TRUE(!observe::wire::validate_envelope_size_limit(1U, 0U));
}

void test_transport_defaults() {
	const observe::transport::DeliveryLimits limits =
		observe::transport::get_default_delivery_limits();
	EXPECT_TRUE(limits.accepted_record_capacity == 1024U);
	EXPECT_TRUE(limits.batch_size == 100U);
	EXPECT_TRUE(limits.flush_interval_milliseconds == 1000U);
	EXPECT_TRUE(limits.attempt_timeout_milliseconds == 10000U);
	EXPECT_TRUE(limits.maximum_attempts == 3U);
	EXPECT_TRUE(limits.spool_cap_bytes == std::size_t{32} * 1024U * 1024U);
	EXPECT_TRUE(limits.envelope_cap_bytes == std::size_t{20} * 1024U * 1024U);
	EXPECT_TRUE(limits.attachment_cap_bytes == std::size_t{10} * 1024U * 1024U);
	EXPECT_TRUE(limits.error_response_cap_bytes == std::size_t{64} * 1024U);
}

void test_platform_capabilities() {
	const observe::platform::PlatformCapabilities capabilities =
		observe::platform::query_host_capabilities();
	EXPECT_TRUE(!capabilities.platform_name.empty());
	EXPECT_TRUE(capabilities.platform_name != "unknown");
	EXPECT_TRUE(!capabilities.architecture.empty());
	EXPECT_TRUE(capabilities.architecture != "unknown");
}

} // namespace

int main() {
	test_version_constants();
	test_core_runtime_lifecycle();
	test_wire_limits();
	test_transport_defaults();
	test_platform_capabilities();

	if (g_failures != 0) {
		std::fprintf(stderr, "%d foundation test assertion(s) failed.\n", g_failures);
		return EXIT_FAILURE;
	}
	std::printf("All foundation tests passed.\n");
	return EXIT_SUCCESS;
}
