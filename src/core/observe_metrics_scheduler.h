// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_records.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <string_view>

namespace observe::core {

inline constexpr std::size_t kAutoMetricCollectorCount = 4U;
inline constexpr std::size_t kMaxAutoMetricStringAttributeLength = 128U;

/// Independent opt-in automatic performance metric collectors.
enum class AutoMetricCollector : uint8_t {
	Frame = 0,
	Rendering = 1,
	Memory = 2,
	Network = 3,
};

/// Enable flags and emission intervals for all automatic metric collectors.
struct AutoMetricsScheduleConfig {
	bool frame_enabled = false;
	double frame_interval_seconds = 1.0;
	bool rendering_enabled = false;
	double rendering_interval_seconds = 1.0;
	bool memory_enabled = false;
	double memory_interval_seconds = 60.0;
	bool network_enabled = false;
	double network_interval_seconds = 10.0;

	[[nodiscard]] static AutoMetricsScheduleConfig
	from_observe_config(const ObserveConfig &config) noexcept;

	[[nodiscard]] bool any_enabled() const noexcept {
		return frame_enabled || rendering_enabled || memory_enabled || network_enabled;
	}
};

/// Bit-like struct indicating which automatic metric collectors are due on a poll tick.
struct DueAutoMetricCollectors {
	bool frame = false;
	bool rendering = false;
	bool memory = false;
	bool network = false;

	[[nodiscard]] bool any() const noexcept {
		return frame || rendering || memory || network;
	}
};

/// Clamps a collector interval into [kMinMetricIntervalSeconds, kMaxMetricIntervalSeconds].
/// NaN or negative infinities map to kMinMetricIntervalSeconds; positive infinity maps to
/// kMaxMetricIntervalSeconds.
[[nodiscard]] double clamp_auto_metric_interval_seconds(double seconds) noexcept;

/// Deterministic monotonic-clock scheduler for independent opt-in automatic metric collectors.
/// Not thread-safe; intended for single-owner main-loop invocation or external synchronization.
class AutoMetricsScheduler {
public:
	AutoMetricsScheduler() noexcept = default;

	/// Applies collector enable flags and clamped intervals.
	void configure(const AutoMetricsScheduleConfig &config) noexcept;
	/// Starts or stops metric scheduling; stopping clears pending baselines.
	void set_running(bool running) noexcept;
	/// Suspends or resumes scheduling across application background/pause transitions.
	void set_paused(bool paused) noexcept;
	/// Clears established baseline timestamps so the next active poll re-anchors deadlines.
	void reset_clock() noexcept;

	[[nodiscard]] bool is_running() const noexcept {
		return running_;
	}

	[[nodiscard]] bool is_paused() const noexcept {
		return paused_;
	}

	[[nodiscard]] bool is_collector_enabled(AutoMetricCollector collector) const noexcept;
	[[nodiscard]] double interval_seconds(AutoMetricCollector collector) const noexcept;
	[[nodiscard]] std::optional<double>
	next_due_seconds(AutoMetricCollector collector) const noexcept;

	/// Advances the scheduler to `monotonic_seconds` and returns collectors due for emission.
	/// On the first active call after start/reset, establishes baseline deadlines and returns none.
	/// Non-finite timestamps or calls while stopped/paused return none.
	[[nodiscard]] DueAutoMetricCollectors poll_due(double monotonic_seconds) noexcept;

private:
	struct CollectorState {
		bool enabled = false;
		double interval_seconds = kMinMetricIntervalSeconds;
		double next_due_seconds = 0.0;
	};

	[[nodiscard]] static std::size_t to_index(AutoMetricCollector collector) noexcept {
		return static_cast<std::size_t>(collector);
	}

	std::array<CollectorState, kAutoMetricCollectorCount> collectors_{};
	bool running_ = false;
	bool paused_ = false;
	bool clock_initialized_ = false;
	bool resume_shift_pending_ = false;
	double last_active_monotonic_seconds_ = 0.0;
};

/// Constant-memory Algorithm R (k = 1) reservoir sampler for per-frame durations in milliseconds.
/// Rejects non-finite and negative samples and supports deterministic RNG injection for testing.
class FrameTimeReservoir {
public:
	using IndexGenerator = std::function<uint64_t(uint64_t upper_exclusive)>;

	FrameTimeReservoir() noexcept;
	explicit FrameTimeReservoir(uint64_t seed) noexcept;
	explicit FrameTimeReservoir(IndexGenerator generator) noexcept;

