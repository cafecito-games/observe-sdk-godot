// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_transport.h"

#include "core/observe_config.h"
#include "wire/observe_wire.h"

namespace observe::transport {

DeliveryLimits get_default_delivery_limits() noexcept {
	return DeliveryLimits{
		.accepted_record_capacity = core::kDefaultMaxQueueCapacity,
		.batch_size = core::kDefaultBatchSize,
		.flush_interval_milliseconds = core::kDefaultFlushIntervalMs,
		.attempt_timeout_milliseconds = core::kDefaultAttemptTimeoutMs,
		.maximum_attempts = core::kDefaultMaxAttempts,
		.spool_cap_bytes = core::kDefaultMaxSpoolBytes,
		.envelope_cap_bytes = observe::wire::kDefaultEnvelopeCapBytes,
		.attachment_cap_bytes = core::kDefaultMaxAttachmentBytes,
		.error_response_cap_bytes = core::kDefaultMaxErrorResponseBytes,
	};
}

} // namespace observe::transport
