// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_trace_context.h"

#include "core/observe_ids.h"

#include <cctype>
#include <cstddef>

namespace observe::core {
namespace {

constexpr std::size_t kTraceparentLength = 55U;
constexpr std::size_t kMaxTargetUrlLength = 4096U;
constexpr std::size_t kMaxPatternLength = 2048U;

[[nodiscard]] bool is_lower_hex_char(char ch) noexcept {
	return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
}

[[nodiscard]] uint8_t lower_hex_nibble(char ch) noexcept {
	if (ch >= '0' && ch <= '9') {
		return static_cast<uint8_t>(ch - '0');
	}
	return static_cast<uint8_t>(10 + (ch - 'a'));
}

[[nodiscard]] bool is_ascii_alpha_num(unsigned char byte) noexcept {
	return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
		   (byte >= '0' && byte <= '9');
}

[[nodiscard]] bool is_ascii_hex(unsigned char byte) noexcept {
	return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') ||
		   (byte >= 'A' && byte <= 'F');
}

[[nodiscard]] std::string to_ascii_lower(std::string_view text) {
	std::string result;
	result.reserve(text.size());
	for (const char ch : text) {
		result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return result;
}

[[nodiscard]] bool ascii_iequals(std::string_view lhs, std::string_view rhs) noexcept {
	if (lhs.size() != rhs.size()) {
		return false;
	}
	for (std::size_t i = 0; i < lhs.size(); ++i) {
		const auto left = static_cast<unsigned char>(lhs[i]);
		const auto right = static_cast<unsigned char>(rhs[i]);
		if (std::tolower(left) != std::tolower(right)) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool has_invalid_url_bytes(std::string_view text) noexcept {
	for (const char ch : text) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte <= 0x20U || byte >= 0x7FU || ch == '\\') {
			return true;
		}
	}
	return false;
}

[[nodiscard]] bool parse_port(std::string_view text, uint16_t &out_port) noexcept {
	if (text.empty() || text.size() > 5U) {
		return false;
	}
	uint32_t value = 0U;
	for (const char ch : text) {
		if (ch < '0' || ch > '9') {
			return false;
		}
		value = value * 10U + static_cast<uint32_t>(ch - '0');
	}
	if (value < 1U || value > 65535U) {
		return false;
	}
	out_port = static_cast<uint16_t>(value);
	return true;
}

[[nodiscard]] bool is_valid_ipv6_literal(std::string_view address) noexcept {
	if (address.empty() || address.size() > 45U) {
		return false;
	}
	bool has_colon = false;
	for (const char ch : address) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte == ':') {
			has_colon = true;
			continue;
		}
		if (!is_ascii_hex(byte) && byte != '.') {
			return false;
		}
	}
	return has_colon;
}

[[nodiscard]] bool is_valid_hostname(std::string_view host) noexcept {
	if (host.empty() || host.size() > 253U) {
		return false;
	}
	if (host.front() == '.' || host.back() == '.' || host.front() == '-' || host.back() == '-') {
		return false;
	}

	std::size_t label_length = 0U;
	char prev_char = '\0';
	for (const char ch : host) {
		const auto byte = static_cast<unsigned char>(ch);
		if (ch == '.') {
			if (label_length == 0U || label_length > 63U || prev_char == '-') {
				return false;
			}
			label_length = 0U;
			prev_char = ch;
			continue;
		}
		if (ch == '-') {
			if (label_length == 0U) {
				return false;
			}
			++label_length;
			prev_char = ch;
			continue;
		}
		if (!is_ascii_alpha_num(byte)) {
			return false;
		}
		++label_length;
		if (label_length > 63U) {
			return false;
		}
		prev_char = ch;
	}
	return label_length > 0U && label_length <= 63U && prev_char != '-';
}

[[nodiscard]] bool is_safe_url_path(std::string_view path) noexcept {
	if (path.empty()) {
		return true;
	}
	if (path.front() != '/') {
		return false;
	}

	std::size_t pos = 0U;
	while (pos < path.size()) {
		const std::size_t next_slash = path.find('/', pos);
		const std::size_t end = (next_slash == std::string_view::npos) ? path.size() : next_slash;
		const std::string_view segment = path.substr(pos, end - pos);

		if (segment == "." || segment == "..") {
			return false;
		}
		for (std::size_t i = 0; i < segment.size(); ++i) {
			if (segment[i] == '%') {
				if (i + 2U >= segment.size()) {
					return false;
				}
				const char hi =
					static_cast<char>(std::tolower(static_cast<unsigned char>(segment[i + 1U])));
				const char lo =
					static_cast<char>(std::tolower(static_cast<unsigned char>(segment[i + 2U])));
				if (!is_lower_hex_char(hi) || !is_lower_hex_char(lo)) {
					return false;
				}
				// Reject percent-encoded '.', '/', or '\' to prevent path-prefix traversal
				// bypasses.
				if ((hi == '2' && (lo == 'e' || lo == 'f')) || (hi == '5' && lo == 'c')) {
					return false;
				}
			}
		}

		if (next_slash == std::string_view::npos) {
			break;
		}
		pos = next_slash + 1U;
	}
	return true;
}

struct ParsedAuthority {
	std::string host;
	std::optional<uint16_t> port;
	bool is_wildcard_subdomain = false;
};

[[nodiscard]] bool parse_authority(std::string_view authority, bool allow_wildcard,
								   ParsedAuthority &out) {
	if (authority.empty() || authority.find('@') != std::string_view::npos) {
		return false;
	}

	if (authority.front() == '[') {
		const std::size_t close_bracket = authority.find(']');
		if (close_bracket == std::string_view::npos) {
			return false;
		}
		const std::string_view ipv6_inner = authority.substr(1U, close_bracket - 1U);
		if (!is_valid_ipv6_literal(ipv6_inner)) {
			return false;
		}
		const std::string_view remainder = authority.substr(close_bracket + 1U);
		if (!remainder.empty()) {
			if (remainder.front() != ':') {
				return false;
			}
			uint16_t parsed_port = 0U;
			if (!parse_port(remainder.substr(1U), parsed_port)) {
				return false;
			}
			out.port = parsed_port;
		}
		out.host = "[" + to_ascii_lower(ipv6_inner) + "]";
		out.is_wildcard_subdomain = false;
		return true;
	}

	const std::size_t colon_pos = authority.find(':');
	std::string_view host_part = authority;
	if (colon_pos != std::string_view::npos) {
		if (authority.find(':', colon_pos + 1U) != std::string_view::npos) {
			return false;
		}
		host_part = authority.substr(0U, colon_pos);
		uint16_t parsed_port = 0U;
		if (!parse_port(authority.substr(colon_pos + 1U), parsed_port)) {
			return false;
		}
		out.port = parsed_port;
	}

	if (allow_wildcard && host_part.starts_with("*.")) {
		const std::string_view base_domain = host_part.substr(2U);
		if (!is_valid_hostname(base_domain)) {
			return false;
		}
		out.host = to_ascii_lower(base_domain);
		out.is_wildcard_subdomain = true;
		return true;
	}

	if (!is_valid_hostname(host_part)) {
		return false;
	}
	out.host = to_ascii_lower(host_part);
	out.is_wildcard_subdomain = false;
	return true;
}

struct ParsedUrl {
	std::string scheme;
	std::string host;
	uint16_t effective_port = 0U;
	std::string path;
};

[[nodiscard]] bool parse_http_url(std::string_view url, ParsedUrl &out) {
	if (url.empty() || url.size() > kMaxTargetUrlLength || has_invalid_url_bytes(url)) {
		return false;
	}

	const std::size_t scheme_sep = url.find("://");
	if (scheme_sep == std::string_view::npos) {
		return false;
	}

	const std::string_view raw_scheme = url.substr(0U, scheme_sep);
	uint16_t default_port = 0U;
	if (ascii_iequals(raw_scheme, "https")) {
		out.scheme = "https";
		default_port = 443U;
	} else if (ascii_iequals(raw_scheme, "http")) {
		out.scheme = "http";
		default_port = 80U;
	} else {
		return false;
	}

	const std::string_view rest = url.substr(scheme_sep + 3U);
	const std::size_t delim_pos = rest.find_first_of("/?#");
	const std::string_view authority =
		(delim_pos == std::string_view::npos) ? rest : rest.substr(0U, delim_pos);

	ParsedAuthority parsed_authority;
	if (!parse_authority(authority, false, parsed_authority)) {
		return false;
	}

	std::string_view raw_path = "/";
	if (delim_pos != std::string_view::npos && rest[delim_pos] == '/') {
		const std::size_t path_end = rest.find_first_of("?#", delim_pos);
		raw_path = (path_end == std::string_view::npos)
					   ? rest.substr(delim_pos)
					   : rest.substr(delim_pos, path_end - delim_pos);
	}
	if (!is_safe_url_path(raw_path)) {
		return false;
	}

	out.host = std::move(parsed_authority.host);
	out.effective_port = parsed_authority.port.value_or(default_port);
	out.path = std::string(raw_path);
	return true;
}

[[nodiscard]] bool host_matches_pattern(const ParsedUrl &url,
										const ParsedAuthority &pattern_authority) noexcept {
	if (!pattern_authority.is_wildcard_subdomain) {
		return url.host == pattern_authority.host;
	}
	// Wildcard `*.example.com` matches subdomains (`a.example.com`, `a.b.example.com`)
	// and never matches the apex (`example.com`) or a suffix-spoofed host (`evilexample.com`).
	const std::string &base = pattern_authority.host;
	if (url.host.size() <= base.size() + 1U) {
		return false;
	}
	if (!url.host.ends_with(base)) {
		return false;
	}
	return url.host[url.host.size() - base.size() - 1U] == '.';
}

[[nodiscard]] bool matches_single_pattern(const ParsedUrl &url, std::string_view pattern) {
	if (pattern.empty() || pattern.size() > kMaxPatternLength || has_invalid_url_bytes(pattern)) {
		return false;
	}

	const std::size_t scheme_sep = pattern.find("://");
	if (scheme_sep != std::string_view::npos) {
		// Origin or origin+path prefix pattern.
		if (pattern.find('?') != std::string_view::npos ||
			pattern.find('#') != std::string_view::npos) {
			return false;
		}
		const std::string_view raw_scheme = pattern.substr(0U, scheme_sep);
		std::string pattern_scheme;
		uint16_t default_port = 0U;
		if (ascii_iequals(raw_scheme, "https")) {
			pattern_scheme = "https";
			default_port = 443U;
		} else if (ascii_iequals(raw_scheme, "http")) {
			pattern_scheme = "http";
			default_port = 80U;
		} else {
			return false;
		}

		const std::string_view rest = pattern.substr(scheme_sep + 3U);
		const std::size_t slash_pos = rest.find('/');
		const std::string_view authority =
			(slash_pos == std::string_view::npos) ? rest : rest.substr(0U, slash_pos);
		const std::string_view pattern_path =
			(slash_pos == std::string_view::npos) ? std::string_view{} : rest.substr(slash_pos);

		ParsedAuthority parsed_authority;
		if (!parse_authority(authority, true, parsed_authority)) {
			return false;
		}
		if (!is_safe_url_path(pattern_path)) {
			return false;
		}

		if (url.scheme != pattern_scheme) {
			return false;
		}
		if (url.effective_port != parsed_authority.port.value_or(default_port)) {
			return false;
		}
		if (!host_matches_pattern(url, parsed_authority)) {
			return false;
		}

		if (pattern_path.empty() || pattern_path == "/") {
			return true;
		}
		if (pattern_path.back() == '/') {
			return url.path.starts_with(pattern_path);
		}
		return url.path == pattern_path ||
			   (url.path.size() > pattern_path.size() && url.path.starts_with(pattern_path) &&
				url.path[pattern_path.size()] == '/');
	}

	// Host or wildcard subdomain pattern without scheme.
	if (pattern.find_first_of("/?#@") != std::string_view::npos) {
		return false;
	}

	ParsedAuthority parsed_authority;
	if (!parse_authority(pattern, true, parsed_authority)) {
		return false;
	}
	if (!host_matches_pattern(url, parsed_authority)) {
		return false;
	}
	if (parsed_authority.port.has_value() && url.effective_port != *parsed_authority.port) {
		return false;
	}
	return true;
}

} // namespace

