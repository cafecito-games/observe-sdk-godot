// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_config.h"
#include "core/observe_ids.h"
#include "core/observe_version.h"
#include "platform/observe_fs.h"
#include "platform/observe_random.h"
#include "transport/observe_transport.h"
#include "wire/observe_envelope.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#endif

namespace {

using namespace observe::core;
using namespace observe::platform;
using namespace observe::transport;
using namespace observe::wire;

std::string to_hex_lower(std::span<const uint8_t> data) {
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.resize(data.size() * 2U);
	for (std::size_t idx = 0U; idx < data.size(); ++idx) {
		out[idx * 2U] = kHex[(data[idx] >> 4U) & 0x0FU];
		out[idx * 2U + 1U] = kHex[data[idx] & 0x0FU];
	}
	return out;
}

struct ScopedTempDir {
	std::filesystem::path path;

	explicit ScopedTempDir(std::string_view prefix) {
		std::array<uint8_t, 8> random_bytes{};
		const Status status = observe::platform::fill_secure_random_bytes(random_bytes);
		REQUIRE(status.ok());
		path = std::filesystem::temp_directory_path() /
			   (std::string(prefix) + "_" + to_hex_lower(random_bytes));
		REQUIRE(FileDirectory{}.open_private(path, true).ok());
	}

	~ScopedTempDir() {
		std::error_code ec;
		std::filesystem::remove_all(path, ec);
	}
};

ObserveConfig make_test_config(const std::filesystem::path &spool_dir = {}) {
	ObserveConfig config;
	config.enabled = true;
	config.endpoint = "https://observe.cafecito.games";
	config.project_id = "test-proj-01";
	config.project_key = "secret_project_key_9f8e7d6c";
	config.common.service = "test-game";
	config.common.environment = "testing";
	config.common.release = "1.0.0";
	config.batch_size = 10U;
	config.flush_interval_ms = 20U;
	config.attempt_timeout_ms = 5000U;
	config.max_attempts = 3U;
	config.max_queue_capacity = 64U;
	config.max_spool_bytes = 4U * 1024U * 1024U;
	config.max_envelope_bytes = 1024U * 1024U;
	config.max_attachment_bytes = 512U * 1024U;
	config.max_error_response_bytes = 64U * 1024U;
	if (!spool_dir.empty()) {
		config.spool_directory = spool_dir.string();
	}
	return config;
}

EventRecord make_event(std::string event_id, std::string message,
					   SeverityLevel level = SeverityLevel::Error, bool is_crash = false) {
	EventRecord event;
	event.event_id = std::move(event_id);
	event.timestamp_seconds = 1767225600.0; // 2026-01-01T00:00:00Z
	event.level = level;
	event.message = std::move(message);
	event.is_crash = is_crash;
	return event;
}

std::vector<uint8_t> make_encoded_event_bytes(std::string event_id, std::string message,
											  PriorityClass priority = PriorityClass::Error) {
	TelemetryBatch batch;
	batch.sent_at_seconds = 1767225600.0;
	batch.priority = priority;
	batch.events.push_back(
		make_event(std::move(event_id), std::move(message),
				   priority == PriorityClass::Crash ? SeverityLevel::Fatal : SeverityLevel::Error,
				   priority == PriorityClass::Crash));
	EncodeOptions opts;
	opts.sdk_name = "observe-godot";
	opts.sdk_version = "0.1.0-dev";
	auto [status, encoded] = encode_batch(batch, opts);
	REQUIRE(status.ok());
	return encoded.bytes;
}

class FakeHttpTransportAdapter final : public HttpTransportAdapter {
public:
	using HandlerFn =
		std::function<HttpResponse(const HttpRequest &, const std::atomic<bool> &, std::size_t)>;

	explicit FakeHttpTransportAdapter(HandlerFn handler = nullptr) : handler_(std::move(handler)) {}

	void set_handler(HandlerFn handler) {
		std::lock_guard<std::mutex> lock(mutex_);
		handler_ = std::move(handler);
	}

	void enqueue_response(HttpResponse response) {
		std::lock_guard<std::mutex> lock(mutex_);
		scripted_responses_.push_back(std::move(response));
	}

	HttpResponse send(const HttpRequest &request, const std::atomic<bool> &cancel_flag) override {
		HandlerFn handler_copy;
		HttpResponse scripted;
		bool has_scripted = false;
		std::size_t call_index = 0U;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			call_index = recorded_requests_.size();
			recorded_requests_.push_back(request);
			handler_copy = handler_;
			if (!scripted_responses_.empty()) {
				scripted = std::move(scripted_responses_.front());
				scripted_responses_.erase(scripted_responses_.begin());
				has_scripted = true;
			}
		}
		cv_.notify_all();

		if (handler_copy) {
			return handler_copy(request, cancel_flag, call_index);
		}
		if (has_scripted) {
			return scripted;
		}
		HttpResponse ok;
		ok.status_code = 200;
		return ok;
	}

	std::vector<HttpRequest> requests() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return recorded_requests_;
	}

	bool wait_for_request_count(std::size_t expected, uint32_t timeout_ms = 2000U) {
		std::unique_lock<std::mutex> lock(mutex_);
		return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
							[&]() { return recorded_requests_.size() >= expected; });
	}

private:
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	HandlerFn handler_;
	std::vector<HttpResponse> scripted_responses_;
	std::vector<HttpRequest> recorded_requests_;
};

std::string body_as_string(const std::vector<uint8_t> &bytes) {
	return std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}

struct FlushRegistrationLatch {
	std::mutex mutex;
	std::condition_variable cv;
	std::vector<std::pair<uint64_t, uint64_t>> registrations;

	void record(uint64_t live_watermark, uint64_t recovery_watermark) {
		{
			std::lock_guard<std::mutex> lock(mutex);
			registrations.emplace_back(live_watermark, recovery_watermark);
		}
		cv.notify_all();
	}

	bool wait_for_count(std::size_t expected, uint32_t timeout_ms = 2000U) {
		std::unique_lock<std::mutex> lock(mutex);
		return cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
						   [&]() { return registrations.size() >= expected; });
	}

	std::pair<uint64_t, uint64_t> at(std::size_t index) {
		std::lock_guard<std::mutex> lock(mutex);
		REQUIRE(index < registrations.size());
		return registrations[index];
	}
};

DeliveryEngineHooks make_fast_hooks(std::vector<uint64_t> *recorded_delays = nullptr,
									double fixed_epoch = 1767225600.0) {
	DeliveryEngineHooks hooks;
	hooks.wall_clock_seconds = [fixed_epoch]() { return fixed_epoch; };
	hooks.jitter_source = []() { return 0.5; };
	hooks.base_backoff_ms = 100.0;
	hooks.max_backoff_ms = 1000.0;
	hooks.backoff_wait_hook = [recorded_delays](uint64_t delay_ms,
												const std::atomic<bool> &cancel_flag) -> bool {
		if (recorded_delays != nullptr) {
			recorded_delays->push_back(delay_ms);
		}
		return cancel_flag.load(std::memory_order_acquire);
	};
	return hooks;
}

HttpResponse make_http_status(int status_code, HttpHeaderList headers = {},
							  std::string diagnostic = {}) {
	HttpResponse resp;
	resp.status_code = status_code;
	resp.headers = std::move(headers);
	resp.diagnostic = std::move(diagnostic);
	return resp;
}

HttpResponse make_http_network_error(std::string diagnostic) {
	HttpResponse resp;
	resp.network_error = true;
	resp.diagnostic = std::move(diagnostic);
	return resp;
}

HttpResponse make_http_timeout(std::string diagnostic) {
	HttpResponse resp;
	resp.timed_out = true;
	resp.diagnostic = std::move(diagnostic);
	return resp;
}

HttpResponse make_http_tls_error(std::string diagnostic) {
	HttpResponse resp;
	resp.tls_error = true;
	resp.diagnostic = std::move(diagnostic);
	return resp;
}

HttpResponse make_http_cancelled() {
	HttpResponse resp;
	resp.cancelled = true;
	return resp;
}

HttpResponse make_http_truncated(int status_code, std::size_t bytes) {
	HttpResponse resp;
	resp.status_code = status_code;
	resp.body.assign(bytes, static_cast<uint8_t>('e'));
	resp.response_truncated = true;
	return resp;
}

} // namespace

