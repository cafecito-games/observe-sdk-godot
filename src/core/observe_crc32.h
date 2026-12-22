// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <span>

namespace observe::core {

// IEEE CRC32 shared by durable recovery records and independently committed crash blocks.
[[nodiscard]] inline uint32_t compute_crc32(std::span<const uint8_t> data) noexcept {
	uint32_t crc = 0xFFFFFFFFU;
	for (const uint8_t byte : data) {
		crc ^= static_cast<uint32_t>(byte);
		for (int bit = 0; bit < 8; ++bit) {
			const uint32_t mask = (crc & 1U) != 0U ? 0xEDB88320U : 0U;
			crc = (crc >> 1U) ^ mask;
		}
	}
	return ~crc;
}

} // namespace observe::core
