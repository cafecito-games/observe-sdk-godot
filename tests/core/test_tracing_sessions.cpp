// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_ids.h"
#include "core/observe_session_manager.h"
#include "core/observe_trace_context.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr const char *kSampleTraceId = "4bf92f3577b34da6a3ce929d0e0e4736";
constexpr const char *kSampleSpanId = "00f067aa0ba902b7";

observe::core::RandomFillFn make_deterministic_rng(uint8_t initial_seed = 1U) {
	auto counter = std::make_shared<std::atomic<uint8_t>>(initial_seed);
	return [counter](std::span<uint8_t> destination) -> observe::core::Status {
		const uint8_t base = counter->fetch_add(1U, std::memory_order_relaxed);
		for (std::size_t i = 0; i < destination.size(); ++i) {
			destination[i] = static_cast<uint8_t>(base + static_cast<uint8_t>(i) + 1U);
		}
		return observe::core::Status::success();
	};
}

} // namespace

TEST_CASE("W3C traceparent parser accepts valid version-00 headers and trims HTTP OWS") {
	const auto sampled =
		observe::core::parse_traceparent("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
	REQUIRE(sampled.has_value());
	CHECK(sampled->trace_id == kSampleTraceId);
	CHECK(sampled->span_id == kSampleSpanId);
	CHECK(sampled->sampled);
	CHECK(sampled->trace_flags == 0x01U);
	CHECK(sampled->is_valid());

	const auto unsampled =
		observe::core::parse_traceparent("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-00");
	REQUIRE(unsampled.has_value());
	CHECK_FALSE(unsampled->sampled);
	CHECK(unsampled->trace_flags == 0x00U);

	// Reserved higher flag bits are preserved while bit 0 determines sampled state.
	const auto reserved_unsampled =
		observe::core::parse_traceparent("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-02");
	REQUIRE(reserved_unsampled.has_value());
	CHECK_FALSE(reserved_unsampled->sampled);
	CHECK(reserved_unsampled->trace_flags == 0x02U);

	const auto reserved_sampled =
		observe::core::parse_traceparent("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-ff");
	REQUIRE(reserved_sampled.has_value());
	CHECK(reserved_sampled->sampled);
	CHECK(reserved_sampled->trace_flags == 0xFFU);

	// Leading/trailing HTTP OWS (SP and HTAB) is accepted cleanly.
	const auto with_ows = observe::core::parse_traceparent(
		" \t00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\t ");
	REQUIRE(with_ows.has_value());
	CHECK(with_ows->trace_id == kSampleTraceId);
	CHECK(with_ows->span_id == kSampleSpanId);
	CHECK(with_ows->sampled);
}

TEST_CASE("W3C traceparent parser rejects malformed, wrong-version, zero, uppercase, and control "
		  "inputs") {
	const std::vector<std::string> invalid_headers = {
		"",
		"01-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
		"ff-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
		"00-4BF92F3577B34DA6A3CE929D0E0E4736-00f067aa0ba902b7-01",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00F067AA0BA902B7-01",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-0F",
		"00-00000000000000000000000000000000-00f067aa0ba902b7-01",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-0000000000000000-01",
		"00-4bf92f3577b34da6a3ce929d0e0e473-00f067aa0ba902b7-01",
		"00-4bf92f3577b34da6a3ce929d0e0e47366-00f067aa0ba902b7-01",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b-01",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b77-01",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-1",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-010",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-extra",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01 trailing",
		"00_4bf92f3577b34da6a3ce929d0e0e4736_00f067aa0ba902b7_01",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\r\n",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\n",
		"00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\v",
		"00-4bf92f3577b34da6a3ce929d0e0e473g-00f067aa0ba902b7-01",
		std::string("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\0", 56),
	};

	for (const std::string &header : invalid_headers) {
		CAPTURE(header);
		CHECK_FALSE(observe::core::parse_traceparent(header).has_value());
	}
}

TEST_CASE("W3C traceparent formatter and header extractor round-trip and fail closed") {
	observe::core::TraceContext sampled_ctx;
	sampled_ctx.trace_id = kSampleTraceId;
	sampled_ctx.span_id = kSampleSpanId;
	sampled_ctx.sampled = true;
	CHECK(observe::core::format_traceparent(sampled_ctx) ==
		  "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");

	observe::core::TraceContext unsampled_ctx = sampled_ctx;
	unsampled_ctx.sampled = false;
	CHECK(observe::core::format_traceparent(unsampled_ctx) ==
		  "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-00");

	// Invalid TraceContext formats to empty string.
	observe::core::TraceContext invalid_ctx;
	invalid_ctx.trace_id = "00000000000000000000000000000000";
	invalid_ctx.span_id = kSampleSpanId;
	CHECK(observe::core::format_traceparent(invalid_ctx).empty());

	// Case-insensitive extraction from header map.
	const std::map<std::string, std::string> headers = {
		{"Content-Type", "application/json"},
		{"TraceParent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01"},
	};
	const auto extracted = observe::core::extract_traceparent_from_headers(headers);
	REQUIRE(extracted.has_value());
	CHECK(extracted->trace_id == kSampleTraceId);
	CHECK(extracted->span_id == kSampleSpanId);
	CHECK(extracted->sampled);

	// Duplicate case-variant traceparent headers fail closed.
	const std::map<std::string, std::string> duplicate_headers = {
		{"traceparent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01"},
		{"Traceparent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-00"},
	};
	CHECK_FALSE(observe::core::extract_traceparent_from_headers(duplicate_headers).has_value());
}

TEST_CASE("Outbound propagation allowlist fails closed on empty list and invalid URLs") {
	const std::vector<std::string> empty_targets;
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://api.example.com/v1", empty_targets));

	const std::vector<std::string> targets = {
		"api.example.com",
		"https://secure.example.org:8443",
		"*.games.example.net",
		"https://prefix.example.io/v1/",
		"https://exactprefix.example.io/api",
		"[::1]:8080",
	};

	// Exact host matching (case-insensitive, any HTTP/HTTPS port).
	CHECK(observe::core::is_propagation_target_allowed("https://api.example.com/users", targets));
	CHECK(observe::core::is_propagation_target_allowed("http://API.EXAMPLE.COM:8080/health",
													   targets));
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://sub.api.example.com/users", targets));
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://evilapi.example.com/users", targets));
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://api.example.com.evil.com/", targets));

	// Exact origin matching (scheme, host, and effective port).
	CHECK(observe::core::is_propagation_target_allowed("https://secure.example.org:8443/data",
													   targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed("http://secure.example.org:8443/data",
															 targets));
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://secure.example.org/data", targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed("https://secure.example.org:8444/data",
															 targets));

	// Wildcard subdomain matching (matches subdomains, rejects apex and suffix spoofs).
	CHECK(observe::core::is_propagation_target_allowed("https://match.games.example.net/lobby",
													   targets));
	CHECK(observe::core::is_propagation_target_allowed("https://us.east.games.example.net/lobby",
													   targets));
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://games.example.net/lobby", targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed("https://evilgames.example.net/lobby",
															 targets));

	// Prefix matching with trailing slash and segment boundary.
	CHECK(observe::core::is_propagation_target_allowed("https://prefix.example.io/v1/items",
													   targets));
	CHECK(observe::core::is_propagation_target_allowed("https://prefix.example.io/v1/", targets));
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://prefix.example.io/v1", targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed("https://prefix.example.io/v2/items",
															 targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed("https://prefix.example.io/v10/items",
															 targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed(
		"https://prefix.example.io/v1/../secret", targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed(
		"https://prefix.example.io/v1/%2e%2e/secret", targets));

	CHECK(observe::core::is_propagation_target_allowed("https://exactprefix.example.io/api",
													   targets));
	CHECK(observe::core::is_propagation_target_allowed("https://exactprefix.example.io/api/v2",
													   targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed(
		"https://exactprefix.example.io/api-admin", targets));

	// IPv6 host + port.
	CHECK(observe::core::is_propagation_target_allowed("http://[::1]:8080/status", targets));
	CHECK_FALSE(observe::core::is_propagation_target_allowed("http://[::1]:9090/status", targets));

	// Rejects userinfo, non-HTTP schemes, control chars, backslashes, and malformed URLs.
	const std::vector<std::string> rejected_urls = {
		"",
		"api.example.com/v1",
		"ftp://api.example.com/file",
		"file:///etc/passwd",
		"javascript:alert(1)",
		"https://api.example.com@evil.com/path",
		"https://user:pass@api.example.com/path",
		"https://evil.com\\@api.example.com/path",
		"https://api.example.com/path\r\nX-Injected: 1",
		"https://api.example.com/with space",
		"https://api.example.com:99999/path",
		"https://api.example.com:0/path",
		"https://:443/path",
	};
	for (const std::string &bad_url : rejected_urls) {
		CAPTURE(bad_url);
		CHECK_FALSE(observe::core::is_propagation_target_allowed(bad_url, targets));
	}

	// Malformed patterns in allowlist match nothing.
	const std::vector<std::string> bad_patterns = {
		"", "*", "*.", "*.*.example.com", "https://user@api.example.com", "ftp://api.example.com",
	};
	CHECK_FALSE(
		observe::core::is_propagation_target_allowed("https://api.example.com/v1", bad_patterns));
}

TEST_CASE("build_outbound_trace_headers emits strictly traceparent only when allowed") {
	observe::core::TraceContext context;
	context.trace_id = kSampleTraceId;
	context.span_id = kSampleSpanId;
	context.sampled = true;

	const std::vector<std::string> targets = {"https://api.example.com/v1/"};
	const auto allowed_headers = observe::core::build_outbound_trace_headers(
		"https://api.example.com/v1/profile?id=42", context, targets);
	REQUIRE(allowed_headers.size() == 1U);
	CHECK(allowed_headers.at("traceparent") ==
		  "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
	CHECK(allowed_headers.find("baggage") == allowed_headers.end());
	CHECK(allowed_headers.find("authorization") == allowed_headers.end());

	// Disallowed target returns empty map.
	CHECK(observe::core::build_outbound_trace_headers("https://thirdparty.invalid/v1/profile",
													  context, targets)
			  .empty());
	// Empty allowlist returns empty map.
	CHECK(observe::core::build_outbound_trace_headers("https://api.example.com/v1/profile", context,
													  {})
			  .empty());
	// Invalid trace context returns empty map even for allowed target.
	observe::core::TraceContext invalid_ctx;
	CHECK(observe::core::build_outbound_trace_headers("https://api.example.com/v1/profile",
													  invalid_ctx, targets)
			  .empty());
}

TEST_CASE("SessionManager automatic start, manual start/end, and error counting") {
	double clock_now = 1000.0;
	observe::core::SessionManager manager(
		{}, [&clock_now]() { return clock_now; }, make_deterministic_rng(10U));

	observe::core::SessionManagerConfig cfg;
	cfg.auto_session_tracking = true;
	cfg.background_timeout_ms = 30000U;
	cfg.common.release = "oakhaven@1.0.0";
	cfg.common.environment = "production";

	const auto init_res = manager.configure(cfg);
	REQUIRE(init_res.status.ok());
	CHECK(init_res.started_new_session);
	CHECK_FALSE(init_res.ended_previous_session);
	REQUIRE(init_res.emitted_sessions.size() == 1U);
	const std::string first_sid = init_res.emitted_sessions[0].session_id;
	CHECK(observe::core::is_valid_uuid(first_sid));
	CHECK(init_res.emitted_sessions[0].status == observe::core::SessionStatus::Ok);
	CHECK(init_res.emitted_sessions[0].error_count == 0U);
	CHECK(init_res.emitted_sessions[0].common.release == "oakhaven@1.0.0");

	// Record errors on active session.
	clock_now = 1005.0;
	CHECK(manager.record_error());
	clock_now = 1007.5;
	CHECK(manager.record_error());
	const auto active = manager.active_session();
	REQUIRE(active.has_value());
	CHECK(active->error_count == 2U);
	CHECK(active->timestamp_seconds == doctest::Approx(1007.5));

	// Manual start_session cleanly ends the errored session first, then starts a fresh session.
	clock_now = 1010.0;
	const auto restart_res = manager.start_session();
	REQUIRE(restart_res.status.ok());
	CHECK(restart_res.ended_previous_session);
	CHECK(restart_res.started_new_session);
	REQUIRE(restart_res.emitted_sessions.size() == 2U);
	CHECK(restart_res.emitted_sessions[0].session_id == first_sid);
	CHECK(restart_res.emitted_sessions[0].status == observe::core::SessionStatus::Errored);
	CHECK(restart_res.emitted_sessions[0].error_count == 2U);
	CHECK(restart_res.emitted_sessions[0].timestamp_seconds == doctest::Approx(1010.0));

	const std::string second_sid = restart_res.emitted_sessions[1].session_id;
	CHECK(observe::core::is_valid_uuid(second_sid));
	CHECK(second_sid != first_sid);
	CHECK(restart_res.emitted_sessions[1].status == observe::core::SessionStatus::Ok);
	CHECK(restart_res.emitted_sessions[1].error_count == 0U);

	// Clean end_session with 0 errors produces Exited status.
	clock_now = 1020.0;
	const auto end_res = manager.end_session();
	REQUIRE(end_res.status.ok());
	CHECK(end_res.ended_previous_session);
	REQUIRE(end_res.emitted_sessions.size() == 1U);
	CHECK(end_res.emitted_sessions[0].session_id == second_sid);
	CHECK(end_res.emitted_sessions[0].status == observe::core::SessionStatus::Exited);
	CHECK(end_res.emitted_sessions[0].error_count == 0U);
	CHECK_FALSE(manager.active_session().has_value());

	// Calling end_session or record_error with no active session is a clean no-op.
	const auto second_end = manager.end_session();
	CHECK(second_end.status.ok());
	CHECK(second_end.emitted_sessions.empty());
	CHECK_FALSE(manager.record_error());
}

TEST_CASE(
	"SessionManager background timeout rollover respects threshold and auto_session_tracking") {
	observe::core::SessionManager manager({}, {}, make_deterministic_rng(30U));

	observe::core::SessionManagerConfig cfg;
	cfg.auto_session_tracking = true;
	cfg.background_timeout_ms = 30000U;
	cfg.common.release = "oakhaven@1.1.0";
	cfg.common.environment = "staging";

	const auto init_res = manager.configure(cfg, 2000.0);
	REQUIRE(init_res.status.ok());
	const std::string sid1 = init_res.emitted_sessions[0].session_id;

	// Short background (29.999s < 30.0s): no rollover.
	manager.on_background(2010.0);
	CHECK(manager.is_backgrounded());
	// Repeated pause preserves earliest background timestamp.
	manager.on_background(2020.0);
	CHECK(manager.background_timestamp_seconds() == doctest::Approx(2010.0));

	const auto short_resume = manager.on_foreground(2039.999);
	CHECK(short_resume.status.ok());
	CHECK(short_resume.emitted_sessions.empty());
	CHECK_FALSE(short_resume.started_new_session);
	CHECK_FALSE(manager.is_backgrounded());
	REQUIRE(manager.active_session().has_value());
	CHECK(manager.active_session()->session_id == sid1);

	// Exact threshold background (30.0s >= 30.0s) after an error: ends as Errored & starts new.
	CHECK(manager.record_error(2045.0));
	manager.on_background(2050.0);
	const auto rollover_res = manager.on_foreground(2080.0);
	REQUIRE(rollover_res.status.ok());
	CHECK(rollover_res.ended_previous_session);
	CHECK(rollover_res.started_new_session);
	REQUIRE(rollover_res.emitted_sessions.size() == 2U);
	CHECK(rollover_res.emitted_sessions[0].session_id == sid1);
	CHECK(rollover_res.emitted_sessions[0].status == observe::core::SessionStatus::Errored);
	CHECK(rollover_res.emitted_sessions[0].error_count == 1U);
	CHECK(rollover_res.emitted_sessions[1].session_id != sid1);
	CHECK(rollover_res.emitted_sessions[1].status == observe::core::SessionStatus::Ok);
	CHECK(rollover_res.emitted_sessions[1].error_count == 0U);

	// Backward clock jump during background does not trigger spurious rollover.
	const std::string sid2 = rollover_res.emitted_sessions[1].session_id;
	manager.on_background(2100.0);
	const auto backward_resume = manager.on_foreground(2095.0);
	CHECK(backward_resume.status.ok());
	CHECK(backward_resume.emitted_sessions.empty());
	CHECK(manager.active_session()->session_id == sid2);

	// When auto_session_tracking is disabled, configure does not start a session and
	// foreground resume does not roll over a manually started session.
	observe::core::SessionManager manual_only({}, {}, make_deterministic_rng(50U));
	observe::core::SessionManagerConfig manual_cfg = cfg;
	manual_cfg.auto_session_tracking = false;
	const auto manual_init = manual_only.configure(manual_cfg, 3000.0);
	CHECK(manual_init.status.ok());
	CHECK(manual_init.emitted_sessions.empty());
	CHECK_FALSE(manual_only.active_session().has_value());

	const auto manual_start = manual_only.start_session(3001.0);
	REQUIRE(manual_start.status.ok());
	manual_only.on_background(3005.0);
	const auto no_rollover = manual_only.on_foreground(3100.0);
	CHECK(no_rollover.status.ok());
	CHECK(no_rollover.emitted_sessions.empty());
	CHECK(manual_only.active_session()->session_id == manual_start.emitted_sessions[0].session_id);
}

TEST_CASE("SessionManager once-only recovered crash session guard prevents duplicate emissions") {
	observe::core::SessionManager manager({}, {}, make_deterministic_rng(70U));

	observe::core::SessionManagerConfig cfg;
	cfg.auto_session_tracking = true;
	cfg.common.release = "oakhaven@2.0.0";
	cfg.common.environment = "production";
	const auto init_res = manager.configure(cfg, 5000.0);
	REQUIRE(init_res.status.ok());
	const std::string live_sid = init_res.emitted_sessions[0].session_id;

	observe::core::CommonFields frozen_common;
	frozen_common.release = "oakhaven@1.9.9";
	frozen_common.environment = "staging";
	frozen_common.service = "oakhaven-client";

	// First recovery for crash-id-001 emits exactly one Crashed session with frozen metadata.
	const auto [st1, crashed1] =
		manager.record_recovered_crash_session("crash-id-001", frozen_common, 4900.0, 4950.0);
	REQUIRE(st1.ok());
	REQUIRE(crashed1.has_value());
	CHECK(observe::core::is_valid_uuid(crashed1->session_id));
	CHECK(crashed1->status == observe::core::SessionStatus::Crashed);
	CHECK(crashed1->error_count == 1U);
	CHECK(crashed1->common.release == "oakhaven@1.9.9");
	CHECK(crashed1->common.environment == "staging");
	CHECK(crashed1->started_timestamp_seconds == doctest::Approx(4900.0));
	CHECK(crashed1->timestamp_seconds == doctest::Approx(4950.0));
	CHECK(manager.has_recorded_crash_recovery("crash-id-001"));

	// Live healthy session is untouched.
	REQUIRE(manager.active_session().has_value());
	CHECK(manager.active_session()->session_id == live_sid);
	CHECK(manager.active_session()->status == observe::core::SessionStatus::Ok);

	// Retrying the same recovery_id returns success with std::nullopt (strictly once-only).
	const auto [st2, crashed2] =
		manager.record_recovered_crash_session("crash-id-001", frozen_common, 4900.0, 4950.0);
	CHECK(st2.ok());
	CHECK_FALSE(crashed2.has_value());

	// Distinct recovery_id emits its own single crashed session.
	const auto [st3, crashed3] =
		manager.record_recovered_crash_session("crash-id-002", frozen_common, 4800.0, 4820.0);
	REQUIRE(st3.ok());
	REQUIRE(crashed3.has_value());
	CHECK(crashed3->session_id != crashed1->session_id);
	CHECK(crashed3->status == observe::core::SessionStatus::Crashed);

	// Pre-marked persisted recovery IDs never re-emit.
	manager.mark_crash_recovery_emitted("persisted-ledger-crash-99");
	const auto [st4, crashed4] = manager.record_recovered_crash_session(
		"persisted-ledger-crash-99", frozen_common, 4700.0, 4710.0);
	CHECK(st4.ok());
	CHECK_FALSE(crashed4.has_value());

	// Invalid inputs fail closed without marking the ID emitted.
	const auto [bad_id_st, bad_id_rec] =
		manager.record_recovered_crash_session("", frozen_common, 4700.0, 4710.0);
	CHECK_FALSE(bad_id_st.ok());
	CHECK_FALSE(bad_id_rec.has_value());

	const auto [nan_st, nan_rec] = manager.record_recovered_crash_session(
		"crash-nan", frozen_common, std::numeric_limits<double>::quiet_NaN(), 4710.0);
	CHECK(nan_st.code == observe::core::ErrorCode::NonFiniteNumber);
	CHECK_FALSE(nan_rec.has_value());
	CHECK_FALSE(manager.has_recorded_crash_recovery("crash-nan"));
}

TEST_CASE("SessionManager handles RNG failure fail-closed and is thread-safe under contention") {
	bool fail_rng = true;
	observe::core::RandomFillFn flaky_rng =
		[&fail_rng, inner = make_deterministic_rng(100U)](
			std::span<uint8_t> destination) -> observe::core::Status {
		if (fail_rng) {
			return observe::core::Status::failure(observe::core::ErrorCode::InternalError,
												  "injected rng failure");
		}
		return inner(destination);
	};

	observe::core::SessionManager flaky_manager({}, {}, flaky_rng);
	const auto [fail_st, fail_rec] =
		flaky_manager.record_recovered_crash_session("retryable-crash", {}, 100.0, 110.0);
	CHECK_FALSE(fail_st.ok());
	CHECK_FALSE(fail_rec.has_value());
	CHECK_FALSE(flaky_manager.has_recorded_crash_recovery("retryable-crash"));

	// Once RNG recovers, the previously failed recovery_id succeeds once.
	fail_rng = false;
	const auto [ok_st, ok_rec] =
		flaky_manager.record_recovered_crash_session("retryable-crash", {}, 100.0, 110.0);
	REQUIRE(ok_st.ok());
	REQUIRE(ok_rec.has_value());
	CHECK(ok_rec->status == observe::core::SessionStatus::Crashed);

	// Concurrent contention test (exercises TSan + once-only guarantee across 8 threads).
	observe::core::SessionManager concurrent_manager({}, {}, make_deterministic_rng(1U));
	observe::core::SessionManagerConfig cfg;
	cfg.auto_session_tracking = true;
	cfg.background_timeout_ms = 100U;
	cfg.common.release = "oakhaven@tsan";
	REQUIRE(concurrent_manager.configure(cfg, 1000.0).status.ok());

	std::atomic<int> crash_emissions{0};
	std::vector<std::thread> threads;
	threads.reserve(8U);

	for (int t = 0; t < 8; ++t) {
		threads.emplace_back([&, t]() {
			const double base_ts = 1100.0 + static_cast<double>(t);
			for (int i = 0; i < 25; ++i) {
				const double ts = base_ts + static_cast<double>(i) * 0.2;
				(void)concurrent_manager.record_error(ts);
				concurrent_manager.on_background(ts);
				(void)concurrent_manager.on_foreground(ts + 0.15);
				(void)concurrent_manager.active_session();

				const auto [st, rec] = concurrent_manager.record_recovered_crash_session(
					"shared-crash-identity", cfg.common, 900.0, 950.0);
				if (st.ok() && rec.has_value()) {
					crash_emissions.fetch_add(1, std::memory_order_relaxed);
				}
			}
			(void)concurrent_manager.start_session(base_ts + 50.0);
			(void)concurrent_manager.end_session(base_ts + 51.0);
		});
	}

	for (std::thread &worker : threads) {
		worker.join();
	}

	CHECK(crash_emissions.load(std::memory_order_relaxed) == 1);
	CHECK(concurrent_manager.has_recorded_crash_recovery("shared-crash-identity"));
}