TEST_CASE("retry classification matches contract") {
	CHECK(classify_http_status(200, false, false, false, false) == HttpOutcomeClass::Success);
	CHECK(classify_http_status(202, false, false, false, false) == HttpOutcomeClass::Success);
	CHECK(classify_http_status(204, false, false, false, false) == HttpOutcomeClass::Success);

	// Retryable classes
	CHECK(classify_http_status(0, true, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(0, false, true, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(0, false, false, false, true) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(408, false, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(425, false, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(429, false, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(500, false, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(502, false, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(503, false, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(504, false, false, false, false) == HttpOutcomeClass::Retryable);
	CHECK(classify_http_status(599, false, false, false, false) == HttpOutcomeClass::Retryable);

	// Permanent classes (TLS fails closed even with status/network flags)
	CHECK(classify_http_status(0, false, false, true, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(500, true, false, true, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(301, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(302, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(303, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(307, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(308, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(400, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(401, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(403, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(404, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(413, false, false, false, false) == HttpOutcomeClass::Permanent);
	CHECK(classify_http_status(415, false, false, false, false) == HttpOutcomeClass::Permanent);
}

TEST_CASE("Retry-After, X-Sentry-Rate-Limits, backoff, and diagnostic redaction") {
	// 2026-01-01T00:00:00Z = 1767225600
	constexpr double kNow = 1767225600.0;

	CHECK(parse_retry_after_seconds("0", kNow) == std::optional<double>(0.0));
	CHECK(parse_retry_after_seconds("42", kNow) == std::optional<double>(42.0));
	CHECK(parse_retry_after_seconds("  120  ", kNow) == std::optional<double>(120.0));
	CHECK(parse_retry_after_seconds("Thu, 01 Jan 2026 00:01:30 GMT", kNow) ==
		  std::optional<double>(90.0));
	CHECK(parse_retry_after_seconds("Wed, 31 Dec 2025 23:59:00 GMT", kNow) ==
		  std::optional<double>(0.0));
	// Leap day valid vs non-leap day invalid
	CHECK(parse_retry_after_seconds("Thu, 29 Feb 2024 00:00:00 GMT", 1709164700.0) ==
		  std::optional<double>(100.0));
	CHECK(!parse_retry_after_seconds("Sat, 29 Feb 2025 00:00:00 GMT", kNow).has_value());

	// Malformed forms
	CHECK(!parse_retry_after_seconds("", kNow).has_value());
	CHECK(!parse_retry_after_seconds("-5", kNow).has_value());
	CHECK(!parse_retry_after_seconds("1.5", kNow).has_value());
	CHECK(!parse_retry_after_seconds("15s", kNow).has_value());
	CHECK(!parse_retry_after_seconds("garbage", kNow).has_value());
	CHECK(!parse_retry_after_seconds("Thu, 01 Jan 2026 00:01:30 UTC", kNow).has_value());
	CHECK(!parse_retry_after_seconds("Xxx, 01 Jan 2026 00:01:30 GMT", kNow).has_value());
	CHECK(!parse_retry_after_seconds("99999999999999999999999999999", kNow).has_value());

	const auto directives = parse_rate_limits_header(
		"60:error;transaction:organization:quota_exceeded, 120::project, bad_entry, -5:error:org");
	REQUIRE(directives.size() == 2U);
	CHECK(directives[0].retry_after_seconds == doctest::Approx(60.0));
	CHECK(directives[0].applies_to(TelemetryCategory::Error));
	CHECK(directives[0].applies_to(TelemetryCategory::Transaction));
	CHECK(!directives[0].applies_to(TelemetryCategory::MetricBucket));
	CHECK(directives[0].scope == "organization");
	CHECK(directives[0].reason == "quota_exceeded");
	CHECK(directives[1].retry_after_seconds == doctest::Approx(120.0));
	CHECK(directives[1].applies_to(TelemetryCategory::MetricBucket));
	CHECK(directives[1].applies_to(TelemetryCategory::LogItem));

	// Multiple headers: longest applicable wins
	const std::vector<std::pair<std::string, std::string>> headers = {
		{"Retry-After", "15"},
		{"X-Sentry-Rate-Limits", "45:error:project, 300:metric_bucket:org"},
		{"x-sentry-rate-limits", "90::org"},
	};
	const std::array<TelemetryCategory, 1> error_cats = {TelemetryCategory::Error};
	const std::array<TelemetryCategory, 1> metric_cats = {TelemetryCategory::MetricBucket};
	CHECK(compute_rate_limit_delay_seconds(headers, error_cats, kNow) ==
		  std::optional<double>(90.0));
	CHECK(compute_rate_limit_delay_seconds(headers, metric_cats, kNow) ==
		  std::optional<double>(300.0));

	// Capped exponential backoff with deterministic jitter
	CHECK(compute_backoff_ms(0U, 500.0, 4000.0, 0.0) == 250U);
	CHECK(compute_backoff_ms(0U, 500.0, 4000.0, 1.0) == 500U);
	CHECK(compute_backoff_ms(1U, 500.0, 4000.0, 1.0) == 1000U);
	CHECK(compute_backoff_ms(2U, 500.0, 4000.0, 1.0) == 2000U);
	CHECK(compute_backoff_ms(3U, 500.0, 4000.0, 1.0) == 4000U);
	CHECK(compute_backoff_ms(10U, 500.0, 4000.0, 1.0) == 4000U);
	CHECK(compute_backoff_ms(10U, 500.0, 4000.0, 0.0) == 2000U);

	// Redaction never exposes project key
	const std::string raw = "auth failed: Sentry sentry_version=7, sentry_key=my_secret_key_123 "
							"(key=my_secret_key_123)";
	const std::string redacted = redact_diagnostic_message(raw, "my_secret_key_123");
	CHECK(redacted.find("my_secret_key_123") == std::string::npos);
	CHECK(redacted.find("[REDACTED]") != std::string::npos);
}

TEST_CASE("spool filenames, atomic persist, quarantine, deduplication, and priority eviction") {
	const std::string fname =
		format_spool_filename(PriorityClass::Crash, 42U, "0123456789abcdef0123456789abcdef");
	CHECK(fname == "0-00000000000000000042-0123456789abcdef0123456789abcdef.env");
	const auto parsed = parse_spool_filename(fname);
	REQUIRE(parsed.has_value());
	CHECK(parsed->priority == PriorityClass::Crash);
	CHECK(parsed->sequence == 42U);
	CHECK(parsed->event_id == "0123456789abcdef0123456789abcdef");

	// Strict filename validation rejects traversal, separators, bad priority, short seq
	CHECK(!parse_spool_filename("../0-00000000000000000001-abc.env").has_value());
	CHECK(!parse_spool_filename("0-00000000000000000001-a..b.env").has_value());
	CHECK(!parse_spool_filename("0-00000000000000000001-a/b.env").has_value());
	CHECK(!parse_spool_filename("0-00000000000000000001-a\\b.env").has_value());
	CHECK(!parse_spool_filename("9-00000000000000000001-abc.env").has_value());
	CHECK(!parse_spool_filename("0-123-abc.env").has_value());
	CHECK(!parse_spool_filename("0-00000000000000000001-abc.txt").has_value());

	ScopedTempDir tmp("observe_spool_unit");
	ScopedTempDir outside("observe_spool_outside");
	const std::filesystem::path outside_target = outside.path / "secret.txt";
	{
		std::ofstream out(outside_target, std::ios::binary);
		out << "do not delete me";
	}

	const std::vector<uint8_t> valid_std = make_encoded_event_bytes(
		"11111111111111111111111111111111", "standard event", PriorityClass::Standard);
	const std::vector<uint8_t> valid_err = make_encoded_event_bytes(
		"22222222222222222222222222222222", "error event", PriorityClass::Error);
	const std::vector<uint8_t> valid_crash = make_encoded_event_bytes(
		"33333333333333333333333333333333", "crash event", PriorityClass::Crash);

	// Plant valid, orphan tmp, empty, corrupt, truncated, oversized, bad-name, symlink, duplicate
	REQUIRE(atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 1U,
															   "11111111111111111111111111111111"),
							  valid_std)
				.ok());
	REQUIRE(atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Error, 2U,
															   "22222222222222222222222222222222"),
							  valid_err)
				.ok());
	REQUIRE(atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Crash, 3U,
															   "33333333333333333333333333333333"),
							  valid_crash)
				.ok());
	// Duplicate valid 32-hex event_id with newer sequence
	REQUIRE(atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 4U,
															   "11111111111111111111111111111111"),
							  valid_std)
				.ok());

	// Orphan temp file
	{
		std::ofstream out(tmp.path / ".tmp-deadbeef", std::ios::binary);
		out << "partial write";
	}
	// Empty file
	{
		std::ofstream out(tmp.path / format_spool_filename(PriorityClass::Standard, 5U, "empty"),
						  std::ios::binary);
	}
	// Corrupt JSON
	{
		std::ofstream out(tmp.path / format_spool_filename(PriorityClass::Standard, 6U, "corrupt"),
						  std::ios::binary);
		out << "not-json\n{\"type\":\"event\"}\n{}\n";
	}
	// Truncated envelope (declares length 500, has 5 bytes)
	{
		std::ofstream out(tmp.path /
							  format_spool_filename(PriorityClass::Standard, 7U, "truncated"),
						  std::ios::binary);
		out << "{}\n{\"type\":\"event\",\"length\":500}\n12345\n";
	}
	// Oversized file (> max_envelope_bytes = 2048)
	{
		std::ofstream out(tmp.path / format_spool_filename(PriorityClass::Standard, 8U, "oversize"),
						  std::ios::binary);
		out << std::string(4096U, 'x');
	}
	// Bad filename
	{
		std::ofstream out(tmp.path / "not_a_valid_spool_name.env", std::ios::binary);
		out << "junk";
	}
	for (const auto &file : std::filesystem::directory_iterator(tmp.path)) {
		std::filesystem::permissions(file.path(), std::filesystem::perms::owner_read |
													  std::filesystem::perms::owner_write);
	}
	// Symlink pointing outside spool
	std::filesystem::create_symlink(
		outside_target, tmp.path / format_spool_filename(PriorityClass::Standard, 9U, "symlink"));

	SpoolStore spool(SpoolConfig{
		.directory = tmp.path,
		.max_spool_bytes = 1024U * 1024U,
		.max_envelope_bytes = 2048U,
		.max_quarantine_bytes = 1024U,
	});
	const SpoolReconcileResult rec = spool.reconcile();
	REQUIRE(rec.status.ok());
	CHECK(rec.orphan_temp_removed == 1U);
	CHECK(rec.quarantined_count ==
		  7U); // dup + empty + corrupt + truncated + oversize + bad + symlink
	REQUIRE(rec.recovered.size() == 3U);
	// Ordered by ascending persisted sequence (FIFO replay), independent of priority.
	CHECK(rec.recovered[0].sequence == 1U);
	CHECK(rec.recovered[0].priority == PriorityClass::Standard);
	CHECK(rec.recovered[1].sequence == 2U);
	CHECK(rec.recovered[1].priority == PriorityClass::Error);
	CHECK(rec.recovered[2].sequence == 3U);
	CHECK(rec.recovered[2].priority == PriorityClass::Crash);
	// Outside symlink target MUST NOT have been modified or deleted!
	CHECK(std::filesystem::exists(outside_target));

	// Quarantine directory total size must stay <= max_quarantine_bytes (1024)
	std::size_t q_bytes = 0U;
	if (std::filesystem::exists(spool.quarantine_directory())) {
		for (const auto &entry :
			 std::filesystem::directory_iterator(spool.quarantine_directory())) {
			q_bytes += static_cast<std::size_t>(entry.file_size());
		}
	}
	CHECK(q_bytes <= 1024U);

	// Priority cap pressure test:
	ScopedTempDir cap_tmp("observe_spool_cap");
	const std::size_t one_size = valid_crash.size();
	// Capacity fits ~2 envelopes.
	SpoolStore cap_spool(SpoolConfig{
		.directory = cap_tmp.path,
		.max_spool_bytes = one_size * 2U + 32U,
		.max_envelope_bytes = 1024U * 1024U,
		.max_quarantine_bytes = 4096U,
	});
	REQUIRE(cap_spool.reconcile().status.ok());

	const auto p1 = cap_spool.persist(1U, PriorityClass::Standard, "std1", valid_std,
									  {CategoryCount{TelemetryCategory::Error, 1U}});
	REQUIRE(p1.status.ok());
	CHECK(p1.committed_on_disk);
	const auto p2 = cap_spool.persist(2U, PriorityClass::Standard, "std2", valid_std,
									  {CategoryCount{TelemetryCategory::Error, 1U}});
	REQUIRE(p2.status.ok());
	CHECK(p2.committed_on_disk);
	CHECK(cap_spool.entry_count() == 2U);

	// With allow_eviction=false, even equal-priority incoming entries must NOT evict existing work.
	const auto p_no_evict = cap_spool.persist(99U, PriorityClass::Standard, "report", valid_std, {},
											  /*allow_eviction=*/false);
	CHECK(!p_no_evict.status.ok());
	CHECK(p_no_evict.status.code == ErrorCode::SizeLimitExceeded);
	CHECK(p_no_evict.rejected_due_to_cap);
	CHECK(!p_no_evict.committed_on_disk);
	CHECK(p_no_evict.evicted.empty());
	CHECK(cap_spool.entry_count() == 2U);

	// Incoming Crash must evict oldest Standard (seq 1)
	const auto p3 = cap_spool.persist(3U, PriorityClass::Crash, "crash1", valid_crash,
									  {CategoryCount{TelemetryCategory::Error, 1U}});
	REQUIRE(p3.status.ok());
	REQUIRE(p3.evicted.size() == 1U);
	CHECK(p3.evicted[0].sequence == 1U);
	CHECK(p3.evicted[0].priority == PriorityClass::Standard);

	// Second Crash evicts remaining Standard (seq 2)
	const auto p4 = cap_spool.persist(4U, PriorityClass::Crash, "crash2", valid_crash,
									  {CategoryCount{TelemetryCategory::Error, 1U}});
	REQUIRE(p4.status.ok());
	REQUIRE(p4.evicted.size() == 1U);
	CHECK(p4.evicted[0].sequence == 2U);

	// Now spool is full of Crash entries; incoming Standard MUST be rejected and NOT evict Crash!
	const auto p5 = cap_spool.persist(5U, PriorityClass::Standard, "std3", valid_std,
									  {CategoryCount{TelemetryCategory::Error, 1U}});
	CHECK(!p5.status.ok());
	CHECK(p5.rejected_due_to_cap);
	CHECK(p5.evicted.empty());
	const auto entries = cap_spool.list_entries();
	REQUIRE(entries.size() == 2U);
	CHECK(entries[0].priority == PriorityClass::Crash);
	CHECK(entries[1].priority == PriorityClass::Crash);
}

TEST_CASE("failure matrix: connection refusal, drop after arrival, retryable HTTP, byte-identical "
		  "retries") {
	const std::vector<HttpResponse> retryable_cases = {
		make_http_network_error("connection refused"),
		make_http_network_error("connection reset after arrival"),
		make_http_timeout("attempt timed out"),
		make_http_status(408),
		make_http_status(425),
		make_http_status(429),
		make_http_status(500),
		make_http_status(502),
		make_http_status(503),
		make_http_status(504),
		make_http_truncated(500, 65536U),
	};

	for (std::size_t idx = 0U; idx < retryable_cases.size(); ++idx) {
		ScopedTempDir tmp("observe_retry_case");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(retryable_cases[idx]);
		fake_http->enqueue_response(make_http_status(idx % 2U == 0U ? 200 : 202));

		std::vector<uint64_t> delays;
		bool spooled_before_first_send = false;
		auto hooks = make_fast_hooks(&delays);
		hooks.after_spool_persist_hook = [&](const SpoolEntry &entry) {
			// Verify file exists on disk BEFORE first network attempt!
			spooled_before_first_send =
				std::filesystem::exists(tmp.path / entry.filename) && fake_http->requests().empty();
		};

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		const auto enq = engine.enqueue_event(
			make_event("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "retry test " + std::to_string(idx)));
		REQUIRE(enq.accepted());

		const FlushResult flush = engine.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());
		CHECK(spooled_before_first_send);

		const auto reqs = fake_http->requests();
		REQUIRE(reqs.size() == 2U);
		CHECK(reqs[0].url == "https://observe.cafecito.games/api/test-proj-01/envelope/");
		// Retries MUST be byte-identical (bytes, event_id, sent_at, item order unchanged)
		CHECK(reqs[0].body == reqs[1].body);
		CHECK(delays.size() == 1U);

		const DeliveryStats stats = engine.stats();
		CHECK(stats.accepted == 1U);
		CHECK(stats.spooled == 1U);
		CHECK(stats.sent == 2U);
		CHECK(stats.retried == 1U);
		CHECK(stats.acknowledged == 1U);
		CHECK(stats.permanent_failures == 0U);

		// Spool file must be atomically removed on acknowledgement
		std::size_t env_count = 0U;
		for (const auto &entry : std::filesystem::directory_iterator(tmp.path)) {
			if (entry.path().extension() == ".env") {
				++env_count;
			}
		}
		CHECK(env_count == 0U);

		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("failure matrix: TLS failure, redirects, permanent 4xx do not retry and redact secrets") {
	const std::vector<HttpResponse> permanent_cases = {
		make_http_tls_error("cert invalid for secret_project_key_9f8e7d6c"),
		make_http_status(301),
		make_http_status(302),
		make_http_status(307),
		make_http_status(400, {}, "bad request with sentry_key=secret_project_key_9f8e7d6c"),
		make_http_status(401),
		make_http_status(403),
		make_http_status(413),
	};

	for (std::size_t idx = 0U; idx < permanent_cases.size(); ++idx) {
		ScopedTempDir tmp("observe_perm_case");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(permanent_cases[idx]);
		// Second request (client report on next flush) succeeds
		fake_http->enqueue_response(make_http_status(200));

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_event(make_event("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "perm test"))
					.accepted());
		const FlushResult flush1 = engine.flush(5000U);
		CHECK(flush1.completed);
		CHECK(flush1.status.code == ErrorCode::PermanentFailure);
		CHECK(flush1.permanent_failures_in_watermark == 1U);

		// Must NOT have retried!
		CHECK(fake_http->requests().size() == 1U);
		const DeliveryStats stats = engine.stats();
		CHECK(stats.sent == 1U);
		CHECK(stats.retried == 0U);
		CHECK(stats.acknowledged == 0U);
		CHECK(stats.permanent_failures == 1U);

		// Diagnostics must never leak project_key
		const auto outcomes = engine.drain_outcomes();
		bool saw_perm_outcome = false;
		for (const DeliveryOutcome &outcome : outcomes) {
			CHECK(outcome.message.find(config.project_key) == std::string::npos);
			if (outcome.kind == DeliveryOutcome::Kind::PermanentFailure) {
				saw_perm_outcome = true;
			}
		}
		CHECK(saw_perm_outcome);

		// Subsequent flush emits client report for the permanent failure
		const FlushResult flush2 = engine.flush(5000U);
		CHECK(flush2.completed);
		CHECK(flush2.status.ok());
		CHECK(engine.stats().client_reports_sent == 1U);
		REQUIRE(fake_http->requests().size() == 2U);
		const std::string report_body = body_as_string(fake_http->requests()[1].body);
		CHECK(report_body.find("\"type\":\"client_report\"") != std::string::npos);

		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("Retry-After integer/IMF-fixdate/malformed and longest X-Sentry-Rate-Limits delay") {
	constexpr double kNow = 1767225600.0; // Thu, 01 Jan 2026 00:00:00 GMT

	// 1. Integer Retry-After + multiple X-Sentry-Rate-Limits: longest applicable wins (75s > 17s;
	// 240s only targets metric_bucket so does NOT apply to Error).
	{
		ScopedTempDir tmp("observe_rl_multi");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(make_http_status(
			429, {
					 {"Retry-After", "17"},
					 {"X-Sentry-Rate-Limits", "45:error:project, 240:metric_bucket:org"},
					 {"X-Sentry-Rate-Limits", "75::org"},
				 }));
		fake_http->enqueue_response(make_http_status(200));

		std::vector<uint64_t> delays;
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks(&delays, kNow));
		REQUIRE(engine.start().ok());
		REQUIRE(
			engine.enqueue_event(make_event("cccccccccccccccccccccccccccccccc", "rl")).accepted());
		REQUIRE(engine.flush(5000U).status.ok());
		REQUIRE(delays.size() == 1U);
		CHECK(delays[0] == 75000U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. IMF-fixdate Retry-After
	{
		ScopedTempDir tmp("observe_rl_date");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(
			make_http_status(429, {{"Retry-After", "Thu, 01 Jan 2026 00:00:35 GMT"}}));
		fake_http->enqueue_response(make_http_status(200));

		std::vector<uint64_t> delays;
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks(&delays, kNow));
		REQUIRE(engine.start().ok());
		REQUIRE(engine.enqueue_event(make_event("dddddddddddddddddddddddddddddddd", "date"))
					.accepted());
		REQUIRE(engine.flush(5000U).status.ok());
		REQUIRE(delays.size() == 1U);
		CHECK(delays[0] == 35000U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 3. Malformed Retry-After falls back to deterministic exponential backoff
	{
		ScopedTempDir tmp("observe_rl_malformed");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(make_http_status(429, {{"Retry-After", "not-a-valid-date"}}));
		fake_http->enqueue_response(make_http_status(200));

		std::vector<uint64_t> delays;
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks(&delays, kNow));
		REQUIRE(engine.start().ok());
		REQUIRE(engine.enqueue_event(make_event("eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", "bad header"))
					.accepted());
		REQUIRE(engine.flush(5000U).status.ok());
		REQUIRE(delays.size() == 1U);
		// base=100, attempt=0, jitter=0.5 => 100 * (0.5 + 0.25) = 75ms
		CHECK(delays[0] == 75U);
		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE(
	"queue full while records are in flight rejects without eviction and emits client report") {
	ScopedTempDir tmp("observe_qfull");

	std::mutex gate_mutex;
	std::condition_variable gate_cv;
	bool release_first = false;
	bool entered_first = false;

	auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
		[&](const HttpRequest &, const std::atomic<bool> &, std::size_t idx) -> HttpResponse {
			if (idx == 0U) {
				std::unique_lock<std::mutex> lock(gate_mutex);
				entered_first = true;
				gate_cv.notify_all();
				gate_cv.wait(lock, [&]() { return release_first; });
			}
			return make_http_status(200);
		});

	ObserveConfig config = make_test_config(tmp.path);
	config.max_queue_capacity = 3U;
	config.batch_size = 1U;
	config.flush_interval_ms = 5U;

	DeliveryEngine engine(config, fake_http, make_fast_hooks());
	REQUIRE(engine.start().ok());

	// 1st record enters in-flight HTTP attempt
	REQUIRE(
		engine.enqueue_event(make_event("10000000000000000000000000000001", "rec1")).accepted());
	{
		std::unique_lock<std::mutex> lock(gate_mutex);
		REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return entered_first; }));
	}
	CHECK(engine.in_flight_count() == 1U);

	// 2nd and 3rd fill remaining capacity (1 in-flight + 2 pending == 3)
	REQUIRE(
		engine.enqueue_event(make_event("10000000000000000000000000000002", "rec2")).accepted());
	REQUIRE(
		engine.enqueue_event(make_event("10000000000000000000000000000003", "rec3")).accepted());
	CHECK(engine.pending_count() + engine.in_flight_count() == 3U);

	// 4th record MUST be rejected immediately with QueueFull and evict NOTHING
	const auto r4 = engine.enqueue_event(make_event("10000000000000000000000000000004", "rec4"));
	CHECK(!r4.accepted());
	CHECK(r4.status.code == ErrorCode::QueueFull);
	CHECK(engine.pending_count() + engine.in_flight_count() == 3U);

	// Release in-flight request and flush everything
	{
		std::lock_guard<std::mutex> lock(gate_mutex);
		release_first = true;
	}
	gate_cv.notify_all();

	const FlushResult flush = engine.flush(5000U);
	CHECK(flush.completed);
	CHECK(flush.status.ok());

	const DeliveryStats stats = engine.stats();
	CHECK(stats.accepted == 3U);
	CHECK(stats.rejected_queue_full == 1U);
	CHECK(stats.acknowledged == 3U);
	CHECK(stats.client_reports_sent >= 1U);

	// Verify rec1, rec2, rec3 were all delivered and client_report reported queue_overflow
	bool saw_rec1 = false;
	bool saw_rec2 = false;
	bool saw_rec3 = false;
	bool saw_queue_overflow_report = false;
	for (const HttpRequest &req : fake_http->requests()) {
		const std::string body = body_as_string(req.body);
		if (body.find("rec1") != std::string::npos) {
			saw_rec1 = true;
		}
		if (body.find("rec2") != std::string::npos) {
			saw_rec2 = true;
		}
		if (body.find("rec3") != std::string::npos) {
			saw_rec3 = true;
		}
		if (body.find("\"type\":\"client_report\"") != std::string::npos &&
			body.find("\"reason\":\"queue_overflow\"") != std::string::npos) {
			saw_queue_overflow_report = true;
		}
	}
	CHECK(saw_rec1);
	CHECK(saw_rec2);
	CHECK(saw_rec3);
	CHECK(saw_queue_overflow_report);

	REQUIRE(engine.shutdown(2000U).ok());
}

TEST_CASE(
	"process restart recovery: after durable write, after ack before delete, and quarantine") {
	ScopedTempDir tmp("observe_restart");

	// Phase A: simulate shutdown(0) while HTTP is blocked -> file persists on disk across restart.
	std::vector<uint8_t> first_attempt_bytes;
	{
		std::mutex m;
		std::condition_variable cv;
		bool started_send = false;
		auto blocked_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &cancel_flag,
				std::size_t) -> HttpResponse {
				{
					std::lock_guard<std::mutex> lock(m);
					first_attempt_bytes = req.body;
					started_send = true;
				}
				cv.notify_all();
				while (!cancel_flag.load(std::memory_order_acquire)) {
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				return make_http_cancelled();
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine1(config, blocked_http, make_fast_hooks());
		REQUIRE(engine1.start().ok());
		REQUIRE(engine1.enqueue_event(make_event("20000000000000000000000000000001", "durable"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(m);
			REQUIRE(cv.wait_for(lock, std::chrono::seconds(2), [&]() { return started_send; }));
		}
		// Immediate shutdown(0) cancels in-flight attempt without deleting spooled file.
		REQUIRE(engine1.shutdown(0U).ok());
		CHECK(engine1.stats().acknowledged == 0U);
	}

	// Also plant a corrupt file and a second valid file representing crash-after-ack-before-delete.
	{
		REQUIRE(atomic_write_file(tmp.path / "2-00000000000000000099-corrupt.env",
								  std::array<uint8_t, 1>{1})
					.ok());
	}

	// Phase B: fresh DeliveryEngine recovers the spooled envelope, quarantines corrupt entry,
	// delivers exact byte-identical payload, and removes spool entry on ack.
	{
		auto ok_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine2(config, ok_http, make_fast_hooks());
		REQUIRE(engine2.start().ok());

		const FlushResult flush = engine2.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());

		const DeliveryStats stats = engine2.stats();
		CHECK(stats.recovered == 1U);
		CHECK(stats.quarantined == 1U);
		CHECK(stats.acknowledged == 1U);

		REQUIRE(ok_http->requests().size() == 1U);
		CHECK(ok_http->requests()[0].body == first_attempt_bytes);

		REQUIRE(engine2.shutdown(2000U).ok());
	}
}

TEST_CASE("flush timeout, flush cancellation preserving work, and repeatable idempotent shutdown") {
	ScopedTempDir tmp("observe_flush_cancel");

	std::mutex gate_mutex;
	std::condition_variable gate_cv;
	bool entered = false;
	bool release = false;

	auto gated_http = std::make_shared<FakeHttpTransportAdapter>(
		[&](const HttpRequest &, const std::atomic<bool> &cancel_flag,
			std::size_t) -> HttpResponse {
			{
				std::lock_guard<std::mutex> lock(gate_mutex);
				entered = true;
			}
			gate_cv.notify_all();
			std::unique_lock<std::mutex> lock(gate_mutex);
			gate_cv.wait(lock,
						 [&]() { return release || cancel_flag.load(std::memory_order_acquire); });
			if (cancel_flag.load(std::memory_order_acquire) && !release) {
				return make_http_cancelled();
			}
			return make_http_status(200);
		});

	ObserveConfig config = make_test_config(tmp.path);
	config.batch_size = 1U;
	FlushRegistrationLatch flush_latch;
	auto hooks = make_fast_hooks();
	hooks.on_flush_waiter_registered_hook = [&](uint64_t live_wm, uint64_t recovery_wm) {
		flush_latch.record(live_wm, recovery_wm);
	};
	DeliveryEngine engine(config, gated_http, hooks);
	REQUIRE(engine.start().ok());

	REQUIRE(
		engine.enqueue_event(make_event("30000000000000000000000000000001", "keep me")).accepted());
	{
		std::unique_lock<std::mutex> lock(gate_mutex);
		REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return entered; }));
	}

	// Flush timeout must return TimedOut WITHOUT deleting work
	const FlushResult timed_out = engine.flush(30U);
	CHECK(!timed_out.completed);
	CHECK(timed_out.status.code == ErrorCode::TimedOut);

	// Flush cancellation must return Cancelled promptly WITHOUT deleting work
	std::atomic<bool> flush_cancel{false};
	std::thread canceller([&]() {
		REQUIRE(flush_latch.wait_for_count(2U));
		flush_cancel.store(true, std::memory_order_release);
	});
	const FlushResult cancelled = engine.flush(5000U, &flush_cancel);
	canceller.join();
	CHECK(!cancelled.completed);
	CHECK(cancelled.status.code == ErrorCode::Cancelled);

	// Unblock delivery: work MUST still be delivered!
	{
		std::lock_guard<std::mutex> lock(gate_mutex);
		release = true;
	}
	gate_cv.notify_all();

	const FlushResult final_flush = engine.flush(5000U);
	CHECK(final_flush.completed);
	CHECK(final_flush.status.ok());
	CHECK(engine.stats().acknowledged == 1U);

	// Concurrent + repeatable shutdown must be idempotent
	std::vector<std::thread> shutdown_threads;
	for (int i = 0; i < 4; ++i) {
		shutdown_threads.emplace_back([&]() { CHECK(engine.shutdown(2000U).ok()); });
	}
	for (std::thread &thread : shutdown_threads) {
		thread.join();
	}
	CHECK(engine.shutdown(2000U).ok());

	// Enqueues after shutdown reject with ShuttingDown
	const auto after_stop =
		engine.enqueue_event(make_event("30000000000000000000000000000002", "too late"));
	CHECK(!after_stop.accepted());
	CHECK(after_stop.status.code == ErrorCode::ShuttingDown);
	CHECK(engine.stats().rejected_shutting_down == 1U);
}

TEST_CASE("spool cap pressure via DeliveryEngine counts evictions and emits client report") {
	ScopedTempDir tmp("observe_spool_evict_engine");

	std::mutex gate_mutex;
	std::condition_variable gate_cv;
	bool entered = false;
	bool release = false;

	auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
		[&](const HttpRequest &, const std::atomic<bool> &cancel_flag,
			std::size_t idx) -> HttpResponse {
			if (idx == 0U) {
				std::unique_lock<std::mutex> lock(gate_mutex);
				entered = true;
				gate_cv.notify_all();
				gate_cv.wait(
					lock, [&]() { return release || cancel_flag.load(std::memory_order_acquire); });
				if (!release) {
					return make_http_cancelled();
				}
			}
			return make_http_status(200);
		});

	// Pre-populate spool with 2 Standard entries, cap = ~2 envelopes, then enqueue Crash!
	const std::vector<uint8_t> std_bytes = make_encoded_event_bytes(
		"40000000000000000000000000000001", "old standard payload", PriorityClass::Standard);
	const std::size_t tight_cap = std_bytes.size() + 32U;

	REQUIRE(atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 1U,
															   "40000000000000000000000000000001"),
							  std_bytes)
				.ok());
	REQUIRE(atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 2U,
															   "40000000000000000000000000000002"),
							  std_bytes)
				.ok());

	ObserveConfig config = make_test_config(tmp.path);
	config.max_spool_bytes = tight_cap;
	config.batch_size = 1U;
	DeliveryEngine engine(config, fake_http, make_fast_hooks());
	REQUIRE(engine.start().ok());

	// Startup reconcile itself evicted 1 Standard entry to meet tight_cap!
	CHECK(engine.stats().evicted_spool == 1U);

	{
		std::lock_guard<std::mutex> lock(gate_mutex);
		release = true;
	}
	gate_cv.notify_all();

	REQUIRE(engine.flush(5000U).status.ok());
	CHECK(engine.stats().client_reports_sent >= 1U);

	bool saw_cache_overflow = false;
	for (const HttpRequest &req : fake_http->requests()) {
		if (body_as_string(req.body).find("\"reason\":\"cache_overflow\"") != std::string::npos) {
			saw_cache_overflow = true;
		}
	}
	CHECK(saw_cache_overflow);
	REQUIRE(engine.shutdown(2000U).ok());
}

TEST_CASE("multi-threaded producer, flush, background, drain_outcomes, and shutdown stress") {
	ScopedTempDir tmp("observe_stress");
	auto fake_http = std::make_shared<FakeHttpTransportAdapter>();

	ObserveConfig config = make_test_config(tmp.path);
	config.max_queue_capacity = 256U;
	config.batch_size = 16U;
	config.flush_interval_ms = 5U;

	DeliveryEngine engine(config, fake_http, make_fast_hooks());
	REQUIRE(engine.start().ok());

	constexpr int kProducerCount = 6;
	constexpr int kPerProducer = 40;
	std::atomic<uint64_t> accepted_count{0U};
	std::atomic<uint64_t> queue_full_count{0U};

	std::vector<std::thread> producers;
	producers.reserve(kProducerCount);
	for (int t = 0; t < kProducerCount; ++t) {
		producers.emplace_back([&, t]() {
			for (int i = 0; i < kPerProducer; ++i) {
				EnqueueResult res;
				if (i % 3 == 0) {
					LogRecord log;
					log.timestamp_seconds = 1767225600.0;
					log.level = SeverityLevel::Info;
					log.body = "log " + std::to_string(t) + ":" + std::to_string(i);
					res = engine.enqueue_log(std::move(log));
				} else if (i % 3 == 1) {
					MetricRecord metric;
					metric.timestamp_seconds = 1767225600.0;
					metric.kind = MetricKind::Counter;
					metric.name = "stress.counter";
					metric.value = 1.0;
					res = engine.enqueue_metric(std::move(metric));
				} else {
					res = engine.enqueue_event(make_event("", "stress event " + std::to_string(t) +
																  ":" + std::to_string(i)));
				}
				if (res.accepted()) {
					accepted_count.fetch_add(1U, std::memory_order_relaxed);
				} else if (res.status.code == ErrorCode::QueueFull) {
					queue_full_count.fetch_add(1U, std::memory_order_relaxed);
				}
				if (i % 10 == 0) {
					engine.notify_background();
					(void)engine.drain_outcomes();
				}
			}
		});
	}

	for (std::thread &producer : producers) {
		producer.join();
	}

	const FlushResult flush = engine.flush(10000U);
	CHECK(flush.completed);
	CHECK(flush.status.ok());

	const DeliveryStats stats = engine.stats();
	CHECK(stats.accepted == accepted_count.load());
	CHECK(stats.rejected_queue_full == queue_full_count.load());
	CHECK(stats.accepted + stats.rejected_queue_full ==
		  static_cast<uint64_t>(kProducerCount * kPerProducer));
	CHECK(stats.acknowledged == stats.accepted);

	REQUIRE(engine.shutdown(5000U).ok());
}

TEST_CASE("events with attachments are isolated into their own envelopes") {
	ScopedTempDir temp_dir("observe_attach_batch");
	ObserveConfig config = make_test_config(temp_dir.path);
	config.batch_size = 10U;
	config.flush_interval_ms = 60000U;

	auto adapter = std::make_shared<FakeHttpTransportAdapter>();
	DeliveryEngine engine(config, adapter, make_fast_hooks());
	REQUIRE(engine.start().ok());

	const std::string first_event_id = "11111111111111111111111111111111";
	const std::string attached_event_id = "22222222222222222222222222222222";
	const std::string trailing_event_id = "33333333333333333333333333333333";

	REQUIRE(engine.enqueue_event(make_event(first_event_id, "plain first event")).accepted());

	EventRecord attached_event = make_event(attached_event_id, "event carrying attachment");
	AttachmentRecord attachment;
	attachment.filename = "note.bin";
	attachment.content_type = "application/octet-stream";
	attachment.bytes = {0x01U, 0x02U, 0x03U, 0x04U};
	attached_event.attachments.push_back(std::move(attachment));
	REQUIRE(engine.enqueue_event(std::move(attached_event)).accepted());

	REQUIRE(engine.enqueue_event(make_event(trailing_event_id, "plain trailing event")).accepted());

	const FlushResult flush = engine.flush(5000U);
	CHECK(flush.completed);
	CHECK(flush.status.ok());

	const std::vector<HttpRequest> requests = adapter->requests();
	REQUIRE(requests.size() == 3U);

	const std::string first_body = body_as_string(requests[0].body);
	const std::string attached_body = body_as_string(requests[1].body);
	const std::string trailing_body = body_as_string(requests[2].body);

	CHECK(first_body.find(first_event_id) != std::string::npos);
	CHECK(first_body.find(attached_event_id) == std::string::npos);
	CHECK(first_body.find("\"type\":\"attachment\"") == std::string::npos);

	const std::size_t header_end = attached_body.find('\n');
	REQUIRE(header_end != std::string::npos);
	const std::string attached_envelope_header = attached_body.substr(0U, header_end);
	CHECK(attached_envelope_header.find("\"event_id\":\"" + attached_event_id + "\"") !=
		  std::string::npos);
	CHECK(attached_body.find("\"type\":\"attachment\"") != std::string::npos);
	CHECK(attached_body.find("note.bin") != std::string::npos);
	CHECK(attached_body.find(first_event_id) == std::string::npos);
	CHECK(attached_body.find(trailing_event_id) == std::string::npos);

	CHECK(trailing_body.find(trailing_event_id) != std::string::npos);
	CHECK(trailing_body.find("\"type\":\"attachment\"") == std::string::npos);

	REQUIRE(engine.shutdown(5000U).ok());
}

TEST_CASE("delivery engine fails closed without spool directory and persists pending work on "
		  "shutdown(0)") {
	// 1. Enabled engine with empty spool_directory fails closed.
	{
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config();
		REQUIRE(config.spool_directory.empty());
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		const Status start_status = engine.start();
		CHECK(!start_status.ok());
		CHECK(start_status.code == ErrorCode::InvalidConfiguration);
		CHECK(!engine.is_running());
	}

	// Disabled engine with empty spool_directory still starts cleanly.
	{
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config();
		config.enabled = false;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		CHECK(engine.start().ok());
		CHECK(engine.shutdown(1000U).ok());
	}

	// 2. shutdown(0) commits pending batch to spool without HTTP; second engine replays exact bytes
	//    and removes spool entry on acknowledgement.
	ScopedTempDir tmp("observe_shutdown_zero_persist");
	std::vector<uint8_t> spooled_bytes;
	{
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 10U;
		config.flush_interval_ms = 60000U;
		DeliveryEngine engine1(config, fake_http, make_fast_hooks());
		REQUIRE(engine1.start().ok());

		REQUIRE(
			engine1.enqueue_event(make_event("50000000000000000000000000000001", "pending-zero"))
				.accepted());
		REQUIRE(engine1.shutdown(0U).ok());
		CHECK(fake_http->requests().empty());
		CHECK(engine1.stats().spooled == 1U);
		CHECK(engine1.stats().acknowledged == 0U);
	}

	std::size_t env_files = 0U;
	for (const auto &entry : std::filesystem::directory_iterator(tmp.path)) {
		if (entry.path().extension() == ".env") {
			++env_files;
			std::ifstream input(entry.path(), std::ios::binary);
			spooled_bytes.assign(std::istreambuf_iterator<char>(input),
								 std::istreambuf_iterator<char>());
		}
	}
	REQUIRE(env_files == 1U);
	REQUIRE(!spooled_bytes.empty());

	{
		auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine2(config, replay_http, make_fast_hooks());
		REQUIRE(engine2.start().ok());
		const FlushResult flush = engine2.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());
		REQUIRE(replay_http->requests().size() == 1U);
		CHECK(replay_http->requests()[0].body == spooled_bytes);
		CHECK(engine2.stats().recovered == 1U);
		CHECK(engine2.stats().acknowledged == 1U);
		REQUIRE(engine2.shutdown(2000U).ok());
	}

	env_files = 0U;
	for (const auto &entry : std::filesystem::directory_iterator(tmp.path)) {
		if (entry.path().extension() == ".env") {
			++env_files;
		}
	}
	CHECK(env_files == 0U);

	// 3. shutdown(0) with pending discards persists standalone client report without HTTP; next
	//    launch replays it without miscounting as user telemetry.
	ScopedTempDir report_tmp("observe_shutdown_zero_report");
	{
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(report_tmp.path);
		DeliveryEngine engine1(config, fake_http, make_fast_hooks());
		REQUIRE(engine1.start().ok());
		engine1.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											   TelemetryCategory::Error, 4U);
		REQUIRE(engine1.shutdown(0U).ok());
		CHECK(fake_http->requests().empty());
		CHECK(engine1.stats().spooled == 1U);
		CHECK(!engine1.stats_tracker().has_pending_discards());
	}
	{
		auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(report_tmp.path);
		DeliveryEngine engine2(config, replay_http, make_fast_hooks());
		REQUIRE(engine2.start().ok());
		const FlushResult flush = engine2.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());
		CHECK(flush.permanent_failures_in_watermark == 0U);
		REQUIRE(replay_http->requests().size() == 1U);
		const std::string body = body_as_string(replay_http->requests()[0].body);
		CHECK(body.find("\"type\":\"client_report\"") != std::string::npos);
		CHECK(body.find("\"quantity\":4") != std::string::npos);
		CHECK(engine2.stats().client_reports_sent == 1U);
		CHECK(engine2.stats().acknowledged == 0U);
		CHECK(engine2.stats().permanent_failures == 0U);
		REQUIRE(engine2.shutdown(2000U).ok());
	}
}

TEST_CASE("spool persist failure and cap rejection never issue HTTP, fail flush once, and fail "
		  "shutdown") {
	// 1. Injected spool write failure issues 0 HTTP requests, restores attached client report,
	//    counts permanent failure once, redacts secrets, and fails flush.
	{
		ScopedTempDir tmp("observe_spool_fail_hook");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		std::atomic<bool> fail_spool{true};

		auto hooks = make_fast_hooks();
		hooks.before_spool_persist_hook = [&](uint64_t, bool) -> Status {
			if (fail_spool.load(std::memory_order_acquire)) {
				return Status::failure(ErrorCode::IoError,
									   "disk full for secret_project_key_9f8e7d6c");
			}
			return Status::success();
		};

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		engine.stats_tracker().record_discard(DiscardReason::SampleRate, TelemetryCategory::LogItem,
											  3U);
		REQUIRE(engine.enqueue_event(make_event("51000000000000000000000000000001", "fail persist"))
					.accepted());

		const FlushResult flush1 = engine.flush(5000U);
		CHECK(flush1.completed);
		CHECK(flush1.status.code == ErrorCode::PermanentFailure);
		CHECK(flush1.permanent_failures_in_watermark == 1U);
		CHECK(fake_http->requests().empty());
		CHECK(engine.stats().permanent_failures == 1U);
		CHECK(engine.stats().acknowledged == 0U);
		CHECK(engine.stats().spooled == 0U);

		// Verify PermanentFailure outcome was emitted with IoError and secret redacted.
		const auto outcomes = engine.drain_outcomes();
		bool saw_permanent_io = false;
		for (const DeliveryOutcome &outcome : outcomes) {
			CHECK(outcome.message.find(config.project_key) == std::string::npos);
			if (outcome.kind == DeliveryOutcome::Kind::PermanentFailure &&
				outcome.error_code == ErrorCode::IoError) {
				saw_permanent_io = true;
			}
		}
		CHECK(saw_permanent_io);

		// Once spool recovers, the restored SampleRate/LogItem + SpoolOverflow/Error discards ship!
		fail_spool.store(false, std::memory_order_release);
		const FlushResult flush2 = engine.flush(5000U);
		CHECK(flush2.completed);
		CHECK(flush2.status.ok());
		CHECK(flush2.permanent_failures_in_watermark == 0U);
		REQUIRE(fake_http->requests().size() == 1U);
		const std::string report_body = body_as_string(fake_http->requests()[0].body);
		CHECK(report_body.find("\"reason\":\"sample_rate\"") != std::string::npos);
		CHECK(report_body.find("\"reason\":\"cache_overflow\"") != std::string::npos);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Full spool cap occupied by higher-priority Crash entry rejects incoming Standard event
	//    with 0 HTTP requests, PermanentFailure outcome (SizeLimitExceeded), failed flush, and
	//    non-OK shutdown status while protecting the Crash entry.
	{
		ScopedTempDir tmp("observe_spool_cap_reject");
		const std::vector<uint8_t> crash_bytes = make_encoded_event_bytes(
			"52000000000000000000000000000001", "pinned crash payload", PriorityClass::Crash);
		const std::size_t one_envelope_cap = crash_bytes.size() + 64U;

		// 2a. Live flush with a Standard envelope exceeding max_spool_bytes -> rejected_due_to_cap.
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.max_spool_bytes = one_envelope_cap;
			config.batch_size = 1U;
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());

			REQUIRE(engine
						.enqueue_event(make_event("52000000000000000000000000000002",
												  std::string(one_envelope_cap + 128U, 'z'),
												  SeverityLevel::Info))
						.accepted());
			const FlushResult cap_flush = engine.flush(5000U);
			CHECK(cap_flush.completed);
			CHECK(cap_flush.status.code == ErrorCode::PermanentFailure);
			CHECK(cap_flush.permanent_failures_in_watermark == 1U);

			for (const HttpRequest &req : fake_http->requests()) {
				CHECK(body_as_string(req.body).find("52000000000000000000000000000002") ==
					  std::string::npos);
			}
			CHECK(engine.stats().evicted_spool >= 1U);
			CHECK(engine.stats().permanent_failures == 1U);

			bool saw_size_limit_perm = false;
			for (const DeliveryOutcome &outcome : engine.drain_outcomes()) {
				if (outcome.kind == DeliveryOutcome::Kind::PermanentFailure &&
					outcome.error_code == ErrorCode::SizeLimitExceeded) {
					saw_size_limit_perm = true;
					CHECK(outcome.message.find("exceeds total spool byte cap") !=
						  std::string::npos);
					CHECK(outcome.message.find("higher-priority") == std::string::npos);
				}
			}
			CHECK(saw_size_limit_perm);
			REQUIRE(engine.shutdown(2000U).ok());
		}

		// 2b. Higher-priority Crash persisted on shutdown(0) occupies cap; following Standard is
		//     rejected due to cap, issues 0 HTTP, protects Crash on disk, and fails shutdown(0).
		ScopedTempDir priority_tmp("observe_spool_priority_cap_reject");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(priority_tmp.path);
			config.max_spool_bytes = one_envelope_cap;
			config.batch_size = 1U;
			config.flush_interval_ms = 60000U;

			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool entered = false;
			fake_http->set_handler([&](const HttpRequest &, const std::atomic<bool> &cancel_flag,
									   std::size_t) -> HttpResponse {
				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					entered = true;
				}
				gate_cv.notify_all();
				while (!cancel_flag.load(std::memory_order_acquire)) {
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				return make_http_cancelled();
			});

			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());

			// Crash event starts in flight (already committed to spool, filling cap).
			REQUIRE(
				engine
					.enqueue_event(make_event("52100000000000000000000000000001",
											  "pinned crash payload", SeverityLevel::Fatal, true))
					.accepted());
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return entered; }));
			}

			// Standard event queued while Crash occupies spool cap.
			REQUIRE(engine
						.enqueue_event(make_event("52100000000000000000000000000002",
												  "standard rejected by crash", SeverityLevel::Info,
												  false))
						.accepted());

			const Status shutdown_status = engine.shutdown(0U);
			CHECK(!shutdown_status.ok());
			CHECK(shutdown_status.code == ErrorCode::SizeLimitExceeded);
			CHECK(fake_http->requests().size() == 1U); // Only the Crash attempt ever went to HTTP.
			CHECK(engine.stats().permanent_failures == 1U);
			CHECK(engine.stats().evicted_spool >= 1U);
		}

		// Verify the protected Crash entry survived on disk and replays on next launch.
		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(priority_tmp.path);
			config.max_spool_bytes = one_envelope_cap;
			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());
			REQUIRE(engine2.flush(5000U).status.ok());
			REQUIRE(replay_http->requests().size() == 1U);
			CHECK(body_as_string(replay_http->requests()[0].body)
					  .find("52100000000000000000000000000001") != std::string::npos);
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}

	// 3. Spool persistence failure during shutdown(0) returns non-OK status to all callers.
	{
		ScopedTempDir tmp("observe_shutdown_fail_status");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		auto hooks = make_fast_hooks();
		hooks.before_spool_persist_hook = [](uint64_t, bool) -> Status {
			return Status::failure(ErrorCode::IoError, "simulated shutdown write failure");
		};

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 10U;
		config.flush_interval_ms = 60000U;
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		REQUIRE(
			engine.enqueue_event(make_event("53000000000000000000000000000001", "cannot persist"))
				.accepted());

		const Status shutdown_status = engine.shutdown(0U);
		CHECK(!shutdown_status.ok());
		CHECK(shutdown_status.code == ErrorCode::IoError);
		CHECK(fake_http->requests().empty());
		CHECK(engine.stats().permanent_failures == 1U);

		// Repeatable shutdown returns the latched failure status instead of falsely claiming Ok.
		const Status second_shutdown = engine.shutdown(0U);
		CHECK(!second_shutdown.ok());
		CHECK(second_shutdown.code == ErrorCode::IoError);
	}
}

