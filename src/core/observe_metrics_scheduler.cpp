// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_metrics_scheduler.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(_WIN32)
#include <windows.h>

#include <psapi.h>
#elif defined(__linux__) || defined(__ANDROID__)
#include <fstream>
#include <sstream>
#include <unistd.h>
#endif

namespace observe::core {

namespace {

[[nodiscard]] uint64_t default_reservoir_seed() noexcept {
	try {
		std::random_device device;
		const uint64_t high = static_cast<uint64_t>(device());
		const uint64_t low = static_cast<uint64_t>(device());
		return (high << 32U) ^ low;
	} catch (...) {
		const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
		return static_cast<uint64_t>(now) ^ 0x9E3779B97F4A7C15ULL;
	}
}

[[nodiscard]] bool is_finite_non_negative(double value) noexcept {
	return std::isfinite(value) && value >= 0.0;
}

} // namespace

AutoMetricsScheduleConfig
AutoMetricsScheduleConfig::from_observe_config(const ObserveConfig &config) noexcept {
	AutoMetricsScheduleConfig out;
	out.frame_enabled = config.auto_metrics_frame_enabled;
	out.frame_interval_seconds =
		clamp_auto_metric_interval_seconds(config.auto_metrics_frame_interval_seconds);
	out.rendering_enabled = config.auto_metrics_rendering_enabled;
	out.rendering_interval_seconds =
		clamp_auto_metric_interval_seconds(config.auto_metrics_rendering_interval_seconds);
	out.memory_enabled = config.auto_metrics_memory_enabled;
	out.memory_interval_seconds =
		clamp_auto_metric_interval_seconds(config.auto_metrics_memory_interval_seconds);
	out.network_enabled = config.auto_metrics_network_enabled;
	out.network_interval_seconds =
		clamp_auto_metric_interval_seconds(config.auto_metrics_network_interval_seconds);
	return out;
}

double clamp_auto_metric_interval_seconds(double seconds) noexcept {
	if (std::isnan(seconds)) {
		return kMinMetricIntervalSeconds;
	}
	if (!std::isfinite(seconds)) {
		return (seconds > 0.0) ? kMaxMetricIntervalSeconds : kMinMetricIntervalSeconds;
	}
	return std::clamp(seconds, kMinMetricIntervalSeconds, kMaxMetricIntervalSeconds);
}

void AutoMetricsScheduler::configure(const AutoMetricsScheduleConfig &config) noexcept {
	collectors_[to_index(AutoMetricCollector::Frame)] = CollectorState{
		config.frame_enabled,
		clamp_auto_metric_interval_seconds(config.frame_interval_seconds),
		0.0,
	};
	collectors_[to_index(AutoMetricCollector::Rendering)] = CollectorState{
		config.rendering_enabled,
		clamp_auto_metric_interval_seconds(config.rendering_interval_seconds),
		0.0,
	};
	collectors_[to_index(AutoMetricCollector::Memory)] = CollectorState{
		config.memory_enabled,
		clamp_auto_metric_interval_seconds(config.memory_interval_seconds),
		0.0,
	};
	collectors_[to_index(AutoMetricCollector::Network)] = CollectorState{
		config.network_enabled,
		clamp_auto_metric_interval_seconds(config.network_interval_seconds),
		0.0,
	};
	reset_clock();
}

void AutoMetricsScheduler::set_running(bool running) noexcept {
	if (running_ == running) {
		return;
	}
	running_ = running;
	reset_clock();
}

void AutoMetricsScheduler::set_paused(bool paused) noexcept {
	if (paused_ == paused) {
		return;
	}
	paused_ = paused;
	if (!paused_ && clock_initialized_) {
		resume_shift_pending_ = true;
	}
}

void AutoMetricsScheduler::reset_clock() noexcept {
	clock_initialized_ = false;
	resume_shift_pending_ = false;
	last_active_monotonic_seconds_ = 0.0;
	for (CollectorState &state : collectors_) {
		state.next_due_seconds = 0.0;
	}
}

bool AutoMetricsScheduler::is_collector_enabled(AutoMetricCollector collector) const noexcept {
	return collectors_[to_index(collector)].enabled;
}

double AutoMetricsScheduler::interval_seconds(AutoMetricCollector collector) const noexcept {
	return collectors_[to_index(collector)].interval_seconds;
}

std::optional<double>
AutoMetricsScheduler::next_due_seconds(AutoMetricCollector collector) const noexcept {
	const CollectorState &state = collectors_[to_index(collector)];
	if (!running_ || !clock_initialized_ || !state.enabled) {
		return std::nullopt;
	}
	return state.next_due_seconds;
}

DueAutoMetricCollectors AutoMetricsScheduler::poll_due(double monotonic_seconds) noexcept {
	DueAutoMetricCollectors due;
	if (!running_ || paused_ || !std::isfinite(monotonic_seconds)) {
		return due;
	}

	if (!clock_initialized_) {
		clock_initialized_ = true;
		resume_shift_pending_ = false;
		last_active_monotonic_seconds_ = monotonic_seconds;
		for (CollectorState &state : collectors_) {
			if (state.enabled) {
				state.next_due_seconds = monotonic_seconds + state.interval_seconds;
			}
		}
		return due;
	}

	if (resume_shift_pending_) {
		resume_shift_pending_ = false;
		const double paused_delta = monotonic_seconds - last_active_monotonic_seconds_;
		if (std::isfinite(paused_delta) && paused_delta > 0.0) {
			for (CollectorState &state : collectors_) {
				if (state.enabled) {
					state.next_due_seconds += paused_delta;
				}
			}
		}
		last_active_monotonic_seconds_ = monotonic_seconds;
		return due;
	}

	if (monotonic_seconds < last_active_monotonic_seconds_) {
		return due;
	}
	last_active_monotonic_seconds_ = monotonic_seconds;

	const auto check_collector = [&](AutoMetricCollector collector) noexcept -> bool {
		CollectorState &state = collectors_[to_index(collector)];
		if (!state.enabled) {
			return false;
		}
		if (monotonic_seconds + 1e-9 < state.next_due_seconds) {
			return false;
		}
		state.next_due_seconds += state.interval_seconds;
		if (state.next_due_seconds <= monotonic_seconds + 1e-9) {
			state.next_due_seconds = monotonic_seconds + state.interval_seconds;
		}
		return true;
	};

	due.frame = check_collector(AutoMetricCollector::Frame);
	due.rendering = check_collector(AutoMetricCollector::Rendering);
	due.memory = check_collector(AutoMetricCollector::Memory);
	due.network = check_collector(AutoMetricCollector::Network);
	return due;
}

FrameTimeReservoir::FrameTimeReservoir() noexcept : prng_(default_reservoir_seed()) {}

FrameTimeReservoir::FrameTimeReservoir(uint64_t seed) noexcept : prng_(seed) {}

FrameTimeReservoir::FrameTimeReservoir(IndexGenerator generator) noexcept
	: prng_(0U), custom_generator_(std::move(generator)) {}

bool FrameTimeReservoir::record_frame_time_ms(double frame_time_ms) noexcept {
	if (!is_finite_non_negative(frame_time_ms)) {
		return false;
	}
	++sample_count_;
	if (sample_count_ == 1U) {
		selected_ms_ = frame_time_ms;
		return true;
	}
	if (next_index(sample_count_) == 0U) {
		selected_ms_ = frame_time_ms;
	}
	return true;
}

std::optional<double> FrameTimeReservoir::consume_sample() noexcept {
	if (sample_count_ == 0U) {
		return std::nullopt;
	}
	const double sample = selected_ms_;
	reset();
	return sample;
}

void FrameTimeReservoir::reset() noexcept {
	sample_count_ = 0U;
	selected_ms_ = 0.0;
}

uint64_t FrameTimeReservoir::next_index(uint64_t upper_exclusive) noexcept {
	if (upper_exclusive <= 1U) {
		return 0U;
	}
	if (custom_generator_) {
		try {
			return custom_generator_(upper_exclusive) % upper_exclusive;
		} catch (...) {
			return 0U;
		}
	}
	std::uniform_int_distribution<uint64_t> distribution(0U, upper_exclusive - 1U);
	return distribution(prng_);
}

std::optional<double> physical_memory_bytes_to_gib(double bytes) noexcept {
	if (!std::isfinite(bytes) || bytes <= 0.0) {
		return std::nullopt;
	}
	constexpr double kBytesPerGiB = 1024.0 * 1024.0 * 1024.0;
	const double gib = bytes / kBytesPerGiB;
	if (!std::isfinite(gib) || gib <= 0.0) {
		return std::nullopt;
	}
	const double snapped = std::round(gib * 100.0) / 100.0;
	if (!std::isfinite(snapped) || snapped <= 0.0) {
		return std::nullopt;
	}
	return snapped;
}

std::string sanitize_bounded_metric_string(std::string_view input, std::size_t max_bytes) {
	std::string sanitized;
	sanitized.reserve(std::min(input.size(), max_bytes));
	for (const char ch : input) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		if (byte < 0x20U || byte == 0x7FU) {
			continue;
		}
		if (sanitized.size() >= max_bytes) {
			break;
		}
		sanitized.push_back(ch);
	}