	/// Records a frame duration in milliseconds. Returns false if non-finite or negative.
	bool record_frame_time_ms(double frame_time_ms) noexcept;

	/// Consumes and returns the selected representative sample for the completed interval,
	/// resetting the reservoir for the next interval. Returns std::nullopt if no valid samples
	/// were recorded.
	[[nodiscard]] std::optional<double> consume_sample() noexcept;

	void reset() noexcept;

	[[nodiscard]] uint64_t sample_count() const noexcept {
		return sample_count_;
	}

private:
	[[nodiscard]] uint64_t next_index(uint64_t upper_exclusive) noexcept;

	std::mt19937_64 prng_;
	IndexGenerator custom_generator_;
	uint64_t sample_count_ = 0U;
	double selected_ms_ = 0.0;
};

/// Shared device/runtime context attributes attached to automatic game performance metrics.
struct CommonMetricContext {
	std::string gpu_name;
	int64_t cpu_cores = 0;
	std::optional<double> ram_gb;
	int64_t resolution_x = 0;
	int64_t resolution_y = 0;
	std::string scene;
};

/// Converts physical memory bytes to GiB snapped to 0.01 precision. Returns std::nullopt for
/// non-positive or non-finite values.
[[nodiscard]] std::optional<double> physical_memory_bytes_to_gib(double bytes) noexcept;

/// Truncates a UTF-8 string to at most `max_bytes` bytes without splitting a multi-byte sequence
/// and strips ASCII control characters to keep metric attribute cardinality bounded and clean.
[[nodiscard]] std::string
sanitize_bounded_metric_string(std::string_view input,
							   std::size_t max_bytes = kMaxAutoMetricStringAttributeLength);

/// Builds bounded automatic metric attributes (`gpu.name`, `cpu.cores`, `ram.gb`, `res.x`, `res.y`,
/// `scene`), omitting missing, non-positive, or non-finite values and bounding string lengths.
[[nodiscard]] AttributeMap build_common_metric_attributes(const CommonMetricContext &context);

/// Raw cumulative or popped byte and packet counters observed for a network host.
struct NetworkTrafficSample {
	double received_bytes = 0.0;
	double sent_bytes = 0.0;
	double received_packets = 0.0;
	double sent_packets = 0.0;
};

/// Derived non-negative per-second network throughput and packet rates.
struct NetworkTrafficRates {
	double in_rate_bytes_per_sec = 0.0;
	double out_rate_bytes_per_sec = 0.0;
	double in_packets_per_sec = 0.0;
	double out_packets_per_sec = 0.0;
};

/// Tracks an ENet host-ID baseline across popped host statistics and computes bounded,
/// non-negative per-second byte and packet rates.
class NetworkRateEstimator {
public:
	NetworkRateEstimator() noexcept = default;

	/// Records a popped traffic sample for `host_id` at `monotonic_seconds`.
	/// The first observation for a given `host_id` establishes the baseline and returns
	/// std::nullopt. Subsequent observations for the same `host_id` with positive elapsed time
	/// and finite non-negative counters return computed rates.
	[[nodiscard]] std::optional<NetworkTrafficRates>
	update(uint64_t host_id, double monotonic_seconds, const NetworkTrafficSample &sample) noexcept;

	void reset() noexcept;

	[[nodiscard]] bool has_baseline() const noexcept {
		return has_baseline_;
	}

	[[nodiscard]] uint64_t baseline_host_id() const noexcept {
		return baseline_host_id_;
	}

private:
	bool has_baseline_ = false;
	uint64_t baseline_host_id_ = 0U;
	double last_sample_monotonic_seconds_ = 0.0;
};

/// Parses Linux/Android `/proc/self/statm` contents using `page_size_bytes` and returns the
/// resident set size in bytes, or std::nullopt if malformed or overflowing.
[[nodiscard]] std::optional<uint64_t>
parse_proc_statm_resident_bytes(std::string_view statm_contents, uint64_t page_size_bytes) noexcept;

/// Queries the current process resident memory (RSS) in bytes using `mach_task_basic_info` on
/// Apple platforms, `WorkingSetSize` on Windows, and `/proc/self/statm` on Linux and Android.
/// Returns std::nullopt if the measurement is unavailable or zero.
[[nodiscard]] std::optional<uint64_t> query_process_resident_memory_bytes() noexcept;

} // namespace observe::core