TEST_CASE(
	"startup recovery failures are accounted accurately across flushes without live traffic") {
	const auto make_multi_event_envelope = [](int count, const std::string &prefix) {
		TelemetryBatch batch;
		batch.sent_at_seconds = 1767225600.0;
		batch.priority = PriorityClass::Error;
		for (int i = 0; i < count; ++i) {
			std::string id = prefix;
			id.resize(31U, '0');
			id.push_back(static_cast<char>('1' + i));
			batch.events.push_back(make_event(id, "recovered event " + std::to_string(i)));
		}
		EncodeOptions options;
		options.sdk_name = "observe-godot";
		options.sdk_version = "0.1.0-dev";
		auto [status, encoded] = encode_batch(batch, options);
		REQUIRE(status.ok());
		return encoded.bytes;
	};

	// 1. Recovered multi-record envelope returning HTTP 400 with NO live traffic fails flush with
	//    exact record count, even if failure finished BEFORE first flush(), and next flush is Ok.
	{
		ScopedTempDir tmp("observe_rec_400");
		const std::vector<uint8_t> bytes =
			make_multi_event_envelope(3, "600000000000000000000000000000");
		REQUIRE(atomic_write_file(
					tmp.path / format_spool_filename(PriorityClass::Error, 1U, "batch"), bytes)
					.ok());

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(make_http_status(400, {}, "bad recovered payload"));
		fake_http->enqueue_response(make_http_status(200));

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		// Wait until recovery failure has ALREADY completed before calling first flush().
		REQUIRE(fake_http->wait_for_request_count(1U));
		const auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		while (engine.stats().permanent_failures < 3U &&
			   std::chrono::steady_clock::now() < wait_deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		REQUIRE(engine.stats().permanent_failures == 3U);

		const FlushResult flush1 = engine.flush(5000U);
		CHECK(flush1.completed);
		CHECK(flush1.status.code == ErrorCode::PermanentFailure);
		CHECK(flush1.permanent_failures_in_watermark == 3U);
		CHECK(engine.stats().acknowledged == 0U);

		const FlushResult flush2 = engine.flush(5000U);
		CHECK(flush2.completed);
		CHECK(flush2.status.ok());
		CHECK(flush2.permanent_failures_in_watermark == 0U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Recovered exhausted 5xx with no live traffic reports exact multi-record count.
	{
		ScopedTempDir tmp("observe_rec_5xx");
		const std::vector<uint8_t> bytes =
			make_multi_event_envelope(2, "610000000000000000000000000000");
		REQUIRE(atomic_write_file(
					tmp.path / format_spool_filename(PriorityClass::Error, 1U, "batch"), bytes)
					.ok());

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(make_http_status(503));
		fake_http->enqueue_response(make_http_status(503));
		fake_http->enqueue_response(make_http_status(200));

		ObserveConfig config = make_test_config(tmp.path);
		config.max_attempts = 2U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		const FlushResult flush = engine.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.code == ErrorCode::PermanentFailure);
		CHECK(flush.permanent_failures_in_watermark == 2U);
		CHECK(engine.stats().permanent_failures == 2U);
		CHECK(engine.stats().retried == 1U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 3. Report-only recovered envelope failing HTTP 400 is excluded from user counts & flush!
	{
		ScopedTempDir tmp("observe_rec_report_only");
		TelemetryBatch report_batch;
		report_batch.sent_at_seconds = 1767225600.0;
		ClientReportRecord report;
		report.timestamp_seconds = 1767225600.0;
		report.discarded_events.push_back(DiscardedEventCount{
			.reason = DiscardReason::QueueOverflow,
			.category = TelemetryCategory::Error,
			.quantity = 5U,
		});
		report_batch.client_reports.push_back(report);
		EncodeOptions options;
		options.sdk_name = "observe-godot";
		options.sdk_version = "0.1.0-dev";
		auto [enc_status, encoded] = encode_batch(report_batch, options);
		REQUIRE(enc_status.ok());

		REQUIRE(atomic_write_file(
					tmp.path / format_spool_filename(PriorityClass::Standard, 1U, "client_report"),
					encoded.bytes)
					.ok());

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(make_http_status(400));

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		const FlushResult flush = engine.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());
		CHECK(flush.permanent_failures_in_watermark == 0U);
		CHECK(engine.stats().permanent_failures == 0U);
		CHECK(engine.stats().acknowledged == 0U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 4. Unreadable recovered entry (corrupted after reconcile) is quarantined, never acknowledged,
	//    increments permanent_failures, emits Diagnostic + PermanentFailure, and fails flush.
	{
		ScopedTempDir tmp("observe_rec_unreadable");
		const std::string gate_filename =
			format_spool_filename(PriorityClass::Crash, 1U, "62000000000000000000000000000001");
		const std::string target_filename =
			format_spool_filename(PriorityClass::Standard, 2U, "62000000000000000000000000000002");

		REQUIRE(atomic_write_file(tmp.path / gate_filename,
								  make_encoded_event_bytes("62000000000000000000000000000001",
														   "gate", PriorityClass::Crash))
					.ok());
		REQUIRE(atomic_write_file(tmp.path / target_filename,
								  make_multi_event_envelope(2, "621000000000000000000000000000"))
					.ok());

		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool gate_entered = false;
		bool release_gate = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &, std::size_t idx) -> HttpResponse {
				if (idx == 0U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					gate_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_gate; });
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return gate_entered; }));
		}

		// Corrupt the second recovered file on disk before worker reads it.
		{
			std::ofstream corrupt(tmp.path / target_filename, std::ios::binary | std::ios::trunc);
			corrupt << "corrupted-after-reconcile";
		}

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_gate = true;
		}
		gate_cv.notify_all();

		const FlushResult flush = engine.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.code == ErrorCode::PermanentFailure);
		CHECK(flush.permanent_failures_in_watermark == 2U);
		CHECK(engine.stats().acknowledged ==
			  1U); // only gate entry acknowledged, never corrupted one
		CHECK(engine.stats().quarantined == 1U);
		CHECK(engine.stats().permanent_failures == 2U);
		CHECK(!std::filesystem::exists(tmp.path / target_filename));

		bool saw_diagnostic = false;
		bool saw_permanent = false;
		for (const DeliveryOutcome &outcome : engine.drain_outcomes()) {
			if (outcome.kind == DeliveryOutcome::Kind::Diagnostic) {
				saw_diagnostic = true;
			}
			if (outcome.kind == DeliveryOutcome::Kind::PermanentFailure) {
				saw_permanent = true;
			}
		}
		CHECK(saw_diagnostic);
		CHECK(saw_permanent);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 5. Transient 503 then 200 on recovered entry reports 0 failures.
	{
		ScopedTempDir tmp("observe_rec_transient_ok");
		REQUIRE(atomic_write_file(
					tmp.path / format_spool_filename(PriorityClass::Error, 1U,
													 "63000000000000000000000000000001"),
					make_encoded_event_bytes("63000000000000000000000000000001", "transient"))
					.ok());

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(make_http_status(503));
		fake_http->enqueue_response(make_http_status(200));

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		const FlushResult flush = engine.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());
		CHECK(flush.permanent_failures_in_watermark == 0U);
		CHECK(engine.stats().acknowledged == 1U);
		CHECK(engine.stats().permanent_failures == 0U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 6. Mixed live + recovered permanent failures count once each; timeout/cancel preserves
	//    unconsumed recovery failures for the next flush.
	{
		ScopedTempDir tmp("observe_rec_mixed_timeout");
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Crash, 1U, "batch"),
							  make_multi_event_envelope(2, "640000000000000000000000000000"))
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 2U,
															   "64100000000000000000000000000001"),
							  make_encoded_event_bytes("64100000000000000000000000000001",
													   "gated rec", PriorityClass::Standard))
				.ok());

		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool second_entered = false;
		bool release_second = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &,
				std::size_t idx) -> HttpResponse {
				if (idx == 0U) {
					return make_http_status(400); // 2 recovered events fail
				}
				if (idx == 1U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					second_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_second; });
					return make_http_status(200); // 1 recovered event succeeds
				}
				if (body_as_string(req.body).find("live-fail") != std::string::npos) {
					return make_http_status(400); // 1 live event fails
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		FlushRegistrationLatch flush_latch;
		auto hooks = make_fast_hooks();
		hooks.on_flush_waiter_registered_hook = [&](uint64_t live_wm, uint64_t recovery_wm) {
			flush_latch.record(live_wm, recovery_wm);
		};
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return second_entered; }));
		}

		// Enqueue a live event that will also fail HTTP 400.
		REQUIRE(engine.enqueue_event(make_event("64200000000000000000000000000001", "live-fail"))
					.accepted());

		// Timed-out flush MUST NOT consume the already-failed recovery ordinal!
		const FlushResult timed_out = engine.flush(25U);
		CHECK(!timed_out.completed);
		CHECK(timed_out.status.code == ErrorCode::TimedOut);

		// Cancelled flush MUST NOT consume failures either!
		std::atomic<bool> cancel_flag{false};
		std::thread canceller([&]() {
			REQUIRE(flush_latch.wait_for_count(2U));
			cancel_flag.store(true, std::memory_order_release);
		});
		const FlushResult cancelled = engine.flush(5000U, &cancel_flag);
		canceller.join();
		CHECK(!cancelled.completed);
		CHECK(cancelled.status.code == ErrorCode::Cancelled);

		// Release gate: next flush MUST report 2 recovered + 1 live = 3 total failures!
		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_second = true;
		}
		gate_cv.notify_all();

		const FlushResult final_flush = engine.flush(5000U);
		CHECK(final_flush.completed);
		CHECK(final_flush.status.code == ErrorCode::PermanentFailure);
		CHECK(final_flush.permanent_failures_in_watermark == 3U);

		// Subsequent empty flush reports 0 failures.
		const FlushResult empty_flush = engine.flush(5000U);
		CHECK(empty_flush.completed);
		CHECK(empty_flush.status.ok());
		CHECK(empty_flush.permanent_failures_in_watermark == 0U);
		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("concurrent and overlapping flush windows isolate failure counts accurately with bounded "
		  "history") {
	// 1. Two concurrent waiters on 1 failed record BOTH observe PermanentFailure with count 1.
	{
		ScopedTempDir tmp("observe_flush_two_waiters");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool http_entered = false;
		bool release_http = false;

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &, std::size_t) -> HttpResponse {
				if (body_as_string(req.body).find("shared-fail") != std::string::npos) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					http_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_http; });
					return make_http_status(400);
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		FlushRegistrationLatch flush_latch;
		auto hooks = make_fast_hooks();
		hooks.on_flush_waiter_registered_hook = [&](uint64_t live_wm, uint64_t recovery_wm) {
			flush_latch.record(live_wm, recovery_wm);
		};
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_event(make_event("70000000000000000000000000000001", "shared-fail"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return http_entered; }));
		}

		FlushResult res1;
		FlushResult res2;
		std::thread t1([&]() { res1 = engine.flush(5000U); });
		std::thread t2([&]() { res2 = engine.flush(5000U); });

		REQUIRE(flush_latch.wait_for_count(2U));
		CHECK(flush_latch.at(0U) == std::pair<uint64_t, uint64_t>{1U, 0U});
		CHECK(flush_latch.at(1U) == std::pair<uint64_t, uint64_t>{1U, 0U});

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_http = true;
		}
		gate_cv.notify_all();

		t1.join();
		t2.join();
		CHECK(res1.completed);
		CHECK(res1.status.code == ErrorCode::PermanentFailure);
		CHECK(res1.permanent_failures_in_watermark == 1U);
		CHECK(res2.completed);
		CHECK(res2.status.code == ErrorCode::PermanentFailure);
		CHECK(res2.permanent_failures_in_watermark == 1U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Overlapping windows ending at seq 2 and seq 3 across a single failed 2-record batch
	//    [seq 2, seq 3] yield counts 1 and 2 respectively, and cancelling a third waiter does not
	//    disturb either active waiter.
	{
		ScopedTempDir tmp("observe_flush_overlap_batch");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool blocker_entered = false;
		bool release_blocker = false;

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &,
				std::size_t idx) -> HttpResponse {
				if (idx == 0U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					blocker_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_blocker; });
					return make_http_status(200);
				}
				if (body_as_string(req.body).find("overlap-rec") != std::string::npos) {
					return make_http_status(400);
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 2U;
		config.flush_interval_ms = 5U;
		FlushRegistrationLatch flush_latch;
		auto hooks = make_fast_hooks();
		hooks.on_flush_waiter_registered_hook = [&](uint64_t live_wm, uint64_t recovery_wm) {
			flush_latch.record(live_wm, recovery_wm);
		};
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		// Seq 1: blocker that keeps worker busy in HTTP so [seq 2, seq 3] batch together.
		REQUIRE(engine.enqueue_event(make_event("71000000000000000000000000000001", "blocker"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return blocker_entered; }));
		}

		// Seq 2 enqueued; Waiter A registers at watermark == 2.
		const auto enq2 =
			engine.enqueue_event(make_event("71000000000000000000000000000002", "overlap-rec-1"));
		REQUIRE(enq2.accepted());
		REQUIRE(enq2.sequence == 2U);

		FlushResult result_a;
		std::thread thread_a([&]() { result_a = engine.flush(5000U); });
		REQUIRE(flush_latch.wait_for_count(1U));
		CHECK(flush_latch.at(0U) == std::pair<uint64_t, uint64_t>{2U, 0U});

		// Also start a cancellable waiter C at watermark == 2 and cancel it before release!
		std::atomic<bool> cancel_c{false};
		FlushResult result_c;
		std::thread thread_c([&]() { result_c = engine.flush(5000U, &cancel_c); });
		REQUIRE(flush_latch.wait_for_count(2U));
		CHECK(flush_latch.at(1U) == std::pair<uint64_t, uint64_t>{2U, 0U});
		cancel_c.store(true, std::memory_order_release);
		thread_c.join();
		CHECK(result_c.status.code == ErrorCode::Cancelled);

		// Seq 3 enqueued; Waiter B registers at watermark == 3.
		const auto enq3 =
			engine.enqueue_event(make_event("71000000000000000000000000000003", "overlap-rec-2"));
		REQUIRE(enq3.accepted());
		REQUIRE(enq3.sequence == 3U);

		FlushResult result_b;
		std::thread thread_b([&]() { result_b = engine.flush(5000U); });
		REQUIRE(flush_latch.wait_for_count(3U));
		CHECK(flush_latch.at(2U) == std::pair<uint64_t, uint64_t>{3U, 0U});

		// Release blocker -> worker dispatches [seq 2, seq 3] as one 2-record batch returning 400!
		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_blocker = true;
		}
		gate_cv.notify_all();

		thread_a.join();
		thread_b.join();

		CHECK(result_a.completed);
		CHECK(result_a.watermark == 2U);
		CHECK(result_a.status.code == ErrorCode::PermanentFailure);
		CHECK(result_a.permanent_failures_in_watermark == 1U);

		CHECK(result_b.completed);
		CHECK(result_b.watermark == 3U);
		CHECK(result_b.status.code == ErrorCode::PermanentFailure);
		CHECK(result_b.permanent_failures_in_watermark == 2U);

		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 3. >4096 failed batches before first flush retain exact count with bounded storage.
	{
		ScopedTempDir tmp("observe_flush_bounded_history");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		auto hooks = make_fast_hooks();
		hooks.before_spool_persist_hook = [](uint64_t, bool) -> Status {
			return Status::failure(ErrorCode::IoError, "bounded history fault");
		};

		ObserveConfig config = make_test_config(tmp.path);
		config.max_queue_capacity = 5000U;
		config.batch_size = 1U;
		config.flush_interval_ms = 1U;
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		constexpr uint64_t kFailedBatches = 4200U;
		for (uint64_t index = 0U; index < kFailedBatches; ++index) {
			REQUIRE(engine.enqueue_event(make_event("", "bulk-fail")).accepted());
		}

		// Wait until worker processes all 4200 failed batches BEFORE calling first flush().
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (engine.stats().permanent_failures < kFailedBatches &&
			   std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		REQUIRE(engine.stats().permanent_failures == kFailedBatches);
		CHECK(engine.pending_failure_history_buckets() <= 2U);

		const FlushResult flush1 = engine.flush(5000U);
		CHECK(flush1.completed);
		CHECK(flush1.status.code == ErrorCode::PermanentFailure);
		CHECK(flush1.permanent_failures_in_watermark == kFailedBatches);
		CHECK(engine.pending_failure_history_buckets() == 0U);

		const FlushResult flush2 = engine.flush(5000U);
		CHECK(flush2.completed);
		CHECK(flush2.status.ok());
		CHECK(flush2.permanent_failures_in_watermark == 0U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 4. Mixed recovery + concurrent live windows isolate recovery-only vs recovery+live counts.
	{
		ScopedTempDir tmp("observe_flush_mixed_windows");
		TelemetryBatch rec_batch;
		rec_batch.sent_at_seconds = 1767225600.0;
		rec_batch.priority = PriorityClass::Error;
		rec_batch.events.push_back(make_event("72000000000000000000000000000001", "rec-a"));
		rec_batch.events.push_back(make_event("72000000000000000000000000000002", "rec-b"));
		EncodeOptions enc_opts;
		enc_opts.sdk_name = "observe-godot";
		enc_opts.sdk_version = "0.1.0-dev";
		auto [enc_status, rec_encoded] = encode_batch(rec_batch, enc_opts);
		REQUIRE(enc_status.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Error, 1U, "batch"),
							  rec_encoded.bytes)
				.ok());

		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool rec_entered = false;
		bool release_rec = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &,
				std::size_t idx) -> HttpResponse {
				if (idx == 0U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					rec_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_rec; });
					return make_http_status(400);
				}
				if (body_as_string(req.body).find("live-rec-mix") != std::string::npos) {
					return make_http_status(400);
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		FlushRegistrationLatch flush_latch;
		auto hooks = make_fast_hooks();
		hooks.on_flush_waiter_registered_hook = [&](uint64_t live_wm, uint64_t recovery_wm) {
			flush_latch.record(live_wm, recovery_wm);
		};
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return rec_entered; }));
		}

		// Waiter A registers before live enqueue -> covers recovery only (2 failures).
		FlushResult res_a;
		std::thread thread_a([&]() { res_a = engine.flush(5000U); });
		REQUIRE(flush_latch.wait_for_count(1U));
		CHECK(flush_latch.at(0U) == std::pair<uint64_t, uint64_t>{0U, 1U});

		// Enqueue 1 live record that also fails -> Waiter B covers recovery + live (3 failures).
		REQUIRE(engine.enqueue_event(make_event("72100000000000000000000000000001", "live-rec-mix"))
					.accepted());
		FlushResult res_b;
		std::thread thread_b([&]() { res_b = engine.flush(5000U); });
		REQUIRE(flush_latch.wait_for_count(2U));
		CHECK(flush_latch.at(1U) == std::pair<uint64_t, uint64_t>{1U, 1U});

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_rec = true;
		}
		gate_cv.notify_all();

		thread_a.join();
		thread_b.join();
		CHECK(res_a.completed);
		CHECK(res_a.status.code == ErrorCode::PermanentFailure);
		CHECK(res_a.permanent_failures_in_watermark == 2U);
		CHECK(res_b.completed);
		CHECK(res_b.status.code == ErrorCode::PermanentFailure);
		CHECK(res_b.permanent_failures_in_watermark == 3U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 5. Shutdown interrupting a pending flush returns ShuttingDown (never Ok).
	{
		ScopedTempDir tmp("observe_flush_interrupted_shutdown");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool http_entered = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &cancel_flag,
				std::size_t) -> HttpResponse {
				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					http_entered = true;
				}
				gate_cv.notify_all();
				while (!cancel_flag.load(std::memory_order_acquire)) {
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				return make_http_cancelled();
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		FlushRegistrationLatch flush_latch;
		auto hooks = make_fast_hooks();
		hooks.on_flush_waiter_registered_hook = [&](uint64_t live_wm, uint64_t recovery_wm) {
			flush_latch.record(live_wm, recovery_wm);
		};
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());
		REQUIRE(engine.enqueue_event(make_event("73000000000000000000000000000001", "interrupted"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return http_entered; }));
		}

		FlushResult flush_res;
		std::thread flush_thread([&]() { flush_res = engine.flush(5000U); });
		REQUIRE(flush_latch.wait_for_count(1U));
		CHECK(flush_latch.at(0U) == std::pair<uint64_t, uint64_t>{1U, 0U});

		REQUIRE(engine.shutdown(0U).ok());
		flush_thread.join();
		CHECK(!flush_res.completed);
		CHECK(flush_res.status.code == ErrorCode::ShuttingDown);
	}
}

TEST_CASE("standalone client reports restore counts on encode/persist failures without spin or "
		  "double-restore") {
	// 1. Injected encoding failure (NaN wall clock) restores discards, merges concurrent discards
	//    additively, emits 1 Diagnostic, issues 0 HTTP requests, and delivers combined counts next.
	{
		ScopedTempDir tmp("observe_report_encode_nan");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		std::atomic<bool> emit_nan_clock{true};
		auto hooks = make_fast_hooks();
		hooks.wall_clock_seconds = [&]() -> double {
			if (emit_nan_clock.load(std::memory_order_acquire)) {
				return std::numeric_limits<double>::quiet_NaN();
			}
			return 1767225600.0;
		};

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::Error, 2U);
		engine.stats_tracker().record_discard(DiscardReason::SampleRate, TelemetryCategory::LogItem,
											  1U);

		const FlushResult flush1 = engine.flush(5000U);
		CHECK(flush1.completed);
		CHECK(flush1.status.ok());
		CHECK(fake_http->requests().empty());
		CHECK(engine.stats().permanent_failures == 0U);
		CHECK(engine.stats().client_reports_sent == 0U);
		CHECK(engine.stats_tracker().has_pending_discards());

		const auto outcomes1 = engine.drain_outcomes();
		std::size_t diagnostic_count = 0U;
		for (const DeliveryOutcome &outcome : outcomes1) {
			if (outcome.kind == DeliveryOutcome::Kind::Diagnostic) {
				++diagnostic_count;
			}
		}
		CHECK(diagnostic_count == 1U);

		// Concurrent discards merge additively with the restored counts.
		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::Error, 3U);
		engine.stats_tracker().record_discard(DiscardReason::BeforeSend,
											  TelemetryCategory::MetricBucket, 4U);

		emit_nan_clock.store(false, std::memory_order_release);
		const FlushResult flush2 = engine.flush(5000U);
		CHECK(flush2.completed);
		CHECK(flush2.status.ok());
		REQUIRE(fake_http->requests().size() == 1U);
		CHECK(engine.stats().client_reports_sent == 1U);
		CHECK(!engine.stats_tracker().has_pending_discards());

		const std::string body = body_as_string(fake_http->requests()[0].body);
		CHECK(body.find("\"reason\":\"queue_overflow\",\"category\":\"error\",\"quantity\":5") !=
			  std::string::npos);
		CHECK(body.find("\"reason\":\"sample_rate\",\"category\":\"log_item\",\"quantity\":1") !=
			  std::string::npos);
		CHECK(
			body.find("\"reason\":\"before_send\",\"category\":\"metric_bucket\",\"quantity\":4") !=
			std::string::npos);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Tight max_envelope_bytes encoding failure restores discards, does not spin, and shuts down
	//    cleanly.
	{
		ScopedTempDir tmp("observe_report_encode_size");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.max_envelope_bytes = 32U; // too small for any client report envelope
		config.max_attachment_bytes = 16U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::Error, 7U);
		const FlushResult flush = engine.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());
		CHECK(fake_http->requests().empty());
		CHECK(engine.stats().permanent_failures == 0U);
		CHECK(engine.stats_tracker().has_pending_discards());

		// Sleep briefly to verify worker parked instead of spinning on restored discards.
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		const auto outcomes = engine.drain_outcomes();
		CHECK(outcomes.size() == 1U);
		CHECK(outcomes[0].kind == DeliveryOutcome::Kind::Diagnostic);

		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 3. Injected spool persist failure restores discards, merges additively, emits bounded
	//    diagnostics without worker spin, and ships combined counts once persist succeeds.
	{
		ScopedTempDir tmp("observe_report_persist_fail");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		std::atomic<bool> fail_report_persist{true};
		std::atomic<uint64_t> report_persist_calls{0U};

		auto hooks = make_fast_hooks();
		hooks.before_spool_persist_hook = [&](uint64_t, bool is_client_report) -> Status {
			if (is_client_report) {
				report_persist_calls.fetch_add(1U, std::memory_order_relaxed);
				if (fail_report_persist.load(std::memory_order_acquire)) {
					return Status::failure(ErrorCode::IoError, "simulated report spool failure");
				}
			}
			return Status::success();
		};

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::Error, 2U);
		REQUIRE(engine.flush(5000U).status.ok());
		CHECK(fake_http->requests().empty());
		CHECK(engine.stats().permanent_failures == 0U);
		CHECK(engine.stats_tracker().has_pending_discards());

		// Confirm worker does not spin on restored discards.
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		CHECK(report_persist_calls.load(std::memory_order_relaxed) == 1U);
		const auto outcomes = engine.drain_outcomes();
		CHECK(outcomes.size() == 1U);
		CHECK(outcomes[0].kind == DeliveryOutcome::Kind::Diagnostic);

		// Add concurrent discard on same key and allow persist to succeed.
		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::Error, 6U);
		fail_report_persist.store(false, std::memory_order_release);
		REQUIRE(engine.flush(5000U).status.ok());

		REQUIRE(fake_http->requests().size() == 1U);
		const std::string body = body_as_string(fake_http->requests()[0].body);
		CHECK(body.find("\"reason\":\"queue_overflow\",\"category\":\"error\",\"quantity\":8") !=
			  std::string::npos);
		CHECK(engine.stats().client_reports_sent == 1U);
		CHECK(!engine.stats_tracker().has_pending_discards());
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 4. Persistent report persist failure across shutdown still shuts down cleanly without hang.
	{
		ScopedTempDir tmp("observe_report_persist_shutdown");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		std::atomic<uint64_t> report_persist_calls{0U};
		auto hooks = make_fast_hooks();
		hooks.before_spool_persist_hook = [&](uint64_t, bool is_client_report) -> Status {
			if (is_client_report) {
				report_persist_calls.fetch_add(1U, std::memory_order_relaxed);
				return Status::failure(ErrorCode::IoError, "persistent report spool error");
			}
			return Status::success();
		};

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());
		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::Error, 2U);
		REQUIRE(engine.shutdown(2000U).ok());
		CHECK(report_persist_calls.load(std::memory_order_relaxed) == 1U);
		CHECK(fake_http->requests().empty());
		CHECK(engine.stats_tracker().has_pending_discards());
	}

	// 5. Committed standalone client report is NOT restored in memory on HTTP cancellation and is
	//    replayed once on next launch from its committed spool file.
	{
		ScopedTempDir tmp("observe_report_committed_cancel");
		{
			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool entered = false;
			auto blocked_http = std::make_shared<FakeHttpTransportAdapter>(
				[&](const HttpRequest &, const std::atomic<bool> &cancel_flag,
					std::size_t) -> HttpResponse {
					{
						std::lock_guard<std::mutex> lock(gate_mutex);
						entered = true;
					}
					gate_cv.notify_all();
					while (!cancel_flag.load(std::memory_order_acquire)) {
						std::this_thread::sleep_for(std::chrono::milliseconds(2));
					}
					return make_http_cancelled();
				});

			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine1(config, blocked_http, make_fast_hooks());
			REQUIRE(engine1.start().ok());
			engine1.stats_tracker().record_discard(DiscardReason::QueueOverflow,
												   TelemetryCategory::Error, 9U);
			engine1.notify_background();
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return entered; }));
			}

			REQUIRE(engine1.shutdown(0U).ok());
			// Ownership already transferred to committed spool file: NEVER restored in memory!
			CHECK(!engine1.stats_tracker().has_pending_discards());
			CHECK(engine1.stats().spooled == 1U);
			CHECK(engine1.stats().client_reports_sent == 0U);
		}

		// Second engine recovers the committed report spool file and sends quantity 9 once.
		{
			auto ok_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine2(config, ok_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());
			const FlushResult flush = engine2.flush(5000U);
			CHECK(flush.completed);
			CHECK(flush.status.ok());
			REQUIRE(ok_http->requests().size() == 1U);
			const std::string body = body_as_string(ok_http->requests()[0].body);
			CHECK(
				body.find("\"reason\":\"queue_overflow\",\"category\":\"error\",\"quantity\":9") !=
				std::string::npos);
			CHECK(engine2.stats().client_reports_sent == 1U);
			CHECK(engine2.stats().acknowledged == 0U);
			for (const DeliveryOutcome &outcome : engine2.drain_outcomes()) {
				CHECK(outcome.kind != DeliveryOutcome::Kind::Acknowledged);
				CHECK(outcome.kind != DeliveryOutcome::Kind::PermanentFailure);
				for (const std::string &event_id : outcome.event_ids) {
					CHECK(event_id != "client_report");
				}
			}
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}
}

