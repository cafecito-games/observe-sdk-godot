// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_metrics_scheduler.h"
#include "core/observe_validation.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <memory>
#include <windows.h>
#endif

using namespace observe::core;

TEST_CASE("Interval clamping enforces [1.0, 86400.0] bounds and handles non-finite inputs") {
	CHECK(clamp_auto_metric_interval_seconds(-100.0) == doctest::Approx(1.0));
	CHECK(clamp_auto_metric_interval_seconds(0.0) == doctest::Approx(1.0));
	CHECK(clamp_auto_metric_interval_seconds(0.25) == doctest::Approx(1.0));
	CHECK(clamp_auto_metric_interval_seconds(1.0) == doctest::Approx(1.0));
	CHECK(clamp_auto_metric_interval_seconds(10.5) == doctest::Approx(10.5));
	CHECK(clamp_auto_metric_interval_seconds(86400.0) == doctest::Approx(86400.0));
	CHECK(clamp_auto_metric_interval_seconds(99999.0) == doctest::Approx(86400.0));
	CHECK(clamp_auto_metric_interval_seconds(std::numeric_limits<double>::quiet_NaN()) ==
		  doctest::Approx(1.0));
	CHECK(clamp_auto_metric_interval_seconds(-std::numeric_limits<double>::infinity()) ==
		  doctest::Approx(1.0));
	CHECK(clamp_auto_metric_interval_seconds(std::numeric_limits<double>::infinity()) ==
		  doctest::Approx(86400.0));

	ObserveConfig config;
	config.auto_metrics_frame_enabled = true;
	config.auto_metrics_frame_interval_seconds = 0.1;
	config.auto_metrics_rendering_enabled = false;
	config.auto_metrics_rendering_interval_seconds = 2.5;
	config.auto_metrics_memory_enabled = true;
	config.auto_metrics_memory_interval_seconds = 90000.0;
	config.auto_metrics_network_enabled = true;
	config.auto_metrics_network_interval_seconds = 10.0;

	const AutoMetricsScheduleConfig schedule =
		AutoMetricsScheduleConfig::from_observe_config(config);
	CHECK(schedule.any_enabled());
	CHECK(schedule.frame_enabled);
	CHECK(schedule.frame_interval_seconds == doctest::Approx(1.0));
	CHECK_FALSE(schedule.rendering_enabled);
	CHECK(schedule.rendering_interval_seconds == doctest::Approx(2.5));
	CHECK(schedule.memory_enabled);
	CHECK(schedule.memory_interval_seconds == doctest::Approx(86400.0));
	CHECK(schedule.network_enabled);
	CHECK(schedule.network_interval_seconds == doctest::Approx(10.0));
}

