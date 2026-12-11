// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_transport.h"

#include "wire/observe_wire.h"

namespace observe::transport {

DeliveryLimits get_default_delivery_limits() noexcept {
	return DeliveryLimits{
		.accepted_record_capacity = 1024U,
		.batch_size = 100U,
		.flush_interval_milliseconds = 1000U,
		.attempt_timeout_milliseconds = 10000U,
		.maximum_attempts = 3U,
		.spool_cap_bytes = std::size_t{32} * 1024U * 1024U,
		.envelope_cap_bytes = observe::wire::kDefaultEnvelopeCapBytes,
		.attachment_cap_bytes = std::size_t{10} * 1024U * 1024U,
		.error_response_cap_bytes = std::size_t{64} * 1024U,
	};
}

} // namespace observe::transport