TEST_CASE("shutdown(0) standalone client report never evicts cancelled Standard event") {
	ScopedTempDir tmp("observe_shutdown_report_no_evict");

	const std::string standard_event_id = "80000000000000000000000000000001";
	const EventRecord standard_event =
		make_event(standard_event_id, "preserve this standard event", SeverityLevel::Info, false);

	// Measure exact sizes of both envelopes so max_spool_bytes fits either alone, but NOT both.
	std::size_t event_envelope_bytes = 0U;
	{
		TelemetryBatch event_batch;
		event_batch.sent_at_seconds = 1767225600.0;
		event_batch.priority = PriorityClass::Standard;
		event_batch.events.push_back(standard_event);
		EncodeOptions opts;
		opts.sdk_name = "observe-godot";
		opts.sdk_version = "0.1.0-dev";
		auto [status, encoded] = encode_batch(event_batch, opts);
		REQUIRE(status.ok());
		event_envelope_bytes = encoded.bytes.size();
	}
	std::size_t report_envelope_bytes = 0U;
	{
		TelemetryBatch report_batch;
		report_batch.sent_at_seconds = 1767225600.0;
		report_batch.priority = PriorityClass::Standard;
		ClientReportRecord report;
		report.timestamp_seconds = 1767225600.0;
		report.discarded_events.push_back(DiscardedEventCount{
			.reason = DiscardReason::QueueOverflow,
			.category = TelemetryCategory::Error,
			.quantity = 1U,
		});
		report_batch.client_reports.push_back(report);
		EncodeOptions opts;
		opts.sdk_name = "observe-godot";
		opts.sdk_version = "0.1.0-dev";
		auto [status, encoded] = encode_batch(report_batch, opts);
		REQUIRE(status.ok());
		report_envelope_bytes = encoded.bytes.size();
	}

	const std::size_t tight_cap = std::max(event_envelope_bytes, report_envelope_bytes) + 16U;
	REQUIRE(tight_cap < event_envelope_bytes + report_envelope_bytes);

	std::vector<uint8_t> first_attempt_bytes;
	{
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool entered_http = false;
		auto blocked_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &cancel_flag,
				std::size_t) -> HttpResponse {
				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					first_attempt_bytes = req.body;
					entered_http = true;
				}
				gate_cv.notify_all();
				while (!cancel_flag.load(std::memory_order_acquire)) {
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				return make_http_cancelled();
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.max_queue_capacity = 1U;
		config.batch_size = 1U;
		config.max_spool_bytes = tight_cap;

		DeliveryEngine engine1(config, blocked_http, make_fast_hooks());
		REQUIRE(engine1.start().ok());

		// 1st Standard event commits to spool and enters blocked HTTP attempt.
		REQUIRE(engine1.enqueue_event(standard_event).accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return entered_http; }));
		}

		// 2nd enqueue overflows queue (capacity 1), recording a pending QueueOverflow discard.
		const EnqueueResult overflow = engine1.enqueue_event(
			make_event("80000000000000000000000000000002", "overflows queue", SeverityLevel::Info));
		CHECK(!overflow.accepted());
		CHECK(overflow.status.code == ErrorCode::QueueFull);
		REQUIRE(engine1.stats_tracker().has_pending_discards());

		// shutdown(0) cancels HTTP and attempts persist-only standalone client report; it MUST
		// NOT evict the Standard event, must restore discards, emit a Diagnostic, and return Ok.
		REQUIRE(engine1.shutdown(0U).ok());
		CHECK(engine1.stats().evicted_spool == 0U);
		CHECK(engine1.stats().acknowledged == 0U);
		CHECK(engine1.stats_tracker().has_pending_discards());

		bool saw_report_cap_diagnostic = false;
		for (const DeliveryOutcome &outcome : engine1.drain_outcomes()) {
			if (outcome.kind == DeliveryOutcome::Kind::Diagnostic &&
				outcome.error_code == ErrorCode::SizeLimitExceeded) {
				saw_report_cap_diagnostic = true;
			}
		}
		CHECK(saw_report_cap_diagnostic);
	}

	// Verify exactly 1 .env file survived on disk and it is the cancelled Standard event.
	std::size_t env_count = 0U;
	for (const auto &entry : std::filesystem::directory_iterator(tmp.path)) {
		if (entry.path().extension() == ".env") {
			++env_count;
		}
	}
	REQUIRE(env_count == 1U);

	// Second engine recovers and delivers the exact cancelled Standard event untouched.
	{
		auto ok_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.max_spool_bytes = tight_cap;
		DeliveryEngine engine2(config, ok_http, make_fast_hooks());
		REQUIRE(engine2.start().ok());
		const FlushResult flush = engine2.flush(5000U);
		CHECK(flush.completed);
		CHECK(flush.status.ok());
		CHECK(engine2.stats().recovered == 1U);
		CHECK(engine2.stats().acknowledged == 1U);
		REQUIRE(ok_http->requests().size() == 1U);
		CHECK(ok_http->requests()[0].body == first_attempt_bytes);
		CHECK(body_as_string(ok_http->requests()[0].body).find(standard_event_id) !=
			  std::string::npos);
		REQUIRE(engine2.shutdown(2000U).ok());
	}
}

TEST_CASE("post-rename spool sync failure preserves single ownership for client reports and "
		  "batches") {
	// 1. Post-rename dir-sync failure where rollback unlink succeeds -> committed_on_disk=false,
	//    file removed, discards restored and sent once, restart sees 0 files.
	{
		ScopedTempDir tmp("observe_post_rename_rollback");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		std::atomic<bool> inject_sync_fail{true};

		auto hooks = make_fast_hooks();
		hooks.spool_write_override = [&](const std::filesystem::path &target_path,
										 std::span<const uint8_t> bytes) -> Status {
			const Status write_status = atomic_write_file(target_path, bytes);
			if (!write_status.ok()) {
				return write_status;
			}
			if (inject_sync_fail.load(std::memory_order_acquire)) {
				return Status::failure(ErrorCode::IoError,
									   "simulated post-rename parent dir fsync failure");
			}
			return Status::success();
		};

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine1(config, fake_http, hooks);
		REQUIRE(engine1.start().ok());
		engine1.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											   TelemetryCategory::Error, 4U);

		REQUIRE(engine1.flush(5000U).status.ok());
		CHECK(fake_http->requests().empty());
		CHECK(engine1.stats().spooled == 0U);
		CHECK(engine1.stats_tracker().has_pending_discards());

		std::size_t env_files = 0U;
		for (const auto &entry : std::filesystem::directory_iterator(tmp.path)) {
			if (entry.path().extension() == ".env") {
				++env_files;
			}
		}
		CHECK(env_files == 0U);

		// Recovery of sync: next flush ships restored counts exactly once.
		inject_sync_fail.store(false, std::memory_order_release);
		REQUIRE(engine1.flush(5000U).status.ok());
		REQUIRE(fake_http->requests().size() == 1U);
		CHECK(body_as_string(fake_http->requests()[0].body)
				  .find("\"reason\":\"queue_overflow\",\"category\":\"error\",\"quantity\":4") !=
			  std::string::npos);
		CHECK(engine1.stats().client_reports_sent == 1U);
		CHECK(!engine1.stats_tracker().has_pending_discards());
		REQUIRE(engine1.shutdown(2000U).ok());

		// Restart finds nothing left on disk -> zero duplicate replay.
		auto restart_http = std::make_shared<FakeHttpTransportAdapter>();
		DeliveryEngine engine2(config, restart_http, make_fast_hooks());
		REQUIRE(engine2.start().ok());
		REQUIRE(engine2.flush(5000U).status.ok());
		CHECK(restart_http->requests().empty());
		CHECK(engine2.stats().recovered == 0U);
		REQUIRE(engine2.shutdown(2000U).ok());
	}

	// 2. Post-rename dir-sync failure where rollback unlink ALSO fails -> committed_on_disk=true,
	//    discards NOT restored in memory, no send in engine1, restart replays exact counts once.
	{
		ScopedTempDir tmp("observe_post_rename_committed");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			std::atomic<bool> inject_sync_fail{true};

			auto hooks = make_fast_hooks();
			hooks.spool_write_override = [&](const std::filesystem::path &target_path,
											 std::span<const uint8_t> bytes) -> Status {
				const Status write_status = atomic_write_file(target_path, bytes);
				if (!write_status.ok()) {
					return write_status;
				}
				if (inject_sync_fail.load(std::memory_order_acquire)) {
					return Status::failure(ErrorCode::IoError,
										   "simulated post-rename parent dir fsync failure");
				}
				return Status::success();
			};
			hooks.spool_rollback_unlink_override = [](const std::filesystem::path &) -> bool {
				return false; // Simulate unlink failure leaving landed file on disk.
			};

			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine1(config, fake_http, hooks);
			REQUIRE(engine1.start().ok());
			engine1.stats_tracker().record_discard(DiscardReason::QueueOverflow,
												   TelemetryCategory::Error, 7U);

			REQUIRE(engine1.flush(5000U).status.ok());
			CHECK(fake_http->requests().empty());
			CHECK(engine1.stats().spooled == 1U);
			CHECK(engine1.stats().client_reports_sent == 0U);
			// Ownership transferred to disk: MUST NOT restore discards in memory!
			CHECK(!engine1.stats_tracker().has_pending_discards());

			// Even after fault clears, engine1 does not double-send the already-committed counts.
			inject_sync_fail.store(false, std::memory_order_release);
			REQUIRE(engine1.flush(5000U).status.ok());
			CHECK(fake_http->requests().empty());
			REQUIRE(engine1.shutdown(2000U).ok());
			CHECK(fake_http->requests().empty());
		}

		// File remained on disk; fresh engine replays quantity 7 exactly once.
		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());
			REQUIRE(engine2.flush(5000U).status.ok());
			REQUIRE(replay_http->requests().size() == 1U);
			CHECK(
				body_as_string(replay_http->requests()[0].body)
					.find("\"reason\":\"queue_overflow\",\"category\":\"error\",\"quantity\":7") !=
				std::string::npos);
			CHECK(engine2.stats().client_reports_sent == 1U);
			CHECK(engine2.stats().acknowledged == 0U);
			for (const DeliveryOutcome &outcome : engine2.drain_outcomes()) {
				CHECK(outcome.kind != DeliveryOutcome::Kind::Acknowledged);
				CHECK(outcome.kind != DeliveryOutcome::Kind::PermanentFailure);
				for (const std::string &event_id : outcome.event_ids) {
					CHECK(event_id != "client_report");
				}
			}
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}

	// 3. Batch carrying an attached client report hitting committed-on-disk sync failure does NOT
	//    restore the attached report or fabricate SpoolOverflow discards; restart replays once.
	{
		ScopedTempDir tmp("observe_post_rename_batch_committed");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			std::atomic<bool> inject_sync_fail{true};

			auto hooks = make_fast_hooks();
			hooks.spool_write_override = [&](const std::filesystem::path &target_path,
											 std::span<const uint8_t> bytes) -> Status {
				const Status write_status = atomic_write_file(target_path, bytes);
				if (!write_status.ok()) {
					return write_status;
				}
				if (inject_sync_fail.load(std::memory_order_acquire)) {
					return Status::failure(ErrorCode::IoError,
										   "simulated batch post-rename dir fsync failure");
				}
				return Status::success();
			};
			hooks.spool_rollback_unlink_override = [](const std::filesystem::path &) -> bool {
				return false;
			};

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 1U;
			DeliveryEngine engine1(config, fake_http, hooks);
			REQUIRE(engine1.start().ok());
			engine1.stats_tracker().record_discard(DiscardReason::SampleRate,
												   TelemetryCategory::LogItem, 3U);
			REQUIRE(engine1
						.enqueue_event(make_event("81000000000000000000000000000001",
												  "batch committed on sync error"))
						.accepted());

			const FlushResult flush1 = engine1.flush(5000U);
			CHECK(flush1.completed);
			CHECK(flush1.status.code == ErrorCode::PermanentFailure);
			CHECK(fake_http->requests().empty());
			// Attached report is inside the committed spool file: never restored or duplicated.
			CHECK(!engine1.stats_tracker().has_pending_discards());

			inject_sync_fail.store(false, std::memory_order_release);
			REQUIRE(engine1.flush(5000U).status.ok());
			CHECK(fake_http->requests().empty());
			REQUIRE(engine1.shutdown(2000U).ok());
		}

		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());
			REQUIRE(engine2.flush(5000U).status.ok());
			REQUIRE(replay_http->requests().size() == 1U);
			const std::string body = body_as_string(replay_http->requests()[0].body);
			CHECK(body.find("81000000000000000000000000000001") != std::string::npos);
			CHECK(
				body.find("\"reason\":\"sample_rate\",\"category\":\"log_item\",\"quantity\":3") !=
				std::string::npos);
			CHECK(engine2.stats().acknowledged == 1U);
			CHECK(engine2.stats().client_reports_sent == 1U);
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}
}

TEST_CASE("recovered events with attachments count accepted records without attachment inflation") {
	const auto make_event_with_two_attachments = [](const std::string &event_id,
													const std::string &message) {
		EventRecord event = make_event(event_id, message);
		AttachmentRecord first;
		first.filename = "a.bin";
		first.content_type = "application/octet-stream";
		first.bytes = {0x01U, 0x02U, 0x03U};
		AttachmentRecord second;
		second.filename = "b.txt";
		second.content_type = "text/plain";
		second.bytes = {'h', 'i'};
		event.attachments.push_back(std::move(first));
		event.attachments.push_back(std::move(second));
		return event;
	};

	// 1. Recovered event with 2 attachments returning HTTP 400 counts 1 permanent failure (not 3),
	//    while preserving both error (1) and attachment (2) categories in discard reporting.
	{
		ScopedTempDir tmp("observe_rec_attach_400");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 10U;
			config.flush_interval_ms = 60000U;
			DeliveryEngine engine1(config, fake_http, make_fast_hooks());
			REQUIRE(engine1.start().ok());
			REQUIRE(engine1
						.enqueue_event(make_event_with_two_attachments(
							"82000000000000000000000000000001", "attached 400"))
						.accepted());
			REQUIRE(engine1.shutdown(0U).ok());
			CHECK(fake_http->requests().empty());
		}

		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			replay_http->enqueue_response(make_http_status(400, {}, "bad attached event"));
			replay_http->enqueue_response(make_http_status(200));

			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());

			const FlushResult flush1 = engine2.flush(5000U);
			CHECK(flush1.completed);
			CHECK(flush1.status.code == ErrorCode::PermanentFailure);
			CHECK(flush1.permanent_failures_in_watermark == 1U);
			CHECK(engine2.stats().permanent_failures == 1U);
			CHECK(engine2.stats().acknowledged == 0U);

			const FlushResult flush2 = engine2.flush(5000U);
			CHECK(flush2.completed);
			CHECK(flush2.status.ok());
			REQUIRE(replay_http->requests().size() == 2U);
			const std::string report_body = body_as_string(replay_http->requests()[1].body);
			CHECK(report_body.find("\"type\":\"client_report\"") != std::string::npos);
			CHECK(report_body.find("\"category\":\"error\",\"quantity\":1") != std::string::npos);
			CHECK(report_body.find("\"category\":\"attachment\",\"quantity\":2") !=
				  std::string::npos);
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}

	// 2. Recovered event with 2 attachments succeeding with HTTP 200 counts 1 acknowledged (not 3).
	{
		ScopedTempDir tmp("observe_rec_attach_200");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 10U;
			config.flush_interval_ms = 60000U;
			DeliveryEngine engine1(config, fake_http, make_fast_hooks());
			REQUIRE(engine1.start().ok());
			REQUIRE(engine1
						.enqueue_event(make_event_with_two_attachments(
							"83000000000000000000000000000001", "attached 200"))
						.accepted());
			REQUIRE(engine1.shutdown(0U).ok());
			CHECK(fake_http->requests().empty());
		}

		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());

			const FlushResult flush = engine2.flush(5000U);
			CHECK(flush.completed);
			CHECK(flush.status.ok());
			CHECK(flush.permanent_failures_in_watermark == 0U);
			CHECK(engine2.stats().acknowledged == 1U);
			CHECK(engine2.stats().permanent_failures == 0U);
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}

	// 3. Unreadable recovered event with 2 attachments counts 1 permanent failure (not 3) and
	//    preserves error + attachment discard accounting.
	{
		ScopedTempDir tmp("observe_rec_attach_unreadable");
		const std::string gate_filename =
			format_spool_filename(PriorityClass::Crash, 1U, "84000000000000000000000000000001");
		const std::string target_filename =
			format_spool_filename(PriorityClass::Standard, 2U, "84000000000000000000000000000002");

		REQUIRE(atomic_write_file(tmp.path / gate_filename,
								  make_encoded_event_bytes("84000000000000000000000000000001",
														   "gate", PriorityClass::Crash))
					.ok());
		{
			TelemetryBatch attached_batch;
			attached_batch.sent_at_seconds = 1767225600.0;
			attached_batch.priority = PriorityClass::Standard;
			attached_batch.events.push_back(make_event_with_two_attachments(
				"84000000000000000000000000000002", "attached unreadable"));
			EncodeOptions opts;
			opts.sdk_name = "observe-godot";
			opts.sdk_version = "0.1.0-dev";
			auto [status, encoded] = encode_batch(attached_batch, opts);
			REQUIRE(status.ok());
			REQUIRE(atomic_write_file(tmp.path / target_filename, encoded.bytes).ok());
		}

		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool gate_entered = false;
		bool release_gate = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &, std::size_t idx) -> HttpResponse {
				if (idx == 0U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					gate_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_gate; });
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return gate_entered; }));
		}

		{
			std::ofstream corrupt(tmp.path / target_filename, std::ios::binary | std::ios::trunc);
			corrupt << "corrupted-attached-envelope";
		}

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_gate = true;
		}
		gate_cv.notify_all();

		const FlushResult flush1 = engine.flush(5000U);
		CHECK(flush1.completed);
		CHECK(flush1.status.code == ErrorCode::PermanentFailure);
		CHECK(flush1.permanent_failures_in_watermark == 1U);
		CHECK(engine.stats().permanent_failures == 1U);
		CHECK(engine.stats().quarantined == 1U);
		CHECK(engine.stats().acknowledged == 1U);

		const FlushResult flush2 = engine.flush(5000U);
		CHECK(flush2.completed);
		CHECK(flush2.status.ok());
		REQUIRE(fake_http->requests().size() == 2U);
		const std::string report_body = body_as_string(fake_http->requests()[1].body);
		CHECK(report_body.find("\"category\":\"error\",\"quantity\":1") != std::string::npos);
		CHECK(report_body.find("\"category\":\"attachment\",\"quantity\":2") != std::string::npos);
		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("shutdown reports SizeLimitExceeded when persisting pending work evicts accepted "
		  "telemetry") {
	const auto make_standard_attached_event = [](const std::string &event_id,
												 const std::string &message) {
		EventRecord event = make_event(event_id, message, SeverityLevel::Info, false);
		AttachmentRecord attachment;
		attachment.filename = "payload.bin";
		attachment.content_type = "application/octet-stream";
		attachment.bytes.assign(256U, static_cast<uint8_t>(0x42U));
		event.attachments.push_back(std::move(attachment));
		return event;
	};

	const EventRecord first_event =
		make_standard_attached_event("91000000000000000000000000000001", "attached std one");
	const EventRecord second_event =
		make_standard_attached_event("91000000000000000000000000000002", "attached std two");

	auto measure_encoded_size = [](const EventRecord &event) -> std::size_t {
		TelemetryBatch batch;
		batch.sent_at_seconds = 1767225600.0;
		batch.priority = PriorityClass::Standard;
		batch.events.push_back(event);
		EncodeOptions opts;
		opts.sdk_name = std::string(observe::core::get_sdk_name());
		opts.sdk_version = std::string(observe::core::get_sdk_version());
		auto [status, encoded] = encode_batch(batch, opts);
		REQUIRE(status.ok());
		return encoded.bytes.size();
	};

	const std::size_t first_size = measure_encoded_size(first_event);
	const std::size_t second_size = measure_encoded_size(second_event);
	REQUIRE(first_size == second_size);
	const std::size_t spool_cap = first_size + 32U;
	REQUIRE(spool_cap < first_size * 2U);

	// 1. Two equally sized Standard-priority attached events persisted on shutdown(0) where the
	//    spool fits one but not both: second evicts first and shutdown(0) MUST fail with
	//    SizeLimitExceeded while preserving the surviving event for recovery on restart.
	{
		ScopedTempDir tmp("observe_shutdown_evict_telemetry");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 10U;
			config.flush_interval_ms = 60000U;
			config.max_spool_bytes = spool_cap;

			DeliveryEngine engine1(config, fake_http, make_fast_hooks());
			REQUIRE(engine1.start().ok());
			REQUIRE(engine1.enqueue_event(first_event).accepted());
			REQUIRE(engine1.enqueue_event(second_event).accepted());

			const Status shutdown_status = engine1.shutdown(0U);
			CHECK(!shutdown_status.ok());
			CHECK(shutdown_status.code == ErrorCode::SizeLimitExceeded);
			CHECK(engine1.shutdown(0U).code == ErrorCode::SizeLimitExceeded);
			CHECK(engine1.stats().evicted_spool >= 1U);
			CHECK(fake_http->requests().empty());
		}

		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.max_spool_bytes = spool_cap;

			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());

			const FlushResult flush = engine2.flush(5000U);
			CHECK(flush.completed);
			CHECK(flush.status.ok());
			REQUIRE(replay_http->requests().size() == 1U);
			const std::string body = body_as_string(replay_http->requests()[0].body);
			CHECK(body.find("91000000000000000000000000000002") != std::string::npos);
			CHECK(body.find("91000000000000000000000000000001") == std::string::npos);
			CHECK(engine2.stats().recovered == 1U);
			CHECK(engine2.stats().acknowledged == 1U);
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}

	// 2. Evicting only a standalone client-report-only spool entry during shutdown does not fail
	//    shutdown because no accepted user telemetry was lost.
	{
		ScopedTempDir tmp("observe_shutdown_evict_report_only");
		TelemetryBatch report_batch;
		report_batch.sent_at_seconds = 1767225600.0;
		report_batch.priority = PriorityClass::Standard;
		ClientReportRecord report;
		report.timestamp_seconds = 1767225600.0;
		report.discarded_events.push_back(DiscardedEventCount{
			.reason = DiscardReason::QueueOverflow,
			.category = TelemetryCategory::Error,
			.quantity = 2U,
		});
		report_batch.client_reports.push_back(report);
		EncodeOptions opts;
		opts.sdk_name = std::string(observe::core::get_sdk_name());
		opts.sdk_version = std::string(observe::core::get_sdk_version());
		auto [report_status, encoded_report] = encode_batch(report_batch, opts);
		REQUIRE(report_status.ok());
		REQUIRE(encoded_report.bytes.size() < spool_cap);
		REQUIRE(encoded_report.bytes.size() + first_size > spool_cap);

		const std::string report_filename =
			format_spool_filename(PriorityClass::Standard, 1U, "client_report");
		REQUIRE(atomic_write_file(tmp.path / report_filename, encoded_report.bytes).ok());

		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool gate_entered = false;
			fake_http->set_handler([&](const HttpRequest &, const std::atomic<bool> &cancel,
									   std::size_t) -> HttpResponse {
				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					gate_entered = true;
				}
				gate_cv.notify_all();
				while (!cancel.load(std::memory_order_acquire)) {
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
				}
				return make_http_cancelled();
			});

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 10U;
			config.flush_interval_ms = 60000U;
			config.max_spool_bytes = spool_cap;

			DeliveryEngine engine1(config, fake_http, make_fast_hooks());
			REQUIRE(engine1.start().ok());
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2),
										 [&]() { return gate_entered; }));
			}

			REQUIRE(engine1.enqueue_event(first_event).accepted());

			const Status shutdown_status = engine1.shutdown(0U);
			CHECK(shutdown_status.ok());
			CHECK(engine1.stats().evicted_spool >= 1U);
			CHECK(!engine1.stats_tracker().has_pending_discards());
		}
	}
}