	// Trim any trailing incomplete UTF-8 multi-byte sequence if truncation split a code point.
	if (!sanitized.empty() && sanitized.size() == max_bytes) {
		std::size_t idx = sanitized.size();
		while (idx > 0U && (static_cast<unsigned char>(sanitized[idx - 1U]) & 0xC0U) == 0x80U) {
			--idx;
		}
		if (idx > 0U) {
			const unsigned char lead = static_cast<unsigned char>(sanitized[idx - 1U]);
			std::size_t expected_len = 1U;
			if ((lead & 0x80U) == 0x00U) {
				expected_len = 1U;
			} else if ((lead & 0xE0U) == 0xC0U) {
				expected_len = 2U;
			} else if ((lead & 0xF0U) == 0xE0U) {
				expected_len = 3U;
			} else if ((lead & 0xF8U) == 0xF0U) {
				expected_len = 4U;
			} else {
				expected_len = 0U;
			}
			const std::size_t actual_len = sanitized.size() - (idx - 1U);
			if (expected_len == 0U || actual_len < expected_len) {
				sanitized.resize(idx - 1U);
			}
		}
	}

	return sanitized;
}

AttributeMap build_common_metric_attributes(const CommonMetricContext &context) {
	AttributeMap attributes;

	if (!context.gpu_name.empty()) {
		std::string gpu = sanitize_bounded_metric_string(context.gpu_name);
		if (!gpu.empty()) {
			attributes.emplace("gpu.name", AttributeValue(std::move(gpu)));
		}
	}

	if (context.cpu_cores > 0) {
		attributes.emplace("cpu.cores", AttributeValue(context.cpu_cores));
	}

	if (context.ram_gb.has_value() && std::isfinite(*context.ram_gb) && *context.ram_gb > 0.0) {
		const double snapped = std::round(*context.ram_gb * 100.0) / 100.0;
		if (std::isfinite(snapped) && snapped > 0.0) {
			attributes.emplace("ram.gb", AttributeValue(snapped));
		}
	}

	if (context.resolution_x > 0 && context.resolution_y > 0) {
		attributes.emplace("res.x", AttributeValue(context.resolution_x));
		attributes.emplace("res.y", AttributeValue(context.resolution_y));
	}

	if (!context.scene.empty()) {
		std::string scene = sanitize_bounded_metric_string(context.scene);
		if (!scene.empty()) {
			attributes.emplace("scene", AttributeValue(std::move(scene)));
		}
	}

	return attributes;
}

