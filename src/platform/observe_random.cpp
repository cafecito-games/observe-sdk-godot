// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_random.h"

#include <cerrno>
#include <cstring>
#include <limits>
#include <string>

#if defined(__APPLE__)
#include <Security/SecRandom.h>
#elif defined(_WIN32)
#include <windows.h>

#include <bcrypt.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace observe::platform {

namespace {

#if defined(__linux__)
std::string format_errno_message(int error_number) {
	char buffer[128] = {};
#if defined(_GNU_SOURCE) && !defined(__ANDROID__)
	const char *result = ::strerror_r(error_number, buffer, sizeof(buffer));
	if (result != nullptr && result[0] != '\0') {
		return std::string(result);
	}
#else
	if (::strerror_r(error_number, buffer, sizeof(buffer)) == 0 && buffer[0] != '\0') {
		return std::string(buffer);
	}
#endif
	return "errno " + std::to_string(error_number);
}
#endif

} // namespace

core::Status fill_secure_random_bytes(std::span<uint8_t> out) {
	if (out.empty()) {
		return core::Status::success();
	}

#if defined(__APPLE__)
	if (SecRandomCopyBytes(kSecRandomDefault, out.size(), out.data()) != errSecSuccess) {
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "Operating system secure random generator failed");
	}
	return core::Status::success();
#elif defined(_WIN32)
	if (out.size() > std::numeric_limits<ULONG>::max() ||
		!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()),
										  BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "Operating system secure random generator failed");
	}
	return core::Status::success();
#elif defined(__linux__)
	std::size_t offset = 0;
	bool fallback_to_urandom = false;

	while (offset < out.size()) {
#if defined(SYS_getrandom)
		const long bytes_read =
			::syscall(SYS_getrandom, out.data() + offset, out.size() - offset, 0);
		if (bytes_read > 0) {
			offset += static_cast<std::size_t>(bytes_read);
			continue;
		}
		if (bytes_read == -1 && errno == EINTR) {
			continue;
		}
		if (bytes_read == -1 && errno == ENOSYS) {
			fallback_to_urandom = true;
			break;
		}
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "getrandom failed: " + format_errno_message(errno));
#else
		fallback_to_urandom = true;
		break;
#endif
	}

	if (!fallback_to_urandom) {
		if (offset != out.size()) {
			return core::Status::failure(core::ErrorCode::Unavailable,
										 "Incomplete read from getrandom");
		}
		return core::Status::success();
	}

	const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "Failed to open /dev/urandom: " + format_errno_message(errno));
	}

	while (offset < out.size()) {
		const ssize_t bytes_read = ::read(fd, out.data() + offset, out.size() - offset);
		if (bytes_read > 0) {
			offset += static_cast<std::size_t>(bytes_read);
			continue;
		}
		if (bytes_read == -1 && errno == EINTR) {
			continue;
		}
		const int saved_errno = (bytes_read == 0) ? EIO : errno;
		::close(fd);
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to read /dev/urandom: " +
										 format_errno_message(saved_errno));
	}

	::close(fd);
	return core::Status::success();
#else
	return core::Status::failure(core::ErrorCode::Unavailable,
								 "Cryptographic random source is unsupported on this platform");
#endif
}

} // namespace observe::platform
