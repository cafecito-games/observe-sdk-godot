// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "transport/observe_attempt_runner.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace observe::core;
using namespace observe::transport;

class ScriptedHttpAdapter final : public HttpTransportAdapter {
public:
	void push_response(HttpResponse response) {
		responses_.push_back(std::move(response));
	}

	HttpResponse send(const HttpRequest &request, const std::atomic<bool> &cancel_flag) override {
		requests_.push_back(request);
		cancel_observations_.push_back(cancel_flag.load(std::memory_order_acquire));
		if (next_index_ < responses_.size()) {
			return responses_[next_index_++];
		}
		HttpResponse ok;
		ok.status_code = 200;
		return ok;
	}

	[[nodiscard]] const std::vector<HttpRequest> &requests() const noexcept {
		return requests_;
	}

private:
	std::vector<HttpResponse> responses_;
	std::size_t next_index_ = 0U;
	std::vector<HttpRequest> requests_;
	std::vector<bool> cancel_observations_;
};

EnvelopeAttemptConfig make_attempt_config(uint32_t max_attempts = 3U) {
	EnvelopeAttemptConfig config;
	config.envelope_url = "https://observe.cafecito.games/api/proj-42/envelope/";
	config.auth_header_value = "Sentry sentry_version=7, sentry_key=pub_key_123, "
							   "sentry_client=observe-godot/0.1.0-dev";
	config.user_agent_value = "observe-godot/0.1.0-dev";
	config.attempt_timeout_ms = 4321U;
	config.max_error_response_bytes = 32768U;
	config.max_attempts = max_attempts;
	config.base_backoff_ms = 200.0;
	config.max_backoff_ms = 1000.0;
	return config;
}

EnvelopeAttemptRequest make_telemetry_request(uint64_t record_count = 3U,
											  bool has_client_report = false) {
	EnvelopeAttemptRequest req;
	const std::string payload = "{\"event_id\":\"abc\"}\n{\"type\":\"event\"}\n{}\n";
	req.bytes.assign(payload.begin(), payload.end());
	req.categories = {
		CategoryCount{.category = TelemetryCategory::Error, .quantity = 2U},
		CategoryCount{.category = TelemetryCategory::LogItem, .quantity = 1U},
	};
	req.record_count = record_count;
	req.has_client_report = has_client_report;
	req.is_client_report_only = false;
	return req;
}

HttpResponse make_status(int status_code, HttpHeaderList headers = {},
						 std::string diagnostic = {}) {
	HttpResponse resp;
	resp.status_code = status_code;
	resp.headers = std::move(headers);
	resp.diagnostic = std::move(diagnostic);
	return resp;
}

} // namespace

