// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <cstdint>
#include <span>

namespace observe::platform {

// Fills `out` with cryptographically secure random bytes obtained from the operating system.
// Fails closed with ErrorCode::Unavailable or ErrorCode::IoError if OS randomness cannot be
// obtained; never falls back to a non-cryptographic generator.
// Thread safety: safe to call concurrently from any thread.
// Ownership: writes directly into caller-provided `out`; an empty span succeeds immediately.
[[nodiscard]] core::Status fill_secure_random_bytes(std::span<uint8_t> out);

} // namespace observe::platform
