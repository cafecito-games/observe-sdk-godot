// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "platform/observe_fs.h"

#include <algorithm>

namespace observe::platform::fs_detail {

using Path = std::filesystem::path;
using core::ErrorCode;
using core::Status;

inline FileResult rejected() {
	return {Status::failure(ErrorCode::PathRejected, "Invalid or untrusted filesystem path")};
}

inline FileResult changed() {
	return {Status::failure(ErrorCode::PathRejected, "File changed during operation"), false, true};
}

inline FileResult too_large() {
	return {Status::failure(ErrorCode::SizeLimitExceeded, "Filesystem limit exceeded")};
}

FileResult open_directory(const Path &absolute, bool create, bool require_private,
						  std::shared_ptr<const Directory> &out);
FileResult sync_directory(const Directory &dir);
FileResult list_names(const Directory &dir, std::size_t limit, std::vector<Path> &names);
FileResult metadata(const Directory &dir, const Path &name, FileInfo &out);
FileResult read_file(const Directory &dir, const Path &name, const FileInfo *expected, bool tail,
					 std::size_t limit, std::vector<uint8_t> &out, FileInfo &actual);
#if defined(_WIN32)
FileResult create_crash(const Directory &dir, const Path &name, void *&handle);
#endif
FileResult create_temp(const Directory &dir, const Path &name, std::span<const uint8_t> bytes,
					   FileInfo &created);
FileResult remove_file(const Directory &dir, const Path &name, const FileInfo &expected);
FileResult move_file(const Directory &dir, const Path &name, const FileInfo &expected,
					 const Directory &destination, const Path &new_name, const FileInfo *original);

// Only an explicitly absent target may still be absent. Repeat this check before every
// replacement attempt so a sharing delay never authorizes overwriting a different file.
inline FileResult verify_target(const Directory &dir, const Path &name, const FileInfo &original) {
	FileInfo current;
	const auto check = metadata(dir, name, current);
	if (!check.ok() && !check.missing) {
		return check;
	}
	return check.missing == original.regular || current != original ? changed() : FileResult{};
}

// The caller publishes the bytes only after rechecking the opened file.
inline FileResult prepare_read(const FileInfo &info, const FileInfo *expected, bool tail,
							   std::size_t limit, std::vector<uint8_t> &bytes) {
	if (expected && *expected != info) {
		return changed();
	}
	if (!info.regular) {
		return rejected();
	}
	if ((!tail && info.size > limit) || std::min<uint64_t>(limit, info.size) > bytes.max_size()) {
		return too_large();
	}
	bytes.resize(static_cast<std::size_t>(std::min<uint64_t>(limit, info.size)));
	return {};
}

} // namespace observe::platform::fs_detail