std::optional<NetworkTrafficRates>
NetworkRateEstimator::update(uint64_t host_id, double monotonic_seconds,
							 const NetworkTrafficSample &sample) noexcept {
	if (host_id == 0U || !std::isfinite(monotonic_seconds)) {
		reset();
		return std::nullopt;
	}

	if (!has_baseline_ || host_id != baseline_host_id_) {
		has_baseline_ = true;
		baseline_host_id_ = host_id;
		last_sample_monotonic_seconds_ = monotonic_seconds;
		return std::nullopt;
	}

	const double elapsed = monotonic_seconds - last_sample_monotonic_seconds_;
	if (!std::isfinite(elapsed) || elapsed <= 0.0) {
		if (monotonic_seconds < last_sample_monotonic_seconds_) {
			last_sample_monotonic_seconds_ = monotonic_seconds;
		}
		return std::nullopt;
	}

	last_sample_monotonic_seconds_ = monotonic_seconds;

	if (!is_finite_non_negative(sample.received_bytes) ||
		!is_finite_non_negative(sample.sent_bytes) ||
		!is_finite_non_negative(sample.received_packets) ||
		!is_finite_non_negative(sample.sent_packets)) {
		return std::nullopt;
	}

	NetworkTrafficRates rates;
	rates.in_rate_bytes_per_sec = std::round(sample.received_bytes / elapsed);
	rates.out_rate_bytes_per_sec = std::round(sample.sent_bytes / elapsed);
	rates.in_packets_per_sec = sample.received_packets / elapsed;
	rates.out_packets_per_sec = sample.sent_packets / elapsed;

	if (!is_finite_non_negative(rates.in_rate_bytes_per_sec) ||
		!is_finite_non_negative(rates.out_rate_bytes_per_sec) ||
		!is_finite_non_negative(rates.in_packets_per_sec) ||
		!is_finite_non_negative(rates.out_packets_per_sec)) {
		return std::nullopt;
	}

	return rates;
}