TEST_CASE("successful attempt sends exact headers, url, limits, and invokes lifecycle hooks") {
	ScriptedHttpAdapter adapter;
	adapter.push_response(make_status(202));

	const EnvelopeAttemptConfig config = make_attempt_config(3U);
	const EnvelopeAttemptRequest req = make_telemetry_request(4U, true);
	std::atomic<bool> cancel_flag{false};

	std::vector<uint32_t> sent_attempts;
	std::vector<std::pair<uint32_t, uint64_t>> scheduled_retries;
	uint32_t before_remove_calls = 0U;

	EnvelopeAttemptHooks hooks;
	hooks.on_attempt_sent = [&](uint32_t attempt) { sent_attempts.push_back(attempt); };
	hooks.on_retry_scheduled = [&](uint32_t attempt, uint64_t delay_ms) {
		scheduled_retries.emplace_back(attempt, delay_ms);
	};
	hooks.on_before_spool_remove = [&]() { ++before_remove_calls; };

	const EnvelopeAttemptResult result =
		run_envelope_attempts(config, req, adapter, cancel_flag, hooks);

	CHECK(result.acknowledged);
	CHECK_FALSE(result.permanent_failure);
	CHECK_FALSE(result.cancelled);
	CHECK(result.should_remove_spool);
	CHECK(result.http_status_code == 202);
	CHECK(result.error_code == ErrorCode::Ok);
	CHECK(result.diagnostic_message == "envelope acknowledged");
	CHECK(result.attempts_sent == 1U);
	CHECK(result.retries_scheduled == 0U);
	CHECK(result.acknowledged_records == 4U);
	CHECK(result.failed_records == 0U);
	CHECK(result.client_report_acknowledged);
	CHECK(result.dropped_categories.empty());

	CHECK(sent_attempts == std::vector<uint32_t>{1U});
	CHECK(scheduled_retries.empty());
	CHECK(before_remove_calls == 1U);

	REQUIRE(adapter.requests().size() == 1U);
	const HttpRequest &http_req = adapter.requests()[0];
	CHECK(http_req.url == config.envelope_url);
	CHECK(http_req.timeout_ms == config.attempt_timeout_ms);
	CHECK(http_req.max_response_bytes == config.max_error_response_bytes);
	CHECK(http_req.body == req.bytes);
	REQUIRE(http_req.headers.size() == 3U);
	CHECK(http_req.headers[0] ==
		  std::pair<std::string, std::string>{"Content-Type", "application/x-sentry-envelope"});
	CHECK(http_req.headers[1] ==
		  std::pair<std::string, std::string>{"X-Sentry-Auth", config.auth_header_value});
	CHECK(http_req.headers[2] ==
		  std::pair<std::string, std::string>{"User-Agent", config.user_agent_value});
}

TEST_CASE("retryable 5xx retries exact max_attempts with identical bytes and exponential backoff") {
	ScriptedHttpAdapter adapter;
	adapter.push_response(make_status(503, {}, "overloaded"));
	adapter.push_response(make_status(502, {}, "bad gateway"));
	adapter.push_response(make_status(200));

	const EnvelopeAttemptConfig config = make_attempt_config(3U);
	const EnvelopeAttemptRequest req = make_telemetry_request(2U, false);
	std::atomic<bool> cancel_flag{false};

	std::vector<uint64_t> scheduled_delays;
	std::vector<uint64_t> waited_delays;
	uint32_t before_remove_calls = 0U;

	EnvelopeAttemptHooks hooks;
	hooks.wall_clock_seconds = []() { return 1767225600.0; };
	hooks.jitter_source = []() { return 0.5; };
	hooks.on_retry_scheduled = [&](uint32_t, uint64_t delay_ms) {
		scheduled_delays.push_back(delay_ms);
	};
	hooks.wait_for_backoff_ms = [&](uint64_t delay_ms, const std::atomic<bool> &) {
		waited_delays.push_back(delay_ms);
		return false;
	};
	hooks.on_before_spool_remove = [&]() { ++before_remove_calls; };

	const EnvelopeAttemptResult result =
		run_envelope_attempts(config, req, adapter, cancel_flag, hooks);

	CHECK(result.acknowledged);
	CHECK(result.should_remove_spool);
	CHECK(result.attempts_sent == 3U);
	CHECK(result.retries_scheduled == 2U);
	CHECK(result.acknowledged_records == 2U);
	CHECK_FALSE(result.client_report_acknowledged);
	CHECK(before_remove_calls == 1U);

	// Equal jitter 0.5 with base 200ms: attempt 0 -> 0.75 * 200 = 150ms, attempt 1 -> 0.75 * 400 =
	// 300ms.
	CHECK(scheduled_delays == std::vector<uint64_t>{150U, 300U});
	CHECK(waited_delays == std::vector<uint64_t>{150U, 300U});

	REQUIRE(adapter.requests().size() == 3U);
	CHECK(adapter.requests()[0].body == req.bytes);
	CHECK(adapter.requests()[1].body == req.bytes);
	CHECK(adapter.requests()[2].body == req.bytes);
}