TEST_CASE("AutoMetricsScheduler schedules independent collectors deterministically") {
	AutoMetricsScheduler scheduler;
	AutoMetricsScheduleConfig config;
	config.frame_enabled = true;
	config.frame_interval_seconds = 1.0;
	config.rendering_enabled = false;
	config.memory_enabled = true;
	config.memory_interval_seconds = 3.0;
	config.network_enabled = false;

	scheduler.configure(config);
	CHECK_FALSE(scheduler.is_running());
	CHECK_FALSE(scheduler.poll_due(10.0).any());

	scheduler.set_running(true);
	CHECK(scheduler.is_running());
	CHECK(scheduler.is_collector_enabled(AutoMetricCollector::Frame));
	CHECK_FALSE(scheduler.is_collector_enabled(AutoMetricCollector::Rendering));
	CHECK(scheduler.is_collector_enabled(AutoMetricCollector::Memory));
	CHECK_FALSE(scheduler.is_collector_enabled(AutoMetricCollector::Network));
	CHECK(scheduler.interval_seconds(AutoMetricCollector::Frame) == doctest::Approx(1.0));
	CHECK(scheduler.interval_seconds(AutoMetricCollector::Memory) == doctest::Approx(3.0));

	// First poll establishes monotonic baseline without emitting immediately.
	CHECK_FALSE(scheduler.poll_due(100.0).any());
	REQUIRE(scheduler.next_due_seconds(AutoMetricCollector::Frame).has_value());
	CHECK(*scheduler.next_due_seconds(AutoMetricCollector::Frame) == doctest::Approx(101.0));
	REQUIRE(scheduler.next_due_seconds(AutoMetricCollector::Memory).has_value());
	CHECK(*scheduler.next_due_seconds(AutoMetricCollector::Memory) == doctest::Approx(103.0));
	CHECK_FALSE(scheduler.next_due_seconds(AutoMetricCollector::Rendering).has_value());

	// Sub-interval poll emits nothing.
	CHECK_FALSE(scheduler.poll_due(100.5).any());

	// Non-finite and regressive timestamps are ignored.
	CHECK_FALSE(scheduler.poll_due(std::numeric_limits<double>::quiet_NaN()).any());
	CHECK_FALSE(scheduler.poll_due(std::numeric_limits<double>::infinity()).any());
	CHECK_FALSE(scheduler.poll_due(99.0).any());

	// At t = 101.0, only frame is due.
	const DueAutoMetricCollectors due1 = scheduler.poll_due(101.0);
	CHECK(due1.frame);
	CHECK_FALSE(due1.rendering);
	CHECK_FALSE(due1.memory);
	CHECK_FALSE(due1.network);

	// At t = 102.0, only frame is due.
	const DueAutoMetricCollectors due2 = scheduler.poll_due(102.0);
	CHECK(due2.frame);
	CHECK_FALSE(due2.memory);

	// At t = 103.0, both frame and memory are due.
	const DueAutoMetricCollectors due3 = scheduler.poll_due(103.0);
	CHECK(due3.frame);
	CHECK(due3.memory);
	CHECK_FALSE(due3.rendering);
	CHECK_FALSE(due3.network);

	// Large hiccup jump emits at most once per poll and reschedules forward without storming.
	const DueAutoMetricCollectors due_jump = scheduler.poll_due(250.0);
	CHECK(due_jump.frame);
	CHECK(due_jump.memory);
	CHECK(*scheduler.next_due_seconds(AutoMetricCollector::Frame) == doctest::Approx(251.0));
	CHECK(*scheduler.next_due_seconds(AutoMetricCollector::Memory) == doctest::Approx(253.0));
	CHECK_FALSE(scheduler.poll_due(250.5).any());
}

TEST_CASE("AutoMetricsScheduler pauses, shifts deadlines on resume, and stops immediately") {
	AutoMetricsScheduler scheduler;
	AutoMetricsScheduleConfig config;
	config.frame_enabled = true;
	config.frame_interval_seconds = 5.0;
	scheduler.configure(config);
	scheduler.set_running(true);

	CHECK_FALSE(scheduler.poll_due(10.0).any());
	CHECK(*scheduler.next_due_seconds(AutoMetricCollector::Frame) == doctest::Approx(15.0));

	// Advance 2 seconds active (3 seconds remaining until next due).
	CHECK_FALSE(scheduler.poll_due(12.0).any());

	// Application pauses: no emissions occur while paused.
	scheduler.set_paused(true);
	CHECK(scheduler.is_paused());
	CHECK_FALSE(scheduler.poll_due(20.0).any());
	CHECK_FALSE(scheduler.poll_due(100.0).any());

	// Application resumes at t = 42.0 (30 seconds paused): deadline shifts from 15.0 to 45.0.
	scheduler.set_paused(false);
	CHECK_FALSE(scheduler.is_paused());
	CHECK_FALSE(scheduler.poll_due(42.0).any());
	CHECK(*scheduler.next_due_seconds(AutoMetricCollector::Frame) == doctest::Approx(45.0));
	CHECK_FALSE(scheduler.poll_due(44.5).any());
	CHECK(scheduler.poll_due(45.0).frame);

	// Stopping immediately suppresses all future polls.
	scheduler.set_running(false);
	CHECK_FALSE(scheduler.is_running());
	CHECK_FALSE(scheduler.next_due_seconds(AutoMetricCollector::Frame).has_value());
	CHECK_FALSE(scheduler.poll_due(100.0).any());
	CHECK_FALSE(scheduler.poll_due(200.0).any());
}