bool TraceContext::is_valid() const noexcept {
	return is_valid_trace_id(trace_id) && is_valid_span_id(span_id);
}

std::optional<TraceContext> parse_traceparent(std::string_view header) {
	// Reject any control character anywhere in the raw header (allowing only HTTP OWS SP/HTAB).
	for (const char ch : header) {
		const auto byte = static_cast<unsigned char>(ch);
		if ((byte < 0x20U && ch != '\t') || byte >= 0x7FU) {
			return std::nullopt;
		}
	}

	// Trim optional leading and trailing HTTP OWS (SP and HTAB).
	std::size_t start = 0U;
	std::size_t end = header.size();
	while (start < end && (header[start] == ' ' || header[start] == '\t')) {
		++start;
	}
	while (end > start && (header[end - 1U] == ' ' || header[end - 1U] == '\t')) {
		--end;
	}

	const std::string_view trimmed = header.substr(start, end - start);
	if (trimmed.size() != kTraceparentLength) {
		return std::nullopt;
	}
	if (trimmed[2] != '-' || trimmed[35] != '-' || trimmed[52] != '-') {
		return std::nullopt;
	}
	if (trimmed[0] != '0' || trimmed[1] != '0') {
		return std::nullopt;
	}

	const std::string_view trace_id = trimmed.substr(3U, 32U);
	const std::string_view span_id = trimmed.substr(36U, 16U);
	const std::string_view flags_hex = trimmed.substr(53U, 2U);

	if (!is_valid_trace_id(trace_id) || !is_valid_span_id(span_id)) {
		return std::nullopt;
	}
	if (!is_lower_hex_char(flags_hex[0]) || !is_lower_hex_char(flags_hex[1])) {
		return std::nullopt;
	}

	const uint8_t flags = static_cast<uint8_t>((lower_hex_nibble(flags_hex[0]) << 4U) |
											   lower_hex_nibble(flags_hex[1]));
	TraceContext context;
	context.trace_id = std::string(trace_id);
	context.span_id = std::string(span_id);
	context.trace_flags = flags;
	context.sampled = (flags & TraceContext::kFlagSampled) != 0U;
	return context;
}