TEST_CASE("Retry-After and X-Sentry-Rate-Limits scheduling overrides exponential backoff") {
	ScriptedHttpAdapter adapter;
	adapter.push_response(
		make_status(429, {{"Retry-After", "7"}, {"X-Sentry-Rate-Limits", "12:error:org"}}));
	adapter.push_response(make_status(429, {{"Retry-After", "Thu, 01 Jan 2026 00:00:05 GMT"}}));
	adapter.push_response(make_status(503, {{"Retry-After", "0"}}));
	adapter.push_response(make_status(200));

	const EnvelopeAttemptConfig config = make_attempt_config(4U);
	const EnvelopeAttemptRequest req = make_telemetry_request(3U, false);
	std::atomic<bool> cancel_flag{false};

	std::vector<uint64_t> scheduled_delays;
	std::vector<uint64_t> waited_delays;

	EnvelopeAttemptHooks hooks;
	hooks.wall_clock_seconds = []() { return 1767225600.0; }; // Thu, 01 Jan 2026 00:00:00 GMT
	hooks.jitter_source = []() { return 0.5; };
	hooks.on_retry_scheduled = [&](uint32_t, uint64_t delay_ms) {
		scheduled_delays.push_back(delay_ms);
	};
	hooks.wait_for_backoff_ms = [&](uint64_t delay_ms, const std::atomic<bool> &) {
		waited_delays.push_back(delay_ms);
		return false;
	};

	const EnvelopeAttemptResult result =
		run_envelope_attempts(config, req, adapter, cancel_flag, hooks);

	CHECK(result.acknowledged);
	CHECK(result.attempts_sent == 4U);
	CHECK(result.retries_scheduled == 3U);
	// 1st retry: max(7s, 12s) = 12000ms. 2nd retry: IMF-fixdate +5s = 5000ms. 3rd retry: 0ms.
	CHECK(scheduled_delays == std::vector<uint64_t>{12000U, 5000U, 0U});
	// Zero delay does not invoke wait_for_backoff_ms.
	CHECK(waited_delays == std::vector<uint64_t>{12000U, 5000U});
}