TEST_CASE("FrameTimeReservoir rejects invalid deltas and deterministically picks one sample") {
	SUBCASE("Rejects non-finite and negative deltas") {
		FrameTimeReservoir reservoir(42U);
		CHECK_FALSE(reservoir.consume_sample().has_value());
		CHECK_FALSE(reservoir.record_frame_time_ms(-0.001));
		CHECK_FALSE(reservoir.record_frame_time_ms(-100.0));
		CHECK_FALSE(reservoir.record_frame_time_ms(std::numeric_limits<double>::quiet_NaN()));
		CHECK_FALSE(reservoir.record_frame_time_ms(std::numeric_limits<double>::infinity()));
		CHECK_FALSE(reservoir.record_frame_time_ms(-std::numeric_limits<double>::infinity()));
		CHECK(reservoir.sample_count() == 0U);
		CHECK_FALSE(reservoir.consume_sample().has_value());

		CHECK(reservoir.record_frame_time_ms(0.0));
		CHECK(reservoir.sample_count() == 1U);
		const std::optional<double> consumed = reservoir.consume_sample();
		REQUIRE(consumed.has_value());
		CHECK(*consumed == doctest::Approx(0.0));
		CHECK(reservoir.sample_count() == 0U);
		CHECK_FALSE(reservoir.consume_sample().has_value());
	}

	SUBCASE("Injectable RNG always returning zero selects last sample") {
		FrameTimeReservoir reservoir([](uint64_t /*upper_exclusive*/) -> uint64_t { return 0U; });
		CHECK(reservoir.record_frame_time_ms(10.0));
		CHECK(reservoir.record_frame_time_ms(16.5));
		CHECK(reservoir.record_frame_time_ms(33.25));
		CHECK(reservoir.sample_count() == 3U);

		const std::optional<double> sample = reservoir.consume_sample();
		REQUIRE(sample.has_value());
		CHECK(*sample == doctest::Approx(33.25));
	}

	SUBCASE("Injectable RNG never returning zero retains first sample") {
		FrameTimeReservoir reservoir(
			[](uint64_t upper_exclusive) -> uint64_t { return upper_exclusive - 1U; });
		CHECK(reservoir.record_frame_time_ms(12.25));
		CHECK(reservoir.record_frame_time_ms(25.0));
		CHECK(reservoir.record_frame_time_ms(40.0));
		CHECK(reservoir.sample_count() == 3U);

		const std::optional<double> sample = reservoir.consume_sample();
		REQUIRE(sample.has_value());
		CHECK(*sample == doctest::Approx(12.25));
	}

	SUBCASE("Seeded PRNG is deterministic and bounded in memory over large frame counts") {
		FrameTimeReservoir first(123456789ULL);
		FrameTimeReservoir second(123456789ULL);
		for (int i = 1; i <= 5000; ++i) {
			const double ms = static_cast<double>(i) * 0.25;
			CHECK(first.record_frame_time_ms(ms));
			CHECK(second.record_frame_time_ms(ms));
		}
		const std::optional<double> s1 = first.consume_sample();
		const std::optional<double> s2 = second.consume_sample();
		REQUIRE(s1.has_value());
		REQUIRE(s2.has_value());
		CHECK(*s1 == doctest::Approx(*s2));
		CHECK(*s1 >= 0.25);
		CHECK(*s1 <= 1250.0);

		first.record_frame_time_ms(16.6);
		first.reset();
		CHECK(first.sample_count() == 0U);
		CHECK_FALSE(first.consume_sample().has_value());
	}
}