std::string format_traceparent(const TraceContext &context) {
	if (!context.is_valid()) {
		return {};
	}
	std::string out;
	out.reserve(kTraceparentLength);
	out.append("00-");
	out.append(context.trace_id);
	out.push_back('-');
	out.append(context.span_id);
	out.append(context.sampled ? "-01" : "-00");
	return out;
}

std::optional<TraceContext>
extract_traceparent_from_headers(const std::map<std::string, std::string> &headers) {
	const std::string *matched_value = nullptr;
	for (const auto &[name, value] : headers) {
		if (ascii_iequals(name, "traceparent")) {
			if (matched_value != nullptr) {
				// Fail closed on duplicate case-variant traceparent headers.
				return std::nullopt;
			}
			matched_value = &value;
		}
	}
	if (matched_value == nullptr) {
		return std::nullopt;
	}
	return parse_traceparent(*matched_value);
}

bool is_propagation_target_allowed(std::string_view url,
								   const std::vector<std::string> &allowed_targets) {
	if (allowed_targets.empty()) {
		return false;
	}

	ParsedUrl parsed_url;
	if (!parse_http_url(url, parsed_url)) {
		return false;
	}

	for (const std::string &pattern : allowed_targets) {
		if (matches_single_pattern(parsed_url, pattern)) {
			return true;
		}
	}
	return false;
}

std::map<std::string, std::string>
build_outbound_trace_headers(std::string_view target_url, const TraceContext &context,
							 const std::vector<std::string> &allowed_targets) {
	if (!context.is_valid()) {
		return {};
	}
	if (!is_propagation_target_allowed(target_url, allowed_targets)) {
		return {};
	}
	std::string header_value = format_traceparent(context);
	if (header_value.empty()) {
		return {};
	}
	return {{"traceparent", std::move(header_value)}};
}

} // namespace observe::core