TEST_CASE("Split batch publishes first-half completion before second-half HTTP finishes") {
	ScopedTempDir tmp("observe_split_batch_early_flush");

	const EventRecord event2 =
		make_event("81000000000000000000000000000002", std::string(1500U, 'a'));
	const EventRecord event3 =
		make_event("81000000000000000000000000000003", std::string(1500U, 'b'));
	const std::vector<uint8_t> single_bytes =
		make_encoded_event_bytes(event2.event_id, event2.message, PriorityClass::Error);
	const std::size_t split_envelope_cap = single_bytes.size() + 256U;
	REQUIRE(split_envelope_cap < single_bytes.size() * 2U);

	std::mutex gate_mutex;
	std::condition_variable gate_cv;
	bool seq1_entered = false;
	bool release_seq1 = false;
	bool seq3_entered = false;
	bool release_seq3 = false;

	auto fake_http = std::make_shared<FakeHttpTransportAdapter>([&](const HttpRequest &request,
																	const std::atomic<bool> &cancel,
																	std::size_t) -> HttpResponse {
		const std::string body = body_as_string(request.body);
		if (body.find("81000000000000000000000000000001") != std::string::npos) {
			{
				std::lock_guard<std::mutex> lock(gate_mutex);
				seq1_entered = true;
			}
			gate_cv.notify_all();
			std::unique_lock<std::mutex> lock(gate_mutex);
			gate_cv.wait_for(lock, std::chrono::seconds(5), [&]() {
				return release_seq1 || cancel.load(std::memory_order_acquire);
			});
			return make_http_status(200);
		}
		if (body.find(event2.event_id) != std::string::npos) {
			return make_http_status(400);
		}
		if (body.find(event3.event_id) != std::string::npos) {
			{
				std::lock_guard<std::mutex> lock(gate_mutex);
				seq3_entered = true;
			}
			gate_cv.notify_all();
			std::unique_lock<std::mutex> lock(gate_mutex);
			gate_cv.wait_for(lock, std::chrono::seconds(5), [&]() {
				return release_seq3 || cancel.load(std::memory_order_acquire);
			});
			return make_http_status(200);
		}
		return make_http_status(200);
	});

	FlushRegistrationLatch registration_latch;
	auto hooks = make_fast_hooks();
	hooks.on_flush_waiter_registered_hook = [&](uint64_t live_watermark,
												uint64_t recovery_watermark) {
		registration_latch.record(live_watermark, recovery_watermark);
	};

	ObserveConfig config = make_test_config(tmp.path);
	config.batch_size = 10U;
	config.flush_interval_ms = 5U;
	config.max_envelope_bytes = split_envelope_cap;
	config.max_attachment_bytes = split_envelope_cap;

	DeliveryEngine engine(config, fake_http, hooks);
	REQUIRE(engine.start().ok());

	// Hold the worker on sequence 1.
	REQUIRE(
		engine.enqueue_event(make_event("81000000000000000000000000000001", "hold")).accepted());
	{
		std::unique_lock<std::mutex> lock(gate_mutex);
		REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return seq1_entered; }));
	}

	// Enqueue sequence 2 and register a flush waiter specifically at watermark 2.
	REQUIRE(engine.enqueue_event(event2).accepted());
	FlushResult flush_watermark2;
	std::thread waiter2([&]() { flush_watermark2 = engine.flush(1500U); });
	REQUIRE(registration_latch.wait_for_count(1U));

	// Enqueue sequence 3 so sequences 2 and 3 batch together and split on size limit.
	REQUIRE(engine.enqueue_event(event3).accepted());

	{
		std::lock_guard<std::mutex> lock(gate_mutex);
		release_seq1 = true;
	}
	gate_cv.notify_all();

	// Waiter 2 must complete with PermanentFailure(1) even while sequence 3 stays blocked in HTTP.
	{
		std::unique_lock<std::mutex> lock(gate_mutex);
		REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return seq3_entered; }));
	}
	waiter2.join();
	CHECK(flush_watermark2.completed);
	CHECK(flush_watermark2.watermark == 2U);
	CHECK(flush_watermark2.status.code == ErrorCode::PermanentFailure);
	CHECK(flush_watermark2.permanent_failures_in_watermark == 1U);

	{
		std::lock_guard<std::mutex> lock(gate_mutex);
		release_seq3 = true;
	}
	gate_cv.notify_all();

	const FlushResult flush_watermark3 = engine.flush(2000U);
	CHECK(flush_watermark3.completed);
	CHECK(flush_watermark3.status.ok());
	CHECK(flush_watermark3.permanent_failures_in_watermark == 0U);
	REQUIRE(engine.shutdown(2000U).ok());
}

TEST_CASE("async flush supports immediate completion, reentrant callback outside locks, "
		  "overlapping waiters, cancellation, and shutdown") {
	// 1. Immediate completion across NotStarted, Disabled, idle Running, prior failure, and
	// Stopped.
	{
		ScopedTempDir tmp("observe_async_flush_immediate");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());

		std::atomic<int> unexpected_callbacks{0};
		const auto forbidden_cb = [&](FlushResult) {
			unexpected_callbacks.fetch_add(1, std::memory_order_relaxed);
		};

		// NotStarted -> immediate NotInitialized, no callback.
		const AsyncFlushHandle not_started = engine.register_async_flush(forbidden_cb);
		CHECK(not_started.completed_immediately);
		CHECK(not_started.waiter_id == 0U);
		CHECK(!not_started.immediate_result.completed);
		CHECK(not_started.immediate_result.status.code == ErrorCode::NotInitialized);

		REQUIRE(engine.start().ok());

		// Idle Running -> immediate Ok, no callback.
		const AsyncFlushHandle idle = engine.register_async_flush(forbidden_cb);
		CHECK(idle.completed_immediately);
		CHECK(idle.waiter_id == 0U);
		CHECK(idle.immediate_result.completed);
		CHECK(idle.immediate_result.status.ok());
		CHECK(idle.immediate_result.permanent_failures_in_watermark == 0U);

		// Completed prior failure before async flush -> immediate PermanentFailure, advances
		// watermark so the next immediate async flush succeeds with Ok.
		fake_http->enqueue_response(make_http_status(400, {}, "bad event"));
		fake_http->enqueue_response(make_http_status(200)); // client report if triggered
		REQUIRE(engine.enqueue_event(make_event("a1000000000000000000000000000001", "fail first"))
					.accepted());
		REQUIRE(fake_http->wait_for_request_count(1U));
		// Wait until record 1 is fully processed (in_flight == 0 and pending == 0).
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		while ((engine.pending_count() > 0U || engine.in_flight_count() > 0U ||
				engine.stats().permanent_failures == 0U) &&
			   std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		// Clear pending discards so immediate flush does not wait on a client report.
		(void)engine.stats_tracker().take_client_report(1767225600.0);

		const AsyncFlushHandle after_fail = engine.register_async_flush(forbidden_cb);
		CHECK(after_fail.completed_immediately);
		CHECK(after_fail.waiter_id == 0U);
		CHECK(after_fail.immediate_result.completed);
		CHECK(after_fail.immediate_result.status.code == ErrorCode::PermanentFailure);
		CHECK(after_fail.immediate_result.permanent_failures_in_watermark == 1U);

		const AsyncFlushHandle after_advance = engine.register_async_flush(forbidden_cb);
		CHECK(after_advance.completed_immediately);
		CHECK(after_advance.immediate_result.completed);
		CHECK(after_advance.immediate_result.status.ok());
		CHECK(after_advance.immediate_result.permanent_failures_in_watermark == 0U);

		REQUIRE(engine.shutdown(2000U).ok());

		// Stopped -> immediate NotInitialized, no callback.
		const AsyncFlushHandle stopped = engine.register_async_flush(forbidden_cb);
		CHECK(stopped.completed_immediately);
		CHECK(stopped.waiter_id == 0U);
		CHECK(!stopped.immediate_result.completed);
		CHECK(stopped.immediate_result.status.code == ErrorCode::NotInitialized);
		CHECK(unexpected_callbacks.load(std::memory_order_relaxed) == 0);

		// Disabled -> immediate Ok, no callback.
		ObserveConfig disabled_cfg = make_test_config(tmp.path);
		disabled_cfg.enabled = false;
		DeliveryEngine disabled_engine(disabled_cfg, fake_http, make_fast_hooks());
		REQUIRE(disabled_engine.start().ok());
		const AsyncFlushHandle disabled_flush = disabled_engine.register_async_flush(forbidden_cb);
		CHECK(disabled_flush.completed_immediately);
		CHECK(disabled_flush.waiter_id == 0U);
		CHECK(disabled_flush.immediate_result.completed);
		CHECK(disabled_flush.immediate_result.status.ok());
		CHECK(unexpected_callbacks.load(std::memory_order_relaxed) == 0);
	}

	// 2. Blocked HTTP pending registration + async callback invoked outside locks (reenters
	//    engine.stats() and engine.enqueue_event() without deadlocking).
	{
		ScopedTempDir tmp("observe_async_flush_reentrant");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool first_entered = false;
		bool release_first = false;

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &, std::size_t) -> HttpResponse {
				if (body_as_string(req.body).find("a2000000000000000000000000000001") !=
					std::string::npos) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					first_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_first; });
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_event(make_event("a2000000000000000000000000000001", "blocked"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return first_entered; }));
		}

		std::mutex cb_mutex;
		std::condition_variable cb_cv;
		bool cb_called = false;
		FlushResult cb_result;
		bool reentrant_enqueue_ok = false;
		uint64_t reentrant_stats_acked = 0U;
		bool reentrant_is_running = false;

		const AsyncFlushHandle handle = engine.register_async_flush([&](FlushResult result) {
			// Reenter DeliveryEngine public APIs from inside the callback.
			reentrant_stats_acked = engine.stats().acknowledged;
			reentrant_is_running = engine.is_running();
			reentrant_enqueue_ok = engine
									   .enqueue_event(make_event("a2000000000000000000000000000002",
																 "reentrant event"))
									   .accepted();
			{
				std::lock_guard<std::mutex> lock(cb_mutex);
				cb_result = std::move(result);
				cb_called = true;
			}
			cb_cv.notify_all();
		});
		CHECK(!handle.completed_immediately);
		CHECK(handle.waiter_id > 0U);

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_first = true;
		}
		gate_cv.notify_all();

		{
			std::unique_lock<std::mutex> lock(cb_mutex);
			REQUIRE(cb_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return cb_called; }));
		}
		CHECK(cb_result.completed);
		CHECK(cb_result.status.ok());
		CHECK(cb_result.watermark == 1U);
		CHECK(cb_result.permanent_failures_in_watermark == 0U);
		CHECK(reentrant_stats_acked == 1U);
		CHECK(reentrant_is_running);
		CHECK(reentrant_enqueue_ok);

		// Verify the event enqueued inside the callback also delivers cleanly.
		const FlushResult final_flush = engine.flush(2000U);
		CHECK(final_flush.completed);
		CHECK(final_flush.status.ok());
		CHECK(engine.stats().acknowledged == 2U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 3. Concurrent overlapping async flush waiters isolate failure counts accurately.
	{
		ScopedTempDir tmp("observe_async_flush_overlapping");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool seq1_entered = false;
		bool release_seq1 = false;

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &, std::size_t) -> HttpResponse {
				const std::string body = body_as_string(req.body);
				if (body.find("a3000000000000000000000000000001") != std::string::npos) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					seq1_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_seq1; });
					return make_http_status(400, {}, "seq1 permanent");
				}
				if (body.find("a3000000000000000000000000000003") != std::string::npos) {
					return make_http_status(400, {}, "seq3 permanent");
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_event(make_event("a3000000000000000000000000000001", "seq1"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return seq1_entered; }));
		}

		std::mutex cb_mutex;
		std::condition_variable cb_cv;
		int completed_count = 0;
		FlushResult result_a;
		FlushResult result_b;
		FlushResult result_c;

		const AsyncFlushHandle handle_a = engine.register_async_flush([&](FlushResult res) {
			std::lock_guard<std::mutex> lock(cb_mutex);
			result_a = std::move(res);
			++completed_count;
			cb_cv.notify_all();
		});
		REQUIRE(engine.enqueue_event(make_event("a3000000000000000000000000000002", "seq2"))
					.accepted());
		const AsyncFlushHandle handle_b = engine.register_async_flush([&](FlushResult res) {
			std::lock_guard<std::mutex> lock(cb_mutex);
			result_b = std::move(res);
			++completed_count;
			cb_cv.notify_all();
		});
		REQUIRE(engine.enqueue_event(make_event("a3000000000000000000000000000003", "seq3"))
					.accepted());
		const AsyncFlushHandle handle_c = engine.register_async_flush([&](FlushResult res) {
			std::lock_guard<std::mutex> lock(cb_mutex);
			result_c = std::move(res);
			++completed_count;
			cb_cv.notify_all();
		});

		REQUIRE(!handle_a.completed_immediately);
		REQUIRE(!handle_b.completed_immediately);
		REQUIRE(!handle_c.completed_immediately);

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_seq1 = true;
		}
		gate_cv.notify_all();

		{
			std::unique_lock<std::mutex> lock(cb_mutex);
			REQUIRE(cb_cv.wait_for(lock, std::chrono::seconds(2),
								   [&]() { return completed_count == 3; }));
		}

		CHECK(result_a.completed);
		CHECK(result_a.watermark == 1U);
		CHECK(result_a.status.code == ErrorCode::PermanentFailure);
		CHECK(result_a.permanent_failures_in_watermark == 1U);

		CHECK(result_b.completed);
		CHECK(result_b.watermark == 2U);
		CHECK(result_b.status.code == ErrorCode::PermanentFailure);
		CHECK(result_b.permanent_failures_in_watermark == 1U);

		CHECK(result_c.completed);
		CHECK(result_c.watermark == 3U);
		CHECK(result_c.status.code == ErrorCode::PermanentFailure);
		CHECK(result_c.permanent_failures_in_watermark == 2U);

		// Subsequent flush after all 3 completed sees 0 failures.
		const FlushResult clean = engine.flush(2000U);
		CHECK(clean.completed);
		CHECK(clean.status.ok());
		CHECK(clean.permanent_failures_in_watermark == 0U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 4. cancel_async_flush does not advance shared watermarks, delete work, or invoke callback.
	{
		ScopedTempDir tmp("observe_async_flush_cancel");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool seq2_entered = false;
		bool release_seq2 = false;

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &, std::size_t) -> HttpResponse {
				const std::string body = body_as_string(req.body);
				if (body.find("a4000000000000000000000000000001") != std::string::npos) {
					return make_http_status(400, {}, "seq1 fails");
				}
				if (body.find("a4000000000000000000000000000002") != std::string::npos) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					seq2_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_seq2; });
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_event(make_event("a4000000000000000000000000000001", "seq1"))
					.accepted());
		REQUIRE(engine.enqueue_event(make_event("a4000000000000000000000000000002", "seq2"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return seq2_entered; }));
		}

		std::atomic<int> cancelled_cb_calls{0};
		const AsyncFlushHandle handle = engine.register_async_flush(
			[&](FlushResult) { cancelled_cb_calls.fetch_add(1, std::memory_order_relaxed); });
		REQUIRE(!handle.completed_immediately);
		REQUIRE(handle.waiter_id > 0U);

		CHECK(!engine.cancel_async_flush(0U));
		CHECK(engine.cancel_async_flush(handle.waiter_id));
		CHECK(!engine.cancel_async_flush(handle.waiter_id));

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_seq2 = true;
		}
		gate_cv.notify_all();

		// Next flush must still see seq1's permanent failure (watermark was not advanced) and
		// seq2 must still have been delivered.
		const FlushResult after_cancel = engine.flush(2000U);
		CHECK(after_cancel.completed);
		CHECK(after_cancel.status.code == ErrorCode::PermanentFailure);
		CHECK(after_cancel.permanent_failures_in_watermark == 1U);
		CHECK(engine.stats().acknowledged == 1U);
		CHECK(cancelled_cb_calls.load(std::memory_order_relaxed) == 0);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 5. shutdown() completes pending async waiters before returning with ShuttingDown,
	//    PermanentFailure, or Ok depending on watermark completion state.
	{
		// 5a. ShuttingDown when blocked HTTP is cancelled by shutdown(0).
		{
			ScopedTempDir tmp("observe_async_flush_shutdown_cancel");
			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool entered = false;

			auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
				[&](const HttpRequest &, const std::atomic<bool> &cancel_flag,
					std::size_t) -> HttpResponse {
					{
						std::lock_guard<std::mutex> lock(gate_mutex);
						entered = true;
					}
					gate_cv.notify_all();
					while (!cancel_flag.load(std::memory_order_acquire)) {
						std::this_thread::sleep_for(std::chrono::milliseconds(2));
					}
					HttpResponse resp;
					resp.cancelled = true;
					return resp;
				});

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 1U;
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());

			REQUIRE(engine.enqueue_event(make_event("a5000000000000000000000000000001", "stuck"))
						.accepted());
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return entered; }));
			}

			bool cb_called = false;
			FlushResult cb_result;
			const AsyncFlushHandle handle = engine.register_async_flush([&](FlushResult res) {
				cb_called = true;
				cb_result = std::move(res);
			});
			REQUIRE(!handle.completed_immediately);

			REQUIRE(engine.shutdown(0U).ok());
			// Callback MUST have run before shutdown() returned.
			CHECK(cb_called);
			CHECK(!cb_result.completed);
			CHECK(cb_result.status.code == ErrorCode::ShuttingDown);
			CHECK(cb_result.permanent_failures_in_watermark == 0U);
		}

		// 5b. PermanentFailure when earlier record in window permanently failed before shutdown(0).
		{
			ScopedTempDir tmp("observe_async_flush_shutdown_perm");
			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool seq2_entered = false;

			auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
				[&](const HttpRequest &req, const std::atomic<bool> &cancel_flag,
					std::size_t) -> HttpResponse {
					if (body_as_string(req.body).find("a5100000000000000000000000000001") !=
						std::string::npos) {
						return make_http_status(400, {}, "bad");
					}
					{
						std::lock_guard<std::mutex> lock(gate_mutex);
						seq2_entered = true;
					}
					gate_cv.notify_all();
					while (!cancel_flag.load(std::memory_order_acquire)) {
						std::this_thread::sleep_for(std::chrono::milliseconds(2));
					}
					HttpResponse resp;
					resp.cancelled = true;
					return resp;
				});

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 1U;
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());

			REQUIRE(engine.enqueue_event(make_event("a5100000000000000000000000000001", "perm"))
						.accepted());
			REQUIRE(engine.enqueue_event(make_event("a5100000000000000000000000000002", "stuck"))
						.accepted());
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2),
										 [&]() { return seq2_entered; }));
			}

			bool cb_called = false;
			FlushResult cb_result;
			const AsyncFlushHandle handle = engine.register_async_flush([&](FlushResult res) {
				cb_called = true;
				cb_result = std::move(res);
			});
			REQUIRE(!handle.completed_immediately);

			REQUIRE(engine.shutdown(0U).ok());
			CHECK(cb_called);
			CHECK(!cb_result.completed);
			CHECK(cb_result.status.code == ErrorCode::PermanentFailure);
			CHECK(cb_result.permanent_failures_in_watermark == 1U);
		}

		// 5c. Ok when work completes cleanly during graceful shutdown(timeout_ms).
		{
			ScopedTempDir tmp("observe_async_flush_shutdown_ok");
			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool entered = false;
			bool release = false;

			auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
				[&](const HttpRequest &, const std::atomic<bool> &, std::size_t) -> HttpResponse {
					std::unique_lock<std::mutex> lock(gate_mutex);
					entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release; });
					return make_http_status(200);
				});

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 1U;
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());

			REQUIRE(engine.enqueue_event(make_event("a5200000000000000000000000000001", "finish"))
						.accepted());
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return entered; }));
			}

			std::atomic<bool> cb_called{false};
			std::mutex cb_mutex;
			FlushResult cb_result;
			const AsyncFlushHandle handle = engine.register_async_flush([&](FlushResult res) {
				{
					std::lock_guard<std::mutex> lock(cb_mutex);
					cb_result = std::move(res);
				}
				cb_called.store(true, std::memory_order_release);
			});
			REQUIRE(!handle.completed_immediately);

			std::thread unblocker([&]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(15));
				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					release = true;
				}
				gate_cv.notify_all();
			});

			REQUIRE(engine.shutdown(5000U).ok());
			unblocker.join();
			CHECK(cb_called.load(std::memory_order_acquire));
			std::lock_guard<std::mutex> lock(cb_mutex);
			CHECK(cb_result.completed);
			CHECK(cb_result.status.ok());
			CHECK(cb_result.permanent_failures_in_watermark == 0U);
		}
	}
}

TEST_CASE("outcomes wakeup callback fires outside locks and outcomes carry accurate drop and "
		  "diagnostic metadata") {
	// 1. Wakeup callback reenters drain_outcomes_with_overflow() and stats() without deadlocking
	//    across worker outcomes, synchronous QueueFull/ShuttingDown rejections, and shutdown clears
	//    the callback so no stale wakeup fires after shutdown.
	{
		ScopedTempDir tmp("observe_wakeup_reentrant");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool seq1_entered = false;
		bool release_seq1 = false;

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &req, const std::atomic<bool> &, std::size_t) -> HttpResponse {
				if (body_as_string(req.body).find("b1000000000000000000000000000001") !=
					std::string::npos) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					seq1_entered = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_seq1; });
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		config.max_queue_capacity = 2U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());

		std::mutex collected_mutex;
		std::vector<DeliveryOutcome> collected;
		std::atomic<int> wakeup_calls{0};
		engine.set_outcomes_available_callback([&]() {
			wakeup_calls.fetch_add(1, std::memory_order_relaxed);
			// Reenter engine locks from inside the wakeup callback (both producer and worker
			// paths).
			(void)engine.stats();
			(void)engine.pending_count();
			(void)engine.is_running();
			DrainedOutcomes drained = engine.drain_outcomes_with_overflow();
			std::lock_guard<std::mutex> lock(collected_mutex);
			for (DeliveryOutcome &item : drained.outcomes) {
				collected.push_back(std::move(item));
			}
		});

		REQUIRE(engine.start().ok());
		REQUIRE(engine.enqueue_event(make_event("b1000000000000000000000000000001", "in-flight"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(
				gate_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return seq1_entered; }));
		}
		// Fill the second slot while first is in-flight.
		REQUIRE(engine.enqueue_event(make_event("b1000000000000000000000000000002", "pending"))
					.accepted());

		// Third enqueue triggers synchronous QueueFull rejection; wakeup fires outside mutex_.
		LogRecord overflow_log;
		overflow_log.timestamp_seconds = 1767225600.0;
		overflow_log.level = SeverityLevel::Info;
		overflow_log.body = "queue full log";
		const EnqueueResult full_res = engine.enqueue_log(overflow_log);
		CHECK(!full_res.accepted());
		CHECK(full_res.status.code == ErrorCode::QueueFull);

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_seq1 = true;
		}
		gate_cv.notify_all();

		const FlushResult flush_res = engine.flush(2000U);
		CHECK(flush_res.completed);
		CHECK(flush_res.status.ok());

		bool saw_queue_full_drop = false;
		int acked_count = 0;
		{
			std::lock_guard<std::mutex> lock(collected_mutex);
			for (const DeliveryOutcome &outcome : collected) {
				if (outcome.kind == DeliveryOutcome::Kind::Acknowledged) {
					++acked_count;
					CHECK(!outcome.synchronous_rejection);
				} else if (outcome.kind == DeliveryOutcome::Kind::Dropped &&
						   outcome.error_code == ErrorCode::QueueFull) {
					saw_queue_full_drop = true;
					CHECK(outcome.synchronous_rejection);
					CHECK(outcome.discard_reason == DiscardReason::QueueOverflow);
					REQUIRE(outcome.dropped_categories.size() == 1U);
					CHECK(outcome.dropped_categories[0].category == TelemetryCategory::LogItem);
					CHECK(outcome.dropped_categories[0].quantity == 1U);
				}
			}
		}
		CHECK(saw_queue_full_drop);
		CHECK(acked_count == 2);
		CHECK(wakeup_calls.load(std::memory_order_relaxed) >= 3);

		REQUIRE(engine.shutdown(2000U).ok());
		const int wakeups_at_shutdown = wakeup_calls.load(std::memory_order_relaxed);

		// Post-shutdown enqueue emits ShuttingDown Dropped with synchronous_rejection == true,
		// and does NOT invoke the cleared wakeup callback.
		const EnqueueResult post_shutdown =
			engine.enqueue_event(make_event("b1000000000000000000000000000003", "after stop"));
		CHECK(post_shutdown.status.code == ErrorCode::ShuttingDown);
		CHECK(wakeup_calls.load(std::memory_order_relaxed) == wakeups_at_shutdown);

		const std::vector<DeliveryOutcome> after_stop = engine.drain_outcomes();
		REQUIRE(after_stop.size() == 1U);
		CHECK(after_stop[0].kind == DeliveryOutcome::Kind::Dropped);
		CHECK(after_stop[0].error_code == ErrorCode::ShuttingDown);
		CHECK(after_stop[0].synchronous_rejection);
	}

	// 2. Multi-category spool cap rejection emits both PermanentFailure and Dropped with exact
	//    SpoolOverflow discard_reason and per-category quantities.
	{
		ScopedTempDir tmp("observe_multicat_cap_reject");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 10U;
		config.flush_interval_ms = 60000U;
		config.max_spool_bytes = 256U; // Smaller than the multi-category batch envelope.
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_event(make_event("b2000000000000000000000000000001", "err1"))
					.accepted());
		REQUIRE(engine.enqueue_event(make_event("b2000000000000000000000000000002", "err2"))
					.accepted());
		for (int idx = 0; idx < 3; ++idx) {
			LogRecord log;
			log.timestamp_seconds = 1767225600.0;
			log.level = SeverityLevel::Info;
			log.body = "log item " + std::to_string(idx);
			REQUIRE(engine.enqueue_log(log).accepted());
		}
		MetricRecord metric;
		metric.timestamp_seconds = 1767225600.0;
		metric.name = "frame.ms";
		metric.kind = MetricKind::Gauge;
		metric.value = 16.5;
		REQUIRE(engine.enqueue_metric(metric).accepted());

		const FlushResult flush_res = engine.flush(2000U);
		CHECK(flush_res.completed);
		CHECK(flush_res.status.code == ErrorCode::PermanentFailure);
		CHECK(flush_res.permanent_failures_in_watermark == 6U);

		bool saw_perm = false;
		bool saw_dropped = false;
		for (const DeliveryOutcome &outcome : engine.drain_outcomes()) {
			if (outcome.kind == DeliveryOutcome::Kind::PermanentFailure &&
				outcome.error_code == ErrorCode::SizeLimitExceeded) {
				saw_perm = true;
				CHECK(outcome.event_ids.size() == 2U);
			}
			if (outcome.kind == DeliveryOutcome::Kind::Dropped &&
				outcome.error_code == ErrorCode::SizeLimitExceeded) {
				saw_dropped = true;
				CHECK(!outcome.synchronous_rejection);
				CHECK(outcome.discard_reason == DiscardReason::SpoolOverflow);
				uint64_t err_qty = 0U;
				uint64_t log_qty = 0U;
				uint64_t metric_qty = 0U;
				for (const CategoryCount &cat : outcome.dropped_categories) {
					if (cat.category == TelemetryCategory::Error) {
						err_qty += cat.quantity;
					} else if (cat.category == TelemetryCategory::LogItem) {
						log_qty += cat.quantity;
					} else if (cat.category == TelemetryCategory::MetricBucket) {
						metric_qty += cat.quantity;
					}
				}
				CHECK(err_qty == 2U);
				CHECK(log_qty == 3U);
				CHECK(metric_qty == 1U);
			}
		}
		CHECK(saw_perm);
		CHECK(saw_dropped);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 3. Spool eviction on multi-category batch carries SpoolOverflow and exact categories, and
	//    startup reconcile eviction invokes wakeup callback outside engine locks.
	{
		ScopedTempDir tmp("observe_multicat_spool_evict");
		// Compute exact size of a multi-category Standard batch envelope.
		TelemetryBatch std_batch;
		std_batch.sent_at_seconds = 1767225600.0;
		std_batch.priority = PriorityClass::Standard;
		std_batch.events.push_back(make_event("b3000000000000000000000000000001",
											  std::string(300, 's'), SeverityLevel::Info));
		LogRecord std_log;
		std_log.timestamp_seconds = 1767225600.0;
		std_log.level = SeverityLevel::Info;
		std_log.body = "evicted log";
		std_batch.logs.push_back(std_log);
		EncodeOptions enc_opts;
		enc_opts.sdk_name = std::string(get_sdk_name());
		enc_opts.sdk_version = std::string(get_sdk_version());
		auto [enc_status, std_encoded] = encode_batch(std_batch, enc_opts);
		REQUIRE(enc_status.ok());

		const std::vector<uint8_t> crash_bytes = make_encoded_event_bytes(
			"b3000000000000000000000000000002", std::string(300, 'c'), PriorityClass::Crash);
		const std::size_t one_slot_cap =
			std::max(std_encoded.bytes.size(), crash_bytes.size()) + 64U;

		// Pre-populate spool with the multi-category Standard entry and the higher-priority Crash
		// entry under a generous cap, then start engine with `one_slot_cap` so reconcile evicts the
		// Standard entry while wakeup callback reenters engine APIs!
		{
			SpoolStore seed_spool(SpoolConfig{
				.directory = tmp.path,
				.max_spool_bytes = one_slot_cap * 4U,
				.max_envelope_bytes = 1024U * 1024U,
			});
			REQUIRE(seed_spool.reconcile().status.ok());
			const std::vector<CategoryCount> std_cats = {
				CategoryCount{.category = TelemetryCategory::Error, .quantity = 1U},
				CategoryCount{.category = TelemetryCategory::LogItem, .quantity = 1U},
			};
			REQUIRE(seed_spool
						.persist(1U, PriorityClass::Standard, "b3000000000000000000000000000001",
								 std_encoded.bytes, std_cats)
						.status.ok());
			const std::vector<CategoryCount> crash_cats = {
				CategoryCount{.category = TelemetryCategory::Error, .quantity = 1U},
			};
			REQUIRE(seed_spool
						.persist(2U, PriorityClass::Crash, "b3000000000000000000000000000002",
								 crash_bytes, crash_cats)
						.status.ok());
		}

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.max_spool_bytes = one_slot_cap;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());

		std::mutex cb_mutex;
		std::vector<DeliveryOutcome> observed;
		engine.set_outcomes_available_callback([&]() {
			// Verify start() does not hold mutex_ while firing reconcile eviction wakeups.
			(void)engine.stats();
			(void)engine.is_running();
			DrainedOutcomes drained = engine.drain_outcomes_with_overflow();
			std::lock_guard<std::mutex> lock(cb_mutex);
			for (DeliveryOutcome &item : drained.outcomes) {
				observed.push_back(std::move(item));
			}
		});

		REQUIRE(engine.start().ok());
		const FlushResult flush_res = engine.flush(2000U);
		CHECK(flush_res.completed);
		CHECK(flush_res.status.ok());
		REQUIRE(engine.shutdown(2000U).ok());

		// Drain any remaining outcomes just in case.
		for (DeliveryOutcome &item : engine.drain_outcomes()) {
			std::lock_guard<std::mutex> lock(cb_mutex);
			observed.push_back(std::move(item));
		}

		bool saw_eviction_drop = false;
		for (const DeliveryOutcome &outcome : observed) {
			if (outcome.kind == DeliveryOutcome::Kind::Dropped &&
				outcome.discard_reason == DiscardReason::SpoolOverflow) {
				saw_eviction_drop = true;
				CHECK(!outcome.synchronous_rejection);
				uint64_t err_qty = 0U;
				uint64_t log_qty = 0U;
				for (const CategoryCount &cat : outcome.dropped_categories) {
					if (cat.category == TelemetryCategory::Error) {
						err_qty += cat.quantity;
					} else if (cat.category == TelemetryCategory::LogItem) {
						log_qty += cat.quantity;
					}
				}
				CHECK(err_qty == 1U);
				CHECK(log_qty == 1U);
			}
		}
		CHECK(saw_eviction_drop);
	}

	// 4. Diagnostic outcomes carry Warning diagnostic_level.
	{
		ScopedTempDir tmp("observe_diag_level");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.max_envelope_bytes = 32U; // Force standalone client report encoding failure.
		config.max_attachment_bytes = 16U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());
		engine.stats_tracker().record_discard(DiscardReason::SampleRate, TelemetryCategory::Error,
											  1U);
		const FlushResult flush_res = engine.flush(2000U);
		CHECK(flush_res.completed);

		bool saw_warning_diag = false;
		for (const DeliveryOutcome &outcome : engine.drain_outcomes()) {
			if (outcome.kind == DeliveryOutcome::Kind::Diagnostic) {
				saw_warning_diag = true;
				CHECK(outcome.diagnostic_level == SeverityLevel::Warning);
			}
		}
		CHECK(saw_warning_diag);
		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("outcome notification queue overflow tracks dropped_delivery_outcomes and per-drain "
		  "delta without affecting telemetry discards") {
	ScopedTempDir tmp("observe_stage1_overflow");
	auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
	ObserveConfig config = make_test_config(tmp.path);
	config.batch_size = 1U;
	config.max_queue_capacity = 64U;

	constexpr std::size_t kOutcomeCap = 4U;
	DeliveryEngineHooks hooks = make_fast_hooks();
	hooks.max_outcomes_override = kOutcomeCap;

	DeliveryEngine engine(config, fake_http, hooks);
	REQUIRE(engine.start().ok());
	CHECK(engine.stats().dropped_delivery_outcomes == 0U);

	const auto make_numbered_id = [](int index) -> std::string {
		char buffer[33];
		std::snprintf(buffer, sizeof(buffer), "c000000000000000000000000000%04x", index);
		return std::string(buffer);
	};

	// 1. Push exactly N outcomes -> 0 dropped, all N returned in FIFO order.
	for (int idx = 1; idx <= static_cast<int>(kOutcomeCap); ++idx) {
		REQUIRE(engine.enqueue_event(make_event(make_numbered_id(idx), "batch1")).accepted());
	}
	REQUIRE(engine.flush(2000U).status.ok());
	CHECK(engine.stats().dropped_delivery_outcomes == 0U);
	CHECK(engine.stats().permanent_failures == 0U);
	CHECK(!engine.stats_tracker().has_pending_discards());

	const DrainedOutcomes first_drain = engine.drain_outcomes_with_overflow();
	CHECK(first_drain.dropped_since_last_drain == 0U);
	REQUIRE(first_drain.outcomes.size() == kOutcomeCap);
	for (std::size_t idx = 0U; idx < kOutcomeCap; ++idx) {
		REQUIRE(first_drain.outcomes[idx].event_ids.size() == 1U);
		CHECK(first_drain.outcomes[idx].event_ids[0] ==
			  make_numbered_id(static_cast<int>(idx + 1U)));
	}

	// 2. Push N + K outcomes (4 + 6 = 10) without draining -> newest 4 kept in FIFO order,
	//    dropped_delivery_outcomes == 6, dropped_since_last_drain == 6, permanent_failures == 0,
	//    and no pending client report discards.
	constexpr int kOverflowCount = 6;
	constexpr int kBurst1Total = static_cast<int>(kOutcomeCap) + kOverflowCount;
	for (int idx = 1; idx <= kBurst1Total; ++idx) {
		REQUIRE(engine.enqueue_event(make_event(make_numbered_id(100 + idx), "burst1")).accepted());
	}
	REQUIRE(engine.flush(2000U).status.ok());
	CHECK(engine.stats().dropped_delivery_outcomes == static_cast<uint64_t>(kOverflowCount));
	CHECK(engine.stats().permanent_failures == 0U);
	CHECK(!engine.stats_tracker().has_pending_discards());

	const DrainedOutcomes burst1_drain = engine.drain_outcomes_with_overflow();
	CHECK(burst1_drain.dropped_since_last_drain == static_cast<uint64_t>(kOverflowCount));
	REQUIRE(burst1_drain.outcomes.size() == kOutcomeCap);
	for (std::size_t idx = 0U; idx < kOutcomeCap; ++idx) {
		REQUIRE(burst1_drain.outcomes[idx].event_ids.size() == 1U);
		CHECK(burst1_drain.outcomes[idx].event_ids[0] ==
			  make_numbered_id(100 + kOverflowCount + static_cast<int>(idx + 1U)));
	}

	// 3. Subsequent idle drain resets delta to 0 while cumulative stat persists.
	const DrainedOutcomes idle_drain = engine.drain_outcomes_with_overflow();
	CHECK(idle_drain.outcomes.empty());
	CHECK(idle_drain.dropped_since_last_drain == 0U);
	CHECK(engine.stats().dropped_delivery_outcomes == static_cast<uint64_t>(kOverflowCount));

	// 4. Repeated burst (4 + 3 = 7) adds cleanly to cumulative stat and reports per-drain delta 3.
	constexpr int kOverflowCount2 = 3;
	for (int idx = 1; idx <= static_cast<int>(kOutcomeCap) + kOverflowCount2; ++idx) {
		REQUIRE(engine.enqueue_event(make_event(make_numbered_id(200 + idx), "burst2")).accepted());
	}
	REQUIRE(engine.flush(2000U).status.ok());
	CHECK(engine.stats().dropped_delivery_outcomes ==
		  static_cast<uint64_t>(kOverflowCount + kOverflowCount2));
	CHECK(engine.stats().permanent_failures == 0U);
	CHECK(!engine.stats_tracker().has_pending_discards());

	const DrainedOutcomes burst2_drain = engine.drain_outcomes_with_overflow();
	CHECK(burst2_drain.dropped_since_last_drain == static_cast<uint64_t>(kOverflowCount2));
	REQUIRE(burst2_drain.outcomes.size() == kOutcomeCap);
	for (std::size_t idx = 0U; idx < kOutcomeCap; ++idx) {
		REQUIRE(burst2_drain.outcomes[idx].event_ids.size() == 1U);
		CHECK(burst2_drain.outcomes[idx].event_ids[0] ==
			  make_numbered_id(200 + kOverflowCount2 + static_cast<int>(idx + 1U)));
	}

	// 5. Cumulative dropped_delivery_outcomes persists across shutdown; fresh engine starts at 0.
	REQUIRE(engine.shutdown(2000U).ok());
	CHECK(engine.stats().dropped_delivery_outcomes ==
		  static_cast<uint64_t>(kOverflowCount + kOverflowCount2));

	DeliveryEngine fresh_engine(config, fake_http, hooks);
	CHECK(fresh_engine.stats().dropped_delivery_outcomes == 0U);
}