TEST_CASE("CommonMetricContext builds bounded, snapped, validated attributes") {
	SUBCASE("Physical memory byte conversion snaps to 0.01 GiB and rejects invalid values") {
		constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
		const std::optional<double> exact = physical_memory_bytes_to_gib(16.0 * kGiB);
		REQUIRE(exact.has_value());
		CHECK(*exact == doctest::Approx(16.0));

		const std::optional<double> fractional = physical_memory_bytes_to_gib(15.9876 * kGiB);
		REQUIRE(fractional.has_value());
		CHECK(*fractional == doctest::Approx(15.99));

		CHECK_FALSE(physical_memory_bytes_to_gib(0.0).has_value());
		CHECK_FALSE(physical_memory_bytes_to_gib(-1024.0).has_value());
		CHECK_FALSE(
			physical_memory_bytes_to_gib(std::numeric_limits<double>::quiet_NaN()).has_value());
		CHECK_FALSE(
			physical_memory_bytes_to_gib(std::numeric_limits<double>::infinity()).has_value());
	}

	SUBCASE("Builds full valid attribute map and enforces 128-byte UTF-8 safe bounds") {
		CommonMetricContext ctx;
		ctx.gpu_name = "Apple M3 Max\n\t" + std::string(200U, 'X');
		ctx.cpu_cores = 14;
		ctx.ram_gb = 36.126;
		ctx.resolution_x = 1920;
		ctx.resolution_y = 1080;
		// 127 ASCII chars + a 3-byte UTF-8 euro sign (E2 82 AC) so truncation must not leave
		// a split UTF-8 code point.
		ctx.scene = std::string(127U, 'a') + "\xE2\x82\xAC" + "tail";

		const AttributeMap attrs = build_common_metric_attributes(ctx);
		CHECK(validate_attribute_map(attrs).ok());

		REQUIRE(attrs.contains("gpu.name"));
		const std::string &gpu = std::get<std::string>(attrs.at("gpu.name").value);
		CHECK(gpu.size() == kMaxAutoMetricStringAttributeLength);
		CHECK(gpu.find('\n') == std::string::npos);
		CHECK(gpu.find('\t') == std::string::npos);

		REQUIRE(attrs.contains("cpu.cores"));
		CHECK(std::get<int64_t>(attrs.at("cpu.cores").value) == 14);

		REQUIRE(attrs.contains("ram.gb"));
		CHECK(std::get<double>(attrs.at("ram.gb").value) == doctest::Approx(36.13));

		REQUIRE(attrs.contains("res.x"));
		REQUIRE(attrs.contains("res.y"));
		CHECK(std::get<int64_t>(attrs.at("res.x").value) == 1920);
		CHECK(std::get<int64_t>(attrs.at("res.y").value) == 1080);

		REQUIRE(attrs.contains("scene"));
		const std::string &scene = std::get<std::string>(attrs.at("scene").value);
		CHECK(scene.size() == 127U);
		CHECK(scene == std::string(127U, 'a'));
	}

	SUBCASE("Omits empty, non-positive, and non-finite attributes") {
		CommonMetricContext ctx;
		ctx.gpu_name = "\r\n\t";
		ctx.cpu_cores = -2;
		ctx.ram_gb = std::numeric_limits<double>::quiet_NaN();
		ctx.resolution_x = 1280;
		ctx.resolution_y = 0;
		ctx.scene = "";

		const AttributeMap attrs = build_common_metric_attributes(ctx);
		CHECK(attrs.empty());

		ctx.ram_gb = std::numeric_limits<double>::infinity();
		CHECK(build_common_metric_attributes(ctx).empty());
	}
}

TEST_CASE("NetworkRateEstimator tracks host-ID baseline and computes bounded per-second rates") {
	NetworkRateEstimator estimator;
	CHECK_FALSE(estimator.has_baseline());

	NetworkTrafficSample initial_pop{5000.0, 2000.0, 50.0, 20.0};
	CHECK_FALSE(estimator.update(101U, 10.0, initial_pop).has_value());
	CHECK(estimator.has_baseline());
	CHECK(estimator.baseline_host_id() == 101U);

	// 2.0 seconds later on the same host: compute rates.
	NetworkTrafficSample interval_pop{2049.0, 1001.0, 40.0, 25.0};
	const std::optional<NetworkTrafficRates> rates = estimator.update(101U, 12.0, interval_pop);
	REQUIRE(rates.has_value());
	CHECK(rates->in_rate_bytes_per_sec == doctest::Approx(1025.0)); // round(2049 / 2) = 1025
	CHECK(rates->out_rate_bytes_per_sec == doctest::Approx(501.0)); // round(1001 / 2) = 501
	CHECK(rates->in_packets_per_sec == doctest::Approx(20.0));
	CHECK(rates->out_packets_per_sec == doctest::Approx(12.5));

	// Zero or negative elapsed time yields no emission.
	CHECK_FALSE(estimator.update(101U, 12.0, interval_pop).has_value());
	CHECK_FALSE(estimator.update(101U, 11.0, interval_pop).has_value());

	// Non-finite or negative counters are rejected safely.
	NetworkTrafficSample negative_pop{-10.0, 100.0, 1.0, 1.0};
	CHECK_FALSE(estimator.update(101U, 15.0, negative_pop).has_value());
	NetworkTrafficSample nan_pop{100.0, std::numeric_limits<double>::quiet_NaN(), 1.0, 1.0};
	CHECK_FALSE(estimator.update(101U, 16.0, nan_pop).has_value());

	// Changing host ID establishes a fresh baseline instead of dividing across hosts.
	CHECK_FALSE(estimator.update(202U, 20.0, initial_pop).has_value());
	CHECK(estimator.baseline_host_id() == 202U);
	const std::optional<NetworkTrafficRates> next_rates =
		estimator.update(202U, 24.0, NetworkTrafficSample{4000.0, 8000.0, 80.0, 160.0});
	REQUIRE(next_rates.has_value());
	CHECK(next_rates->in_rate_bytes_per_sec == doctest::Approx(1000.0));
	CHECK(next_rates->out_rate_bytes_per_sec == doctest::Approx(2000.0));
	CHECK(next_rates->in_packets_per_sec == doctest::Approx(20.0));
	CHECK(next_rates->out_packets_per_sec == doctest::Approx(40.0));

	// Host ID 0 resets baseline.
	CHECK_FALSE(estimator.update(0U, 25.0, interval_pop).has_value());
	CHECK_FALSE(estimator.has_baseline());
}

