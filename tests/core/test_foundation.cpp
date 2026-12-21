// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_version.h"
#include "platform/observe_platform.h"
#include "transport/observe_transport.h"
#include "wire/observe_wire.h"

#include <cstddef>

TEST_CASE("SDK version constants are populated") {
	CHECK(observe::core::get_sdk_name() == "observe-godot");
	CHECK(observe::core::get_sdk_version() == "0.1.0-dev");
	CHECK_FALSE(observe::core::get_sdk_version().empty());
}

TEST_CASE("CoreRuntime initializes, shuts down idempotently, and supports re-initialization") {
	observe::core::CoreRuntime runtime;
	CHECK_FALSE(runtime.is_initialized());
	CHECK(runtime.initialize());
	CHECK(runtime.is_initialized());
	CHECK_FALSE(runtime.initialize());

	runtime.shutdown();
	CHECK_FALSE(runtime.is_initialized());
	runtime.shutdown();
	CHECK_FALSE(runtime.is_initialized());

	CHECK(runtime.initialize());
	CHECK(runtime.is_initialized());
}

TEST_CASE("Wire module reports name and validates envelope size limits") {
	CHECK(observe::wire::wire_module_name() == "observe-wire");
	CHECK(observe::wire::validate_envelope_size_limit(0U));
	CHECK(observe::wire::validate_envelope_size_limit(observe::wire::kDefaultEnvelopeCapBytes));
	CHECK_FALSE(
		observe::wire::validate_envelope_size_limit(observe::wire::kDefaultEnvelopeCapBytes + 1U));
	CHECK_FALSE(observe::wire::validate_envelope_size_limit(1U, 0U));
}

TEST_CASE("Transport default delivery limits match architecture contract") {
	const observe::transport::DeliveryLimits limits =
		observe::transport::get_default_delivery_limits();
	CHECK(limits.accepted_record_capacity == 1024U);
	CHECK(limits.batch_size == 100U);
	CHECK(limits.flush_interval_milliseconds == 1000U);
	CHECK(limits.attempt_timeout_milliseconds == 10000U);
	CHECK(limits.maximum_attempts == 3U);
	CHECK(limits.spool_cap_bytes == std::size_t{32} * 1024U * 1024U);
	CHECK(limits.envelope_cap_bytes == std::size_t{20} * 1024U * 1024U);
	CHECK(limits.attachment_cap_bytes == std::size_t{10} * 1024U * 1024U);
	CHECK(limits.error_response_cap_bytes == std::size_t{64} * 1024U);
}

TEST_CASE("Platform host capabilities are detected") {
	const observe::platform::PlatformCapabilities capabilities =
		observe::platform::query_host_capabilities();
	CHECK_FALSE(capabilities.platform_name.empty());
	CHECK(capabilities.platform_name != "unknown");
	CHECK_FALSE(capabilities.architecture.empty());
	CHECK(capabilities.architecture != "unknown");
}

TEST_CASE("Issue 54 negative control") {
    CHECK(false);
}