void NetworkRateEstimator::reset() noexcept {
	has_baseline_ = false;
	baseline_host_id_ = 0U;
	last_sample_monotonic_seconds_ = 0.0;
}

std::optional<uint64_t> parse_proc_statm_resident_bytes(std::string_view statm_contents,
														uint64_t page_size_bytes) noexcept {
	if (page_size_bytes == 0U || statm_contents.empty()) {
		return std::nullopt;
	}

	const auto skip_spaces = [&](std::size_t pos) noexcept -> std::size_t {
		while (pos < statm_contents.size() &&
			   (statm_contents[pos] == ' ' || statm_contents[pos] == '\t' ||
				statm_contents[pos] == '\r' || statm_contents[pos] == '\n')) {
			++pos;
		}
		return pos;
	};

	const auto find_token_end = [&](std::size_t pos) noexcept -> std::size_t {
		while (pos < statm_contents.size() && statm_contents[pos] != ' ' &&
			   statm_contents[pos] != '\t' && statm_contents[pos] != '\r' &&
			   statm_contents[pos] != '\n') {
			++pos;
		}
		return pos;
	};

	// First token: total virtual program size in pages.
	const std::size_t first_start = skip_spaces(0U);
	const std::size_t first_end = find_token_end(first_start);
	if (first_start == first_end) {
		return std::nullopt;
	}

	// Second token: resident set size in pages.
	const std::size_t second_start = skip_spaces(first_end);
	const std::size_t second_end = find_token_end(second_start);
	if (second_start == second_end) {
		return std::nullopt;
	}

	uint64_t resident_pages = 0U;
	const char *begin = statm_contents.data() + second_start;
	const char *end = statm_contents.data() + second_end;
	const auto [ptr, ec] = std::from_chars(begin, end, resident_pages);
	if (ec != std::errc{} || ptr != end || resident_pages == 0U) {
		return std::nullopt;
	}

	if (resident_pages > std::numeric_limits<uint64_t>::max() / page_size_bytes) {
		return std::nullopt;
	}

	return resident_pages * page_size_bytes;
}

std::optional<uint64_t> query_process_resident_memory_bytes() noexcept {
#if defined(__APPLE__)
	mach_task_basic_info info{};
	mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
	const kern_return_t result = task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
										   reinterpret_cast<task_info_t>(&info), &count);
	if (result != KERN_SUCCESS || info.resident_size == 0U) {
		return std::nullopt;
	}
	return static_cast<uint64_t>(info.resident_size);
#elif defined(_WIN32)
	PROCESS_MEMORY_COUNTERS counters{};
	if (!::K32GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters)) ||
		counters.WorkingSetSize == 0U) {
		return std::nullopt;
	}
	return static_cast<uint64_t>(counters.WorkingSetSize);
#elif defined(__linux__) || defined(__ANDROID__)
	try {
		const long page_size = ::sysconf(_SC_PAGESIZE);
		if (page_size <= 0) {
			return std::nullopt;
		}
		std::ifstream stream("/proc/self/statm");
		if (!stream.is_open()) {
			return std::nullopt;
		}
		std::string line;
		if (!std::getline(stream, line)) {
			return std::nullopt;
		}
		return parse_proc_statm_resident_bytes(line, static_cast<uint64_t>(page_size));
	} catch (...) {
		return std::nullopt;
	}
#else
	return std::nullopt;
#endif
}

} // namespace observe::core