TEST_CASE("concurrent outcome push and drain_outcomes_with_overflow accounting stress") {
	ScopedTempDir tmp("observe_stage1_overflow_stress");
	auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
	ObserveConfig config = make_test_config(tmp.path);
	config.batch_size = 1U;
	config.max_queue_capacity = 32U;

	DeliveryEngineHooks hooks = make_fast_hooks();
	hooks.max_outcomes_override = 8U;

	DeliveryEngine engine(config, fake_http, hooks);

	std::atomic<uint64_t> wakeup_count{0U};
	engine.set_outcomes_available_callback([&]() {
		wakeup_count.fetch_add(1U, std::memory_order_relaxed);
		(void)engine.stats();
	});

	REQUIRE(engine.start().ok());

	std::atomic<bool> producers_done{false};
	std::atomic<uint64_t> total_drained{0U};
	std::atomic<uint64_t> total_dropped_deltas{0U};
	std::atomic<uint64_t> accepted_events{0U};
	std::atomic<uint64_t> queue_full_rejects{0U};

	std::vector<std::thread> consumers;
	for (int idx = 0; idx < 2; ++idx) {
		consumers.emplace_back([&]() {
			while (!producers_done.load(std::memory_order_acquire)) {
				const DrainedOutcomes drained = engine.drain_outcomes_with_overflow();
				total_drained.fetch_add(drained.outcomes.size(), std::memory_order_relaxed);
				total_dropped_deltas.fetch_add(drained.dropped_since_last_drain,
											   std::memory_order_relaxed);
				std::this_thread::yield();
			}
		});
	}

	std::vector<std::thread> producers;
	for (int thread_idx = 0; thread_idx < 3; ++thread_idx) {
		producers.emplace_back([&, thread_idx]() {
			for (int item = 0; item < 40; ++item) {
				char id_buf[33];
				std::snprintf(id_buf, sizeof(id_buf), "d%02x0000000000000000000000000%04x",
							  thread_idx, item);
				const EnqueueResult res =
					engine.enqueue_event(make_event(id_buf, "concurrent outcome stress"));
				if (res.accepted()) {
					accepted_events.fetch_add(1U, std::memory_order_relaxed);
				} else if (res.status.code == ErrorCode::QueueFull) {
					queue_full_rejects.fetch_add(1U, std::memory_order_relaxed);
				}
			}
		});
	}

	for (std::thread &producer : producers) {
		producer.join();
	}
	REQUIRE(engine.flush(5000U).status.ok());
	producers_done.store(true, std::memory_order_release);
	for (std::thread &consumer : consumers) {
		consumer.join();
	}

	const DrainedOutcomes final_drain = engine.drain_outcomes_with_overflow();
	total_drained.fetch_add(final_drain.outcomes.size(), std::memory_order_relaxed);
	total_dropped_deltas.fetch_add(final_drain.dropped_since_last_drain, std::memory_order_relaxed);

	const DeliveryStats final_stats = engine.stats();
	CHECK(total_dropped_deltas.load(std::memory_order_relaxed) ==
		  final_stats.dropped_delivery_outcomes);
	CHECK(total_drained.load(std::memory_order_relaxed) +
			  total_dropped_deltas.load(std::memory_order_relaxed) ==
		  accepted_events.load(std::memory_order_relaxed) +
			  queue_full_rejects.load(std::memory_order_relaxed));
	CHECK(final_stats.permanent_failures == 0U);
	CHECK(wakeup_count.load(std::memory_order_relaxed) ==
		  accepted_events.load(std::memory_order_relaxed) +
			  queue_full_rejects.load(std::memory_order_relaxed));
	REQUIRE(engine.shutdown(2000U).ok());
}

TEST_CASE("deterministic pre-shutdown committed-on-disk, rollback, eviction, and shutdown-time "
		  "failure status invariants") {
	const auto wait_until_not_running = [](const DeliveryEngine &engine) -> bool {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (engine.is_running()) {
			if (std::chrono::steady_clock::now() >= deadline) {
				return false;
			}
			std::this_thread::yield();
		}
		return true;
	};

	const auto make_standard_attached_event = [](const std::string &event_id,
												 const std::string &message) {
		EventRecord event = make_event(event_id, message, SeverityLevel::Info, false);
		AttachmentRecord attachment;
		attachment.filename = "payload.bin";
		attachment.content_type = "application/octet-stream";
		attachment.bytes.assign(256U, static_cast<uint8_t>(0x42U));
		event.attachments.push_back(std::move(attachment));
		return event;
	};

	const auto measure_encoded_size = [](const EventRecord &event) -> std::size_t {
		TelemetryBatch batch;
		batch.sent_at_seconds = 1767225600.0;
		batch.priority = PriorityClass::Standard;
		batch.events.push_back(event);
		EncodeOptions opts;
		opts.sdk_name = std::string(observe::core::get_sdk_name());
		opts.sdk_version = std::string(observe::core::get_sdk_version());
		auto [status, encoded] = encode_batch(batch, opts);
		REQUIRE(status.ok());
		return encoded.bytes.size();
	};

	// 1. Pre-shutdown committed-on-disk post-rename sync failure paused after live leaf publication
	//    and before worker_main() reacquires mutex_: concurrent and repeated shutdown(2000) MUST
	//    deterministically return Ok, preserve single ownership, and replay once on restart.
	{
		ScopedTempDir tmp("observe_issue23_committed_interleave");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			std::atomic<bool> inject_sync_fail{true};
			std::mutex hook_mutex;
			std::condition_variable hook_cv;
			bool leaf_published = false;
			bool release_worker = false;

			auto hooks = make_fast_hooks();
			hooks.spool_write_override = [&](const std::filesystem::path &target_path,
											 std::span<const uint8_t> bytes) -> Status {
				const Status write_status = atomic_write_file(target_path, bytes);
				if (!write_status.ok()) {
					return write_status;
				}
				if (inject_sync_fail.load(std::memory_order_acquire)) {
					return Status::failure(ErrorCode::IoError,
										   "simulated post-rename dir fsync failure");
				}
				return Status::success();
			};
			hooks.spool_rollback_unlink_override = [](const std::filesystem::path &) -> bool {
				return false;
			};
			hooks.after_live_leaf_publish_hook = [&]() {
				std::unique_lock<std::mutex> lock(hook_mutex);
				leaf_published = true;
				hook_cv.notify_all();
				hook_cv.wait(lock, [&]() { return release_worker; });
			};

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 1U;
			DeliveryEngine engine1(config, fake_http, hooks);
			REQUIRE(engine1.start().ok());
			engine1.stats_tracker().record_discard(DiscardReason::SampleRate,
												   TelemetryCategory::LogItem, 3U);
			REQUIRE(engine1
						.enqueue_event(
							make_event("85000000000000000000000000000001", "committed interleave"))
						.accepted());

			{
				std::unique_lock<std::mutex> lock(hook_mutex);
				REQUIRE(hook_cv.wait_for(lock, std::chrono::seconds(5),
										 [&]() { return leaf_published; }));
			}

			// Worker is deterministically parked between publish_live_leaf_completion() and
			// worker_main() lock reacquisition: flush() must already see terminal PermanentFailure.
			const FlushResult flush1 = engine1.flush(5000U);
			CHECK(flush1.completed);
			CHECK(flush1.status.code == ErrorCode::PermanentFailure);
			CHECK(flush1.permanent_failures_in_watermark == 1U);
			CHECK(fake_http->requests().empty());
			CHECK(engine1.stats().spooled == 1U);
			CHECK(engine1.stats().permanent_failures == 1U);
			CHECK(!engine1.stats_tracker().has_pending_discards());

			bool saw_permanent_io = false;
			bool saw_dropped = false;
			for (const DeliveryOutcome &outcome : engine1.drain_outcomes()) {
				if (outcome.kind == DeliveryOutcome::Kind::PermanentFailure &&
					outcome.error_code == ErrorCode::IoError) {
					saw_permanent_io = true;
					CHECK(outcome.dropped_categories.empty());
				}
				if (outcome.kind == DeliveryOutcome::Kind::Dropped) {
					saw_dropped = true;
				}
			}
			CHECK(saw_permanent_io);
			CHECK(!saw_dropped);

			// Clear fault injection and transition state_ to ShuttingDown BEFORE releasing worker.
			inject_sync_fail.store(false, std::memory_order_release);
			Status shutdown_status_a;
			Status shutdown_status_b;
			std::thread shutdown_thread_a([&]() { shutdown_status_a = engine1.shutdown(2000U); });
			REQUIRE(wait_until_not_running(engine1));
			std::thread shutdown_thread_b([&]() { shutdown_status_b = engine1.shutdown(2000U); });

			{
				std::lock_guard<std::mutex> lock(hook_mutex);
				release_worker = true;
			}
			hook_cv.notify_all();

			shutdown_thread_a.join();
			shutdown_thread_b.join();
			CHECK(shutdown_status_a.ok());
			CHECK(shutdown_status_b.ok());
			CHECK(engine1.shutdown(2000U).ok());
			CHECK(fake_http->requests().empty());
			CHECK(!engine1.stats_tracker().has_pending_discards());
		}

		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());
			REQUIRE(engine2.flush(5000U).status.ok());
			REQUIRE(replay_http->requests().size() == 1U);
			const std::string body = body_as_string(replay_http->requests()[0].body);
			CHECK(body.find("85000000000000000000000000000001") != std::string::npos);
			CHECK(
				body.find("\"reason\":\"sample_rate\",\"category\":\"log_item\",\"quantity\":3") !=
				std::string::npos);
			CHECK(engine2.stats().acknowledged == 1U);
			CHECK(engine2.stats().client_reports_sent == 1U);
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}

	// 2. Pre-shutdown rollback-succeeded sync failure (committed_on_disk == false) paused in the
	//    exact same window: file is unlinked, discards are restored once, shutdown(2000) returns
	//    Ok, and restart finds 0 files.
	{
		ScopedTempDir tmp("observe_issue23_rollback_interleave");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			std::atomic<bool> inject_sync_fail{true};
			std::mutex hook_mutex;
			std::condition_variable hook_cv;
			bool leaf_published = false;
			bool release_worker = false;

			auto hooks = make_fast_hooks();
			hooks.spool_write_override = [&](const std::filesystem::path &target_path,
											 std::span<const uint8_t> bytes) -> Status {
				const Status write_status = atomic_write_file(target_path, bytes);
				if (!write_status.ok()) {
					return write_status;
				}
				if (inject_sync_fail.load(std::memory_order_acquire)) {
					return Status::failure(ErrorCode::IoError,
										   "simulated rollbackable post-rename dir fsync failure");
				}
				return Status::success();
			};
			hooks.after_live_leaf_publish_hook = [&]() {
				std::unique_lock<std::mutex> lock(hook_mutex);
				leaf_published = true;
				hook_cv.notify_all();
				hook_cv.wait(lock, [&]() { return release_worker; });
			};

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 1U;
			DeliveryEngine engine1(config, fake_http, hooks);
			REQUIRE(engine1.start().ok());
			engine1.stats_tracker().record_discard(DiscardReason::SampleRate,
												   TelemetryCategory::LogItem, 4U);
			REQUIRE(engine1
						.enqueue_event(
							make_event("85000000000000000000000000000002", "rollback interleave"))
						.accepted());

			{
				std::unique_lock<std::mutex> lock(hook_mutex);
				REQUIRE(hook_cv.wait_for(lock, std::chrono::seconds(5),
										 [&]() { return leaf_published; }));
			}

			CHECK(fake_http->requests().empty());
			CHECK(engine1.stats().spooled == 0U);
			CHECK(engine1.stats().permanent_failures == 1U);
			CHECK(engine1.stats_tracker().has_pending_discards());

			inject_sync_fail.store(false, std::memory_order_release);
			Status shutdown_status;
			std::thread shutdown_thread([&]() { shutdown_status = engine1.shutdown(2000U); });
			REQUIRE(wait_until_not_running(engine1));

			{
				std::lock_guard<std::mutex> lock(hook_mutex);
				release_worker = true;
			}
			hook_cv.notify_all();

			shutdown_thread.join();
			CHECK(shutdown_status.ok());
			CHECK(engine1.shutdown(2000U).ok());
			REQUIRE(fake_http->requests().size() == 1U);
			const std::string report_body = body_as_string(fake_http->requests()[0].body);
			CHECK(report_body.find("85000000000000000000000000000002") == std::string::npos);
			CHECK(report_body.find(
					  "\"reason\":\"sample_rate\",\"category\":\"log_item\",\"quantity\":4") !=
				  std::string::npos);
			CHECK(report_body.find(
					  "\"reason\":\"cache_overflow\",\"category\":\"error\",\"quantity\":1") !=
				  std::string::npos);
		}

		{
			auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine2(config, replay_http, make_fast_hooks());
			REQUIRE(engine2.start().ok());
			REQUIRE(engine2.flush(5000U).status.ok());
			CHECK(replay_http->requests().empty());
			CHECK(engine2.stats().recovered == 0U);
			REQUIRE(engine2.shutdown(2000U).ok());
		}
	}

	// 3. Pre-shutdown spool eviction (while state_ == Running) MUST NOT poison shutdown() when
	//    shutdown(0) cancels the subsequent HTTP attempt OR when shutdown(2000) starts during HTTP.
	{
		const EventRecord ev1 =
			make_standard_attached_event("85000000000000000000000000000011", "evict one");
		const EventRecord ev2 =
			make_standard_attached_event("85000000000000000000000000000012", "evict two");
		const std::size_t one_size = measure_encoded_size(ev1);
		REQUIRE(one_size == measure_encoded_size(ev2));
		const std::size_t spool_cap = one_size + 32U;
		REQUIRE(spool_cap < one_size * 2U);

		// 3a. Pre-shutdown eviction followed by shutdown(0) cancelling in-flight HTTP.
		{
			ScopedTempDir tmp("observe_issue23_preshutdown_evict_cancel");
			{
				std::atomic<bool> inject_sync_fail{true};
				std::mutex gate_mutex;
				std::condition_variable gate_cv;
				bool http_entered = false;
				bool release_http = false;

				auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
					[&](const HttpRequest &, const std::atomic<bool> &cancel,
						std::size_t) -> HttpResponse {
						std::unique_lock<std::mutex> lock(gate_mutex);
						http_entered = true;
						gate_cv.notify_all();
						gate_cv.wait(lock, [&]() { return release_http; });
						if (cancel.load(std::memory_order_acquire)) {
							return make_http_cancelled();
						}
						return make_http_status(200);
					});

				auto hooks = make_fast_hooks();
				hooks.spool_write_override = [&](const std::filesystem::path &target_path,
												 std::span<const uint8_t> bytes) -> Status {
					const Status write_status = atomic_write_file(target_path, bytes);
					if (!write_status.ok()) {
						return write_status;
					}
					if (inject_sync_fail.load(std::memory_order_acquire)) {
						return Status::failure(ErrorCode::IoError,
											   "pin first entry on disk via sync error");
					}
					return Status::success();
				};
				hooks.spool_rollback_unlink_override = [](const std::filesystem::path &) -> bool {
					return false;
				};

				ObserveConfig config = make_test_config(tmp.path);
				config.batch_size = 1U;
				config.max_spool_bytes = spool_cap;
				DeliveryEngine engine1(config, fake_http, hooks);
				REQUIRE(engine1.start().ok());

				REQUIRE(engine1.enqueue_event(ev1).accepted());
				const FlushResult f1 = engine1.flush(5000U);
				REQUIRE(f1.completed);
				REQUIRE(f1.status.code == ErrorCode::PermanentFailure);

				inject_sync_fail.store(false, std::memory_order_release);
				REQUIRE(engine1.enqueue_event(ev2).accepted());
				{
					std::unique_lock<std::mutex> lock(gate_mutex);
					REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(5),
											 [&]() { return http_entered; }));
				}
				// ev2 already evicted ev1 while state_ == Running; now cancel via shutdown(0).
				CHECK(engine1.stats().evicted_spool >= 1U);

				Status shutdown_status;
				std::thread shutdown_thread([&]() { shutdown_status = engine1.shutdown(0U); });
				REQUIRE(wait_until_not_running(engine1));

				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					release_http = true;
				}
				gate_cv.notify_all();

				shutdown_thread.join();
				CHECK(shutdown_status.ok());
				CHECK(engine1.shutdown(0U).ok());
			}

			// Surviving ev2 remains on disk and replays once on restart.
			{
				auto replay_http = std::make_shared<FakeHttpTransportAdapter>();
				ObserveConfig config = make_test_config(tmp.path);
				config.max_spool_bytes = spool_cap;
				DeliveryEngine engine2(config, replay_http, make_fast_hooks());
				REQUIRE(engine2.start().ok());
				REQUIRE(engine2.flush(5000U).status.ok());
				REQUIRE(replay_http->requests().size() >= 1U);
				CHECK(body_as_string(replay_http->requests()[0].body).find(ev2.event_id) !=
					  std::string::npos);
				REQUIRE(engine2.shutdown(2000U).ok());
			}
		}

		// 3b. Pre-shutdown eviction followed by shutdown(2000) while HTTP is still in-flight.
		{
			ScopedTempDir tmp("observe_issue23_preshutdown_evict_drain");
			std::atomic<bool> inject_sync_fail{true};
			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool http_entered = false;
			bool release_http = false;

			auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
				[&](const HttpRequest &request, const std::atomic<bool> &,
					std::size_t) -> HttpResponse {
					if (body_as_string(request.body).find(ev2.event_id) != std::string::npos) {
						std::unique_lock<std::mutex> lock(gate_mutex);
						http_entered = true;
						gate_cv.notify_all();
						gate_cv.wait(lock, [&]() { return release_http; });
					}
					return make_http_status(200);
				});

			auto hooks = make_fast_hooks();
			hooks.spool_write_override = [&](const std::filesystem::path &target_path,
											 std::span<const uint8_t> bytes) -> Status {
				const Status write_status = atomic_write_file(target_path, bytes);
				if (!write_status.ok()) {
					return write_status;
				}
				if (inject_sync_fail.load(std::memory_order_acquire)) {
					return Status::failure(ErrorCode::IoError,
										   "pin first entry on disk via sync error");
				}
				return Status::success();
			};
			hooks.spool_rollback_unlink_override = [](const std::filesystem::path &) -> bool {
				return false;
			};

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 1U;
			config.max_spool_bytes = spool_cap;
			DeliveryEngine engine(config, fake_http, hooks);
			REQUIRE(engine.start().ok());

			REQUIRE(engine.enqueue_event(ev1).accepted());
			REQUIRE(engine.flush(5000U).status.code == ErrorCode::PermanentFailure);

			inject_sync_fail.store(false, std::memory_order_release);
			REQUIRE(engine.enqueue_event(ev2).accepted());
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::seconds(5),
										 [&]() { return http_entered; }));
			}

			Status shutdown_status;
			std::thread shutdown_thread([&]() { shutdown_status = engine.shutdown(2000U); });
			REQUIRE(wait_until_not_running(engine));

			{
				std::lock_guard<std::mutex> lock(gate_mutex);
				release_http = true;
			}
			gate_cv.notify_all();

			shutdown_thread.join();
			CHECK(shutdown_status.ok());
			CHECK(engine.shutdown(2000U).ok());
		}
	}

	// 4. True shutdown-time uncommitted persistence failure (IoError and SizeLimitExceeded) and
	//    true shutdown-time spool eviction MUST still return deterministic non-OK status to
	//    concurrent and repeated shutdown() callers.
	{
		// 4a. Uncommitted IoError during shutdown(0).
		{
			ScopedTempDir tmp("observe_issue23_shutdown_uncommitted_io");
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			auto hooks = make_fast_hooks();
			hooks.before_spool_persist_hook = [](uint64_t, bool) -> Status {
				return Status::failure(ErrorCode::IoError, "shutdown uncommitted io error");
			};

			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 10U;
			config.flush_interval_ms = 60000U;
			DeliveryEngine engine(config, fake_http, hooks);
			REQUIRE(engine.start().ok());
			REQUIRE(
				engine
					.enqueue_event(make_event("85000000000000000000000000000031", "uncommitted io"))
					.accepted());

			Status status_a;
			Status status_b;
			std::thread t1([&]() { status_a = engine.shutdown(0U); });
			std::thread t2([&]() { status_b = engine.shutdown(0U); });
			t1.join();
			t2.join();
			CHECK(status_a.code == ErrorCode::IoError);
			CHECK(status_b.code == ErrorCode::IoError);
			CHECK(engine.shutdown(0U).code == ErrorCode::IoError);
			CHECK(fake_http->requests().empty());
		}

		// 4b. Uncommitted wire-encode SizeLimitExceeded during shutdown(0).
		{
			ScopedTempDir tmp("observe_issue23_shutdown_encode_limit");
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 10U;
			config.flush_interval_ms = 60000U;
			config.max_envelope_bytes = 256U;
			config.max_attachment_bytes = 256U;
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());
			REQUIRE(engine
						.enqueue_event(
							make_event("85000000000000000000000000000032", std::string(1024U, 'x')))
						.accepted());

			const Status shutdown_status = engine.shutdown(0U);
			CHECK(shutdown_status.code == ErrorCode::SizeLimitExceeded);
			CHECK(engine.shutdown(0U).code == ErrorCode::SizeLimitExceeded);
			CHECK(fake_http->requests().empty());
		}

		// 4c. True shutdown-time spool eviction returns SizeLimitExceeded to concurrent callers.
		{
			const EventRecord ev1 =
				make_standard_attached_event("85000000000000000000000000000033", "shutdown one");
			const EventRecord ev2 =
				make_standard_attached_event("85000000000000000000000000000034", "shutdown two");
			const std::size_t one_size = measure_encoded_size(ev1);
			REQUIRE(one_size == measure_encoded_size(ev2));
			const std::size_t spool_cap = one_size + 32U;

			ScopedTempDir tmp("observe_issue23_shutdown_evict");
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 10U;
			config.flush_interval_ms = 60000U;
			config.max_spool_bytes = spool_cap;
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());
			REQUIRE(engine.enqueue_event(ev1).accepted());
			REQUIRE(engine.enqueue_event(ev2).accepted());

			Status status_a;
			Status status_b;
			std::thread t1([&]() { status_a = engine.shutdown(0U); });
			std::thread t2([&]() { status_b = engine.shutdown(0U); });
			t1.join();
			t2.join();
			CHECK(status_a.code == ErrorCode::SizeLimitExceeded);
			CHECK(status_b.code == ErrorCode::SizeLimitExceeded);
			CHECK(engine.shutdown(0U).code == ErrorCode::SizeLimitExceeded);
			CHECK(fake_http->requests().empty());
		}
	}
}

