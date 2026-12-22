// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace observe::platform {

// Strict conversions for SDK paths. Empty, malformed, NUL and traversal inputs clear the output.
// Windows accepts local drive paths or relative paths, never device namespaces or streams.
[[nodiscard]] core::Status path_from_utf8(std::string_view input, std::filesystem::path &out);
[[nodiscard]] core::Status path_to_utf8(const std::filesystem::path &input, std::string &out);

// Only a confirmed absent entry sets missing. Changed identifies a failed snapshot check.
// A committed mutation must be accounted for even if a subsequent directory sync failed.
struct FileResult {
	core::Status status;
	bool missing = false;
	bool changed = false;
	bool committed = false;

	[[nodiscard]] bool ok() const noexcept {
		return status.ok();
	}
};

// Compare the entire snapshot for conditional operations. Native timestamps are opaque except
// for modified_seconds (Unix epoch, for eviction). This is not a digest of the file contents.
struct FileInfo {
	uint64_t volume = 0;
	uint64_t index = 0;
	uint64_t size = 0;
	uint64_t modified = 0;
	uint64_t changed = 0;
	int64_t modified_seconds = 0;
	bool regular = false;
	bool directory = false;
	bool symlink = false;

	bool operator==(const FileInfo &) const = default;
};

struct FileEntry {
	std::string name;
	FileInfo info;
	FileResult result;
};

// Synchronous persistence fault injection for tests. Empty hooks perform normal I/O.
struct FileWriteHooks {
	std::function<core::Status()> before_replace;
	std::function<core::Status()> after_replace;
};

namespace fs_detail {
struct Directory;
}

// Healthy-launch synchronous I/O. Copies retain the same checked directory. Const operations may
// run concurrently. Serialize mutations of the same name. Child names are single UTF-8 components.
// No input buffers are retained. POSIX mutations use a final identity check followed by *at on
// the pinned directory. As POSIX has no conditional unlink, callers must own the mutation scope.
class FileDirectory {
public:
	// Fail closed on links or non-directories. Create missing components privately if requested.
	// Existing consumer permissions are never changed. A failed open clears any previous handle.
	[[nodiscard]] FileResult open(const std::filesystem::path &path, bool create = false);
	// Additionally require owner-only access on the final directory and its regular files.
	[[nodiscard]] FileResult open_private(const std::filesystem::path &path, bool create = false);

#if defined(_WIN32)
	// Healthy crash setup only. Create a private, exclusive write-through file. On success
	// caller owns the Windows HANDLE and closes it after the last writer has disarmed.
	[[nodiscard]] FileResult preopen_crash(std::string_view name, void *&handle) const;
#endif
	[[nodiscard]] FileResult inspect(std::string_view name, FileInfo &out) const;
	// Per-entry failures do not hide siblings. SizeLimitExceeded retains the first limit results.
	[[nodiscard]] FileResult scan(std::size_t limit, std::vector<FileEntry> &out) const;
	// Read an entire regular file, or its last limit bytes when tail is set, from one handle.
	// On failure bytes and actual are cleared. An optional expected snapshot must still match.
	[[nodiscard]] FileResult read(std::string_view name, std::size_t limit,
								  std::vector<uint8_t> &bytes, const FileInfo *expected = nullptr,
								  FileInfo *actual = nullptr, bool tail = false) const;

	// Exclusive random private temp, durable flush, checked close and atomic replacement.
	// Windows uses FlushFileBuffers and MoveFileExW with write-through, without a directory
	// fsync equivalent. A power loss may still lose the directory update. No cross-volume copy.
	[[nodiscard]] FileResult write(std::string_view name, std::span<const uint8_t> bytes,
								   const FileWriteHooks &hooks = {}) const;
	[[nodiscard]] FileResult probe() const;
	[[nodiscard]] FileResult sync() const;

	// No overwrite for quarantine. Removal also supports checked POSIX link and FIFO cleanup.
	[[nodiscard]] FileResult move(std::string_view name, const FileInfo &expected,
								  const FileDirectory &destination,
								  std::string_view new_name) const;
	[[nodiscard]] FileResult remove(std::string_view name, const FileInfo &expected) const;

private:
	std::shared_ptr<const fs_detail::Directory> directory_;
	[[nodiscard]] FileResult open_impl(const std::filesystem::path &path, bool create,
									   bool require_private);
};

// Compatibility entry point. Use FileDirectory::write for commit detail.
[[nodiscard]] core::Status atomic_write_file(const std::filesystem::path &target_path,
											 std::span<const uint8_t> data);

// A validated file retains its checked parent and identity. Reads are synchronous and concurrent
// like FileDirectory::read and clear bytes on failure, including changes since validation.
struct ContainedFile {
	std::filesystem::path canonical;
	FileDirectory directory;
	std::string name;
	FileInfo info;

	[[nodiscard]] FileResult read(std::size_t limit, std::vector<uint8_t> &bytes,
								  bool tail = false) const {
		return directory.read(name, limit, bytes, &info, nullptr, tail);
	}
};

// Resolve and pin a regular file under an approved root. On failure, clear any previous snapshot.
// Only confirmed absence sets missing. Denied access and exhausted sharing retries retain status.
[[nodiscard]] FileResult
validate_contained_path(const std::filesystem::path &candidate,
						const std::vector<std::filesystem::path> &approved_roots,
						ContainedFile &out);

// Resolve an existing regular file strictly inside an approved directory. POSIX accepts internal
// symlinks after canonicalization. Windows rejects reparse points. On failure canonical_out clears.
[[nodiscard]] core::Status
validate_contained_path(const std::filesystem::path &candidate,
						const std::vector<std::filesystem::path> &approved_roots,
						std::filesystem::path &canonical_out);

} // namespace observe::platform
