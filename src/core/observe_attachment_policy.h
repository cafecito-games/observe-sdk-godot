// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_records.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace observe::core {

inline constexpr std::size_t kDefaultRecentLogMaxBytes = std::size_t{1024} * 1024U;
inline constexpr uint32_t kDefaultSceneTreeMaxNodes = 2000U;
inline constexpr uint32_t kDefaultSceneTreeMaxDepth = 64U;
inline constexpr std::size_t kMinSceneTreeMaxBytes = 64U;

/// Validate a caller path before the engine can normalize traversal away, then convert the
/// resolved UTF-8 path to its native form. Only virtual paths call globalize, synchronously on
/// the calling thread. No input is retained and failures clear out.
[[nodiscard]] Status
resolve_attachment_path(std::string_view raw,
						const std::function<std::string(std::string_view)> &globalize,
						std::filesystem::path &out);

/// Result returned by `read_bounded_recent_log`, carrying status, attachment bytes, and truncation
/// flag.
struct RecentLogReadResult {
	Status status = Status::success();
	AttachmentRecord attachment;
	bool truncated = false;
	bool missing = false;

	[[nodiscard]] bool ok() const noexcept {
		return status.ok();
	}
};

/// Scrubs credentials, authorization headers, query/key-value secrets, email addresses, and
/// user home-directory paths from plain-text log or path strings when PII collection is disabled.
/// Pure function with no global state; safe to call from any thread.
[[nodiscard]] std::string scrub_sensitive_text(std::string_view input);

/// Scrubs user home-directory path segments from filesystem paths while preserving engine virtual
/// paths such as `res://` and `user://`.
/// Pure function with no global state; safe to call from any thread.
[[nodiscard]] std::string scrub_sensitive_path(std::string_view path);

/// Validates canonical containment of `path` beneath `approved_roots` using
/// `platform::validate_contained_path`, reads at most the trailing `max_bytes` bytes without
/// allocating unbounded memory, optionally scrubs secrets and PII when `!send_default_pii`, and
/// returns an `AttachmentRecord` (`filename="godot.log"`, `content_type="text/plain"`,
/// `attachment_type="event.attachment"`).
///
/// Rejects path traversal segments (`..`), symlink escapes outside approved roots, missing files,
/// non-regular files (directories, FIFOs, sockets, devices), and zero byte limits.
/// Thread safety: safe to call concurrently from any thread.
[[nodiscard]] RecentLogReadResult
read_bounded_recent_log(const std::filesystem::path &path,
						const std::vector<std::filesystem::path> &approved_roots,
						std::size_t max_bytes, bool send_default_pii);

/// Engine-agnostic descriptor representing a single Godot scene-tree node for snapshot
/// serialization.
struct SceneTreeNodeDescriptor {
	std::string name;
	std::string class_name;
	std::string scene_file_path;
	std::string script_path;
	std::vector<SceneTreeNodeDescriptor> children;
};

/// Bounds and privacy options controlling scene-tree snapshot serialization.
struct SceneTreeSnapshotOptions {
	uint32_t max_nodes = kDefaultSceneTreeMaxNodes;
	uint32_t max_depth = kDefaultSceneTreeMaxDepth;
	std::size_t max_bytes = kDefaultMaxAttachmentBytes;
	bool send_default_pii = false;
};

/// Result returned by `SceneTreeSnapshotBuilder`, reporting the JSON attachment and truncation
/// reasons.
struct SceneTreeSnapshotResult {
	Status status = Status::success();
	AttachmentRecord attachment;
	uint32_t node_count = 0U;
	uint32_t max_depth_reached = 0U;
	bool truncated = false;
	bool truncated_by_nodes = false;
	bool truncated_by_depth = false;
	bool truncated_by_bytes = false;

	[[nodiscard]] bool ok() const noexcept {
		return status.ok();
	}
};

/// Serializes structured scene-tree node descriptors into a bounded view-hierarchy JSON attachment
/// (`filename="view-hierarchy.json"`, `content_type="application/json"`,
/// `attachment_type="event.view_hierarchy"`).
///
/// Enforces `max_nodes`, `max_depth`, and `max_bytes` strictly, guarantees valid UTF-8 JSON output
/// within `max_bytes`, and sets `"truncated":true` at the root object whenever any cap is reached.
/// Thread safety: immutable after construction; safe to invoke concurrently from any thread.
class SceneTreeSnapshotBuilder {
public:
	explicit SceneTreeSnapshotBuilder(SceneTreeSnapshotOptions options = {}) noexcept;

	/// Builds a bounded view-hierarchy JSON attachment rooted at `root`.
	[[nodiscard]] SceneTreeSnapshotResult build(const SceneTreeNodeDescriptor &root) const;
	/// Builds a bounded view-hierarchy JSON attachment containing multiple top-level windows.
	[[nodiscard]] SceneTreeSnapshotResult
	build_windows(const std::vector<SceneTreeNodeDescriptor> &windows) const;

private:
	SceneTreeSnapshotOptions options_;
};

/// Evaluates whether an automatic screenshot should be captured for an event.
/// Requires `config.attach_screenshot`, `event_level >= config.screenshot_level`, `!is_crash`,
/// `!is_headless`, `is_main_thread`, and at most one capture per engine frame
/// (`!last_captured_frame.has_value() || current_frame != *last_captured_frame`).
/// Pure function; safe to call from any thread.
[[nodiscard]] bool should_capture_screenshot(const ObserveConfig &config, SeverityLevel event_level,
											 bool is_crash, bool is_headless, bool is_main_thread,
											 uint64_t current_frame,
											 std::optional<uint64_t> last_captured_frame) noexcept;

/// Returns true if `event` already contains an attachment with exact filename `filename`.
[[nodiscard]] bool has_attachment_named(const EventRecord &event,
										std::string_view filename) noexcept;

} // namespace observe::core
