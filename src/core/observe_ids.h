// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace observe::core {

/// Callback that fills the destination span with random bytes.
/// Production callers leave this empty to use the operating system CSPRNG.
using RandomFillFn = std::function<Status(std::span<uint8_t>)>;

/// Fills destination with cryptographically secure random bytes from the host OS.
/// Never falls back to weak or deterministic pseudo-random generators.
[[nodiscard]] Status fill_secure_random_bytes(std::span<uint8_t> destination);

/// Formats 16 bytes as a canonical lowercase hyphenated UUIDv4 string
/// (`xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx`), applying RFC 4122 version 4 and
/// variant bits to a local copy before encoding.
[[nodiscard]] std::string format_uuid_v4(std::span<const uint8_t, 16> bytes);

/// Generates a 36-character lowercase hyphenated UUIDv4 string.
[[nodiscard]] std::pair<Status, std::string> generate_uuid_v4(const RandomFillFn &rng = {});

/// Generates a 32-character lowercase hexadecimal event identifier with UUIDv4
/// version and variant bits set.
[[nodiscard]] std::pair<Status, std::string> generate_event_id(const RandomFillFn &rng = {});

/// Generates a 32-character lowercase hexadecimal trace identifier guaranteed
/// to be non-all-zero.
[[nodiscard]] std::pair<Status, std::string> generate_trace_id(const RandomFillFn &rng = {});

/// Generates a 16-character lowercase hexadecimal span identifier guaranteed
/// to be non-all-zero.
[[nodiscard]] std::pair<Status, std::string> generate_span_id(const RandomFillFn &rng = {});

/// Returns true if value is 32 lowercase hexadecimal characters and not all zero.
[[nodiscard]] bool is_valid_event_id(std::string_view value) noexcept;

/// Returns true if value is 32 lowercase hexadecimal characters and not all zero.
[[nodiscard]] bool is_valid_trace_id(std::string_view value) noexcept;

/// Returns true if value is 16 lowercase hexadecimal characters and not all zero.
[[nodiscard]] bool is_valid_span_id(std::string_view value) noexcept;

/// Returns true if value is a 36-character lowercase hyphenated UUID string
/// (`xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx`).
[[nodiscard]] bool is_valid_uuid(std::string_view value) noexcept;

} // namespace observe::core
