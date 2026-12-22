// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace observe::platform {

inline constexpr std::size_t kDefaultMaxDebugImages = 1024U;

// Formats the little-endian Windows GUID fields shared by PE and ELF debug IDs.
[[nodiscard]] std::string format_windows_guid(std::span<const uint8_t, 16> bytes);

// Converts a raw ELF NT_GNU_BUILD_ID descriptor into a canonical 36-character lowercase
// hyphenated UUID matching Observe's ELF debug-ID rule:
// - Rejects build IDs shorter than 16 bytes (never zero-pads).
// - Bytes [0:4], [4:6], and [6:8] are interpreted as little-endian fields and reversed.
// - Bytes [8:16] are preserved in big-endian order.
// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] std::optional<std::string>
format_elf_build_id_to_debug_uuid(std::span<const uint8_t> build_id);

// Formats a 16-byte Mach-O LC_UUID into a canonical 36-character lowercase hyphenated UUID.
// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] std::string format_macho_uuid_to_debug_uuid(std::span<const uint8_t, 16> uuid_bytes);

// Formats raw identifier bytes (such as an ELF build ID or Mach-O UUID) as lowercase hexadecimal.
// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] std::string format_code_id_hex(std::span<const uint8_t> raw_bytes);

// Normalizes a 36-character hyphenated UUID (case-insensitive) into canonical lowercase form.
// Returns std::nullopt if `input` is not a valid 36-character hyphenated hexadecimal UUID.
// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] std::optional<std::string> normalize_debug_uuid(std::string_view input);

// Enumerates loaded binary debug images in the current process for native frame symbolication.
// - Windows: copies the active PE snapshot. Empty when stopped or invalidated.
// - Apple targets: queries dyld headers, LC_UUID, and __TEXT segment bounds (`type = "macho"`).
// - Linux/Android targets: queries dl_iterate_phdr, lowest PT_LOAD span, and NT_GNU_BUILD_ID
//   (`type = "elf"`).
// Caps output at `min(max_images, 1024)`. Images without a valid debug identifier or non-zero
// image size are omitted.
// Thread safety: safe to call on healthy threads; not async-signal-safe (crash handlers must
// snapshot images ahead of time rather than calling dyld/dl_iterate_phdr in fatal context).
[[nodiscard]] std::vector<core::DebugImageRecord>
enumerate_loaded_debug_images(std::size_t max_images = kDefaultMaxDebugImages);

// Finds the index of the debug image covering `instruction_address` (half-open range
// `[image_address, image_address + image_size)`), or std::nullopt if none matches.
// Thread safety: pure function, safe to call concurrently from any thread.
[[nodiscard]] std::optional<std::size_t>
find_debug_image_for_address(std::span<const core::DebugImageRecord> images,
							 uint64_t instruction_address) noexcept;

} // namespace observe::platform
