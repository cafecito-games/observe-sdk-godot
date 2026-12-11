// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace observe::wire {

inline constexpr std::size_t kDefaultMaxEnvelopeBytes = std::size_t{20} * 1024U * 1024U;
inline constexpr std::size_t kDefaultMaxAttachmentBytes = std::size_t{10} * 1024U * 1024U;

struct EncodeOptions {
	std::string sdk_name;
	std::string sdk_version;
	std::size_t max_envelope_bytes = kDefaultMaxEnvelopeBytes;
	std::size_t max_attachment_bytes = kDefaultMaxAttachmentBytes;
};

struct EncodedEnvelope {
	std::vector<uint8_t> bytes;
	std::string envelope_event_id;
	core::PriorityClass priority = core::PriorityClass::Standard;
	std::size_t item_count = 0U;
};

[[nodiscard]] std::pair<core::Status, EncodedEnvelope>
encode_batch(const core::TelemetryBatch &batch, const EncodeOptions &options);

[[nodiscard]] std::string build_auth_header(std::string_view project_key, std::string_view sdk_name,
											std::string_view sdk_version);

[[nodiscard]] std::string redact_auth_header(std::string_view header);

[[nodiscard]] std::string build_envelope_path(std::string_view project_id);

[[nodiscard]] bool is_valid_debug_id(std::string_view debug_id) noexcept;

[[nodiscard]] std::string sanitize_attachment_filename(std::string_view filename,
													   std::string_view attachment_type);

[[nodiscard]] std::string format_rfc3339_utc(double epoch_seconds);

} // namespace observe::wire