namespace {

struct DecodedRequestItem {
	std::string type;
	std::string header_json;
	std::string payload;
	std::size_t item_count = 0U;
};

struct DecodedRequestEnvelope {
	std::string header_json;
	std::vector<DecodedRequestItem> items;
};

std::string find_json_string_value(std::string_view json, std::string_view key,
								   std::size_t start_pos = 0U,
								   std::size_t *next_pos_out = nullptr) {
	const std::string needle = "\"" + std::string(key) + "\":\"";
	const std::size_t found = json.find(needle, start_pos);
	if (found == std::string_view::npos) {
		if (next_pos_out != nullptr) {
			*next_pos_out = std::string_view::npos;
		}
		return {};
	}
	const std::size_t value_start = found + needle.size();
	const std::size_t value_end = json.find('"', value_start);
	if (value_end == std::string_view::npos) {
		if (next_pos_out != nullptr) {
			*next_pos_out = std::string_view::npos;
		}
		return {};
	}
	if (next_pos_out != nullptr) {
		*next_pos_out = value_end + 1U;
	}
	return std::string(json.substr(value_start, value_end - value_start));
}

std::size_t find_json_uint_value(std::string_view json, std::string_view key) {
	const std::string needle = "\"" + std::string(key) + "\":";
	const std::size_t found = json.find(needle);
	if (found == std::string_view::npos) {
		return 0U;
	}
	const std::size_t start = found + needle.size();
	std::size_t end = start;
	while (end < json.size() && json[end] >= '0' && json[end] <= '9') {
		++end;
	}
	std::size_t value = 0U;
	const auto [ptr, ec] = std::from_chars(json.data() + start, json.data() + end, value);
	if (ec != std::errc{} || ptr != json.data() + end) {
		return 0U;
	}
	return value;
}

DecodedRequestEnvelope decode_request_envelope(const std::vector<uint8_t> &bytes) {
	DecodedRequestEnvelope decoded;
	const std::string_view view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
	const std::size_t header_end = view.find('\n');
	REQUIRE(header_end != std::string_view::npos);
	decoded.header_json = std::string(view.substr(0U, header_end));

	std::size_t pos = header_end + 1U;
	while (pos < view.size()) {
		if (view[pos] == '\n') {
			++pos;
			continue;
		}
		const std::size_t item_header_end = view.find('\n', pos);
		REQUIRE(item_header_end != std::string_view::npos);
		const std::string_view item_header = view.substr(pos, item_header_end - pos);
		pos = item_header_end + 1U;

		const std::size_t payload_length = find_json_uint_value(item_header, "length");
		REQUIRE(pos + payload_length <= view.size());
		DecodedRequestItem item;
		item.type = find_json_string_value(item_header, "type");
		item.header_json = std::string(item_header);
		item.item_count = find_json_uint_value(item_header, "item_count");
		item.payload = std::string(view.substr(pos, payload_length));
		pos += payload_length;
		if (pos < view.size() && view[pos] == '\n') {
			++pos;
		}
		decoded.items.push_back(std::move(item));
	}
	return decoded;
}

std::vector<std::string> decode_record_labels_in_order(const std::vector<HttpRequest> &requests) {
	std::vector<std::string> labels;
	for (const HttpRequest &request : requests) {
		const DecodedRequestEnvelope envelope = decode_request_envelope(request.body);
		for (const DecodedRequestItem &item : envelope.items) {
			if (item.type == "log") {
				std::size_t cursor = 0U;
				while (cursor != std::string_view::npos) {
					std::size_t next_pos = std::string_view::npos;
					const std::string body =
						find_json_string_value(item.payload, "body", cursor, &next_pos);
					if (next_pos == std::string_view::npos) {
						break;
					}
					labels.push_back("log:" + body);
					cursor = next_pos;
				}
			} else if (item.type == "event") {
				labels.push_back("event:" + find_json_string_value(item.payload, "message"));
			} else if (item.type == "trace_metric") {
				std::size_t cursor = 0U;
				while (cursor != std::string_view::npos) {
					std::size_t next_pos = std::string_view::npos;
					const std::string name =
						find_json_string_value(item.payload, "name", cursor, &next_pos);
					if (next_pos == std::string_view::npos) {
						break;
					}
					labels.push_back("metric:" + name);
					cursor = next_pos;
				}
			} else if (item.type == "attachment") {
				labels.push_back("attachment:" +
								 find_json_string_value(item.header_json, "filename"));
			}
		}
	}
	return labels;
}

LogRecord make_test_log(std::string body, std::string trace_id = {}) {
	LogRecord log;
	log.timestamp_seconds = 1767225600.0;
	log.level = SeverityLevel::Info;
	log.body = std::move(body);
	log.trace_id = std::move(trace_id);
	return log;
}

MetricRecord make_test_metric(std::string name, double value = 1.0, std::string trace_id = {}) {
	MetricRecord metric;
	metric.timestamp_seconds = 1767225600.0;
	metric.kind = MetricKind::Counter;
	metric.name = std::move(name);
	metric.value = value;
	metric.trace_id = std::move(trace_id);
	return metric;
}

} // namespace

TEST_CASE("mixed telemetry preserves FIFO admission order across all batch triggers while "
		  "batching adjacent logs and metrics") {
	const std::vector<std::string> expected_abcd = {
		"log:A",
		"event:B",
		"metric:C",
		"log:D",
	};

	auto enqueue_abcd = [](DeliveryEngine &engine) {
		REQUIRE(
			engine.enqueue_log(make_test_log("A", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")).accepted());
		EventRecord event_b = make_event("11111111111111111111111111111111", "B");
		event_b.trace_id = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
		REQUIRE(engine.enqueue_event(std::move(event_b)).accepted());
		REQUIRE(
			engine.enqueue_metric(make_test_metric("C", 3.0, "cccccccccccccccccccccccccccccccc"))
				.accepted());
		REQUIRE(
			engine.enqueue_log(make_test_log("D", "dddddddddddddddddddddddddddddddd")).accepted());
	};

	// 1. Size trigger (long flush_interval_ms proves no extra interval wait per run).
	{
		ScopedTempDir tmp("observe_fifo_size_trigger");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 4U;
		config.flush_interval_ms = 60000U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		enqueue_abcd(engine);
		REQUIRE(fake_http->wait_for_request_count(1U, 2000U));
		REQUIRE(engine.flush(2000U).status.ok());

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 1U);
		CHECK(decode_record_labels_in_order(requests) == expected_abcd);
		const DecodedRequestEnvelope env = decode_request_envelope(requests[0].body);
		REQUIRE(env.items.size() == 4U);
		CHECK(env.items[0].type == "log");
		CHECK(env.items[0].payload.find("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") != std::string::npos);
		CHECK(env.items[1].type == "event");
		CHECK(env.items[1].payload.find("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb") != std::string::npos);
		CHECK(env.items[2].type == "trace_metric");
		CHECK(env.items[2].payload.find("cccccccccccccccccccccccccccccccc") != std::string::npos);
		CHECK(env.items[3].type == "log");
		CHECK(env.items[3].payload.find("dddddddddddddddddddddddddddddddd") != std::string::npos);

		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Interval trigger (single interval dispatches mixed batch without per-run delay).
	{
		ScopedTempDir tmp("observe_fifo_interval_trigger");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 64U;
		config.flush_interval_ms = 25U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		enqueue_abcd(engine);
		REQUIRE(fake_http->wait_for_request_count(1U, 2000U));
		REQUIRE(engine.flush(2000U).status.ok());

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 1U);
		CHECK(decode_record_labels_in_order(requests) == expected_abcd);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 3. Explicit flush trigger (also verifies adjacent logs & adjacent metrics batch together).
	{
		ScopedTempDir tmp("observe_fifo_flush_trigger");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 64U;
		config.flush_interval_ms = 60000U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_log(make_test_log("A1")).accepted());
		REQUIRE(engine.enqueue_log(make_test_log("A2")).accepted());
		REQUIRE(
			engine.enqueue_event(make_event("22222222222222222222222222222222", "B")).accepted());
		REQUIRE(engine.enqueue_metric(make_test_metric("C1", 1.0)).accepted());
		REQUIRE(engine.enqueue_metric(make_test_metric("C2", 2.0)).accepted());
		REQUIRE(engine.enqueue_log(make_test_log("D")).accepted());

		const FlushResult flush_result = engine.flush(2000U);
		REQUIRE(flush_result.status.ok());
		CHECK(flush_result.completed);

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 1U);
		const DecodedRequestEnvelope env = decode_request_envelope(requests[0].body);
		REQUIRE(env.items.size() == 4U);
		CHECK(env.items[0].type == "log");
		CHECK(env.items[0].item_count == 2U);
		CHECK(env.items[1].type == "event");
		CHECK(env.items[2].type == "trace_metric");
		CHECK(env.items[2].item_count == 2U);
		CHECK(env.items[3].type == "log");
		CHECK(env.items[3].item_count == 1U);
		CHECK(decode_record_labels_in_order(requests) ==
			  std::vector<std::string>{"log:A1", "log:A2", "event:B", "metric:C1", "metric:C2",
									   "log:D"});
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 4. Background trigger.
	{
		ScopedTempDir tmp("observe_fifo_background_trigger");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 64U;
		config.flush_interval_ms = 60000U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		enqueue_abcd(engine);
		engine.notify_background();
		REQUIRE(fake_http->wait_for_request_count(1U, 2000U));
		REQUIRE(engine.flush(2000U).status.ok());

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 1U);
		CHECK(decode_record_labels_in_order(requests) == expected_abcd);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 5. Shutdown trigger (graceful shutdown delivery + zero-timeout persist & restart replay).
	{
		ScopedTempDir tmp("observe_fifo_shutdown_trigger");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 64U;
		config.flush_interval_ms = 60000U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		enqueue_abcd(engine);
		REQUIRE(engine.shutdown(2000U).ok());

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 1U);
		CHECK(decode_record_labels_in_order(requests) == expected_abcd);
	}
	{
		ScopedTempDir tmp("observe_fifo_shutdown_persist_replay");
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			config.batch_size = 64U;
			config.flush_interval_ms = 60000U;
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());
			enqueue_abcd(engine);
			REQUIRE(engine.shutdown(0U).ok());
			CHECK(fake_http->requests().empty());
		}
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());
			REQUIRE(engine.flush(2000U).status.ok());

			const std::vector<HttpRequest> requests = fake_http->requests();
			REQUIRE(requests.size() == 1U);
			CHECK(decode_record_labels_in_order(requests) == expected_abcd);
			REQUIRE(engine.shutdown(2000U).ok());
		}
	}
}

TEST_CASE("forced splitting and attachment isolation preserve mixed FIFO order, associations, "
		  "in-flight capacity, client reports, and byte-identical retries") {
	// 1. Forced splitting of mixed [log A, event B, metric C, log D] with client report + retry.
	{
		ScopedTempDir tmp("observe_fifo_forced_split");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		// Retry first split envelope once with HTTP 503 to verify byte-identical retries.
		fake_http->enqueue_response(make_http_status(503));
		fake_http->enqueue_response(make_http_status(200));
		fake_http->enqueue_response(make_http_status(200));
		fake_http->enqueue_response(make_http_status(200));
		fake_http->enqueue_response(make_http_status(200));

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 4U;
		config.flush_interval_ms = 60000U;
		config.max_queue_capacity = 4U;
		// Tight cap forces the 4-record mixed batch to split into 2 halves, while each half
		// (plus attached client report) fits cleanly.
		config.max_envelope_bytes = 900U;
		config.max_attachment_bytes = 512U;

		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		// Seed a pending discard so the first successfully encoded split leaf attaches a
		// client_report after the oversized full batch restores it.
		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::LogItem, 2U);

		REQUIRE(engine.enqueue_log(make_test_log("A-" + std::string(180U, 'a'))).accepted());
		REQUIRE(engine
					.enqueue_event(make_event("31000000000000000000000000000001",
											  "B-" + std::string(180U, 'b')))
					.accepted());
		REQUIRE(
			engine.enqueue_metric(make_test_metric("C." + std::string(180U, 'c'), 5.0)).accepted());
		REQUIRE(engine.enqueue_log(make_test_log("D-" + std::string(180U, 'd'))).accepted());

		const FlushResult flush_result = engine.flush(5000U);
		REQUIRE(flush_result.status.ok());
		CHECK(flush_result.completed);
		CHECK(engine.pending_count() == 0U);
		CHECK(engine.in_flight_count() == 0U);
		CHECK(engine.stats().client_reports_sent == 1U);

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() >= 3U);
		// Attempt 0 (503) and attempt 1 (200) must be byte-identical.
		CHECK(requests[0].body == requests[1].body);

		// Deduplicate the retried attempt and verify exact FIFO order across all delivered leaves.
		std::vector<HttpRequest> delivered;
		for (std::size_t idx = 1U; idx < requests.size(); ++idx) {
			CHECK(requests[idx].body.size() <= config.max_envelope_bytes);
			delivered.push_back(requests[idx]);
		}
		CHECK(decode_record_labels_in_order(delivered) == std::vector<std::string>{
															  "log:A-" + std::string(180U, 'a'),
															  "event:B-" + std::string(180U, 'b'),
															  "metric:C." + std::string(180U, 'c'),
															  "log:D-" + std::string(180U, 'd'),
														  });

		bool saw_client_report = false;
		for (const HttpRequest &req : delivered) {
			const DecodedRequestEnvelope env = decode_request_envelope(req.body);
			for (const DecodedRequestItem &item : env.items) {
				if (item.type == "client_report") {
					saw_client_report = true;
				}
			}
		}
		CHECK(saw_client_report);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Attachment isolation preserves mixed FIFO order, event-attachment association,
	//    in-flight capacity accounting, and single interval dispatch (no extra flush interval).
	{
		ScopedTempDir tmp("observe_fifo_attachment_isolation");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool entered_first = false;
		bool release_first = false;

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &, std::size_t call_index) {
				if (call_index == 0U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					entered_first = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_first; });
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 4U;
		config.flush_interval_ms = 30U;
		config.max_queue_capacity = 4U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		EventRecord event_b = make_event("32000000000000000000000000000002", "B-attached");
		AttachmentRecord attachment;
		attachment.filename = "state.bin";
		attachment.content_type = "application/octet-stream";
		attachment.bytes = {0x41U, 0x42U, 0x43U};
		event_b.attachments.push_back(std::move(attachment));

		REQUIRE(engine.enqueue_log(make_test_log("A")).accepted());
		REQUIRE(engine.enqueue_event(std::move(event_b)).accepted());
		REQUIRE(engine.enqueue_metric(make_test_metric("C", 1.0)).accepted());
		REQUIRE(engine.enqueue_log(make_test_log("D")).accepted());

		// Wait until [log A] is in-flight while [event B, metric C, log D] remain pending:
		// pending (3) + in_flight (1) == max_queue_capacity (4), so a 5th record must fail full.
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(gate_cv.wait_for(lock, std::chrono::milliseconds(2000),
									 [&]() { return entered_first; }));
		}
		CHECK(engine.in_flight_count() == 1U);
		CHECK(engine.pending_count() == 3U);
		const EnqueueResult rejected = engine.enqueue_log(make_test_log("overflow"));
		CHECK(!rejected.accepted());
		CHECK(rejected.status.code == ErrorCode::QueueFull);

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_first = true;
		}
		gate_cv.notify_all();

		REQUIRE(fake_http->wait_for_request_count(3U, 2000U));
		REQUIRE(engine.flush(2000U).status.ok());

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 3U);

		// Request 0: [log A]
		const DecodedRequestEnvelope env0 = decode_request_envelope(requests[0].body);
		REQUIRE(env0.items.size() == 1U);
		CHECK(env0.items[0].type == "log");

		// Request 1: isolated [event B + attachment state.bin] with matching envelope event_id
		const DecodedRequestEnvelope env1 = decode_request_envelope(requests[1].body);
		CHECK(find_json_string_value(env1.header_json, "event_id") ==
			  "32000000000000000000000000000002");
		REQUIRE(env1.items.size() >= 2U);
		CHECK(env1.items[0].type == "event");
		CHECK(env1.items[1].type == "attachment");
		CHECK(env1.items[1].payload == "ABC");

		// Request 2: [metric C, log D] in exact FIFO order
		const DecodedRequestEnvelope env2 = decode_request_envelope(requests[2].body);
		REQUIRE(env2.items.size() >= 2U);
		CHECK(env2.items[0].type == "trace_metric");
		CHECK(env2.items[1].type == "log");

		CHECK(decode_record_labels_in_order(requests) ==
			  std::vector<std::string>{"log:A", "event:B-attached", "attachment:state.bin",
									   "metric:C", "log:D"});
		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("startup recovery replays surviving envelopes in ascending sequence order before new "
		  "work while retaining priority eviction under pressure") {
	// 1. Without pressure: Standard 1 (mixed envelope), Crash 2, Error 3 recover BEFORE new work 4
	//    and send in sequence order 1, 2, 3, 4.
	{
		ScopedTempDir tmp("observe_recovery_fifo_order");

		// Seed seq 1 as a previously persisted mixed-item Standard envelope.
		TelemetryBatch mixed_seq1;
		mixed_seq1.sent_at_seconds = 1767225600.0;
		mixed_seq1.priority = PriorityClass::Standard;
		mixed_seq1.logs.push_back(make_test_log("rec1-log"));
		mixed_seq1.metrics.push_back(make_test_metric("rec1.metric", 7.0));
		mixed_seq1.ordered_entries = {
			TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Log, .index = 0U},
			TelemetryBatchEntry{.kind = TelemetryBatchRecordKind::Metric, .index = 0U},
		};
		EncodeOptions enc_opts;
		enc_opts.sdk_name = "observe-godot";
		enc_opts.sdk_version = "0.1.0-dev";
		auto [enc_status, enc_seq1] = encode_batch(mixed_seq1, enc_opts);
		REQUIRE(enc_status.ok());

		const std::vector<uint8_t> crash_seq2 = make_encoded_event_bytes(
			"41000000000000000000000000000002", "rec2-crash", PriorityClass::Crash);
		const std::vector<uint8_t> error_seq3 = make_encoded_event_bytes(
			"41000000000000000000000000000003", "rec3-error", PriorityClass::Error);

		REQUIRE(atomic_write_file(tmp.path /
									  format_spool_filename(PriorityClass::Standard, 1U, "batch"),
								  enc_seq1.bytes)
					.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Crash, 2U,
															   "41000000000000000000000000000002"),
							  crash_seq2)
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Error, 3U,
															   "41000000000000000000000000000003"),
							  error_seq3)
				.ok());

		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool entered_first = false;
		bool release_first = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &, std::size_t call_index) {
				if (call_index == 0U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					entered_first = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_first; });
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		// Gate on request 0 (recovered seq 1) and enqueue new live work while seq 2 & 3 remain in
		// recovered_queue_ to prove recovered work drains completely before new live work.
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(gate_cv.wait_for(lock, std::chrono::milliseconds(2000),
									 [&]() { return entered_first; }));
		}
		REQUIRE(engine
					.enqueue_event(
						make_event("41000000000000000000000000000004", "live4-after-recovery"))
					.accepted());

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_first = true;
		}
		gate_cv.notify_all();

		REQUIRE(engine.flush(5000U).status.ok());

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 4U);
		CHECK(requests[0].body == enc_seq1.bytes);
		CHECK(requests[1].body == crash_seq2);
		CHECK(requests[2].body == error_seq3);
		CHECK(decode_record_labels_in_order(requests) ==
			  std::vector<std::string>{"log:rec1-log", "metric:rec1.metric", "event:rec2-crash",
									   "event:rec3-error", "event:live4-after-recovery"});
		CHECK(engine.stats().recovered == 3U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Under cap pressure: evict lower priority first (oldest among equals), count losses once,
	//    and replay surviving entries in ascending sequence order despite sequence gaps.
	{
		ScopedTempDir tmp("observe_recovery_pressure_fifo");
		const std::vector<uint8_t> std1 =
			make_encoded_event_bytes("42000000000000000000000000000001",
									 "std1-" + std::string(120U, '1'), PriorityClass::Standard);
		const std::vector<uint8_t> std2 =
			make_encoded_event_bytes("42000000000000000000000000000002",
									 "std2-" + std::string(120U, '2'), PriorityClass::Standard);
		const std::vector<uint8_t> crash3 =
			make_encoded_event_bytes("42000000000000000000000000000003",
									 "crash3-" + std::string(120U, '3'), PriorityClass::Crash);
		const std::vector<uint8_t> err4 =
			make_encoded_event_bytes("42000000000000000000000000000004",
									 "err4-" + std::string(120U, '4'), PriorityClass::Error);
		const std::vector<uint8_t> std5 =
			make_encoded_event_bytes("42000000000000000000000000000005",
									 "std5-" + std::string(120U, '5'), PriorityClass::Standard);

		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 1U,
															   "42000000000000000000000000000001"),
							  std1)
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 2U,
															   "42000000000000000000000000000002"),
							  std2)
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Crash, 3U,
															   "42000000000000000000000000000003"),
							  crash3)
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Error, 4U,
															   "42000000000000000000000000000004"),
							  err4)
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 5U,
															   "42000000000000000000000000000005"),
							  std5)
				.ok());

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		ObserveConfig config = make_test_config(tmp.path);
		config.max_spool_bytes = crash3.size() + err4.size() + std5.size() + 8U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		const FlushResult flush_result = engine.flush(5000U);
		REQUIRE(flush_result.status.ok());
		CHECK(flush_result.completed);

		const DeliveryStats stats = engine.stats();
		CHECK(stats.evicted_spool == 2U);
		CHECK(stats.recovered == 3U);
		CHECK(stats.acknowledged == 3U);
		CHECK(stats.client_reports_sent == 1U);

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() == 4U);
		CHECK(requests[0].body == crash3);
		CHECK(requests[1].body == err4);
		CHECK(requests[2].body == std5);
		const DecodedRequestEnvelope report_env = decode_request_envelope(requests[3].body);
		REQUIRE(report_env.items.size() == 1U);
		CHECK(report_env.items[0].type == "client_report");
		CHECK(report_env.items[0].payload.find("\"reason\":\"cache_overflow\"") !=
			  std::string::npos);
		CHECK(report_env.items[0].payload.find("\"quantity\":2") != std::string::npos);
		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("overlapping flushes, terminal failures, and interrupted replay preserve exact counts, "
		  "sequence order, and completion boundaries") {
	// 1. Overlapping sync/async flushes across recovered sequence gaps with terminal failures +
	//    live mixed records report exact failure counts and completion boundaries.
	{
		ScopedTempDir tmp("observe_overlap_flush_gap_fail");
		// Sequences 2 (Standard, fails HTTP 400), 5 (Crash, succeeds), 9 (Error, fails HTTP 400).
		const std::vector<uint8_t> seq2 = make_encoded_event_bytes(
			"51000000000000000000000000000002", "rec-seq2-fail", PriorityClass::Standard);
		const std::vector<uint8_t> seq5 = make_encoded_event_bytes(
			"51000000000000000000000000000005", "rec-seq5-ok", PriorityClass::Crash);
		const std::vector<uint8_t> seq9 = make_encoded_event_bytes(
			"51000000000000000000000000000009", "rec-seq9-fail", PriorityClass::Error);

		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Standard, 2U,
															   "51000000000000000000000000000002"),
							  seq2)
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Crash, 5U,
															   "51000000000000000000000000000005"),
							  seq5)
				.ok());
		REQUIRE(
			atomic_write_file(tmp.path / format_spool_filename(PriorityClass::Error, 9U,
															   "51000000000000000000000000000009"),
							  seq9)
				.ok());

		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool entered_first = false;
		bool release_all = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &, std::size_t call_index) {
				if (call_index == 0U) {
					std::unique_lock<std::mutex> lock(gate_mutex);
					entered_first = true;
					gate_cv.notify_all();
					gate_cv.wait(lock, [&]() { return release_all; });
					return make_http_status(400); // seq 2 fails
				}
				if (call_index == 1U) {
					return make_http_status(200); // seq 5 succeeds
				}
				if (call_index == 2U) {
					return make_http_status(400); // seq 9 fails
				}
				if (call_index == 3U) {
					return make_http_status(200); // live batch 1 succeeds (log A)
				}
				if (call_index == 4U) {
					return make_http_status(400); // live batch 2 fails (event B)
				}
				return make_http_status(200);
			});

		FlushRegistrationLatch latch;
		auto hooks = make_fast_hooks();
		hooks.on_flush_waiter_registered_hook = [&](uint64_t live_wm, uint64_t rec_wm) {
			latch.record(live_wm, rec_wm);
		};

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, hooks);
		REQUIRE(engine.start().ok());

		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(gate_cv.wait_for(lock, std::chrono::milliseconds(2000),
									 [&]() { return entered_first; }));
		}

		// Live seq 1 (log A -> 200), register sync flush1 covering recovered(3) + live(1).
		REQUIRE(engine.enqueue_log(make_test_log("live-A")).accepted());
		FlushResult flush1_result;
		std::thread flush1_thread([&]() { flush1_result = engine.flush(5000U); });
		REQUIRE(latch.wait_for_count(1U, 2000U));

		// Live seq 2 (event B -> 400), register overlapping async flush2 covering live(2).
		REQUIRE(engine.enqueue_event(make_event("51000000000000000000000000000010", "live-B-fail"))
					.accepted());
		std::mutex async_mutex;
		std::condition_variable async_cv;
		bool async_done = false;
		FlushResult flush2_result;
		const AsyncFlushHandle async_handle = engine.register_async_flush([&](FlushResult res) {
			{
				std::lock_guard<std::mutex> lock(async_mutex);
				flush2_result = std::move(res);
				async_done = true;
			}
			async_cv.notify_all();
		});
		REQUIRE(!async_handle.completed_immediately);

		{
			std::lock_guard<std::mutex> lock(gate_mutex);
			release_all = true;
		}
		gate_cv.notify_all();

		flush1_thread.join();
		{
			std::unique_lock<std::mutex> lock(async_mutex);
			REQUIRE(async_cv.wait_for(lock, std::chrono::milliseconds(5000),
									  [&]() { return async_done; }));
		}

		// flush1 covered 2 recovered failures (seq 2 + seq 9) and 0 live failures.
		CHECK(flush1_result.completed);
		CHECK(flush1_result.status.code == ErrorCode::PermanentFailure);
		CHECK(flush1_result.permanent_failures_in_watermark == 2U);

		// Overlapping flush2 registered before flush1 completed: covers the same 2 recovered
		// failures + 1 live failure (event B) = 3 total failures.
		CHECK(flush2_result.completed);
		CHECK(flush2_result.status.code == ErrorCode::PermanentFailure);
		CHECK(flush2_result.permanent_failures_in_watermark == 3U);

		const std::vector<HttpRequest> requests = fake_http->requests();
		REQUIRE(requests.size() >= 5U);
		CHECK(requests[0].body == seq2);
		CHECK(requests[1].body == seq5);
		CHECK(requests[2].body == seq9);
		CHECK(decode_record_labels_in_order(
				  std::vector<HttpRequest>(requests.begin(), requests.begin() + 5)) ==
			  std::vector<std::string>{"event:rec-seq2-fail", "event:rec-seq5-ok",
									   "event:rec-seq9-fail", "log:live-A", "event:live-B-fail"});
		CHECK(engine.stats().permanent_failures == 3U);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Interrupted replay: cancel during recovered seq 2 (leaving seq 2, seq 5, seq 9 untouched
	//    on disk), then restart and verify remaining entries replay cleanly in ascending sequence
	//    order with unchanged payloads and accurate flush completion.
	{
		ScopedTempDir tmp("observe_interrupted_replay_fifo");
		const std::string f1 =
			format_spool_filename(PriorityClass::Standard, 1U, "52000000000000000000000000000001");
		const std::string f2 =
			format_spool_filename(PriorityClass::Crash, 4U, "52000000000000000000000000000004");
		const std::string f3 =
			format_spool_filename(PriorityClass::Error, 7U, "52000000000000000000000000000007");
		const std::vector<uint8_t> b1 = make_encoded_event_bytes(
			"52000000000000000000000000000001", "rec1-done", PriorityClass::Standard);
		const std::vector<uint8_t> b2 = make_encoded_event_bytes(
			"52000000000000000000000000000004", "rec4-interrupted", PriorityClass::Crash);
		const std::vector<uint8_t> b3 = make_encoded_event_bytes(
			"52000000000000000000000000000007", "rec7-deferred", PriorityClass::Error);

		REQUIRE(atomic_write_file(tmp.path / f1, b1).ok());
		REQUIRE(atomic_write_file(tmp.path / f2, b2).ok());
		REQUIRE(atomic_write_file(tmp.path / f3, b3).ok());

		// Launch 1: seq 1 acknowledges; seq 4 blocks until shutdown(0) cancels it.
		{
			std::mutex gate_mutex;
			std::condition_variable gate_cv;
			bool entered_second = false;
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
				[&](const HttpRequest &, const std::atomic<bool> &cancel_flag,
					std::size_t call_index) {
					if (call_index == 0U) {
						return make_http_status(200);
					}
					{
						std::lock_guard<std::mutex> lock(gate_mutex);
						entered_second = true;
					}
					gate_cv.notify_all();
					while (!cancel_flag.load(std::memory_order_acquire)) {
						std::this_thread::sleep_for(std::chrono::milliseconds(5));
					}
					return make_http_cancelled();
				});

			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());
			{
				std::unique_lock<std::mutex> lock(gate_mutex);
				REQUIRE(gate_cv.wait_for(lock, std::chrono::milliseconds(2000),
										 [&]() { return entered_second; }));
			}
			REQUIRE(engine.shutdown(0U).ok());
			CHECK(fake_http->requests().size() == 2U);
			CHECK(fake_http->requests()[0].body == b1);
			CHECK(fake_http->requests()[1].body == b2);
		}

		// Verify seq 1 was removed while seq 4 and seq 7 remain on disk with identical bytes.
		CHECK(!std::filesystem::exists(tmp.path / f1));
		CHECK(std::filesystem::exists(tmp.path / f2));
		CHECK(std::filesystem::exists(tmp.path / f3));
		{
			SpoolStore inspect(SpoolConfig{.directory = tmp.path});
			const SpoolReconcileResult rec = inspect.reconcile();
			REQUIRE(rec.status.ok());
			REQUIRE(rec.recovered.size() == 2U);
			CHECK(rec.recovered[0].filename == f2);
			CHECK(rec.recovered[1].filename == f3);
			std::vector<uint8_t> on_disk_2;
			std::vector<uint8_t> on_disk_3;
			REQUIRE(inspect.read_entry(f2, on_disk_2).ok());
			REQUIRE(inspect.read_entry(f3, on_disk_3).ok());
			CHECK(on_disk_2 == b2);
			CHECK(on_disk_3 == b3);
		}

		// Launch 2: replays seq 4 then seq 7 in ascending sequence order.
		{
			auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
			ObserveConfig config = make_test_config(tmp.path);
			DeliveryEngine engine(config, fake_http, make_fast_hooks());
			REQUIRE(engine.start().ok());
			const FlushResult flush_result = engine.flush(5000U);
			REQUIRE(flush_result.status.ok());
			CHECK(flush_result.completed);
			CHECK(flush_result.permanent_failures_in_watermark == 0U);
			CHECK(engine.stats().recovered == 2U);
			CHECK(engine.stats().acknowledged == 2U);

			const std::vector<HttpRequest> requests = fake_http->requests();
			REQUIRE(requests.size() == 2U);
			CHECK(requests[0].body == b2);
			CHECK(requests[1].body == b3);
			REQUIRE(engine.shutdown(2000U).ok());
		}
	}
}