TEST_CASE("OS resident memory query and /proc/self/statm parser behave accurately") {
	const std::optional<uint64_t> rss = query_process_resident_memory_bytes();
	REQUIRE(rss.has_value());
	CHECK(*rss > 0U);
	CHECK(*rss < (uint64_t{1} << 40U)); // Sanity bound (< 1 TiB)

	const std::optional<uint64_t> parsed =
		parse_proc_statm_resident_bytes("123456 4096 1024 10 0 2048 0\n", 4096U);
	REQUIRE(parsed.has_value());
	CHECK(*parsed == 4096U * 4096U);

	const std::optional<uint64_t> tabs =
		parse_proc_statm_resident_bytes("  9000\t250\t100 ", 16384U);
	REQUIRE(tabs.has_value());
	CHECK(*tabs == 250U * 16384U);

	CHECK_FALSE(parse_proc_statm_resident_bytes("", 4096U).has_value());
	CHECK_FALSE(parse_proc_statm_resident_bytes("12345", 4096U).has_value());
	CHECK_FALSE(parse_proc_statm_resident_bytes("12345 0 0", 4096U).has_value());
	CHECK_FALSE(parse_proc_statm_resident_bytes("12345 abc 0", 4096U).has_value());
	CHECK_FALSE(parse_proc_statm_resident_bytes("12345 -5 0", 4096U).has_value());
	CHECK_FALSE(parse_proc_statm_resident_bytes("12345 100 0", 0U).has_value());
	CHECK_FALSE(parse_proc_statm_resident_bytes("12345 18446744073709551615 0", 4096U).has_value());
}

#if defined(_WIN32)
TEST_CASE("Windows working set grows after touching 64 MiB of newly committed memory") {
	const auto before = query_process_resident_memory_bytes();
	REQUIRE(before.has_value());
	REQUIRE(*before > 0U);

	constexpr std::size_t kBytes = 64U * 1024U * 1024U;
	const auto release = [](void *address) { ::VirtualFree(address, 0, MEM_RELEASE); };
	std::unique_ptr<void, decltype(release)> allocation(
		::VirtualAlloc(nullptr, kBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), release);
	REQUIRE(allocation != nullptr);
	SYSTEM_INFO system{};
	::GetSystemInfo(&system);
	auto *bytes = static_cast<volatile uint8_t *>(allocation.get());
	for (std::size_t offset = 0; offset < kBytes; offset += system.dwPageSize) {
		bytes[offset] = 1;
	}

	const auto after = query_process_resident_memory_bytes();
	REQUIRE(after.has_value());
	CHECK(*after > *before);
}
#endif

TEST_CASE("Concurrent scheduler, reservoir, and OS RSS queries are thread-safe") {
	std::vector<std::thread> workers;
	workers.reserve(4U);
	for (uint64_t worker_id = 0U; worker_id < 4U; ++worker_id) {
		workers.emplace_back([worker_id]() {
			AutoMetricsScheduler scheduler;
			AutoMetricsScheduleConfig cfg;
			cfg.frame_enabled = true;
			cfg.frame_interval_seconds = 1.0;
			cfg.memory_enabled = true;
			cfg.memory_interval_seconds = 2.0;
			scheduler.configure(cfg);
			scheduler.set_running(true);

			FrameTimeReservoir reservoir(1000U + worker_id);
			NetworkRateEstimator estimator;

			for (int step = 0; step < 50; ++step) {
				const double now = static_cast<double>(step) * 0.25;
				(void)reservoir.record_frame_time_ms(16.0 + static_cast<double>(worker_id));
				const DueAutoMetricCollectors due = scheduler.poll_due(now);
				if (due.frame) {
					const std::optional<double> sample = reservoir.consume_sample();
					CHECK(sample.has_value());
				}
				if (due.memory) {
					const std::optional<uint64_t> rss = query_process_resident_memory_bytes();
					CHECK(rss.has_value());
				}
				(void)estimator.update(1U + worker_id, now,
									   NetworkTrafficSample{128.0, 64.0, 2.0, 1.0});
			}
		});
	}
	for (std::thread &worker : workers) {
		worker.join();
	}
}
