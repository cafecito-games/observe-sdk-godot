// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_error.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace observe::platform {

// Atomically writes `data` to `target_path` by creating a CSPRNG-named temporary file in the
// same directory with mode 0600 (O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC), writing
// all bytes, performing a durable flush (F_FULLFSYNC on Apple, fsync on Linux/Android), checking
// close(), renaming atomically over `target_path`, and syncing the parent directory.
// On any failure before rename, the temporary file is removed so no orphan files remain.
// Thread safety: safe to call concurrently for distinct target paths; concurrent writes to the
// same target path race on last-rename-wins without corrupting file contents.
[[nodiscard]] core::Status atomic_write_file(const std::filesystem::path &target_path,
											 std::span<const uint8_t> data);

// Canonicalizes `candidate` and verifies it resolves to an existing regular file strictly inside
// at least one canonicalized directory listed in `approved_roots`.
// Rejects empty paths, embedded NUL bytes, path traversal components (`..`), symlinks that escape
// all approved roots, non-existent paths, directories, FIFOs, sockets, and device nodes.
// On success, writes the resolved canonical path to `canonical_out`. On failure, clears
// `canonical_out` and returns ErrorCode::PathRejected.
// Thread safety: safe to call concurrently from any thread.
[[nodiscard]] core::Status
validate_contained_path(const std::filesystem::path &candidate,
						const std::vector<std::filesystem::path> &approved_roots,
						std::filesystem::path &canonical_out);

} // namespace observe::platform