TEST_CASE("characterization: concurrent shutdown shares single join owner, consistent terminal "
		  "status, reentrant callbacks, and deadline cancellation") {
	// 1. Concurrent shutdown calls while HTTP is blocked share one join owner and return the
	//    exact same terminal status, while an async flush callback invoked during shutdown can
	//    reentrantly call shutdown/enqueue/register_async_flush without deadlocking.
	{
		ScopedTempDir tmp("observe_char_concurrent_shutdown");
		std::mutex gate_mutex;
		std::condition_variable gate_cv;
		bool http_entered = false;
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &cancel_flag, std::size_t) {
				{
					std::lock_guard<std::mutex> lock(gate_mutex);
					http_entered = true;
				}
				gate_cv.notify_all();
				while (!cancel_flag.load(std::memory_order_acquire)) {
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
				}
				return make_http_cancelled();
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 1U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		REQUIRE(engine.start().ok());

		REQUIRE(engine.enqueue_event(make_event("61000000000000000000000000000001", "in-flight"))
					.accepted());
		{
			std::unique_lock<std::mutex> lock(gate_mutex);
			REQUIRE(gate_cv.wait_for(lock, std::chrono::milliseconds(2000),
									 [&]() { return http_entered; }));
		}
		// Enqueue a second event that will remain pending when shutdown deadline expires, plus a
		// pending discard so shutdown persists a standalone client report once.
		REQUIRE(engine.enqueue_event(make_event("61000000000000000000000000000002", "pending-2"))
					.accepted());
		engine.stats_tracker().record_discard(DiscardReason::QueueOverflow,
											  TelemetryCategory::Error, 3U);

		std::atomic<int> reentrant_callback_calls{0};
		Status reentrant_shutdown_status = Status::failure(ErrorCode::InternalError, "unset");
		EnqueueResult reentrant_enqueue_result{};
		AsyncFlushHandle reentrant_async_handle{};
		const AsyncFlushHandle pending_async = engine.register_async_flush([&](FlushResult res) {
			CHECK_FALSE(res.completed);
			CHECK(res.status.code == ErrorCode::ShuttingDown);
			reentrant_shutdown_status = engine.shutdown(0U);
			reentrant_enqueue_result = engine.enqueue_event(
				make_event("61000000000000000000000000000099", "reentrant-after-stop"));
			reentrant_async_handle = engine.register_async_flush([](FlushResult) {});
			reentrant_callback_calls.fetch_add(1, std::memory_order_acq_rel);
		});
		REQUIRE_FALSE(pending_async.completed_immediately);

		// Launch 4 concurrent shutdown callers (first with short timeout > 0 so deadline expiry
		// cancels the blocked attempt and persists pending-2 + client report without extra HTTP).
		std::array<Status, 4> statuses;
		std::vector<std::thread> callers;
		callers.reserve(statuses.size());
		for (std::size_t idx = 0U; idx < statuses.size(); ++idx) {
			callers.emplace_back([&, idx]() { statuses[idx] = engine.shutdown(25U); });
		}
		for (std::thread &caller : callers) {
			caller.join();
		}

		for (const Status &st : statuses) {
			CHECK(st.ok());
		}
		CHECK(reentrant_callback_calls.load(std::memory_order_acquire) == 1);
		CHECK(reentrant_shutdown_status.ok());
		CHECK(reentrant_enqueue_result.status.code == ErrorCode::ShuttingDown);
		CHECK(reentrant_async_handle.completed_immediately);
		CHECK(reentrant_async_handle.immediate_result.status.code == ErrorCode::NotInitialized);

		// Only the first in-flight event issued HTTP; pending-2 and standalone client report were
		// persisted to disk without HTTP.
		CHECK(fake_http->requests().size() == 1U);
		CHECK_FALSE(engine.stats_tracker().has_pending_discards());

		SpoolStore inspect(SpoolConfig{.directory = tmp.path});
		const SpoolReconcileResult rec = inspect.reconcile();
		REQUIRE(rec.status.ok());
		CHECK(rec.recovered.size() == 3U);
		CHECK(engine.shutdown(0U).ok());
	}
}

TEST_CASE("characterization: recovery lifecycle callbacks, session stripping, and offline "
		  "preservation lock down merged delivery behavior") {
	auto make_recovery_batch = [](std::string_view event_id, std::string_view recovery_id,
								  bool include_session) {
		TelemetryBatch batch;
		batch.sent_at_seconds = 1767225600.0;
		batch.priority = PriorityClass::Crash;
		batch.envelope_event_id = std::string(event_id);
		EventRecord event =
			make_event(std::string(event_id), "crash-event-" + std::string(event_id),
					   SeverityLevel::Fatal, true);
		event.contexts["recovery"]["recovery_id"] = JsonValue(std::string(recovery_id));
		batch.events.push_back(std::move(event));
		if (include_session) {
			SessionRecord session;
			session.session_id = "sess-rec-" + std::string(recovery_id);
			session.status = SessionStatus::Crashed;
			session.started_timestamp_seconds = 1767225500.0;
			session.timestamp_seconds = 1767225600.0;
			batch.sessions.push_back(std::move(session));
		}
		return batch;
	};

	// 1. Live recovery batch: Spooled -> lost-ack retry strips crashed session -> Acknowledged
	//    with DeferPreserveSpool keeps the stripped spool file on disk.
	{
		ScopedTempDir tmp("observe_char_recovery_strip_defer");
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		HttpResponse lost_ack = make_http_network_error("connection reset after write");
		lost_ack.request_transmitted = true;
		fake_http->enqueue_response(lost_ack);
		fake_http->enqueue_response(make_http_status(200));

		ObserveConfig config = make_test_config(tmp.path);
		config.max_attempts = 2U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());

		std::mutex cb_mutex;
		std::vector<RecoveryDeliveryEvent> events;
		engine.set_recovery_lifecycle_callback([&](const RecoveryDeliveryEvent &ev) {
			{
				std::lock_guard<std::mutex> lock(cb_mutex);
				events.push_back(ev);
			}
			if (ev.kind == RecoveryDeliveryEventKind::Acknowledged) {
				return RecoveryLifecycleDecision::DeferPreserveSpool;
			}
			return RecoveryLifecycleDecision::Continue;
		});

		REQUIRE(engine.start().ok());
		const EnqueueResult enq = engine.enqueue_recovery_batch(
			"rec-strip-01",
			make_recovery_batch("62000000000000000000000000000001", "rec-strip-01", true),
			/*includes_crashed_session=*/true);
		REQUIRE(enq.accepted());
		const FlushResult flush_res = engine.flush(5000U);
		REQUIRE(flush_res.status.ok());
		CHECK(flush_res.completed);

		const std::vector<HttpRequest> reqs = fake_http->requests();
		REQUIRE(reqs.size() == 2U);
		CHECK(body_as_string(reqs[0].body).find("\"type\":\"session\"") != std::string::npos);
		CHECK(body_as_string(reqs[1].body).find("\"type\":\"session\"") == std::string::npos);

		{
			std::lock_guard<std::mutex> lock(cb_mutex);
			REQUIRE(events.size() == 2U);
			CHECK(events[0].kind == RecoveryDeliveryEventKind::Spooled);
			CHECK(events[0].recovery_id == "rec-strip-01");
			CHECK(events[0].includes_crashed_session);
			CHECK(events[1].kind == RecoveryDeliveryEventKind::Acknowledged);
			CHECK(events[1].recovery_id == "rec-strip-01");
			CHECK_FALSE(events[1].includes_crashed_session);
		}

		// File was preserved on disk (stripped of session) because Acknowledged returned
		// DeferPreserveSpool.
		const std::vector<SpoolEntry> active = engine.active_recovery_spool_entries();
		REQUIRE(active.size() == 1U);
		CHECK(active[0].recovery_id == "rec-strip-01");
		CHECK_FALSE(active[0].has_session);
		REQUIRE(engine.shutdown(2000U).ok());
	}

	// 2. Startup recovery BeforeSendRecovered decisions: DropAlreadyAcknowledged removes without
	//    HTTP, DeferPreserveSpool keeps on disk without HTTP, ProceedStripSession strips session
	//    before first HTTP attempt, and offline retry exhaustion preserves spool without counting
	//    permanent_failures.
	{
		ScopedTempDir tmp("observe_char_recovery_before_send");
		EncodeOptions enc_opts;
		enc_opts.sdk_name = "observe-godot";
		enc_opts.sdk_version = "0.1.0-dev";

		auto write_recovery_file = [&](uint64_t seq, std::string_view event_id,
									   std::string_view recovery_id, bool with_session) {
			auto [st, encoded] =
				encode_batch(make_recovery_batch(event_id, recovery_id, with_session), enc_opts);
			REQUIRE(st.ok());
			const std::string name = format_spool_filename(PriorityClass::Crash, seq, event_id);
			REQUIRE(atomic_write_file(tmp.path / name, encoded.bytes).ok());
			return name;
		};

		const std::string f_drop =
			write_recovery_file(1U, "63000000000000000000000000000001", "rec-drop", false);
		const std::string f_defer =
			write_recovery_file(2U, "63000000000000000000000000000002", "rec-defer", false);
		const std::string f_strip =
			write_recovery_file(3U, "63000000000000000000000000000003", "rec-strip", true);
		const std::string f_offline =
			write_recovery_file(4U, "63000000000000000000000000000004", "rec-offline", false);

		auto fake_http = std::make_shared<FakeHttpTransportAdapter>();
		fake_http->enqueue_response(make_http_status(200)); // rec-strip
		fake_http->enqueue_response(make_http_network_error("offline-1"));
		fake_http->enqueue_response(make_http_network_error("offline-2"));

		ObserveConfig config = make_test_config(tmp.path);
		config.max_attempts = 2U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());

		std::mutex cb_mutex;
		std::vector<RecoveryDeliveryEvent> events;
		engine.set_recovery_lifecycle_callback([&](const RecoveryDeliveryEvent &ev) {
			{
				std::lock_guard<std::mutex> lock(cb_mutex);
				events.push_back(ev);
			}
			if (ev.kind == RecoveryDeliveryEventKind::BeforeSendRecovered) {
				if (ev.recovery_id == "rec-drop") {
					return RecoveryLifecycleDecision::DropAlreadyAcknowledged;
				}
				if (ev.recovery_id == "rec-defer") {
					return RecoveryLifecycleDecision::DeferPreserveSpool;
				}
				if (ev.recovery_id == "rec-strip") {
					return RecoveryLifecycleDecision::ProceedStripSession;
				}
			}
			return RecoveryLifecycleDecision::Continue;
		});

		REQUIRE(engine.start().ok());
		const FlushResult flush_res = engine.flush(5000U);
		// rec-offline exhausted retries so FlushTracker counts permanent_failure for the flush
		// watermark, while stats_.permanent_failures remains 0 because the recovery spool file
		// was preserved on disk.
		CHECK(flush_res.completed);
		CHECK(flush_res.status.code == ErrorCode::PermanentFailure);
		CHECK(flush_res.permanent_failures_in_watermark == 1U);
		CHECK(engine.stats().permanent_failures == 0U);
		// f_strip's reconciled entry.categories counted 1 event + 1 session before stripping.
		CHECK(engine.stats().acknowledged == 2U);

		const std::vector<HttpRequest> reqs = fake_http->requests();
		REQUIRE(reqs.size() == 3U);
		CHECK(body_as_string(reqs[0].body).find("\"type\":\"session\"") == std::string::npos);

		CHECK_FALSE(std::filesystem::exists(tmp.path / f_drop));
		CHECK(std::filesystem::exists(tmp.path / f_defer));
		CHECK_FALSE(std::filesystem::exists(tmp.path / f_strip));
		CHECK(std::filesystem::exists(tmp.path / f_offline));
		REQUIRE(engine.shutdown(2000U).ok());
	}
}

TEST_CASE("characterization: overlapping flush, cancel, background, reentrant async callbacks, "
		  "and concurrent shutdown stress") {
	for (int iteration = 0; iteration < 3; ++iteration) {
		ScopedTempDir tmp("observe_char_overlap_stress_" + std::to_string(iteration));
		std::atomic<uint64_t> http_calls{0U};
		auto fake_http = std::make_shared<FakeHttpTransportAdapter>(
			[&](const HttpRequest &, const std::atomic<bool> &cancel_flag, std::size_t) {
				const uint64_t n = http_calls.fetch_add(1U, std::memory_order_relaxed);
				if (cancel_flag.load(std::memory_order_acquire)) {
					return make_http_cancelled();
				}
				if ((n % 7U) == 3U) {
					return make_http_status(400, {}, "permanent-400");
				}
				return make_http_status(200);
			});

		ObserveConfig config = make_test_config(tmp.path);
		config.batch_size = 4U;
		config.flush_interval_ms = 5U;
		config.max_queue_capacity = 32U;
		DeliveryEngine engine(config, fake_http, make_fast_hooks());
		std::atomic<uint64_t> outcomes_cb_calls{0U};
		engine.set_outcomes_available_callback([&]() {
			outcomes_cb_calls.fetch_add(1U, std::memory_order_relaxed);
			(void)engine.stats();
		});
		REQUIRE(engine.start().ok());

		std::atomic<bool> stop_producers{false};
		std::atomic<uint64_t> async_callbacks_fired{0U};
		std::vector<std::thread> workers;

		// Producer threads.
		for (int p = 0; p < 2; ++p) {
			workers.emplace_back([&, p]() {
				for (int i = 0; i < 40 && !stop_producers.load(std::memory_order_acquire); ++i) {
					const std::string suffix = std::to_string(p * 100 + i);
					std::string event_id(32U - std::min<std::size_t>(32U, suffix.size()), 'a');
					event_id += suffix;
					(void)engine.enqueue_event(make_event(event_id, "stress-" + suffix));
					if ((i % 5) == 0) {
						engine.notify_background();
					}
				}
			});
		}

		// Sync flush + cancel + async flush + reentrant callback thread.
		workers.emplace_back([&]() {
			for (int i = 0; i < 20 && !stop_producers.load(std::memory_order_acquire); ++i) {
				std::atomic<bool> cancel_flag{false};
				if ((i % 3) == 0) {
					cancel_flag.store(true, std::memory_order_release);
				}
				(void)engine.flush(10U, &cancel_flag);
				const AsyncFlushHandle h = engine.register_async_flush([&](FlushResult) {
					async_callbacks_fired.fetch_add(1U, std::memory_order_relaxed);
					(void)engine.drain_outcomes_with_overflow();
					(void)engine.pending_count();
					(void)engine.in_flight_count();
				});
				if (!h.completed_immediately && (i % 2) == 0) {
					(void)engine.cancel_async_flush(h.waiter_id);
				}
			}
		});

		// Concurrent shutdown callers.
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
		stop_producers.store(true, std::memory_order_release);
		std::array<Status, 3> shutdown_results;
		std::vector<std::thread> shutdown_threads;
		for (std::size_t idx = 0U; idx < shutdown_results.size(); ++idx) {
			shutdown_threads.emplace_back(
				[&, idx]() { shutdown_results[idx] = engine.shutdown(500U); });
		}
		for (std::thread &t : workers) {
			t.join();
		}
		for (std::thread &t : shutdown_threads) {
			t.join();
		}

		for (const Status &st : shutdown_results) {
			CHECK(st.code == shutdown_results[0].code);
		}
		CHECK_FALSE(engine.is_running());
		CHECK(engine.in_flight_count() == 0U);
	}
}

#if defined(__APPLE__)
namespace {

class LocalLoopbackHttpServer {
public:
	LocalLoopbackHttpServer() {
		listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
		REQUIRE(listen_fd_ >= 0);

		int reuse = 1;
		(void)::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

		sockaddr_in addr{};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		addr.sin_port = 0;
		REQUIRE(::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
		REQUIRE(::listen(listen_fd_, 16) == 0);

		socklen_t addr_len = sizeof(addr);
		REQUIRE(::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&addr), &addr_len) == 0);
		port_ = ntohs(addr.sin_port);

		thread_ = std::thread(&LocalLoopbackHttpServer::serve_loop, this);
	}

	~LocalLoopbackHttpServer() {
		stop_.store(true, std::memory_order_release);
		if (thread_.joinable()) {
			thread_.join();
		}
		if (listen_fd_ >= 0) {
			::shutdown(listen_fd_, SHUT_RDWR);
			::close(listen_fd_);
			listen_fd_ = -1;
		}
	}

	std::string base_url() const {
		return "http://127.0.0.1:" + std::to_string(port_);
	}

	bool redirect_target_hit() const noexcept {
		return redirect_target_hit_.load(std::memory_order_acquire);
	}

private:
	void serve_loop() {
		while (!stop_.load(std::memory_order_acquire)) {
			pollfd pfd{};
			pfd.fd = listen_fd_;
			pfd.events = POLLIN;
			const int ready = ::poll(&pfd, 1, 25);
			if (ready <= 0) {
				continue;
			}
			const int client_fd = ::accept(listen_fd_, nullptr, nullptr);
			if (client_fd < 0) {
				continue;
			}
			handle_client(client_fd);
			::close(client_fd);
		}
	}

	void send_all(int fd, std::string_view data) const {
		std::size_t sent = 0U;
		while (sent < data.size()) {
			const ssize_t count = ::send(fd, data.data() + sent, data.size() - sent, 0);
			if (count <= 0) {
				return;
			}
			sent += static_cast<std::size_t>(count);
		}
	}

	void handle_client(int client_fd) {
		std::string req;
		char buf[2048];
		while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384U) {
			pollfd pfd{};
			pfd.fd = client_fd;
			pfd.events = POLLIN;
			if (::poll(&pfd, 1, 500) <= 0) {
				break;
			}
			const ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
			if (n <= 0) {
				break;
			}
			req.append(buf, static_cast<std::size_t>(n));
		}

		const std::size_t first_space = req.find(' ');
		const std::size_t second_space =
			first_space == std::string::npos ? std::string::npos : req.find(' ', first_space + 1U);
		const std::string path =
			(first_space != std::string::npos && second_space != std::string::npos)
				? req.substr(first_space + 1U, second_space - first_space - 1U)
				: "/";

		if (path == "/redirect-target") {
			redirect_target_hit_.store(true, std::memory_order_release);
			send_all(client_fd,
					 "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
			return;
		}
		if (path == "/redirect") {
			const std::string resp =
				"HTTP/1.1 302 Found\r\nLocation: " + base_url() +
				"/redirect-target\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
			send_all(client_fd, resp);
			return;
		}
		if (path == "/oversize") {
			const std::string body(128U * 1024U, 'A');
			const std::string header = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: " +
									   std::to_string(body.size()) +
									   "\r\nConnection: close\r\n\r\n";
			send_all(client_fd, header);
			send_all(client_fd, body);
			return;
		}
		if (path == "/slow") {
			for (int i = 0; i < 100 && !stop_.load(std::memory_order_acquire); ++i) {
				pollfd pfd{};
				pfd.fd = client_fd;
				pfd.events = POLLIN;
				if (::poll(&pfd, 1, 20) > 0) {
					char scratch[16];
					if (::recv(client_fd, scratch, sizeof(scratch), 0) <= 0) {
						break;
					}
				}
			}
			return;
		}

		send_all(client_fd,
				 "HTTP/1.1 200 OK\r\nX-Observe-Test: ok\r\nContent-Length: 2\r\nConnection: "
				 "close\r\n\r\nok");
	}

	int listen_fd_ = -1;
	uint16_t port_ = 0U;
	std::atomic<bool> stop_{false};
	std::atomic<bool> redirect_target_hit_{false};
	std::thread thread_;
};

} // namespace

TEST_CASE(
	"Apple NSURLSession adapter live loopback: 200, 302 blocked, 64 KiB cap, cancel, timeout") {
	LocalLoopbackHttpServer server;
	auto adapter = create_apple_http_adapter();
	REQUIRE(adapter != nullptr);

	// 1. Normal 200 OK POST
	{
		HttpRequest req;
		req.url = server.base_url() + "/api/proj/envelope/";
		req.headers = {
			{"Content-Type", "application/x-sentry-envelope"},
			{"X-Sentry-Auth", "Sentry sentry_version=7, sentry_key=loopback_test_key"},
		};
		const std::string payload = "{}\n{\"type\":\"event\",\"length\":2}\n{}\n";
		req.body.assign(payload.begin(), payload.end());
		req.timeout_ms = 5000U;
		req.max_response_bytes = 64U * 1024U;

		std::atomic<bool> cancel{false};
		const HttpResponse resp = adapter->send(req, cancel);
		CHECK(resp.status_code == 200);
		CHECK(!resp.network_error);
		CHECK(!resp.timed_out);
		CHECK(!resp.tls_error);
		CHECK(!resp.cancelled);
		CHECK(!resp.response_truncated);
		CHECK(body_as_string(resp.body) == "ok");
	}

	// 2. 302 redirect MUST NOT be followed and auth MUST NOT reach /redirect-target
	{
		HttpRequest req;
		req.url = server.base_url() + "/redirect";
		req.headers = {{"X-Sentry-Auth", "Sentry sentry_version=7, sentry_key=never_forward"}};
		req.timeout_ms = 5000U;
		req.max_response_bytes = 64U * 1024U;

		std::atomic<bool> cancel{false};
		const HttpResponse resp = adapter->send(req, cancel);
		CHECK(resp.status_code == 302);
		CHECK(!resp.network_error);
		CHECK(!server.redirect_target_hit());
	}

	// 3. >64 KiB response body is capped at 64 KiB and flagged response_truncated
	{
		HttpRequest req;
		req.url = server.base_url() + "/oversize";
		req.timeout_ms = 5000U;
		req.max_response_bytes = 64U * 1024U;

		std::atomic<bool> cancel{false};
		const HttpResponse resp = adapter->send(req, cancel);
		CHECK(resp.status_code == 500);
		CHECK(resp.response_truncated);
		CHECK(resp.body.size() == 64U * 1024U);
		CHECK(!resp.cancelled);
	}

	// 4. Prompt cancellation on /slow
	{
		HttpRequest req;
		req.url = server.base_url() + "/slow";
		req.timeout_ms = 10000U;
		req.max_response_bytes = 64U * 1024U;

		std::atomic<bool> cancel{false};
		const auto t0 = std::chrono::steady_clock::now();
		std::thread canceller([&]() {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			cancel.store(true, std::memory_order_release);
		});
		const HttpResponse resp = adapter->send(req, cancel);
		canceller.join();
		const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
									std::chrono::steady_clock::now() - t0)
									.count();
		CHECK(resp.cancelled);
		CHECK(elapsed_ms < 2000);
	}

	// 5. Per-attempt timeout on /slow
	{
		HttpRequest req;
		req.url = server.base_url() + "/slow";
		req.timeout_ms = 150U;
		req.max_response_bytes = 64U * 1024U;

		std::atomic<bool> cancel{false};
		const HttpResponse resp = adapter->send(req, cancel);
		CHECK(resp.timed_out);
	}
}
#endif