TEST_CASE(
	"permanent 4xx, 3xx, and TLS errors never retry while retry exhaustion maps error codes") {
	std::atomic<bool> cancel_flag{false};
	EnvelopeAttemptHooks fast_hooks;
	fast_hooks.wall_clock_seconds = []() { return 1767225600.0; };
	fast_hooks.jitter_source = []() { return 0.5; };
	fast_hooks.wait_for_backoff_ms = [](uint64_t, const std::atomic<bool> &) { return false; };

	SUBCASE("permanent 400 fails immediately without retry") {
		ScriptedHttpAdapter adapter;
		adapter.push_response(make_status(400, {}, "bad envelope"));
		uint32_t before_remove_calls = 0U;
		EnvelopeAttemptHooks hooks = fast_hooks;
		hooks.on_before_spool_remove = [&]() { ++before_remove_calls; };

		const EnvelopeAttemptRequest req = make_telemetry_request(5U);
		const EnvelopeAttemptResult res =
			run_envelope_attempts(make_attempt_config(3U), req, adapter, cancel_flag, hooks);

		CHECK_FALSE(res.acknowledged);
		CHECK(res.permanent_failure);
		CHECK_FALSE(res.cancelled);
		CHECK(res.should_remove_spool);
		CHECK(res.attempts_sent == 1U);
		CHECK(res.retries_scheduled == 0U);
		CHECK(res.http_status_code == 400);
		CHECK(res.error_code == ErrorCode::PermanentFailure);
		CHECK(res.discard_reason == DiscardReason::PermanentHttpError);
		CHECK(res.failed_records == 5U);
		CHECK(res.dropped_categories == req.categories);
		CHECK(before_remove_calls == 0U);
	}

	SUBCASE("TLS failure is permanent and records NetworkError discard reason") {
		ScriptedHttpAdapter adapter;
		HttpResponse tls_fail;
		tls_fail.tls_error = true;
		tls_fail.diagnostic = "certificate expired";
		adapter.push_response(std::move(tls_fail));

		const EnvelopeAttemptResult res = run_envelope_attempts(
			make_attempt_config(3U), make_telemetry_request(2U), adapter, cancel_flag, fast_hooks);

		CHECK(res.permanent_failure);
		CHECK(res.should_remove_spool);
		CHECK(res.attempts_sent == 1U);
		CHECK(res.error_code == ErrorCode::PermanentFailure);
		CHECK(res.discard_reason == DiscardReason::NetworkError);
		CHECK(res.diagnostic_message.find("TLS") != std::string::npos);
	}

	SUBCASE("exhausted 429 maps to RateLimited and RateLimitBackoff") {
		ScriptedHttpAdapter adapter;
		adapter.push_response(make_status(429, {}, "slow down"));
		adapter.push_response(make_status(429, {}, "still limited"));

		const EnvelopeAttemptResult res = run_envelope_attempts(
			make_attempt_config(2U), make_telemetry_request(3U), adapter, cancel_flag, fast_hooks);

		CHECK(res.permanent_failure);
		CHECK(res.should_remove_spool);
		CHECK(res.attempts_sent == 2U);
		CHECK(res.retries_scheduled == 1U);
		CHECK(res.error_code == ErrorCode::RateLimited);
		CHECK(res.discard_reason == DiscardReason::RateLimitBackoff);
		CHECK(res.failed_records == 3U);
	}

	SUBCASE("exhausted timeouts map to TimedOut and NetworkError") {
		ScriptedHttpAdapter adapter;
		HttpResponse timeout_resp;
		timeout_resp.timed_out = true;
		timeout_resp.diagnostic = "attempt deadline exceeded";
		adapter.push_response(timeout_resp);
		adapter.push_response(timeout_resp);

		const EnvelopeAttemptResult res = run_envelope_attempts(
			make_attempt_config(2U), make_telemetry_request(1U), adapter, cancel_flag, fast_hooks);

		CHECK(res.permanent_failure);
		CHECK(res.should_remove_spool);
		CHECK(res.attempts_sent == 2U);
		CHECK(res.retries_scheduled == 1U);
		CHECK(res.error_code == ErrorCode::TimedOut);
		CHECK(res.discard_reason == DiscardReason::NetworkError);
	}

	SUBCASE("exhausted 5xx maps to TransportError and max_attempts=0 clamps to 1") {
		ScriptedHttpAdapter adapter;
		adapter.push_response(make_status(500, {}, "internal"));

		const EnvelopeAttemptResult res = run_envelope_attempts(
			make_attempt_config(0U), make_telemetry_request(1U), adapter, cancel_flag, fast_hooks);

		CHECK(res.permanent_failure);
		CHECK(res.should_remove_spool);
		CHECK(res.attempts_sent == 1U);
		CHECK(res.retries_scheduled == 0U);
		CHECK(res.error_code == ErrorCode::TransportError);
		CHECK(res.discard_reason == DiscardReason::NetworkError);
	}
}

