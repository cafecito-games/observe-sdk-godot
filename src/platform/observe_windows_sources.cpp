// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_windows_sources.h"

#include "core/observe_ids.h"
#include "core/observe_recovery_ledger.h"
#include "platform/observe_fs.h"

#include <utility>

namespace observe::platform {
namespace {
using core::ErrorCode;
using core::Status;
constexpr size_t uuid_size = 36;
constexpr std::string_view token_prefix = "win1.";
constexpr std::string_view suffix = ".obsraw";

std::string source_token(std::string_view id, std::string_view project, const FileInfo &info,
						 std::span<const uint8_t> bytes) {
	// Bind even the unaccepted tail of a torn write. File metadata alone cannot prove
	// byte equality. A byte-identical replacement also must not authorize deletion.
	std::string input;
	for (auto word : {info.volume, info.index, info.modified, info.changed, info.size}) {
		for (unsigned i = 0; i < 8; ++i)
			input.push_back(static_cast<char>(word >> (8 * i)));
	}
	input.append(reinterpret_cast<const char *>(bytes.data()), bytes.size());
	return std::string(token_prefix) + std::string(id) + "." + std::string(project) + "." +
		   core::recovery_fingerprint(input);
}

bool matches(const WindowsArtifact &parsed, std::string_view project, std::string_view id) {
	return (parsed.state == WindowsEvidence::Minimal ||
			parsed.state == WindowsEvidence::Complete) &&
		   parsed.record.recovery_id == id &&
		   parsed.record.frozen_metadata.project_identity == project;
}
} // namespace

std::string windows_source_name(std::string_view project, std::string_view id) {
	if (!core::is_valid_project_identity(project) || !core::is_valid_uuid(id) ||
		id == "00000000-0000-0000-0000-000000000000")
		return {};
	return "windows-" + std::string(project) + "-" + std::string(id) + std::string(suffix);
}

WindowsDiscovery discover_windows_sources(const std::filesystem::path &raw,
										  const std::filesystem::path &quarantine,
										  std::string_view project,
										  std::string_view active_recovery_id) {
	WindowsDiscovery out;
	auto warn = [&](const char *message) {
		if (out.diagnostics.size() < kWindowsDiagnosticLimit)
			out.diagnostics.emplace_back(message);
	};
	if (!core::is_valid_project_identity(project)) {
		warn("Missing Windows crash project identity");
		return out;
	}
	FileDirectory dir;
	const auto opened = dir.open_private(raw);
	if (!opened.ok()) {
		if (!opened.missing)
			warn("Could not open private Windows crash directory");
		return out;
	}
	std::vector<FileEntry> entries;
	const auto scan = dir.scan(kWindowsScanEntries, entries);
	if (!scan.ok()) {
		if (scan.status.code != ErrorCode::SizeLimitExceeded) {
			warn("Could not scan Windows crash files");
			return out;
		}
		warn("Windows crash scan reached its entry limit");
	}
	const std::string prefix = "windows-" + std::string(project) + "-";
	FileDirectory destination;
	bool tried_quarantine = false;
	bool ready = false;
	for (const auto &entry : entries) {
		if (out.artifacts.size() >= kWindowsDiscoveryLimit) {
			warn("Windows crash recovery reached its artifact limit");
			break;
		}
		const std::string_view name = entry.name;
		if (!name.starts_with("windows-") || !name.ends_with(suffix))
			continue;
		if (!name.starts_with(prefix) || name.size() != prefix.size() + uuid_size + suffix.size()) {
			warn("Preserved a foreign or unknown Windows crash file");
			continue;
		}
		const auto id = name.substr(prefix.size(), uuid_size);
		if (id == active_recovery_id)
			continue;
		if (!entry.result.ok() || !entry.info.regular || entry.info.symlink ||
			windows_source_name(project, id) != name) {
			warn("Preserved an inaccessible or untrusted Windows crash file");
			continue;
		}
		auto isolate = [&](const char *reason) {
			if (!tried_quarantine) {
				tried_quarantine = true;
				ready = destination.open_private(quarantine, true).ok();
			}
			if (!ready || !dir.move(name, entry.info, destination, name).ok()) {
				warn("Could not quarantine a damaged Windows crash file");
			} else {
				warn(reason);
			}
		};
		if (entry.info.size > kWindowsArtifactLimit) {
			isolate("Quarantined oversized Windows crash file");
			continue;
		}
		std::vector<uint8_t> bytes;
		if (!dir.read(name, kWindowsArtifactLimit, bytes, &entry.info).ok()) {
			warn("Windows crash file changed or could not be read");
			continue;
		}
		auto parsed = parse_windows_artifact(bytes);
		if (parsed.state == WindowsEvidence::Unused) {
			// The active writer denies sharing. Only an abandoned empty pre-open
			// can reach this point, and removal compares the same snapshot.
			if (!dir.remove(name, entry.info).ok())
				warn("Could not remove unused Windows crash file");
			continue;
		}
		if (parsed.state == WindowsEvidence::Invalid) {
			isolate("Quarantined invalid Windows crash minimum");
			continue;
		}
		if (!matches(parsed, project, id)) {
			warn("Preserved Windows evidence with a different project or launch identity");
			continue;
		}
		if (parsed.state == WindowsEvidence::Minimal)
			warn("Recovered Windows crash minimum without a verified stack");
		out.artifacts.push_back(
			{std::move(parsed.record), source_token(id, project, entry.info, bytes)});
	}
	return out;
}

Status cleanup_windows_source(const std::filesystem::path &raw, std::string_view project,
							  std::string_view token) {
	auto rejected = []() {
		return Status::failure(ErrorCode::PathRejected, "Invalid Windows crash source token");
	};
	if (!core::is_valid_project_identity(project) || !token.starts_with(token_prefix) ||
		token.size() != token_prefix.size() + uuid_size + 2 + project.size() + 64)
		return rejected();
	const auto id = token.substr(token_prefix.size(), uuid_size);
	const auto name = windows_source_name(project, id);
	if (name.empty() ||
		token.substr(token_prefix.size() + uuid_size, project.size() + 2) !=
			"." + std::string(project) + "." ||
		token.substr(token.size() - 64).find_first_not_of("0123456789abcdef") !=
			std::string_view::npos)
		return rejected();
	FileDirectory dir;
	auto result = dir.open_private(raw);
	if (!result.ok())
		return result.missing ? Status::success() : result.status;
	std::vector<uint8_t> bytes;
	FileInfo info;
	result = dir.read(name, kWindowsArtifactLimit, bytes, nullptr, &info);
	if (!result.ok())
		return result.missing ? Status::success() : result.status;
	if (!matches(parse_windows_artifact(bytes), project, id) ||
		token != source_token(id, project, info, bytes)) {
		return Status::failure(ErrorCode::PathRejected,
							   "Windows crash source changed before cleanup");
	}
	result = dir.remove(name, info);
	return result.missing ? Status::success() : result.status;
}

} // namespace observe::platform
