// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_sampler.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace observe::core {

namespace {

[[nodiscard]] double uint64_to_unit_interval(uint64_t value) noexcept {
	constexpr double kInvTwoPow53 = 1.0 / 9007199254740992.0;
	return static_cast<double>(value >> 11U) * kInvTwoPow53;
}

[[nodiscard]] uint64_t read_big_endian_u64(std::span<const uint8_t, 8> bytes) noexcept {
	uint64_t result = 0U;
	for (const uint8_t byte : bytes) {
		result = (result << 8U) | static_cast<uint64_t>(byte);
	}
	return result;
}

[[nodiscard]] uint8_t hex_nibble(char ch) noexcept {
	if (ch >= '0' && ch <= '9') {
		return static_cast<uint8_t>(ch - '0');
	}
	return static_cast<uint8_t>(10 + (ch - 'a'));
}

[[nodiscard]] uint64_t parse_lower_64_bits(std::string_view trace_id) noexcept {
	uint64_t value = 0U;
	for (std::size_t i = 16U; i < 32U; ++i) {
		value = (value << 4U) | static_cast<uint64_t>(hex_nibble(trace_id[i]));
	}
	return value;
}

} // namespace

bool should_sample(double sample_rate, const RandomFillFn &rng) {
	if (!std::isfinite(sample_rate) || sample_rate <= 0.0) {
		return false;
	}
	if (sample_rate >= 1.0) {
		return true;
	}

	std::array<uint8_t, 8> bytes{};
	const Status status = rng ? rng(bytes) : fill_secure_random_bytes(bytes);
	if (!status.ok()) {
		return false;
	}

	const uint64_t raw = read_big_endian_u64(bytes);
	return uint64_to_unit_interval(raw) < sample_rate;
}

bool should_sample_trace(double sample_rate, std::string_view trace_id, const RandomFillFn &rng) {
	if (!std::isfinite(sample_rate) || sample_rate <= 0.0) {
		return false;
	}
	if (sample_rate >= 1.0) {
		return true;
	}
	if (is_valid_trace_id(trace_id)) {
		const uint64_t lower = parse_lower_64_bits(trace_id);
		return uint64_to_unit_interval(lower) < sample_rate;
	}
	return should_sample(sample_rate, rng);
}

} // namespace observe::core