TEST_CASE("cancellation before send, during send, or during backoff preserves spool entry") {
	SUBCASE("pre-cancelled flag issues zero HTTP attempts") {
		ScriptedHttpAdapter adapter;
		std::atomic<bool> cancel_flag{true};

		const EnvelopeAttemptResult res = run_envelope_attempts(
			make_attempt_config(3U), make_telemetry_request(2U), adapter, cancel_flag);

		CHECK(res.cancelled);
		CHECK_FALSE(res.acknowledged);
		CHECK_FALSE(res.permanent_failure);
		CHECK_FALSE(res.should_remove_spool);
		CHECK(res.error_code == ErrorCode::Cancelled);
		CHECK(res.attempts_sent == 0U);
		CHECK(adapter.requests().empty());
	}

	SUBCASE("in-flight HTTP cancellation preserves spool without retry") {
		ScriptedHttpAdapter adapter;
		HttpResponse cancelled_resp;
		cancelled_resp.cancelled = true;
		adapter.push_response(std::move(cancelled_resp));
		std::atomic<bool> cancel_flag{false};

		const EnvelopeAttemptResult res = run_envelope_attempts(
			make_attempt_config(3U), make_telemetry_request(2U), adapter, cancel_flag);

		CHECK(res.cancelled);
		CHECK_FALSE(res.permanent_failure);
		CHECK_FALSE(res.should_remove_spool);
		CHECK(res.error_code == ErrorCode::Cancelled);
		CHECK(res.attempts_sent == 1U);
		CHECK(res.retries_scheduled == 0U);
	}

	SUBCASE("cancellation during backoff wait preserves spool and stops retries") {
		ScriptedHttpAdapter adapter;
		adapter.push_response(make_status(503));
		std::atomic<bool> cancel_flag{false};

		EnvelopeAttemptHooks hooks;
		hooks.wall_clock_seconds = []() { return 1767225600.0; };
		hooks.jitter_source = []() { return 0.5; };
		hooks.wait_for_backoff_ms = [](uint64_t, const std::atomic<bool> &) { return true; };

		const EnvelopeAttemptResult res = run_envelope_attempts(
			make_attempt_config(3U), make_telemetry_request(2U), adapter, cancel_flag, hooks);

		CHECK(res.cancelled);
		CHECK_FALSE(res.permanent_failure);
		CHECK_FALSE(res.should_remove_spool);
		CHECK(res.error_code == ErrorCode::Cancelled);
		CHECK(res.attempts_sent == 1U);
		CHECK(res.retries_scheduled == 1U);
	}
}

TEST_CASE("client-report-only accounting differs cleanly from telemetry accounting") {
	std::atomic<bool> cancel_flag{false};
	EnvelopeAttemptHooks fast_hooks;
	fast_hooks.wall_clock_seconds = []() { return 1767225600.0; };
	fast_hooks.jitter_source = []() { return 0.5; };
	fast_hooks.wait_for_backoff_ms = [](uint64_t, const std::atomic<bool> &) { return false; };

	EnvelopeAttemptRequest report_req;
	report_req.bytes = {static_cast<uint8_t>('{'), static_cast<uint8_t>('}')};
	report_req.record_count = 0U;
	report_req.has_client_report = true;
	report_req.is_client_report_only = true;

	SUBCASE("report-only success acknowledges report without incrementing record count") {
		ScriptedHttpAdapter adapter;
		adapter.push_response(make_status(200));

		const EnvelopeAttemptResult res = run_envelope_attempts(make_attempt_config(2U), report_req,
																adapter, cancel_flag, fast_hooks);

		CHECK(res.acknowledged);
		CHECK(res.should_remove_spool);
		CHECK(res.acknowledged_records == 0U);
		CHECK(res.client_report_acknowledged);
	}

	SUBCASE(
		"report-only permanent failure records zero failed records and zero dropped categories") {
		ScriptedHttpAdapter adapter;
		adapter.push_response(make_status(403, {}, "forbidden"));

		const EnvelopeAttemptResult res = run_envelope_attempts(make_attempt_config(2U), report_req,
																adapter, cancel_flag, fast_hooks);

		CHECK(res.permanent_failure);
		CHECK(res.should_remove_spool);
		CHECK(res.failed_records == 0U);
		CHECK(res.dropped_categories.empty());
		CHECK(res.diagnostic_message.find("standalone client report delivery failed:") == 0U);
	}

	SUBCASE(
		"report-only retry exhaustion records zero failed records and zero dropped categories") {
		ScriptedHttpAdapter adapter;
		adapter.push_response(make_status(503));
		adapter.push_response(make_status(503));

		const EnvelopeAttemptResult res = run_envelope_attempts(make_attempt_config(2U), report_req,
																adapter, cancel_flag, fast_hooks);

		CHECK(res.permanent_failure);
		CHECK(res.should_remove_spool);
		CHECK(res.failed_records == 0U);
		CHECK(res.dropped_categories.empty());
		CHECK(res.diagnostic_message.find("standalone client report delivery failed:") == 0U);
	}
}
