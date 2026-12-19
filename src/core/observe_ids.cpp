// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_ids.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>

#if defined(__APPLE__)
#include <Security/SecRandom.h>
#elif defined(_WIN32)
#include <windows.h>

#include <bcrypt.h>
#elif defined(__linux__) || defined(__ANDROID__)
#include <cerrno>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace observe::core {

namespace {

constexpr std::array<char, 16> kHexDigits = {
	'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
};

constexpr int kMaxAllZeroRetries = 8;

[[nodiscard]] bool is_lower_hex(char ch) noexcept {
	return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
}

[[nodiscard]] bool is_all_zero_bytes(std::span<const uint8_t> bytes) noexcept {
	return std::all_of(bytes.begin(), bytes.end(), [](uint8_t byte) { return byte == 0U; });
}

[[nodiscard]] bool is_non_zero_lower_hex(std::string_view value,
										 std::size_t expected_length) noexcept {
	if (value.size() != expected_length) {
		return false;
	}
	bool any_non_zero = false;
	for (const char ch : value) {
		if (!is_lower_hex(ch)) {
			return false;
		}
		if (ch != '0') {
			any_non_zero = true;
		}
	}
	return any_non_zero;
}

[[nodiscard]] std::string encode_lower_hex(std::span<const uint8_t> bytes) {
	std::string output;
	output.reserve(bytes.size() * 2U);
	for (const uint8_t byte : bytes) {
		output.push_back(kHexDigits[(byte >> 4U) & 0x0FU]);
		output.push_back(kHexDigits[byte & 0x0FU]);
	}
	return output;
}

void apply_uuid_v4_bits(std::array<uint8_t, 16> &bytes) noexcept {
	bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0FU) | 0x40U);
	bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3FU) | 0x80U);
}

[[nodiscard]] Status fill_bytes(std::span<uint8_t> destination, const RandomFillFn &rng) {
	if (rng) {
		return rng(destination);
	}
	return fill_secure_random_bytes(destination);
}

#if defined(__linux__) || defined(__ANDROID__)
[[nodiscard]] Status fill_from_urandom(std::span<uint8_t> destination) {
	const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return Status::failure(ErrorCode::InternalError,
							   "Failed to open /dev/urandom for secure random bytes.");
	}

	std::size_t offset = 0;
	while (offset < destination.size()) {
		const ssize_t read_count =
			::read(fd, destination.data() + offset, destination.size() - offset);
		if (read_count < 0) {
			if (errno == EINTR) {
				continue;
			}
			::close(fd);
			return Status::failure(ErrorCode::InternalError,
								   "Failed to read secure random bytes from /dev/urandom.");
		}
		if (read_count == 0) {
			::close(fd);
			return Status::failure(ErrorCode::InternalError,
								   "Unexpected end of stream reading /dev/urandom.");
		}
		offset += static_cast<std::size_t>(read_count);
	}

	::close(fd);
	return Status::success();
}
#endif

} // namespace

Status fill_secure_random_bytes(std::span<uint8_t> destination) {
	if (destination.empty()) {
		return Status::success();
	}

#if defined(__APPLE__)
	const int result =
		SecRandomCopyBytes(kSecRandomDefault, destination.size(), destination.data());
	if (result != errSecSuccess) {
		return Status::failure(ErrorCode::InternalError,
							   "SecRandomCopyBytes failed to provide secure random bytes.");
	}
	return Status::success();
#elif defined(_WIN32)
	if (destination.size() > std::numeric_limits<ULONG>::max() ||
		!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, destination.data(),
										  static_cast<ULONG>(destination.size()),
										  BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
		return Status::failure(ErrorCode::InternalError,
							   "BCryptGenRandom failed to provide secure random bytes.");
	}
	return Status::success();
#elif defined(__linux__) || defined(__ANDROID__)
	std::size_t offset = 0;
	while (offset < destination.size()) {
#if defined(SYS_getrandom)
		const long generated =
			::syscall(SYS_getrandom, destination.data() + offset, destination.size() - offset, 0U);
		if (generated < 0) {
			if (errno == EINTR) {
				continue;
			}
			if (errno == ENOSYS) {
				return fill_from_urandom(destination.subspan(offset));
			}
			return Status::failure(ErrorCode::InternalError,
								   "getrandom syscall failed to provide secure random bytes.");
		}
		if (generated == 0) {
			return Status::failure(ErrorCode::InternalError,
								   "getrandom syscall returned zero bytes.");
		}
		offset += static_cast<std::size_t>(generated);
#else
		return fill_from_urandom(destination.subspan(offset));
#endif
	}
	return Status::success();
#else
	return Status::failure(ErrorCode::Unavailable,
						   "Secure random generator is unavailable on this platform.");
#endif
}

