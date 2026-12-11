// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "wire/observe_wire.h"

namespace observe::wire {

std::string_view wire_module_name() noexcept {
	return "observe-wire";
}

bool validate_envelope_size_limit(std::size_t payload_bytes, std::size_t max_bytes) noexcept {
	return max_bytes > 0U && payload_bytes <= max_bytes;
}

bool validate_attachment_size_limit(std::size_t payload_bytes, std::size_t max_bytes) noexcept {
	return max_bytes > 0U && payload_bytes <= max_bytes;
}

} // namespace observe::wire
