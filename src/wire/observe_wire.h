// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <string_view>

namespace observe::wire {

inline constexpr std::size_t kDefaultEnvelopeCapBytes = std::size_t{20} * 1024U * 1024U;

[[nodiscard]] std::string_view wire_module_name() noexcept;
[[nodiscard]] bool
validate_envelope_size_limit(std::size_t payload_bytes,
							 std::size_t max_bytes = kDefaultEnvelopeCapBytes) noexcept;

} // namespace observe::wire