std::string format_uuid_v4(std::span<const uint8_t, 16> bytes) {
	std::array<uint8_t, 16> copy{};
	std::copy(bytes.begin(), bytes.end(), copy.begin());
	apply_uuid_v4_bits(copy);

	std::string output;
	output.reserve(36U);
	for (std::size_t i = 0; i < copy.size(); ++i) {
		if (i == 4U || i == 6U || i == 8U || i == 10U) {
			output.push_back('-');
		}
		output.push_back(kHexDigits[(copy[i] >> 4U) & 0x0FU]);
		output.push_back(kHexDigits[copy[i] & 0x0FU]);
	}
	return output;
}

std::pair<Status, std::string> generate_uuid_v4(const RandomFillFn &rng) {
	std::array<uint8_t, 16> bytes{};
	Status status = fill_bytes(bytes, rng);
	if (!status.ok()) {
		return std::make_pair(std::move(status), std::string{});
	}
	return std::make_pair(Status::success(), format_uuid_v4(bytes));
}

std::pair<Status, std::string> generate_event_id(const RandomFillFn &rng) {
	std::array<uint8_t, 16> bytes{};
	Status status = fill_bytes(bytes, rng);
	if (!status.ok()) {
		return std::make_pair(std::move(status), std::string{});
	}
	apply_uuid_v4_bits(bytes);
	return std::make_pair(Status::success(), encode_lower_hex(bytes));
}

std::pair<Status, std::string> generate_trace_id(const RandomFillFn &rng) {
	std::array<uint8_t, 16> bytes{};
	for (int attempt = 0; attempt < kMaxAllZeroRetries; ++attempt) {
		Status status = fill_bytes(bytes, rng);
		if (!status.ok()) {
			return std::make_pair(std::move(status), std::string{});
		}
		if (!is_all_zero_bytes(bytes)) {
			return std::make_pair(Status::success(), encode_lower_hex(bytes));
		}
	}
	return std::make_pair(
		Status::failure(ErrorCode::InternalError,
						"Random source produced only zero bytes for trace identifier."),
		std::string{});
}

std::pair<Status, std::string> generate_span_id(const RandomFillFn &rng) {
	std::array<uint8_t, 8> bytes{};
	for (int attempt = 0; attempt < kMaxAllZeroRetries; ++attempt) {
		Status status = fill_bytes(bytes, rng);
		if (!status.ok()) {
			return std::make_pair(std::move(status), std::string{});
		}
		if (!is_all_zero_bytes(bytes)) {
			return std::make_pair(Status::success(), encode_lower_hex(bytes));
		}
	}
	return std::make_pair(
		Status::failure(ErrorCode::InternalError,
						"Random source produced only zero bytes for span identifier."),
		std::string{});
}

bool is_valid_event_id(std::string_view value) noexcept {
	return is_non_zero_lower_hex(value, 32U);
}

bool is_valid_trace_id(std::string_view value) noexcept {
	return is_non_zero_lower_hex(value, 32U);
}

bool is_valid_span_id(std::string_view value) noexcept {
	return is_non_zero_lower_hex(value, 16U);
}

bool is_valid_uuid(std::string_view value) noexcept {
	if (value.size() != 36U) {
		return false;
	}
	for (std::size_t i = 0; i < value.size(); ++i) {
		if (i == 8U || i == 13U || i == 18U || i == 23U) {
			if (value[i] != '-') {
				return false;
			}
		} else if (!is_lower_hex(value[i])) {
			return false;
		}
	}
	return true;
}

} // namespace observe::core
