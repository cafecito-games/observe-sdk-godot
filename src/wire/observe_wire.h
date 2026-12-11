// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "wire/observe_envelope.h"
#include "wire/observe_json.h"

#include <cstddef>
#include <string_view>

namespace observe::wire {

inline constexpr std::size_t kDefaultEnvelopeCapBytes = kDefaultMaxEnvelopeBytes;
inline constexpr std::size_t kDefaultAttachmentCapBytes = kDefaultMaxAttachmentBytes;

[[nodiscard]] std::string_view wire_module_name() noexcept;
[[nodiscard]] bool
validate_envelope_size_limit(std::size_t payload_bytes,
							 std::size_t max_bytes = kDefaultEnvelopeCapBytes) noexcept;
[[nodiscard]] bool
validate_attachment_size_limit(std::size_t payload_bytes,
							   std::size_t max_bytes = kDefaultAttachmentCapBytes) noexcept;

} // namespace observe::wire
