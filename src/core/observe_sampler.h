// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_ids.h"

#include <string_view>

namespace observe::core {

/// Evaluates an independent sampling decision for `sample_rate` in `[0.0, 1.0]`.
/// - Non-finite values and rates `<= 0.0` always return false without calling `rng`.
/// - Rates `>= 1.0` always return true without calling `rng`.
/// - Intermediate rates consume 8 big-endian random bytes from `rng` (or the
///   host OS CSPRNG when empty), failing closed (false) if random generation fails.
[[nodiscard]] bool should_sample(double sample_rate, const RandomFillFn &rng = {});

/// Evaluates a root trace sampling decision for `sample_rate` in `[0.0, 1.0]`.
/// - When `trace_id` is a valid 32-character lowercase hexadecimal trace ID,
///   the decision is deterministically derived from its lower 64 bits so root
///   sampling decisions are reproducible and monotonic across rates.
/// - Child spans inherit the root span's boolean decision rather than re-sampling.
/// - When `trace_id` is empty or invalid, falls back to `should_sample(sample_rate, rng)`.
[[nodiscard]] bool should_sample_trace(double sample_rate, std::string_view trace_id,
									   const RandomFillFn &rng = {});

} // namespace observe::core
