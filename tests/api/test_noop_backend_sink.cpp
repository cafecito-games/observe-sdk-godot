// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "api/observe_noop_backend_sink.h"
#include "api/observe_runtime_hub.h"

#include <string>
#include <vector>

namespace {

using namespace observe;
using namespace observe::api;

core::ObserveConfig make_config() {
	core::ObserveConfig config;
	config.endpoint = "https://ingest.observe.invalid";
	config.project_id = "noop-test";
	config.project_key = "noop-key";
	config.auto_session_tracking = false;
	config.native_crash_capture_enabled = false;
	return config;
}

std::vector<std::string> drain_delivered_ids(ObserveRuntimeHub &hub) {
	std::vector<std::string> ids;
	for (const MainThreadEvent &event : hub.drain_main_thread_events()) {
		CHECK(event.kind != MainThreadEvent::Kind::DeliveryFailed);
		if (event.kind == MainThreadEvent::Kind::DeliverySucceeded) {
			ids.push_back(event.event_id);
		}
	}
	return ids;
}

} // namespace

TEST_CASE("no-op sink acknowledges each accepted record and restarts cleanly") {
	ObserveRuntimeHub hub;
	hub.set_crash_platform_hooks({});
	hub.set_backend_sink(create_noop_backend_sink());

	core::EventRecord early;
	early.message = "before initialize";
	CHECK_FALSE(hub.capture_event(early).accepted());

	REQUIRE(hub.initialize(make_config()).ok());
	CHECK(hub.is_initialized());
	(void)hub.drain_main_thread_events();

	core::EventRecord event;
	event.message = "discarded";
	const core::CaptureResult event_result = hub.capture_event(event);
	REQUIRE(event_result.accepted());
	REQUIRE_FALSE(event_result.event_id.empty());

	core::FeedbackRecord feedback;
	feedback.message = "discarded feedback";
	const core::CaptureResult feedback_result = hub.capture_feedback(feedback);
	REQUIRE(feedback_result.accepted());

	core::LogRecord log;
	log.body = "discarded log";
	REQUIRE(hub.capture_log(log).accepted());

	CHECK(drain_delivered_ids(hub) ==
		  std::vector<std::string>{event_result.event_id, feedback_result.event_id});
	CHECK(hub.flush(0U).ok());

	const DeliveryStatsSnapshot stats = hub.delivery_stats();
	CHECK(stats.accepted == 3U);
	CHECK(stats.sent == 3U);
	CHECK(stats.acknowledged == 3U);
	CHECK(stats.permanent_failures == 0U);

	CHECK(hub.shutdown(0U).ok());
	CHECK_FALSE(hub.is_initialized());
	CHECK_FALSE(hub.capture_event(event).accepted());

	REQUIRE(hub.initialize(make_config()).ok());
	CHECK(hub.delivery_stats().acknowledged == 0U);
}
