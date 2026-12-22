// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_spool_directory.h"

#include "api/observe_variant_convert.h"
#include "platform/observe_fs.h"
#include "transport/observe_spool.h"

#include <godot_cpp/classes/project_settings.hpp>

#include <algorithm>
#include <filesystem>
#include <string_view>
#include <utility>

namespace observe::api {
namespace {

using Path = std::filesystem::path;

core::Status reject_directory() {
	return core::Status::failure(
		core::ErrorCode::PathRejected,
		"spool_directory must reference a dedicated directory, not the user data root.");
}

Path normalized(const Path &path) {
	const auto clean = path.lexically_normal();
	return clean.has_filename() ? clean : clean.parent_path();
}

// Comparing names alone misses case aliases and Windows short names. Inspect through the
// checked parent so a denied lookup or a reparse point cannot masquerade as absence.
core::Status directory_identity(const Path &path, platform::FileInfo &info) {
	std::string name;
	if (const auto status = platform::path_to_utf8(path.filename(), name); !status.ok()) {
		return status;
	}
	platform::FileDirectory parent;
	if (const auto opened = parent.open(path.parent_path()); !opened.ok()) {
		return opened.status;
	}
	if (const auto checked = parent.inspect(name, info); !checked.ok()) {
		return checked.status;
	}
	return info.directory ? core::Status::success() : reject_directory();
}

core::Status validate_directory(const Path &candidate, const Path &user_root, bool under_user) {
	const auto root = normalized(user_root);
	const auto directory = normalized(candidate);
	if (directory == root || directory == "." || !directory.has_filename()) {
		return reject_directory();
	}

	if (under_user) {
		const auto relative = directory.lexically_relative(root);
		if (relative.empty() || *relative.begin() == "..") {
			return reject_directory();
		}
	}

	// FileDirectory checks all existing ancestors without following links or creating storage.
	platform::FileDirectory spool;
	const auto opened = spool.open_private(directory);
	if (opened.missing) {
		return core::Status::success();
	}
	if (!opened.ok() || under_user) {
		return opened.status;
	}

	std::error_code ec;
	const auto absolute = std::filesystem::absolute(directory, ec);
	if (ec) {
		return reject_directory();
	}
	platform::FileInfo candidate_info;
	platform::FileInfo root_info;
	if (const auto status = directory_identity(absolute, candidate_info); !status.ok()) {
		return status;
	}
	if (const auto status = directory_identity(root, root_info); !status.ok()) {
		return status;
	}
	if (candidate_info.volume == root_info.volume && candidate_info.index == root_info.index) {
		return reject_directory();
	}
	return core::Status::success();
}

} // namespace

core::Status resolve_godot_spool_directory(core::ObserveConfig &config,
										   std::string_view user_data_dir) {
	if (!config.enabled) {
		return core::Status::success();
	}
	if (user_data_dir.empty()) {
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "Godot user data directory is unavailable.");
	}
	Path user_root;
	if (const auto status = platform::path_from_utf8(user_data_dir, user_root); !status.ok()) {
		return status;
	}
	if (config.spool_directory.empty()) {
		const auto derived = transport::derive_default_spool_directory(user_root, config.endpoint,
																	   config.project_id);
		if (!derived.ok()) {
			return derived.status;
		}
		return platform::path_to_utf8(derived.path, config.spool_directory);
	}

	if (config.spool_directory.starts_with("res://")) {
		return core::Status::failure(
			core::ErrorCode::PathRejected,
			"spool_directory must not use a read-only res:// resource path.");
	}

	constexpr std::string_view user_prefix = "user://";
	const bool under_user = config.spool_directory.starts_with(user_prefix);
	std::string resolved = config.spool_directory;
	if (under_user) {
		// Validate the original bytes before Godot can replace malformed UTF-8 or simplify '..'.
		auto suffix = resolved.substr(user_prefix.size());
		// Godot virtual paths treat both separators alike, including on POSIX.
		std::replace(suffix.begin(), suffix.end(), '\\', '/');
		Path relative;
		if (const auto status = platform::path_from_utf8(suffix, relative); !status.ok()) {
			return status;
		}
		if (relative.has_root_path() || normalized(relative) == ".") {
			return reject_directory();
		}
		auto *settings = godot::ProjectSettings::get_singleton();
		if (!settings) {
			return core::Status::failure(
				core::ErrorCode::PathRejected,
				"Unable to resolve user:// spool_directory: ProjectSettings is unavailable.");
		}
		resolved = to_std_string(settings->globalize_path(to_godot_string(resolved)));
	}

	Path candidate;
	if (const auto status = platform::path_from_utf8(resolved, candidate); !status.ok()) {
		return status;
	}
	if (const auto status = validate_directory(candidate, user_root, under_user); !status.ok()) {
		return status;
	}
	config.spool_directory = std::move(resolved);
	return core::Status::success();
}

} // namespace observe::api
