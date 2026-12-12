// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_fs.h"

#include "platform/observe_random.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace observe::platform {

namespace {

std::string format_errno_message(int error_number) {
	char buffer[128] = {};
#if defined(_GNU_SOURCE) && !defined(__ANDROID__) && !defined(__APPLE__)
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

std::string to_lowercase_hex(std::span<const uint8_t> bytes) {
	static constexpr char kHexDigits[] = "0123456789abcdef";
	std::string out;
	out.resize(bytes.size() * 2U);
	for (std::size_t index = 0; index < bytes.size(); ++index) {
		out[index * 2U] = kHexDigits[(bytes[index] >> 4U) & 0x0FU];
		out[index * 2U + 1U] = kHexDigits[bytes[index] & 0x0FU];
	}
	return out;
}

bool sync_descriptor_durable(int fd) noexcept {
#if defined(__APPLE__)
	if (::fcntl(fd, F_FULLFSYNC) == 0) {
		return true;
	}
	if (errno == ENOTSUP || errno == EINVAL || errno == ENOTTY) {
		return ::fsync(fd) == 0;
	}
	return false;
#else
	return ::fsync(fd) == 0;
#endif
}

bool contains_embedded_nul(const std::filesystem::path &path) noexcept {
	return path.native().find('\0') != std::filesystem::path::string_type::npos;
}

bool has_parent_traversal_component(const std::filesystem::path &path) {
	for (const auto &component : path) {
		if (component == "..") {
			return true;
		}
	}
	return false;
}

bool is_strictly_within_root(const std::filesystem::path &canonical_path,
							 const std::filesystem::path &canonical_root) {
	auto root_it = canonical_root.begin();
	auto path_it = canonical_path.begin();
	for (; root_it != canonical_root.end(); ++root_it, ++path_it) {
		if (path_it == canonical_path.end()) {
			return false;
		}
		if (*root_it != *path_it) {
			return false;
		}
	}
	return path_it != canonical_path.end();
}

} // namespace

core::Status atomic_write_file(const std::filesystem::path &target_path,
							   std::span<const uint8_t> data) {
	if (target_path.empty() || contains_embedded_nul(target_path) || !target_path.has_filename()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Target path must specify a valid file name");
	}
	const std::filesystem::path file_name = target_path.filename();
	if (file_name == "." || file_name == "..") {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Target path must not end with '.' or '..'");
	}

	std::filesystem::path parent_dir = target_path.parent_path();
	if (parent_dir.empty()) {
		parent_dir = ".";
	}

	std::array<uint8_t, 16> random_bytes{};
	const core::Status random_status = fill_secure_random_bytes(random_bytes);
	if (!random_status.ok()) {
		return random_status;
	}

	const std::filesystem::path temp_path = parent_dir / (".tmp-" + to_lowercase_hex(random_bytes));

	const int fd =
		::open(temp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		return core::Status::failure(core::ErrorCode::IoError, "Failed to create temporary file: " +
																   format_errno_message(errno));
	}

	std::size_t written = 0;
	while (written < data.size()) {
		const ssize_t count = ::write(fd, data.data() + written, data.size() - written);
		if (count > 0) {
			written += static_cast<std::size_t>(count);
			continue;
		}
		if (count == -1 && errno == EINTR) {
			continue;
		}
		const int saved_errno = (count == 0) ? EIO : errno;
		::close(fd);
		::unlink(temp_path.c_str());
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to write temporary file: " +
										 format_errno_message(saved_errno));
	}

	if (!sync_descriptor_durable(fd)) {
		const int saved_errno = errno;
		::close(fd);
		::unlink(temp_path.c_str());
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to sync temporary file: " +
										 format_errno_message(saved_errno));
	}

	if (::close(fd) != 0) {
		const int saved_errno = errno;
		::unlink(temp_path.c_str());
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to close temporary file: " +
										 format_errno_message(saved_errno));
	}

	if (::rename(temp_path.c_str(), target_path.c_str()) != 0) {
		const int saved_errno = errno;
		::unlink(temp_path.c_str());
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to rename temporary file into place: " +
										 format_errno_message(saved_errno));
	}

	const int dir_fd = ::open(parent_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir_fd < 0) {
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to open parent directory for sync: " +
										 format_errno_message(errno));
	}

	const bool dir_synced = sync_descriptor_durable(dir_fd);
	const int saved_errno = errno;
	::close(dir_fd);
	if (!dir_synced) {
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to sync parent directory: " +
										 format_errno_message(saved_errno));
	}

	return core::Status::success();
}

core::Status validate_contained_path(const std::filesystem::path &candidate,
									 const std::vector<std::filesystem::path> &approved_roots,
									 std::filesystem::path &canonical_out) {
	canonical_out.clear();

	if (candidate.empty() || contains_embedded_nul(candidate)) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Candidate path is empty or contains invalid bytes");
	}
	if (approved_roots.empty()) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "No approved root directories configured");
	}
	if (has_parent_traversal_component(candidate)) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Candidate path contains forbidden parent traversal");
	}

	std::error_code ec;
	const std::filesystem::path canonical_candidate = std::filesystem::canonical(candidate, ec);
	if (ec || canonical_candidate.empty()) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Candidate path could not be canonicalized");
	}

	struct stat file_stat = {};
	if (::lstat(canonical_candidate.c_str(), &file_stat) != 0 || !S_ISREG(file_stat.st_mode)) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Candidate path must resolve to a regular file");
	}

	for (const std::filesystem::path &root : approved_roots) {
		if (root.empty() || contains_embedded_nul(root)) {
			continue;
		}
		std::error_code root_ec;
		const std::filesystem::path canonical_root = std::filesystem::canonical(root, root_ec);
		if (root_ec || canonical_root.empty()) {
			continue;
		}
		if (!std::filesystem::is_directory(canonical_root, root_ec) || root_ec) {
			continue;
		}
		if (is_strictly_within_root(canonical_candidate, canonical_root)) {
			canonical_out = canonical_candidate;
			return core::Status::success();
		}
	}

	return core::Status::failure(core::ErrorCode::PathRejected,
								 "Candidate path resolves outside all approved root directories");
}

} // namespace observe::platform
