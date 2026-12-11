// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>

namespace observe::transport {

struct DeliveryLimits {
	std::size_t accepted_record_capacity;
	std::size_t batch_size;
	std::uint32_t flush_interval_milliseconds;
	std::uint32_t attempt_timeout_milliseconds;
	std::uint32_t maximum_attempts;
	std::size_t spool_cap_bytes;
	std::size_t envelope_cap_bytes;
	std::size_t attachment_cap_bytes;
	std::size_t error_response_cap_bytes;
};

[[nodiscard]] DeliveryLimits get_default_delivery_limits() noexcept;

} // namespace observe::transport
