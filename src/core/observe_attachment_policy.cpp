// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_attachment_policy.h"

#include "platform/observe_fs.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace observe::core {

namespace {

constexpr std::string_view kRedactedMarker = "[REDACTED]";
constexpr std::string_view kRedactedEmailMarker = "[REDACTED_EMAIL]";
constexpr std::string_view kHierarchyHeader = R"({"rendering_system":"Godot","windows":[)";
constexpr std::string_view kTruncatedSuffix = R"(,"truncated":true})";

[[nodiscard]] char ascii_lower(char ch) noexcept {
	return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
}

[[nodiscard]] bool is_ascii_alpha(char ch) noexcept {
	return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

[[nodiscard]] bool is_ascii_alnum(char ch) noexcept {
	return is_ascii_alpha(ch) || (ch >= '0' && ch <= '9');
}

[[nodiscard]] bool is_header_name_char(char ch) noexcept {
	return is_ascii_alnum(ch) || ch == '-' || ch == '_';
}

[[nodiscard]] bool is_email_local_char(char ch) noexcept {
	return is_ascii_alnum(ch) || ch == '.' || ch == '_' || ch == '%' || ch == '+' || ch == '-';
}

[[nodiscard]] bool is_email_domain_char(char ch) noexcept {
	return is_ascii_alnum(ch) || ch == '.' || ch == '-';
}

[[nodiscard]] bool is_key_char(char ch) noexcept {
	return is_ascii_alnum(ch) || ch == '_' || ch == '-';
}

[[nodiscard]] bool is_secret_value_delimiter(char ch) noexcept {
	return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '&' || ch == ',' ||
		   ch == ';' || ch == '"' || ch == '\'' || ch == ')' || ch == '}' || ch == ']';
}

[[nodiscard]] bool iequals(std::string_view left, std::string_view right) noexcept {
	if (left.size() != right.size()) {
		return false;
	}
	for (std::size_t i = 0; i < left.size(); ++i) {
		if (ascii_lower(left[i]) != ascii_lower(right[i])) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool iends_with(std::string_view text, std::string_view suffix) noexcept {
	if (text.size() < suffix.size()) {
		return false;
	}
	return iequals(text.substr(text.size() - suffix.size()), suffix);
}

[[nodiscard]] bool istarts_with(std::string_view text, std::string_view prefix) noexcept {
	if (text.size() < prefix.size()) {
		return false;
	}
	return iequals(text.substr(0U, prefix.size()), prefix);
}

[[nodiscard]] bool is_sensitive_header_name(std::string_view header_name) noexcept {
	if (iequals(header_name, "authorization") || iequals(header_name, "proxy-authorization") ||
		iequals(header_name, "cookie") || iequals(header_name, "set-cookie") ||
		iequals(header_name, "x-api-key") || iequals(header_name, "x-auth-token") ||
		iequals(header_name, "x-observe-key")) {
		return true;
	}
	if (istarts_with(header_name, "x-") &&
		(iends_with(header_name, "-auth") || iends_with(header_name, "-key") ||
		 iends_with(header_name, "-token") || iends_with(header_name, "-secret"))) {
		return true;
	}
	return false;
}

[[nodiscard]] bool is_sensitive_key_name(std::string_view key) noexcept {
	static constexpr std::array<std::string_view, 10> kSensitiveKeys = {
		"project_key",	 "api_key",	   "apikey", "access_token", "refresh_token",
		"session_token", "auth_token", "token",	 "password",	 "secret",
	};
	for (const std::string_view candidate : kSensitiveKeys) {
		if (iequals(key, candidate)) {
			return true;
		}
	}
	return iends_with(key, "_key") || iends_with(key, "_token") || iends_with(key, "_secret") ||
		   iends_with(key, "_password") || iequals(key, "passwd");
}

[[nodiscard]] std::string scrub_home_directory_paths(std::string_view input) {
	std::string out;
	out.reserve(input.size());

	std::size_t i = 0U;
	while (i < input.size()) {
		const std::string_view remaining = input.substr(i);

		// Match POSIX /Users/<name>/ or /home/<name>/
		std::size_t prefix_len = 0U;
		if (remaining.starts_with("/Users/")) {
			prefix_len = 7U;
		} else if (remaining.starts_with("/home/")) {
			prefix_len = 6U;
		} else if (remaining.size() >= 10U && is_ascii_alpha(remaining[0]) && remaining[1] == ':' &&
				   (remaining[2] == '\\' || remaining[2] == '/') &&
				   iequals(remaining.substr(3U, 5U), "Users") &&
				   (remaining[8] == '\\' || remaining[8] == '/')) {
			prefix_len = 9U;
		}

		if (prefix_len > 0U) {
			const std::size_t user_start = i + prefix_len;
			std::size_t user_end = user_start;
			while (user_end < input.size() && input[user_end] != '/' && input[user_end] != '\\' &&
				   !std::isspace(static_cast<unsigned char>(input[user_end])) &&
				   input[user_end] != '"' && input[user_end] != '\'' && input[user_end] != ',' &&
				   input[user_end] != ';' && input[user_end] != ')' && input[user_end] != ']') {
				++user_end;
			}
			const std::string_view username = input.substr(user_start, user_end - user_start);
			if (!username.empty() && username != kRedactedMarker && username != "Shared" &&
				username != "Public") {
				out.append(input.substr(i, prefix_len));
				out.append(kRedactedMarker);
				if (user_end < input.size() &&
					(input[user_end] == '/' || input[user_end] == '\\')) {
					out.push_back(input[user_end]);
					i = user_end + 1U;
				} else {
					i = user_end;
				}
				continue;
			}
		}

		out.push_back(input[i]);
		++i;
	}

	return out;
}

[[nodiscard]] std::string scrub_url_userinfo(std::string_view input) {
	std::string out;
	out.reserve(input.size());

	std::size_t i = 0U;
	while (i < input.size()) {
		const std::size_t scheme_pos = input.find("://", i);
		if (scheme_pos == std::string_view::npos) {
			out.append(input.substr(i));
			break;
		}
		const std::size_t authority_start = scheme_pos + 3U;
		std::size_t authority_end = authority_start;
		while (authority_end < input.size() && input[authority_end] != '/' &&
			   input[authority_end] != '?' && input[authority_end] != '#' &&
			   !std::isspace(static_cast<unsigned char>(input[authority_end])) &&
			   input[authority_end] != '"' && input[authority_end] != '\'') {
			++authority_end;
		}
		const std::string_view authority =
			input.substr(authority_start, authority_end - authority_start);
		const std::size_t at_pos = authority.rfind('@');
		if (at_pos != std::string_view::npos && at_pos > 0U) {
			out.append(input.substr(i, authority_start - i));
			out.append(kRedactedMarker);
			out.append(authority.substr(at_pos));
			i = authority_end;
			continue;
		}

		out.append(input.substr(i, authority_end - i));
		i = authority_end;
	}

	return out;
}

[[nodiscard]] std::string scrub_headers_and_tokens_line(std::string_view line) {
	// Check for HTTP-style "Header-Name: value" anywhere at start of line or after
	// whitespace/prefix.
	std::size_t scan = 0U;
	while (scan < line.size()) {
		if (scan == 0U || line[scan - 1U] == ' ' || line[scan - 1U] == '\t' ||
			line[scan - 1U] == '[' || line[scan - 1U] == ']') {
			std::size_t name_end = scan;
			while (name_end < line.size() && is_header_name_char(line[name_end])) {
				++name_end;
			}
			if (name_end > scan && name_end < line.size() && line[name_end] == ':') {
				const std::string_view header_name = line.substr(scan, name_end - scan);
				if (is_sensitive_header_name(header_name)) {
					std::string redacted;
					redacted.reserve(name_end + 2U + kRedactedMarker.size());
					redacted.append(line.substr(0U, name_end + 1U));
					redacted.push_back(' ');
					redacted.append(kRedactedMarker);
					return redacted;
				}
			}
		}
		++scan;
	}

	std::string out;
	out.reserve(line.size());

	std::size_t i = 0U;
	while (i < line.size()) {
		const std::string_view remaining = line.substr(i);

		// Redact "Bearer <token>"
		if ((i == 0U || !is_ascii_alnum(line[i - 1U])) && istarts_with(remaining, "bearer ")) {
			out.append(remaining.substr(0U, 7U));
			std::size_t val_start = i + 7U;
			while (val_start < line.size() && (line[val_start] == ' ' || line[val_start] == '\t')) {
				out.push_back(line[val_start]);
				++val_start;
			}
			std::size_t val_end = val_start;
			while (val_end < line.size() && !is_secret_value_delimiter(line[val_end])) {
				++val_end;
			}
			if (val_end > val_start) {
				out.append(kRedactedMarker);
				i = val_end;
				continue;
			}
		}

		// Redact key=value or "key": "value" for sensitive keys.
		if (is_ascii_alpha(line[i]) && (i == 0U || !is_key_char(line[i - 1U]))) {
			std::size_t key_end = i;
			while (key_end < line.size() && is_key_char(line[key_end])) {
				++key_end;
			}
			const std::string_view key = line.substr(i, key_end - i);
			if (is_sensitive_key_name(key)) {
				std::size_t sep = key_end;
				if (sep < line.size() && (line[sep] == '"' || line[sep] == '\'')) {
					++sep;
				}
				while (sep < line.size() && (line[sep] == ' ' || line[sep] == '\t')) {
					++sep;
				}
				if (sep < line.size() && (line[sep] == '=' || line[sep] == ':')) {
					++sep;
					while (sep < line.size() && (line[sep] == ' ' || line[sep] == '\t')) {
						++sep;
					}
					char quote = '\0';
					if (sep < line.size() && (line[sep] == '"' || line[sep] == '\'')) {
						quote = line[sep];
						++sep;
					}
					std::size_t val_end = sep;
					if (quote != '\0') {
						while (val_end < line.size() && line[val_end] != quote) {
							++val_end;
						}
					} else {
						while (val_end < line.size() && !is_secret_value_delimiter(line[val_end])) {
							++val_end;
						}
					}
					if (val_end > sep) {
						out.append(line.substr(i, sep - i));
						out.append(kRedactedMarker);
						if (quote != '\0' && val_end < line.size() && line[val_end] == quote) {
							out.push_back(quote);
							i = val_end + 1U;
						} else {
							i = val_end;
						}
						continue;
					}
				}
			}
		}

		out.push_back(line[i]);
		++i;
	}

	return out;
}

[[nodiscard]] std::string scrub_emails(std::string_view input) {
	std::string out;
	out.reserve(input.size());

	std::size_t i = 0U;
	while (i < input.size()) {
		if (is_email_local_char(input[i])) {
			std::size_t local_end = i;
			while (local_end < input.size() && is_email_local_char(input[local_end])) {
				++local_end;
			}
			if (local_end < input.size() && input[local_end] == '@') {
				const std::size_t domain_start = local_end + 1U;
				std::size_t domain_end = domain_start;
				bool has_dot = false;
				while (domain_end < input.size() && is_email_domain_char(input[domain_end])) {
					if (input[domain_end] == '.') {
						has_dot = true;
					}
					++domain_end;
				}
				const std::string_view domain =
					input.substr(domain_start, domain_end - domain_start);
				if (has_dot && domain.size() >= 3U && domain.front() != '.' &&
					domain.back() != '.') {
					out.append(kRedactedEmailMarker);
					i = domain_end;
					continue;
				}
			}
			out.append(input.substr(i, local_end - i));
			i = local_end;
			continue;
		}
		out.push_back(input[i]);
		++i;
	}

	return out;
}

[[nodiscard]] std::size_t skip_leading_utf8_continuations(const std::vector<uint8_t> &bytes,
														  std::size_t start_offset) noexcept {
	std::size_t offset = start_offset;
	std::size_t skipped = 0U;
	while (offset < bytes.size() && skipped < 3U && (bytes[offset] & 0xC0U) == 0x80U) {
		++offset;
		++skipped;
	}
	return offset;
}

void append_json_escaped_string(std::string &out, std::string_view value) {
	static constexpr char kHexDigits[] = "0123456789abcdef";
	out.push_back('"');
	for (const char ch : value) {
		const auto byte = static_cast<unsigned char>(ch);
		switch (ch) {
		case '"':
			out.append("\\\"");
			break;
		case '\\':
			out.append("\\\\");
			break;
		case '\b':
			out.append("\\b");
			break;
		case '\f':
			out.append("\\f");
			break;
		case '\n':
			out.append("\\n");
			break;
		case '\r':
			out.append("\\r");
			break;
		case '\t':
			out.append("\\t");
			break;
		default:
			if (byte < 0x20U) {
				out.append("\\u00");
				out.push_back(kHexDigits[(byte >> 4U) & 0x0FU]);
				out.push_back(kHexDigits[byte & 0x0FU]);
			} else {
				out.push_back(ch);
			}
			break;
		}
	}
	out.push_back('"');
}

struct SnapshotBuildState {
	const SceneTreeSnapshotOptions &options;
	std::string out;
	uint32_t node_count = 0U;
	uint32_t max_depth_reached = 0U;
	bool truncated = false;
	bool truncated_by_nodes = false;
	bool truncated_by_depth = false;
	bool truncated_by_bytes = false;

	// Bytes reserved to close all open structures above `depth` plus `]` for windows and
	// `,"truncated":true}`.
	[[nodiscard]] static std::size_t ancestor_closing_overhead(uint32_t depth) noexcept {
		// Inside windows array at depth 1: `]` (1) + `,"truncated":true}` (18) = 19 bytes.
		// Each parent level above depth 1 also requires `]}` (2 bytes).
		return 1U + kTruncatedSuffix.size() + static_cast<std::size_t>(depth - 1U) * 2U;
	}

	bool serialize_node(const SceneTreeNodeDescriptor &node, uint32_t depth, bool emit_comma) {
		if (node_count >= options.max_nodes) {
			truncated = true;
			truncated_by_nodes = true;
			return false;
		}
		if (depth > options.max_depth) {
			truncated = true;
			truncated_by_depth = true;
			return false;
		}

		std::string head;
		head.reserve(64U + node.name.size() + node.class_name.size());
		if (emit_comma) {
			head.push_back(',');
		}
		head.append(R"({"name":)");
		append_json_escaped_string(head, node.name);
		head.append(R"(,"class":)");
		append_json_escaped_string(head, node.class_name);

		if (!node.scene_file_path.empty()) {
			const std::string scene_str = options.send_default_pii
											  ? node.scene_file_path
											  : scrub_sensitive_path(node.scene_file_path);
			head.append(R"(,"scene":)");
			append_json_escaped_string(head, scene_str);
		}
		if (!node.script_path.empty()) {
			const std::string script_str = options.send_default_pii
											   ? node.script_path
											   : scrub_sensitive_path(node.script_path);
			head.append(R"(,"script":)");
			append_json_escaped_string(head, script_str);
		}

		const std::size_t required_bytes = head.size() + 1U + ancestor_closing_overhead(depth);
		if (out.size() > options.max_bytes || required_bytes > options.max_bytes - out.size()) {
			truncated = true;
			truncated_by_bytes = true;
			return false;
		}

		out.append(head);
		++node_count;
		max_depth_reached = std::max(max_depth_reached, depth);

		if (!node.children.empty()) {
			if (depth >= options.max_depth) {
				truncated = true;
				truncated_by_depth = true;
			} else if (node_count >= options.max_nodes) {
				truncated = true;
				truncated_by_nodes = true;
			} else {
				static constexpr std::string_view kChildrenPrefix = R"(,"children":[)";
				const std::size_t saved_size = out.size();
				// Need room for prefix + `]` + `}` + ancestor closing overhead.
				const std::size_t children_open_min =
					kChildrenPrefix.size() + 2U + ancestor_closing_overhead(depth);
				if (children_open_min > options.max_bytes - out.size()) {
					truncated = true;
					truncated_by_bytes = true;
				} else {
					out.append(kChildrenPrefix);
					bool emitted_any_child = false;
					for (const SceneTreeNodeDescriptor &child : node.children) {
						if (!serialize_node(child, depth + 1U, emitted_any_child)) {
							if (truncated_by_nodes || truncated_by_bytes) {
								break;
							}
							continue;
						}
						emitted_any_child = true;
					}
					if (emitted_any_child) {
						out.push_back(']');
					} else {
						out.resize(saved_size);
					}
				}
			}
		}

		out.push_back('}');
		return true;
	}
};

} // namespace

std::string scrub_sensitive_path(std::string_view path) {
	if (path.starts_with("res://") || path.starts_with("user://")) {
		return std::string(path);
	}
	return scrub_home_directory_paths(path);
}

std::string scrub_sensitive_text(std::string_view input) {
	if (input.empty()) {
		return {};
	}

	std::string result;
	result.reserve(input.size());

	std::size_t line_start = 0U;
	while (line_start <= input.size()) {
		const std::size_t newline_pos = input.find('\n', line_start);
		const bool has_newline = (newline_pos != std::string_view::npos);
		std::string_view line = has_newline ? input.substr(line_start, newline_pos - line_start)
											: input.substr(line_start);
		const bool has_cr = !line.empty() && line.back() == '\r';
		if (has_cr) {
			line.remove_suffix(1U);
		}

		std::string scrubbed = scrub_headers_and_tokens_line(line);
		scrubbed = scrub_url_userinfo(scrubbed);
		scrubbed = scrub_home_directory_paths(scrubbed);
		scrubbed = scrub_emails(scrubbed);

		result.append(scrubbed);
		if (has_cr) {
			result.push_back('\r');
		}
		if (has_newline) {
			result.push_back('\n');
			line_start = newline_pos + 1U;
			if (line_start == input.size()) {
				break;
			}
		} else {
			break;
		}
	}

	return result;
}

RecentLogReadResult
read_bounded_recent_log(const std::filesystem::path &path,
						const std::vector<std::filesystem::path> &approved_roots,
						std::size_t max_bytes, bool send_default_pii) {
	RecentLogReadResult result;
	if (max_bytes == 0U) {
		result.status = Status::failure(ErrorCode::InvalidArgument,
										"Recent log max_bytes must be greater than zero.");
		return result;
	}

	std::filesystem::path canonical_path;
	const Status path_status =
		platform::validate_contained_path(path, approved_roots, canonical_path);
	if (!path_status.ok()) {
		result.status = path_status;
		return result;
	}

	const int fd = ::open(canonical_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		result.status = Status::failure(ErrorCode::IoError, "Failed to open recent log file.");
		return result;
	}

	struct stat file_stat = {};
	if (::fstat(fd, &file_stat) != 0 || !S_ISREG(file_stat.st_mode)) {
		::close(fd);
		result.status = Status::failure(ErrorCode::PathRejected,
										"Recent log path must resolve to a regular file.");
		return result;
	}

	const uint64_t file_size =
		(file_stat.st_size > 0) ? static_cast<uint64_t>(file_stat.st_size) : uint64_t{0};
	uint64_t read_offset = 0U;
	std::size_t to_read = 0U;
	if (file_size > static_cast<uint64_t>(max_bytes)) {
		read_offset = file_size - static_cast<uint64_t>(max_bytes);
		to_read = max_bytes;
		result.truncated = true;
	} else {
		to_read = static_cast<std::size_t>(file_size);
	}

	if (read_offset > 0U) {
		if (read_offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
			::lseek(fd, static_cast<off_t>(read_offset), SEEK_SET) < 0) {
			::close(fd);
			result.status = Status::failure(ErrorCode::IoError, "Failed to seek recent log file.");
			return result;
		}
	}

	std::vector<uint8_t> raw_bytes;
	raw_bytes.resize(to_read);
	std::size_t total_read = 0U;
	while (total_read < to_read) {
		const ssize_t count = ::read(fd, raw_bytes.data() + total_read, to_read - total_read);
		if (count > 0) {
			total_read += static_cast<std::size_t>(count);
			continue;
		}
		if (count == 0) {
			break;
		}
		if (errno == EINTR) {
			continue;
		}
		::close(fd);
		result.status = Status::failure(ErrorCode::IoError, "Failed to read recent log file.");
		return result;
	}
	::close(fd);
	raw_bytes.resize(total_read);

	if (result.truncated && !raw_bytes.empty()) {
		const std::size_t aligned_start = skip_leading_utf8_continuations(raw_bytes, 0U);
		if (aligned_start > 0U) {
			raw_bytes.erase(raw_bytes.begin(),
							raw_bytes.begin() + static_cast<std::ptrdiff_t>(aligned_start));
		}
	}

	if (!send_default_pii && !raw_bytes.empty()) {
		const std::string_view raw_text(reinterpret_cast<const char *>(raw_bytes.data()),
										raw_bytes.size());
		std::string scrubbed = scrub_sensitive_text(raw_text);
		raw_bytes.assign(scrubbed.begin(), scrubbed.end());
		if (raw_bytes.size() > max_bytes) {
			const std::size_t trim =
				skip_leading_utf8_continuations(raw_bytes, raw_bytes.size() - max_bytes);
			raw_bytes.erase(raw_bytes.begin(),
							raw_bytes.begin() + static_cast<std::ptrdiff_t>(trim));
			result.truncated = true;
		}
	}

	result.attachment.filename = "godot.log";
	result.attachment.content_type = "text/plain";
	result.attachment.attachment_type = "event.attachment";
	result.attachment.bytes = std::move(raw_bytes);
	result.status = Status::success();
	return result;
}

SceneTreeSnapshotBuilder::SceneTreeSnapshotBuilder(SceneTreeSnapshotOptions options) noexcept
	: options_(options) {}

SceneTreeSnapshotResult SceneTreeSnapshotBuilder::build(const SceneTreeNodeDescriptor &root) const {
	std::vector<SceneTreeNodeDescriptor> windows;
	windows.push_back(root);
	return build_windows(windows);
}

SceneTreeSnapshotResult
SceneTreeSnapshotBuilder::build_windows(const std::vector<SceneTreeNodeDescriptor> &windows) const {
	SceneTreeSnapshotResult result;
	if (options_.max_nodes == 0U || options_.max_depth == 0U) {
		result.status = Status::failure(
			ErrorCode::InvalidArgument,
			"Scene-tree snapshot max_nodes and max_depth must be greater than zero.");
		return result;
	}
	if (options_.max_bytes < kMinSceneTreeMaxBytes) {
		result.status = Status::failure(
			ErrorCode::SizeLimitExceeded,
			"Scene-tree snapshot max_bytes is too small to encode view hierarchy envelope.");
		return result;
	}

	SnapshotBuildState state{options_, {}, 0U, 0U, false, false, false, false};
	state.out.reserve(std::min<std::size_t>(options_.max_bytes, 4096U));
	state.out.append(kHierarchyHeader);

	bool emitted_any_window = false;
	for (const SceneTreeNodeDescriptor &window : windows) {
		if (!state.serialize_node(window, 1U, emitted_any_window)) {
			if (state.truncated_by_nodes || state.truncated_by_bytes) {
				break;
			}
			continue;
		}
		emitted_any_window = true;
	}

	state.out.push_back(']');
	if (state.truncated) {
		state.out.append(kTruncatedSuffix);
	} else {
		state.out.push_back('}');
	}

	result.attachment.filename = "view-hierarchy.json";
	result.attachment.content_type = "application/json";
	result.attachment.attachment_type = "event.view_hierarchy";
	result.attachment.bytes.assign(state.out.begin(), state.out.end());
	result.node_count = state.node_count;
	result.max_depth_reached = state.max_depth_reached;
	result.truncated = state.truncated;
	result.truncated_by_nodes = state.truncated_by_nodes;
	result.truncated_by_depth = state.truncated_by_depth;
	result.truncated_by_bytes = state.truncated_by_bytes;
	result.status = Status::success();
	return result;
}

bool should_capture_screenshot(const ObserveConfig &config, SeverityLevel event_level,
							   bool is_crash, bool is_headless, bool is_main_thread,
							   uint64_t current_frame,
							   std::optional<uint64_t> last_captured_frame) noexcept {
	if (!config.attach_screenshot) {
		return false;
	}
	if (static_cast<int32_t>(event_level) < static_cast<int32_t>(config.screenshot_level)) {
		return false;
	}
	if (is_crash) {
		return false;
	}
	if (is_headless) {
		return false;
	}
	if (!is_main_thread) {
		return false;
	}
	if (last_captured_frame.has_value() && *last_captured_frame == current_frame) {
		return false;
	}
	return true;
}

bool has_attachment_named(const EventRecord &event, std::string_view filename) noexcept {
	for (const AttachmentRecord &attachment : event.attachments) {
		if (attachment.filename == filename) {
			return true;
		}
	}
	return false;
}

} // namespace observe::core
