// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_spool.h"

#include "core/observe_ids.h"
#include "platform/observe_fs.h"
#include "platform/observe_random.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace observe::transport {
namespace {

constexpr std::size_t kMaxSanitizedIdLength = 64U;
constexpr std::size_t kSequenceDigits = 20U;
constexpr std::size_t kDefaultMinQuarantineBytes = std::size_t{64} * 1024U;
constexpr std::size_t kDefaultMaxQuarantineBytes = std::size_t{4} * 1024U * 1024U;

[[nodiscard]] char priority_digit(core::PriorityClass priority) noexcept {
	switch (priority) {
	case core::PriorityClass::Crash:
		return '0';
	case core::PriorityClass::Error:
		return '1';
	case core::PriorityClass::Standard:
		return '2';
	}
	return '2';
}

[[nodiscard]] std::optional<core::PriorityClass> priority_from_digit(char digit) noexcept {
	switch (digit) {
	case '0':
		return core::PriorityClass::Crash;
	case '1':
		return core::PriorityClass::Error;
	case '2':
		return core::PriorityClass::Standard;
	default:
		return std::nullopt;
	}
}

[[nodiscard]] int priority_rank(core::PriorityClass priority) noexcept {
	switch (priority) {
	case core::PriorityClass::Crash:
		return 0;
	case core::PriorityClass::Error:
		return 1;
	case core::PriorityClass::Standard:
		return 2;
	}
	return 2;
}

[[nodiscard]] bool is_safe_id_char(char ch) noexcept {
	const unsigned char uc = static_cast<unsigned char>(ch);
	return std::isalnum(uc) != 0 || ch == '_' || ch == '-';
}

[[nodiscard]] std::string sanitize_event_id_for_filename(std::string_view event_id) {
	std::string out;
	out.reserve(std::min(event_id.size(), kMaxSanitizedIdLength));
	for (const char ch : event_id) {
		if (out.size() >= kMaxSanitizedIdLength) {
			break;
		}
		if (is_safe_id_char(ch)) {
			out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
		}
	}
	if (out.empty()) {
		return "batch";
	}
	return out;
}

[[nodiscard]] std::string to_hex_lower(std::span<const uint8_t> bytes) {
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.resize(bytes.size() * 2U);
	for (std::size_t index = 0U; index < bytes.size(); ++index) {
		out[index * 2U] = kHex[(bytes[index] >> 4U) & 0x0FU];
		out[index * 2U + 1U] = kHex[bytes[index] & 0x0FU];
	}
	return out;
}

[[nodiscard]] constexpr uint32_t rotate_right_32(uint32_t value, uint32_t bits) noexcept {
	return (value >> bits) | (value << (32U - bits));
}

[[nodiscard]] std::array<uint8_t, 32> compute_sha256(std::string_view input) {
	static constexpr std::array<uint32_t, 64> kRoundConstants = {
		0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U,
		0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU,
		0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU,
		0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
		0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
		0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
		0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U,
		0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
		0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U,
		0xc67178f2U,
	};

	std::array<uint32_t, 8> state = {
		0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
		0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
	};

	const uint64_t message_bit_length = static_cast<uint64_t>(input.size()) * 8U;
	const std::size_t remainder = (input.size() + 1U) % 64U;
	const std::size_t zero_padding = remainder <= 56U ? (56U - remainder) : (120U - remainder);
	std::vector<uint8_t> padded;
	padded.reserve(input.size() + 1U + zero_padding + 8U);
	for (const char ch : input) {
		padded.push_back(static_cast<uint8_t>(static_cast<unsigned char>(ch)));
	}
	padded.push_back(0x80U);
	padded.insert(padded.end(), zero_padding, 0x00U);
	for (int shift = 56; shift >= 0; shift -= 8) {
		padded.push_back(
			static_cast<uint8_t>((message_bit_length >> static_cast<unsigned>(shift)) & 0xFFU));
	}

	std::array<uint32_t, 64> schedule{};
	for (std::size_t block_offset = 0U; block_offset < padded.size(); block_offset += 64U) {
		for (std::size_t word_index = 0U; word_index < 16U; ++word_index) {
			const std::size_t byte_offset = block_offset + word_index * 4U;
			schedule[word_index] = (static_cast<uint32_t>(padded[byte_offset]) << 24U) |
								   (static_cast<uint32_t>(padded[byte_offset + 1U]) << 16U) |
								   (static_cast<uint32_t>(padded[byte_offset + 2U]) << 8U) |
								   static_cast<uint32_t>(padded[byte_offset + 3U]);
		}
		for (std::size_t word_index = 16U; word_index < 64U; ++word_index) {
			const uint32_t sigma0 = rotate_right_32(schedule[word_index - 15U], 7U) ^
									rotate_right_32(schedule[word_index - 15U], 18U) ^
									(schedule[word_index - 15U] >> 3U);
			const uint32_t sigma1 = rotate_right_32(schedule[word_index - 2U], 17U) ^
									rotate_right_32(schedule[word_index - 2U], 19U) ^
									(schedule[word_index - 2U] >> 10U);
			schedule[word_index] =
				schedule[word_index - 16U] + sigma0 + schedule[word_index - 7U] + sigma1;
		}

		uint32_t word_a = state[0];
		uint32_t word_b = state[1];
		uint32_t word_c = state[2];
		uint32_t word_d = state[3];
		uint32_t word_e = state[4];
		uint32_t word_f = state[5];
		uint32_t word_g = state[6];
		uint32_t word_h = state[7];

		for (std::size_t round = 0U; round < 64U; ++round) {
			const uint32_t upper_sigma1 = rotate_right_32(word_e, 6U) ^
										  rotate_right_32(word_e, 11U) ^
										  rotate_right_32(word_e, 25U);
			const uint32_t choice = (word_e & word_f) ^ ((~word_e) & word_g);
			const uint32_t temp1 =
				word_h + upper_sigma1 + choice + kRoundConstants[round] + schedule[round];
			const uint32_t upper_sigma0 = rotate_right_32(word_a, 2U) ^
										  rotate_right_32(word_a, 13U) ^
										  rotate_right_32(word_a, 22U);
			const uint32_t majority = (word_a & word_b) ^ (word_a & word_c) ^ (word_b & word_c);
			const uint32_t temp2 = upper_sigma0 + majority;

			word_h = word_g;
			word_g = word_f;
			word_f = word_e;
			word_e = word_d + temp1;
			word_d = word_c;
			word_c = word_b;
			word_b = word_a;
			word_a = temp1 + temp2;
		}

		state[0] += word_a;
		state[1] += word_b;
		state[2] += word_c;
		state[3] += word_d;
		state[4] += word_e;
		state[5] += word_f;
		state[6] += word_g;
		state[7] += word_h;
	}

	std::array<uint8_t, 32> digest{};
	for (std::size_t index = 0U; index < state.size(); ++index) {
		digest[index * 4U] = static_cast<uint8_t>((state[index] >> 24U) & 0xFFU);
		digest[index * 4U + 1U] = static_cast<uint8_t>((state[index] >> 16U) & 0xFFU);
		digest[index * 4U + 2U] = static_cast<uint8_t>((state[index] >> 8U) & 0xFFU);
		digest[index * 4U + 3U] = static_cast<uint8_t>(state[index] & 0xFFU);
	}
	return digest;
}

[[nodiscard]] std::string to_ascii_lower(std::string_view text) {
	std::string lowered;
	lowered.reserve(text.size());
	for (const char ch : text) {
		lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return lowered;
}

[[nodiscard]] bool has_control_or_whitespace(std::string_view text) noexcept {
	for (const char ch : text) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		if (byte <= 0x20U || byte >= 0x7FU) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] std::optional<uint32_t> parse_port_number(std::string_view port_text) noexcept {
	if (port_text.empty() || port_text.size() > 5U) {
		return std::nullopt;
	}
	uint32_t port_value = 0U;
	for (const char ch : port_text) {
		if (ch < '0' || ch > '9') {
			return std::nullopt;
		}
		port_value = port_value * 10U + static_cast<uint32_t>(ch - '0');
	}
	if (port_value < 1U || port_value > 65535U) {
		return std::nullopt;
	}
	return port_value;
}

[[nodiscard]] std::optional<std::string> normalize_endpoint_for_spool(std::string_view endpoint) {
	if (endpoint.empty() || has_control_or_whitespace(endpoint)) {
		return std::nullopt;
	}
	if (endpoint.find('?') != std::string_view::npos ||
		endpoint.find('#') != std::string_view::npos) {
		return std::nullopt;
	}

	const std::size_t scheme_separator = endpoint.find("://");
	if (scheme_separator == std::string_view::npos) {
		return std::nullopt;
	}

	const std::string scheme = to_ascii_lower(endpoint.substr(0U, scheme_separator));
	if (scheme != "http" && scheme != "https") {
		return std::nullopt;
	}

	const std::string_view remainder = endpoint.substr(scheme_separator + 3U);
	const std::size_t slash_position = remainder.find('/');
	const std::string_view authority =
		slash_position == std::string_view::npos ? remainder : remainder.substr(0U, slash_position);
	std::string_view path = slash_position == std::string_view::npos
								? std::string_view{}
								: remainder.substr(slash_position);

	if (authority.empty() || authority.find('@') != std::string_view::npos) {
		return std::nullopt;
	}

	std::string normalized_host;
	std::optional<uint32_t> port;
	if (authority.front() == '[') {
		const std::size_t close_bracket = authority.find(']');
		if (close_bracket == std::string_view::npos || close_bracket <= 1U) {
			return std::nullopt;
		}
		normalized_host = to_ascii_lower(authority.substr(0U, close_bracket + 1U));
		const std::string_view after_bracket = authority.substr(close_bracket + 1U);
		if (!after_bracket.empty()) {
			if (after_bracket.front() != ':') {
				return std::nullopt;
			}
			port = parse_port_number(after_bracket.substr(1U));
			if (!port.has_value()) {
				return std::nullopt;
			}
		}
	} else {
		const std::size_t colon_position = authority.find(':');
		std::string_view host_view = authority;
		if (colon_position != std::string_view::npos) {
			if (authority.find(':', colon_position + 1U) != std::string_view::npos) {
				return std::nullopt;
			}
			host_view = authority.substr(0U, colon_position);
			port = parse_port_number(authority.substr(colon_position + 1U));
			if (!port.has_value()) {
				return std::nullopt;
			}
		}
		if (host_view.empty()) {
			return std::nullopt;
		}
		normalized_host = to_ascii_lower(host_view);
	}

	while (!path.empty() && path.back() == '/') {
		path.remove_suffix(1U);
	}

	std::string normalized = scheme + "://" + normalized_host;
	if (port.has_value()) {
		const bool is_default_port =
			(scheme == "http" && *port == 80U) || (scheme == "https" && *port == 443U);
		if (!is_default_port) {
			normalized.push_back(':');
			normalized.append(std::to_string(*port));
		}
	}
	normalized.append(path);
	return normalized;
}

[[nodiscard]] core::Status normalize_spool_root_path(const std::filesystem::path &directory,
													 std::string &normalized_out) {
	if (directory.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidConfiguration,
									 "spool directory must not be empty");
	}
	const std::string raw_path = directory.string();
	if (raw_path.find('\0') != std::string::npos) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "spool directory contains embedded NUL byte");
	}
	for (const std::filesystem::path &component : directory) {
		if (component == "..") {
			return core::Status::failure(core::ErrorCode::PathRejected,
										 "spool directory must not contain parent traversal");
		}
	}

	std::string text = directory.lexically_normal().string();
	while (true) {
		while (text.size() > 1U && text.back() == '/') {
			text.pop_back();
		}
		if (text.size() >= 2U && text[text.size() - 2U] == '/' && text.back() == '.') {
			text.resize(text.size() - 2U);
			if (text.empty()) {
				text = "/";
			}
			continue;
		}
		break;
	}
	if (text.empty() || text == "." || text == "..") {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "spool directory must resolve to a concrete directory path");
	}
	normalized_out = std::move(text);
	return core::Status::success();
}

[[nodiscard]] core::Status validate_or_create_spool_root(const std::filesystem::path &directory,
														 bool verify_writable) {
	std::string normalized_root;
	const core::Status normalize_status = normalize_spool_root_path(directory, normalized_root);
	if (!normalize_status.ok()) {
		return normalize_status;
	}

	struct stat root_stat = {};
	bool created_directory = false;
	if (::lstat(normalized_root.c_str(), &root_stat) == 0) {
		if (S_ISLNK(root_stat.st_mode)) {
			return core::Status::failure(core::ErrorCode::PathRejected,
										 "spool directory must not be a symlink");
		}
		if (!S_ISDIR(root_stat.st_mode)) {
			return core::Status::failure(core::ErrorCode::PathRejected,
										 "spool directory path is not a directory");
		}
	} else if (errno == ENOENT) {
		std::error_code create_error;
		std::filesystem::create_directories(std::filesystem::path(normalized_root), create_error);
		if (create_error) {
			return core::Status::failure(core::ErrorCode::IoError,
										 "failed to create spool directory");
		}
		if (::lstat(normalized_root.c_str(), &root_stat) != 0) {
			return core::Status::failure(core::ErrorCode::IoError,
										 "failed to verify created spool directory");
		}
		if (S_ISLNK(root_stat.st_mode) || !S_ISDIR(root_stat.st_mode)) {
			return core::Status::failure(core::ErrorCode::PathRejected,
										 "created spool path is not a regular directory");
		}
		created_directory = true;
	} else if (errno == ENOTDIR || errno == ELOOP) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "spool directory parent path is invalid");
	} else {
		return core::Status::failure(core::ErrorCode::IoError, "failed to inspect spool directory");
	}

	if (created_directory) {
		::chmod(normalized_root.c_str(), 0700);
	}

	if (verify_writable) {
		std::array<uint8_t, 8> random_bytes{};
		std::string probe_suffix;
		if (platform::fill_secure_random_bytes(random_bytes).ok()) {
			probe_suffix = to_hex_lower(random_bytes);
		} else {
			probe_suffix = std::to_string(static_cast<uint64_t>(::getpid()));
		}
		const std::filesystem::path probe_path =
			std::filesystem::path(normalized_root) / (".tmp-probe-" + probe_suffix);
		const int probe_fd =
			::open(probe_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (probe_fd < 0) {
			return core::Status::failure(core::ErrorCode::IoError,
										 "spool directory is not writable");
		}
		const bool closed = (::close(probe_fd) == 0);
		const bool unlinked = (::unlink(probe_path.c_str()) == 0);
		if (!closed || !unlinked) {
			return core::Status::failure(core::ErrorCode::IoError,
										 "spool directory writability probe failed");
		}
	}

	return core::Status::success();
}

[[nodiscard]] bool sync_descriptor(int fd) noexcept {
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

// Minimal recursive-descent JSON validator used to check envelope and item header lines.
class JsonLineScanner {
public:
	explicit JsonLineScanner(std::string_view text) noexcept : text_(text) {}

	[[nodiscard]] bool parse_object(std::map<std::string, std::string> *string_fields = nullptr,
									std::map<std::string, uint64_t> *uint_fields = nullptr,
									std::string *nested_recovery_id_out = nullptr) {
		skip_ws();
		if (!consume('{')) {
			return false;
		}
		skip_ws();
		if (peek() == '}') {
			++pos_;
			skip_ws();
			return pos_ == text_.size();
		}
		while (true) {
			skip_ws();
			std::string key;
			if (!parse_string(key)) {
				return false;
			}
			skip_ws();
			if (!consume(':')) {
				return false;
			}
			skip_ws();
			if (!parse_value(&key, string_fields, uint_fields, 0U,
							 (key == "contexts") ? nested_recovery_id_out : nullptr, false)) {
				return false;
			}
			skip_ws();
			if (consume(',')) {
				continue;
			}
			if (consume('}')) {
				break;
			}
			return false;
		}
		skip_ws();
		return pos_ == text_.size();
	}

private:
	static constexpr std::size_t kMaxNestingDepth = 32U;

	[[nodiscard]] char peek() const noexcept {
		return pos_ < text_.size() ? text_[pos_] : '\0';
	}

	void skip_ws() noexcept {
		while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' ||
									   text_[pos_] == '\r' || text_[pos_] == '\n')) {
			++pos_;
		}
	}

	[[nodiscard]] bool consume(char expected) noexcept {
		if (pos_ < text_.size() && text_[pos_] == expected) {
			++pos_;
			return true;
		}
		return false;
	}

	[[nodiscard]] bool parse_string(std::string &out) {
		if (!consume('"')) {
			return false;
		}
		out.clear();
		while (pos_ < text_.size()) {
			const unsigned char ch = static_cast<unsigned char>(text_[pos_++]);
			if (ch == '"') {
				return true;
			}
			if (ch < 0x20U) {
				return false;
			}
			if (ch == '\\') {
				if (pos_ >= text_.size()) {
					return false;
				}
				const char esc = text_[pos_++];
				switch (esc) {
				case '"':
				case '\\':
				case '/':
					out.push_back(esc);
					break;
				case 'b':
					out.push_back('\b');
					break;
				case 'f':
					out.push_back('\f');
					break;
				case 'n':
					out.push_back('\n');
					break;
				case 'r':
					out.push_back('\r');
					break;
				case 't':
					out.push_back('\t');
					break;
				case 'u': {
					if (pos_ + 4U > text_.size()) {
						return false;
					}
					for (std::size_t i = 0U; i < 4U; ++i) {
						if (std::isxdigit(static_cast<unsigned char>(text_[pos_ + i])) == 0) {
							return false;
						}
					}
					pos_ += 4U;
					out.push_back('?');
					break;
				}
				default:
					return false;
				}
				continue;
			}
			out.push_back(static_cast<char>(ch));
		}
		return false;
	}

	[[nodiscard]] bool parse_number(std::optional<uint64_t> &uint_out) {
		uint_out.reset();
		const std::size_t start = pos_;
		bool is_negative = false;
		bool is_float = false;
		if (peek() == '-') {
			is_negative = true;
			++pos_;
		}
		if (pos_ >= text_.size()) {
			return false;
		}
		if (text_[pos_] == '0') {
			++pos_;
		} else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
			while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
				++pos_;
			}
		} else {
			return false;
		}
		if (peek() == '.') {
			is_float = true;
			++pos_;
			if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
				return false;
			}
			while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
				++pos_;
			}
		}
		if (peek() == 'e' || peek() == 'E') {
			is_float = true;
			++pos_;
			if (peek() == '+' || peek() == '-') {
				++pos_;
			}
			if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
				return false;
			}
			while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
				++pos_;
			}
		}
		if (!is_negative && !is_float) {
			uint64_t parsed = 0U;
			const std::string_view token = text_.substr(start, pos_ - start);
			const auto [ptr, ec] =
				std::from_chars(token.data(), token.data() + token.size(), parsed);
			if (ec == std::errc{} && ptr == token.data() + token.size()) {
				uint_out = parsed;
			}
		}
		return true;
	}

	[[nodiscard]] bool parse_value(const std::string *top_level_key,
								   std::map<std::string, std::string> *string_fields,
								   std::map<std::string, uint64_t> *uint_fields, std::size_t depth,
								   std::string *recovery_id_target = nullptr,
								   bool capture_recovery_id_string = false) {
		if (depth > kMaxNestingDepth) {
			return false;
		}
		skip_ws();
		const char ch = peek();
		if (ch == '"') {
			std::string str_val;
			if (!parse_string(str_val)) {
				return false;
			}
			if (depth == 0U && top_level_key != nullptr && string_fields != nullptr) {
				(*string_fields)[*top_level_key] = std::move(str_val);
			} else if (capture_recovery_id_string && recovery_id_target != nullptr &&
					   recovery_id_target->empty()) {
				*recovery_id_target = std::move(str_val);
			}
			return true;
		}
		if (ch == '{') {
			++pos_;
			skip_ws();
			if (consume('}')) {
				return true;
			}
			while (true) {
				skip_ws();
				std::string nested_key;
				if (!parse_string(nested_key)) {
					return false;
				}
				skip_ws();
				if (!consume(':')) {
					return false;
				}
				std::string *child_recovery_target = nullptr;
				bool child_capture_string = false;
				if (recovery_id_target != nullptr) {
					if (depth == 0U && nested_key == "recovery") {
						child_recovery_target = recovery_id_target;
					} else if (depth == 1U && nested_key == "recovery_id") {
						child_recovery_target = recovery_id_target;
						child_capture_string = true;
					}
				}
				if (!parse_value(nullptr, nullptr, nullptr, depth + 1U, child_recovery_target,
								 child_capture_string)) {
					return false;
				}
				skip_ws();
				if (consume(',')) {
					continue;
				}
				return consume('}');
			}
		}
		if (ch == '[') {
			++pos_;
			skip_ws();
			if (consume(']')) {
				return true;
			}
			while (true) {
				if (!parse_value(nullptr, nullptr, nullptr, depth + 1U, nullptr, false)) {
					return false;
				}
				skip_ws();
				if (consume(',')) {
					continue;
				}
				return consume(']');
			}
		}
		if (ch == 't' && text_.substr(pos_, 4U) == "true") {
			pos_ += 4U;
			return true;
		}
		if (ch == 'f' && text_.substr(pos_, 5U) == "false") {
			pos_ += 5U;
			return true;
		}
		if (ch == 'n' && text_.substr(pos_, 4U) == "null") {
			pos_ += 4U;
			return true;
		}
		if (ch == '-' || (ch >= '0' && ch <= '9')) {
			std::optional<uint64_t> uint_val;
			if (!parse_number(uint_val)) {
				return false;
			}
			if (depth == 0U && top_level_key != nullptr && uint_fields != nullptr &&
				uint_val.has_value()) {
				(*uint_fields)[*top_level_key] = *uint_val;
			}
			return true;
		}
		return false;
	}

	std::string_view text_;
	std::size_t pos_ = 0U;
};

[[nodiscard]] std::optional<core::TelemetryCategory>
category_from_item_type(std::string_view item_type) noexcept {
	if (item_type == "event") {
		return core::TelemetryCategory::Error;
	}
	if (item_type == "log") {
		return core::TelemetryCategory::LogItem;
	}
	if (item_type == "trace_metric") {
		return core::TelemetryCategory::MetricBucket;
	}
	if (item_type == "transaction") {
		return core::TelemetryCategory::Transaction;
	}
	if (item_type == "attachment") {
		return core::TelemetryCategory::Attachment;
	}
	if (item_type == "feedback" || item_type == "user_report") {
		return core::TelemetryCategory::Feedback;
	}
	if (item_type == "session") {
		return core::TelemetryCategory::Session;
	}
	return std::nullopt;
}

[[nodiscard]] core::Status read_regular_file_bounded(const std::filesystem::path &path,
													 std::size_t max_bytes,
													 std::vector<uint8_t> &bytes_out) {
	bytes_out.clear();
	const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		return core::Status::failure(core::ErrorCode::IoError, "failed to open spool file");
	}

	struct stat st = {};
	if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		::close(fd);
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "spool path is not a regular file");
	}
	if (st.st_size <= 0) {
		::close(fd);
		return core::Status::failure(core::ErrorCode::InvalidArgument, "spool file is empty");
	}
	const auto file_size = static_cast<uint64_t>(st.st_size);
	if (file_size > static_cast<uint64_t>(max_bytes)) {
		::close(fd);
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "spool file exceeds maximum envelope byte cap");
	}

	bytes_out.resize(static_cast<std::size_t>(file_size));
	std::size_t offset = 0U;
	while (offset < bytes_out.size()) {
		const ssize_t count = ::read(fd, bytes_out.data() + offset, bytes_out.size() - offset);
		if (count > 0) {
			offset += static_cast<std::size_t>(count);
			continue;
		}
		if (count == -1 && errno == EINTR) {
			continue;
		}
		::close(fd);
		bytes_out.clear();
		return core::Status::failure(core::ErrorCode::IoError, "failed to read spool file");
	}
	::close(fd);
	return core::Status::success();
}

[[nodiscard]] bool candidate_priority_order_less(const SpoolEntry &lhs,
												 const SpoolEntry &rhs) noexcept {
	const int lhs_rank = priority_rank(lhs.priority);
	const int rhs_rank = priority_rank(rhs.priority);
	if (lhs_rank != rhs_rank) {
		return lhs_rank < rhs_rank;
	}
	if (lhs.sequence != rhs.sequence) {
		return lhs.sequence < rhs.sequence;
	}
	return lhs.filename < rhs.filename;
}

[[nodiscard]] bool replay_order_less(const SpoolEntry &lhs, const SpoolEntry &rhs) noexcept {
	if (lhs.sequence != rhs.sequence) {
		return lhs.sequence < rhs.sequence;
	}
	const int lhs_rank = priority_rank(lhs.priority);
	const int rhs_rank = priority_rank(rhs.priority);
	if (lhs_rank != rhs_rank) {
		return lhs_rank < rhs_rank;
	}
	return lhs.filename < rhs.filename;
}

} // namespace

SpoolDirectoryResult derive_default_spool_directory(const std::filesystem::path &base_root,
													std::string_view endpoint,
													std::string_view project_id) {
	SpoolDirectoryResult result;
	if (base_root.empty()) {
		result.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											  "base spool root directory must not be empty");
		return result;
	}
	if (base_root.string().find('\0') != std::string::npos) {
		result.status = core::Status::failure(
			core::ErrorCode::PathRejected, "base spool root directory contains embedded NUL byte");
		return result;
	}
	if (endpoint.empty()) {
		result.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											  "endpoint must not be empty");
		return result;
	}
	if (project_id.empty()) {
		result.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											  "project_id must not be empty");
		return result;
	}
	if (has_control_or_whitespace(project_id)) {
		result.status =
			core::Status::failure(core::ErrorCode::InvalidConfiguration,
								  "project_id must not contain whitespace or control characters");
		return result;
	}

	const std::optional<std::string> normalized_endpoint = normalize_endpoint_for_spool(endpoint);
	if (!normalized_endpoint.has_value()) {
		result.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											  "endpoint is invalid for default spool derivation");
		return result;
	}

	std::string hash_input;
	hash_input.reserve(normalized_endpoint->size() + 1U + project_id.size());
	hash_input.append(*normalized_endpoint);
	hash_input.push_back('\n');
	hash_input.append(project_id);

	const std::array<uint8_t, 32> digest = compute_sha256(hash_input);
	const std::string destination_hash = to_hex_lower(std::span<const uint8_t>(digest.data(), 16U));

	// Reject symlinks or non-directories along the managed default path beneath base_root so
	// initialization cannot redirect writes outside the user-data root.
	std::string normalized_base;
	const core::Status base_status = normalize_spool_root_path(base_root, normalized_base);
	if (!base_status.ok()) {
		result.status = base_status;
		return result;
	}
	const std::filesystem::path base_path(normalized_base);
	const std::array<std::filesystem::path, 4> managed_chain = {
		base_path,
		base_path / "observe",
		base_path / "observe" / "spool",
		base_path / "observe" / "spool" / destination_hash,
	};
	for (const std::filesystem::path &candidate : managed_chain) {
		struct stat candidate_stat = {};
		if (::lstat(candidate.c_str(), &candidate_stat) == 0) {
			if (S_ISLNK(candidate_stat.st_mode)) {
				result.status =
					core::Status::failure(core::ErrorCode::PathRejected,
										  "default spool path must not traverse a symlink");
				return result;
			}
			if (!S_ISDIR(candidate_stat.st_mode)) {
				result.status =
					core::Status::failure(core::ErrorCode::PathRejected,
										  "default spool path component is not a directory");
				return result;
			}
		} else if (errno == ENOENT) {
			break;
		} else if (errno == ENOTDIR || errno == ELOOP) {
			result.status = core::Status::failure(core::ErrorCode::PathRejected,
												  "default spool path parent is invalid");
			return result;
		} else {
			result.status = core::Status::failure(core::ErrorCode::IoError,
												  "failed to inspect default spool path");
			return result;
		}
	}

	result.path = base_path / "observe" / "spool" / destination_hash;
	result.status = core::Status::success();
	return result;
}

std::string format_spool_filename(core::PriorityClass priority, uint64_t sequence,
								  std::string_view event_id) {
	std::string seq_str = std::to_string(sequence);
	if (seq_str.size() < kSequenceDigits) {
		seq_str.insert(0U, kSequenceDigits - seq_str.size(), '0');
	}
	const std::string sanitized_id = sanitize_event_id_for_filename(event_id);

	std::string filename;
	filename.reserve(2U + kSequenceDigits + 1U + sanitized_id.size() + 4U);
	filename.push_back(priority_digit(priority));
	filename.push_back('-');
	filename.append(seq_str);
	filename.push_back('-');
	filename.append(sanitized_id);
	filename.append(".env");
	return filename;
}

std::optional<SpoolEntry> parse_spool_filename(std::string_view filename) {
	// Expected exact form: `<0|1|2>-<20 digits>-<[A-Za-z0-9_-]{1,64}>.env`
	if (filename.size() < 28U) {
		return std::nullopt;
	}
	if (filename.find('\0') != std::string_view::npos ||
		filename.find('/') != std::string_view::npos ||
		filename.find('\\') != std::string_view::npos ||
		filename.find("..") != std::string_view::npos) {
		return std::nullopt;
	}
	if (!filename.ends_with(".env")) {
		return std::nullopt;
	}

	const std::optional<core::PriorityClass> priority = priority_from_digit(filename[0]);
	if (!priority.has_value() || filename[1] != '-' || filename[2 + kSequenceDigits] != '-') {
		return std::nullopt;
	}

	const std::string_view seq_view = filename.substr(2U, kSequenceDigits);
	for (const char ch : seq_view) {
		if (ch < '0' || ch > '9') {
			return std::nullopt;
		}
	}
	uint64_t sequence = 0U;
	const auto [ptr, ec] =
		std::from_chars(seq_view.data(), seq_view.data() + seq_view.size(), sequence);
	if (ec != std::errc{} || ptr != seq_view.data() + seq_view.size()) {
		return std::nullopt;
	}

	const std::size_t id_start = 2U + kSequenceDigits + 1U;
	const std::size_t id_length = filename.size() - id_start - 4U;
	if (id_length == 0U || id_length > kMaxSanitizedIdLength) {
		return std::nullopt;
	}
	const std::string_view id_view = filename.substr(id_start, id_length);
	for (const char ch : id_view) {
		if (!is_safe_id_char(ch)) {
			return std::nullopt;
		}
	}

	SpoolEntry entry;
	entry.filename = std::string(filename);
	entry.sequence = sequence;
	entry.priority = *priority;
	entry.event_id = std::string(id_view);
	return entry;
}

bool validate_envelope_structure(std::span<const uint8_t> bytes, std::size_t max_envelope_bytes,
								 std::vector<CategoryCount> *categories_out,
								 bool *has_client_report_out, bool *is_client_report_only_out,
								 std::string *recovery_id_out, bool *has_session_out) {
	if (categories_out != nullptr) {
		categories_out->clear();
	}
	if (has_client_report_out != nullptr) {
		*has_client_report_out = false;
	}
	if (is_client_report_only_out != nullptr) {
		*is_client_report_only_out = false;
	}
	if (recovery_id_out != nullptr) {
		recovery_id_out->clear();
	}
	if (has_session_out != nullptr) {
		*has_session_out = false;
	}
	if (bytes.empty() || bytes.size() > max_envelope_bytes) {
		return false;
	}

	const std::string_view view(reinterpret_cast<const char *>(bytes.data()), bytes.size());

	// Line 1: envelope header JSON object.
	const std::size_t first_nl = view.find('\n');
	if (first_nl == std::string_view::npos) {
		return false;
	}
	std::string_view header_line = view.substr(0U, first_nl);
	if (!header_line.empty() && header_line.back() == '\r') {
		header_line.remove_suffix(1U);
	}
	{
		JsonLineScanner scanner(header_line);
		if (!scanner.parse_object()) {
			return false;
		}
	}

	std::map<core::TelemetryCategory, uint64_t> category_totals;
	std::size_t pos = first_nl + 1U;
	std::size_t item_count = 0U;
	std::size_t client_report_item_count = 0U;
	std::size_t non_client_report_item_count = 0U;
	bool saw_session_item = false;
	std::string extracted_recovery_id;

	while (pos < view.size()) {
		if (view[pos] == '\n') {
			++pos;
			continue;
		}
		const std::size_t item_header_end = view.find('\n', pos);
		if (item_header_end == std::string_view::npos) {
			return false;
		}
		std::string_view item_header_line = view.substr(pos, item_header_end - pos);
		if (!item_header_line.empty() && item_header_line.back() == '\r') {
			item_header_line.remove_suffix(1U);
		}
		std::map<std::string, std::string> str_fields;
		std::map<std::string, uint64_t> uint_fields;
		{
			JsonLineScanner scanner(item_header_line);
			if (!scanner.parse_object(&str_fields, &uint_fields)) {
				return false;
			}
		}

		const auto type_it = str_fields.find("type");
		if (type_it == str_fields.end() || type_it->second.empty()) {
			return false;
		}

		pos = item_header_end + 1U;
		const std::size_t payload_start = pos;
		std::size_t payload_size = 0U;

		const auto length_it = uint_fields.find("length");
		if (length_it != uint_fields.end()) {
			const uint64_t payload_length = length_it->second;
			if (payload_length > static_cast<uint64_t>(view.size() - pos)) {
				return false;
			}
			payload_size = static_cast<std::size_t>(payload_length);
			pos += payload_size;
			if (pos < view.size()) {
				if (view[pos] == '\r' && pos + 1U < view.size() && view[pos + 1U] == '\n') {
					pos += 2U;
				} else if (view[pos] == '\n') {
					++pos;
				} else {
					return false;
				}
			}
		} else {
			const std::size_t payload_end = view.find('\n', pos);
			if (payload_end == std::string_view::npos) {
				if (pos >= view.size()) {
					return false;
				}
				payload_size = view.size() - pos;
				pos = view.size();
			} else {
				if (payload_end == pos) {
					return false;
				}
				payload_size = payload_end - pos;
				pos = payload_end + 1U;
			}
		}

		if (type_it->second == "event" && recovery_id_out != nullptr &&
			extracted_recovery_id.empty() && payload_size > 0U) {
			const std::string_view event_json = view.substr(payload_start, payload_size);
			JsonLineScanner event_scanner(event_json);
			std::string candidate_recovery_id;
			if (event_scanner.parse_object(nullptr, nullptr, &candidate_recovery_id) &&
				!candidate_recovery_id.empty() && candidate_recovery_id.size() <= 128U) {
				extracted_recovery_id = std::move(candidate_recovery_id);
			}
		}

		if (type_it->second == "session") {
			saw_session_item = true;
		}

		if (type_it->second == "client_report") {
			++client_report_item_count;
		} else {
			++non_client_report_item_count;
		}

		if (const auto category = category_from_item_type(type_it->second); category.has_value()) {
			uint64_t count = 1U;
			if (const auto hint_it = uint_fields.find("item_count");
				hint_it != uint_fields.end() && hint_it->second > 0U) {
				count = hint_it->second;
			}
			category_totals[*category] += count;
		}
		++item_count;
	}

	if (item_count == 0U) {
		return false;
	}

	const bool has_client_report = client_report_item_count > 0U;
	const bool is_client_report_only = has_client_report && non_client_report_item_count == 0U;
	if (has_client_report_out != nullptr) {
		*has_client_report_out = has_client_report;
	}
	if (is_client_report_only_out != nullptr) {
		*is_client_report_only_out = is_client_report_only;
	}
	if (recovery_id_out != nullptr) {
		*recovery_id_out = std::move(extracted_recovery_id);
	}
	if (has_session_out != nullptr) {
		*has_session_out = saw_session_item;
	}

	if (categories_out != nullptr) {
		categories_out->reserve(category_totals.size());
		for (const auto &[category, quantity] : category_totals) {
			categories_out->push_back(CategoryCount{.category = category, .quantity = quantity});
		}
	}
	return true;
}

std::optional<std::vector<uint8_t>>
strip_session_items_from_envelope(std::span<const uint8_t> envelope_bytes) {
	if (envelope_bytes.empty()) {
		return std::nullopt;
	}
	const std::string_view view(reinterpret_cast<const char *>(envelope_bytes.data()),
								envelope_bytes.size());
	const std::size_t header_end = view.find('\n');
	if (header_end == std::string_view::npos || header_end == 0U) {
		return std::nullopt;
	}

	std::vector<uint8_t> out;
	out.reserve(envelope_bytes.size());
	out.insert(out.end(), envelope_bytes.begin(),
			   envelope_bytes.begin() + static_cast<std::ptrdiff_t>(header_end + 1U));

	std::size_t pos = header_end + 1U;
	bool stripped_any = false;
	std::size_t kept_items = 0U;

	while (pos < view.size()) {
		while (pos < view.size() && (view[pos] == '\n' || view[pos] == '\r')) {
			++pos;
		}
		if (pos >= view.size()) {
			break;
		}
		const std::size_t item_start = pos;
		const std::size_t item_header_end = view.find('\n', pos);
		if (item_header_end == std::string_view::npos || item_header_end == pos) {
			return std::nullopt;
		}
		std::string_view item_header_line = view.substr(pos, item_header_end - pos);
		if (!item_header_line.empty() && item_header_line.back() == '\r') {
			item_header_line.remove_suffix(1U);
		}
		std::map<std::string, std::string> str_fields;
		std::map<std::string, uint64_t> uint_fields;
		{
			JsonLineScanner scanner(item_header_line);
			if (!scanner.parse_object(&str_fields, &uint_fields)) {
				return std::nullopt;
			}
		}
		const auto type_it = str_fields.find("type");
		if (type_it == str_fields.end() || type_it->second.empty()) {
			return std::nullopt;
		}

		pos = item_header_end + 1U;
		if (const auto length_it = uint_fields.find("length"); length_it != uint_fields.end()) {
			const uint64_t payload_length = length_it->second;
			if (payload_length > static_cast<uint64_t>(view.size() - pos)) {
				return std::nullopt;
			}
			pos += static_cast<std::size_t>(payload_length);
			if (pos < view.size()) {
				if (view[pos] == '\r' && pos + 1U < view.size() && view[pos + 1U] == '\n') {
					pos += 2U;
				} else if (view[pos] == '\n') {
					++pos;
				} else {
					return std::nullopt;
				}
			}
		} else {
			const std::size_t payload_end = view.find('\n', pos);
			if (payload_end == std::string_view::npos) {
				if (pos >= view.size()) {
					return std::nullopt;
				}
				pos = view.size();
			} else {
				if (payload_end == pos) {
					return std::nullopt;
				}
				pos = payload_end + 1U;
			}
		}

		if (type_it->second == "session") {
			stripped_any = true;
			continue;
		}
		out.insert(out.end(), envelope_bytes.begin() + static_cast<std::ptrdiff_t>(item_start),
				   envelope_bytes.begin() + static_cast<std::ptrdiff_t>(pos));
		++kept_items;
	}

	if (!stripped_any || kept_items == 0U) {
		return std::nullopt;
	}
	return out;
}

SpoolStore::SpoolStore(SpoolConfig config) : config_(std::move(config)) {}

std::size_t SpoolStore::effective_quarantine_cap() const noexcept {
	if (config_.max_quarantine_bytes > 0U) {
		return config_.max_quarantine_bytes;
	}
	const std::size_t quarter = config_.max_spool_bytes / 4U;
	const std::size_t bounded =
		std::clamp(quarter, kDefaultMinQuarantineBytes, kDefaultMaxQuarantineBytes);
	return std::min(bounded, std::max(config_.max_spool_bytes, kDefaultMinQuarantineBytes));
}

bool SpoolStore::sync_directory(const std::filesystem::path &dir) const noexcept {
	const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	const bool synced = sync_descriptor(fd);
	::close(fd);
	return synced;
}

void SpoolStore::enforce_quarantine_cap_locked(std::size_t incoming_bytes) {
	const std::size_t cap = effective_quarantine_cap();
	const std::filesystem::path qdir = quarantine_directory();

	const int qdir_fd = ::open(qdir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (qdir_fd < 0) {
		return;
	}
	const int scan_fd = ::dup(qdir_fd);
	if (scan_fd < 0) {
		::close(qdir_fd);
		return;
	}
	DIR *dir = ::fdopendir(scan_fd);
	if (dir == nullptr) {
		::close(scan_fd);
		::close(qdir_fd);
		return;
	}

	struct QuarantineFile {
		std::string name;
		std::size_t size = 0U;
		time_t mtime = 0;
	};
	std::vector<QuarantineFile> files;
	std::size_t total_size = 0U;

	while (struct dirent *ent = ::readdir(dir)) {
		const std::string name(ent->d_name);
		if (name == "." || name == "..") {
			continue;
		}
		struct stat st = {};
		if (::fstatat(qdir_fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
			continue;
		}
		if (!S_ISREG(st.st_mode)) {
			(void)::unlinkat(qdir_fd, name.c_str(), 0);
			continue;
		}
		const auto sz = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0U;
		total_size += sz;
		files.push_back(QuarantineFile{.name = name, .size = sz, .mtime = st.st_mtime});
	}
	::closedir(dir);

	if (total_size + incoming_bytes <= cap) {
		::close(qdir_fd);
		return;
	}

	std::sort(files.begin(), files.end(), [](const QuarantineFile &a, const QuarantineFile &b) {
		if (a.mtime != b.mtime) {
			return a.mtime < b.mtime;
		}
		return a.name < b.name;
	});

	for (const QuarantineFile &file : files) {
		if (total_size + incoming_bytes <= cap) {
			break;
		}
		(void)::unlinkat(qdir_fd, file.name.c_str(), 0);
		total_size = total_size >= file.size ? total_size - file.size : 0U;
	}
	::close(qdir_fd);
}

void SpoolStore::quarantine_regular_file_locked(const std::filesystem::path &source_path,
												std::size_t file_size) {
	const std::size_t cap = effective_quarantine_cap();
	if (file_size > cap) {
		// Oversized entry cannot fit inside the bounded quarantine cap; remove without delivering.
		::unlink(source_path.c_str());
		return;
	}

	const std::filesystem::path qdir = quarantine_directory();
	struct stat qstat = {};
	if (::lstat(qdir.c_str(), &qstat) == 0) {
		if (S_ISLNK(qstat.st_mode) || !S_ISDIR(qstat.st_mode)) {
			// Refuse to follow a symlinked or non-directory quarantine path; remove corrupt entry
			// locally without touching any external target.
			::unlink(source_path.c_str());
			return;
		}
	} else if (errno == ENOENT) {
		if (::mkdir(qdir.c_str(), 0700) != 0 && errno != EEXIST) {
			::unlink(source_path.c_str());
			return;
		}
	} else {
		::unlink(source_path.c_str());
		return;
	}

	const int qdir_fd = ::open(qdir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (qdir_fd < 0) {
		::unlink(source_path.c_str());
		return;
	}
	(void)::fchmod(qdir_fd, 0700);

	enforce_quarantine_cap_locked(file_size);

	std::array<uint8_t, 8> random_bytes{};
	std::string suffix;
	if (platform::fill_secure_random_bytes(random_bytes).ok()) {
		suffix = to_hex_lower(random_bytes);
	} else {
		suffix = std::to_string(file_size);
	}
	const std::string dest_name = "q-" + suffix + ".bad";
	if (::renameat(AT_FDCWD, source_path.c_str(), qdir_fd, dest_name.c_str()) != 0) {
		::close(qdir_fd);
		::unlink(source_path.c_str());
		return;
	}
	(void)sync_descriptor(qdir_fd);
	::close(qdir_fd);
	(void)sync_directory(config_.directory);
}

core::Status SpoolStore::unlink_entry_file_locked(const std::string &filename) {
	const std::filesystem::path target = config_.directory / filename;
	if (::unlink(target.c_str()) != 0 && errno != ENOENT) {
		return core::Status::failure(core::ErrorCode::IoError, "failed to remove spool file");
	}
	(void)sync_directory(config_.directory);
	return core::Status::success();
}

SpoolReconcileResult SpoolStore::reconcile() {
	std::lock_guard<std::mutex> lock(mutex_);
	SpoolReconcileResult result;
	entries_.clear();
	current_bytes_ = 0U;

	const core::Status root_status =
		validate_or_create_spool_root(config_.directory, /*verify_writable=*/true);
	if (!root_status.ok()) {
		result.status = root_status;
		return result;
	}

	std::string normalized_root;
	const core::Status normalize_status =
		normalize_spool_root_path(config_.directory, normalized_root);
	if (!normalize_status.ok()) {
		result.status = normalize_status;
		return result;
	}
	const int dir_fd =
		::open(normalized_root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dir_fd < 0) {
		const core::ErrorCode code = (errno == ELOOP || errno == ENOTDIR)
										 ? core::ErrorCode::PathRejected
										 : core::ErrorCode::IoError;
		result.status = core::Status::failure(code, "failed to open spool directory");
		return result;
	}

	struct stat quarantine_stat = {};
	if (::fstatat(dir_fd, "quarantine", &quarantine_stat, AT_SYMLINK_NOFOLLOW) == 0) {
		if (S_ISLNK(quarantine_stat.st_mode) || !S_ISDIR(quarantine_stat.st_mode)) {
			::close(dir_fd);
			result.status = core::Status::failure(
				core::ErrorCode::PathRejected,
				"spool quarantine entry must be a regular directory, not a symlink");
			return result;
		}
	} else if (errno != ENOENT) {
		::close(dir_fd);
		result.status = core::Status::failure(core::ErrorCode::IoError,
											  "failed to inspect spool quarantine directory");
		return result;
	}
	DIR *dir = ::fdopendir(dir_fd);
	if (dir == nullptr) {
		::close(dir_fd);
		result.status =
			core::Status::failure(core::ErrorCode::IoError, "failed to enumerate spool directory");
		return result;
	}

	std::vector<std::string> names;
	while (struct dirent *ent = ::readdir(dir)) {
		const std::string name(ent->d_name);
		if (name == "." || name == ".." || name == "quarantine") {
			continue;
		}
		names.push_back(name);
	}
	::closedir(dir);

	std::sort(names.begin(), names.end());

	std::vector<SpoolEntry> candidates;
	for (const std::string &name : names) {
		const std::filesystem::path full_path = config_.directory / name;
		struct stat st = {};
		if (::lstat(full_path.c_str(), &st) != 0) {
			continue;
		}

		// Clean up orphaned temporary writes from interrupted atomic_write_file calls.
		if (name.rfind(".tmp-", 0U) == 0U) {
			if (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
				if (::unlink(full_path.c_str()) == 0) {
					++result.orphan_temp_removed;
				}
			}
			continue;
		}

		// Reject symlinks and non-regular files without following them.
		if (S_ISLNK(st.st_mode) || (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) {
			::unlink(full_path.c_str());
			++result.quarantined_count;
			continue;
		}
		if (S_ISDIR(st.st_mode)) {
			// Unexpected subdirectory in spool root; never follow or deliver.
			continue;
		}

		const auto file_size = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0U;

		const std::optional<SpoolEntry> parsed = parse_spool_filename(name);
		if (!parsed.has_value()) {
			quarantine_regular_file_locked(full_path, file_size);
			++result.quarantined_count;
			continue;
		}

		if (file_size == 0U || file_size > config_.max_envelope_bytes) {
			quarantine_regular_file_locked(full_path, file_size);
			++result.quarantined_count;
			continue;
		}

		std::vector<uint8_t> payload;
		const core::Status read_status =
			read_regular_file_bounded(full_path, config_.max_envelope_bytes, payload);
		if (!read_status.ok()) {
			quarantine_regular_file_locked(full_path, file_size);
			++result.quarantined_count;
			continue;
		}

		std::vector<CategoryCount> categories;
		bool has_client_report = false;
		bool is_client_report_only = false;
		std::string recovery_id;
		bool has_session = false;
		if (!validate_envelope_structure(
				payload, config_.max_envelope_bytes, &categories, &has_client_report,
				&is_client_report_only,
				parsed->priority == core::PriorityClass::Crash ? &recovery_id : nullptr,
				&has_session)) {
			quarantine_regular_file_locked(full_path, file_size);
			++result.quarantined_count;
			continue;
		}

		SpoolEntry valid_entry = *parsed;
		valid_entry.size_bytes = payload.size();
		valid_entry.categories = std::move(categories);
		valid_entry.has_client_report = has_client_report;
		valid_entry.is_client_report_only = is_client_report_only;
		valid_entry.recovery_id = std::move(recovery_id);
		valid_entry.has_session = has_session;
		candidates.push_back(std::move(valid_entry));
	}

	std::sort(candidates.begin(), candidates.end(), candidate_priority_order_less);

	// Deduplicate colliding sequence numbers or colliding valid 32-hex event IDs.
	std::set<uint64_t> seen_sequences;
	std::set<std::string> seen_event_ids;
	std::vector<SpoolEntry> unique_entries;
	unique_entries.reserve(candidates.size());

	for (SpoolEntry &entry : candidates) {
		const bool duplicate_seq = !seen_sequences.insert(entry.sequence).second;
		bool duplicate_event_id = false;
		if (!duplicate_seq && core::is_valid_event_id(entry.event_id)) {
			duplicate_event_id = !seen_event_ids.insert(entry.event_id).second;
		}
		if (duplicate_seq || duplicate_event_id) {
			quarantine_regular_file_locked(config_.directory / entry.filename, entry.size_bytes);
			++result.quarantined_count;
			continue;
		}
		unique_entries.push_back(std::move(entry));
	}

	// Register unique valid entries, then enforce max_spool_bytes by evicting lowest priority,
	// oldest sequence first.
	for (const SpoolEntry &entry : unique_entries) {
		entries_.emplace(entry.filename, entry);
		current_bytes_ += entry.size_bytes;
	}

	while (current_bytes_ > config_.max_spool_bytes && !entries_.empty()) {
		auto victim_it = entries_.end();
		for (auto it = entries_.begin(); it != entries_.end(); ++it) {
			if (victim_it == entries_.end()) {
				victim_it = it;
				continue;
			}
			const int cand_rank = priority_rank(it->second.priority);
			const int best_rank = priority_rank(victim_it->second.priority);
			if (cand_rank > best_rank ||
				(cand_rank == best_rank && it->second.sequence < victim_it->second.sequence)) {
				victim_it = it;
			}
		}
		if (victim_it == entries_.end()) {
			break;
		}
		SpoolEntry evicted = victim_it->second;
		(void)unlink_entry_file_locked(evicted.filename);
		current_bytes_ =
			current_bytes_ >= evicted.size_bytes ? current_bytes_ - evicted.size_bytes : 0U;
		entries_.erase(victim_it);
		result.evicted.push_back(std::move(evicted));
	}

	result.recovered.reserve(entries_.size());
	for (const auto &[filename, entry] : entries_) {
		(void)filename;
		result.recovered.push_back(entry);
	}
	std::sort(result.recovered.begin(), result.recovered.end(), replay_order_less);
	result.status = core::Status::success();
	return result;
}

SpoolPersistResult SpoolStore::persist(uint64_t sequence, core::PriorityClass priority,
									   std::string_view event_id, std::span<const uint8_t> bytes,
									   std::vector<CategoryCount> categories, bool allow_eviction,
									   std::string_view recovery_id, bool has_session) {
	SpoolPersistResult result;
	if (config_.directory.empty()) {
		result.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											  "spool directory must not be empty");
		return result;
	}
	if (bytes.empty()) {
		result.status = core::Status::failure(core::ErrorCode::InvalidArgument,
											  "envelope bytes must not be empty");
		return result;
	}
	if (bytes.size() > config_.max_envelope_bytes) {
		result.status = core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											  "envelope exceeds maximum envelope byte cap");
		return result;
	}
	if (bytes.size() > config_.max_spool_bytes) {
		result.rejected_due_to_cap = true;
		result.status = core::Status::failure(core::ErrorCode::SizeLimitExceeded,
											  "envelope exceeds total spool byte cap");
		return result;
	}

	std::lock_guard<std::mutex> lock(mutex_);

	const core::Status root_status =
		validate_or_create_spool_root(config_.directory, /*verify_writable=*/false);
	if (!root_status.ok()) {
		result.status = root_status;
		return result;
	}

	// Check whether evicting lower-or-equal priority entries can satisfy max_spool_bytes.
	const int incoming_rank = priority_rank(priority);
	if (current_bytes_ + bytes.size() > config_.max_spool_bytes) {
		if (!allow_eviction) {
			result.rejected_due_to_cap = true;
			result.status = core::Status::failure(core::ErrorCode::SizeLimitExceeded,
												  "spool cap reached and eviction is disabled");
			return result;
		}
		std::size_t evictable_bytes = 0U;
		for (const auto &[filename, entry] : entries_) {
			(void)filename;
			if (priority_rank(entry.priority) >= incoming_rank) {
				evictable_bytes += entry.size_bytes;
			}
		}
		const std::size_t protected_bytes =
			current_bytes_ >= evictable_bytes ? current_bytes_ - evictable_bytes : 0U;
		if (protected_bytes + bytes.size() > config_.max_spool_bytes) {
			// Higher-priority entries occupy the cap; protect them and reject incoming entry.
			result.rejected_due_to_cap = true;
			result.status = core::Status::failure(core::ErrorCode::SizeLimitExceeded,
												  "spool cap occupied by higher-priority entries");
			return result;
		}

		while (current_bytes_ + bytes.size() > config_.max_spool_bytes) {
			auto victim_it = entries_.end();
			for (auto it = entries_.begin(); it != entries_.end(); ++it) {
				const int cand_rank = priority_rank(it->second.priority);
				if (cand_rank < incoming_rank) {
					continue;
				}
				if (victim_it == entries_.end()) {
					victim_it = it;
					continue;
				}
				const int best_rank = priority_rank(victim_it->second.priority);
				if (cand_rank > best_rank ||
					(cand_rank == best_rank && it->second.sequence < victim_it->second.sequence)) {
					victim_it = it;
				}
			}
			if (victim_it == entries_.end()) {
				result.rejected_due_to_cap = true;
				result.status = core::Status::failure(core::ErrorCode::SizeLimitExceeded,
													  "unable to free spool space");
				return result;
			}

			SpoolEntry evicted = victim_it->second;
			(void)unlink_entry_file_locked(evicted.filename);
			current_bytes_ =
				current_bytes_ >= evicted.size_bytes ? current_bytes_ - evicted.size_bytes : 0U;
			entries_.erase(victim_it);
			result.evicted.push_back(std::move(evicted));
		}
	}

	const std::string filename = format_spool_filename(priority, sequence, event_id);
	const std::optional<SpoolEntry> parsed = parse_spool_filename(filename);
	if (!parsed.has_value()) {
		result.status = core::Status::failure(core::ErrorCode::InternalError,
											  "generated spool filename failed validation");
		return result;
	}

	const std::filesystem::path target_path = config_.directory / filename;
	struct stat pre_stat = {};
	const bool existed_before = (::lstat(target_path.c_str(), &pre_stat) == 0);

	const core::Status write_status = config_.atomic_write_override
										  ? config_.atomic_write_override(target_path, bytes)
										  : platform::atomic_write_file(target_path, bytes);
	if (!write_status.ok()) {
		result.status = write_status;
		struct stat landed_stat = {};
		const bool target_present = (::lstat(target_path.c_str(), &landed_stat) == 0);
		const bool newly_landed =
			target_present && (!existed_before || landed_stat.st_ino != pre_stat.st_ino);
		if (newly_landed) {
			bool rolled_back = false;
			if (!existed_before) {
				if (config_.rollback_unlink_override) {
					rolled_back = config_.rollback_unlink_override(target_path);
				} else {
					rolled_back = (::unlink(target_path.c_str()) == 0 || errno == ENOENT);
				}
			}
			if (rolled_back) {
				(void)sync_directory(config_.directory);
				result.committed_on_disk = false;
				return result;
			}
			// Rename landed on disk and rollback did not remove the file; ownership transferred to
			// disk, so register the entry to keep spool accounting consistent.
			bool has_client_report = false;
			bool is_client_report_only = false;
			bool parsed_has_session = false;
			(void)validate_envelope_structure(bytes, config_.max_envelope_bytes, nullptr,
											  &has_client_report, &is_client_report_only, nullptr,
											  &parsed_has_session);

			SpoolEntry stored = *parsed;
			stored.size_bytes = bytes.size();
			stored.categories = std::move(categories);
			stored.has_client_report = has_client_report;
			stored.is_client_report_only = is_client_report_only;
			stored.recovery_id = std::string(recovery_id);
			stored.has_session = has_session || parsed_has_session;

			if (const auto existing_it = entries_.find(filename); existing_it != entries_.end()) {
				current_bytes_ = current_bytes_ >= existing_it->second.size_bytes
									 ? current_bytes_ - existing_it->second.size_bytes
									 : 0U;
				existing_it->second = stored;
			} else {
				entries_.emplace(filename, stored);
			}
			current_bytes_ += stored.size_bytes;

			result.entry = std::move(stored);
			result.committed_on_disk = true;
			return result;
		}
		result.committed_on_disk = false;
		return result;
	}

	bool has_client_report = false;
	bool is_client_report_only = false;
	bool parsed_has_session = false;
	(void)validate_envelope_structure(bytes, config_.max_envelope_bytes, nullptr,
									  &has_client_report, &is_client_report_only, nullptr,
									  &parsed_has_session);

	SpoolEntry stored = *parsed;
	stored.size_bytes = bytes.size();
	stored.categories = std::move(categories);
	stored.has_client_report = has_client_report;
	stored.is_client_report_only = is_client_report_only;
	stored.recovery_id = std::string(recovery_id);
	stored.has_session = has_session || parsed_has_session;

	if (const auto existing_it = entries_.find(filename); existing_it != entries_.end()) {
		current_bytes_ = current_bytes_ >= existing_it->second.size_bytes
							 ? current_bytes_ - existing_it->second.size_bytes
							 : 0U;
		existing_it->second = stored;
	} else {
		entries_.emplace(filename, stored);
	}
	current_bytes_ += stored.size_bytes;

	result.entry = std::move(stored);
	result.committed_on_disk = true;
	result.status = core::Status::success();
	return result;
}

core::Status SpoolStore::read_entry(const std::string &filename,
									std::vector<uint8_t> &bytes_out) const {
	if (!parse_spool_filename(filename).has_value()) {
		return core::Status::failure(core::ErrorCode::PathRejected, "invalid spool filename");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const core::Status read_status = read_regular_file_bounded(
		config_.directory / filename, config_.max_envelope_bytes, bytes_out);
	if (!read_status.ok()) {
		return read_status;
	}
	if (!validate_envelope_structure(bytes_out, config_.max_envelope_bytes)) {
		bytes_out.clear();
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "spooled envelope failed structure validation");
	}
	return core::Status::success();
}

core::Status SpoolStore::remove(const std::string &filename) {
	if (!parse_spool_filename(filename).has_value()) {
		return core::Status::failure(core::ErrorCode::PathRejected, "invalid spool filename");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const core::Status unlink_status = unlink_entry_file_locked(filename);
	if (unlink_status.ok()) {
		if (const auto it = entries_.find(filename); it != entries_.end()) {
			current_bytes_ = current_bytes_ >= it->second.size_bytes
								 ? current_bytes_ - it->second.size_bytes
								 : 0U;
			entries_.erase(it);
		}
	}
	return unlink_status;
}

core::Status SpoolStore::replace_envelope_bytes(const std::string &filename,
												std::span<const uint8_t> new_bytes,
												bool has_session) {
	if (!parse_spool_filename(filename).has_value() || new_bytes.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "invalid spool filename or empty envelope replacement");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(filename);
	if (it == entries_.end()) {
		return core::Status::failure(core::ErrorCode::Unavailable, "spool entry not found");
	}
	const std::filesystem::path target = config_.directory / filename;
	const core::Status write_status = config_.atomic_write_override
										  ? config_.atomic_write_override(target, new_bytes)
										  : platform::atomic_write_file(target, new_bytes);
	if (!write_status.ok()) {
		return write_status;
	}
	const std::size_t old_size = it->second.size_bytes;
	current_bytes_ = current_bytes_ >= old_size ? (current_bytes_ - old_size) : 0U;
	it->second.size_bytes = new_bytes.size();
	it->second.has_session = has_session;
	current_bytes_ += new_bytes.size();
	return core::Status::success();
}

core::Status SpoolStore::quarantine_entry(const std::string &filename) {
	if (!parse_spool_filename(filename).has_value()) {
		return core::Status::failure(core::ErrorCode::PathRejected, "invalid spool filename");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const std::filesystem::path target = config_.directory / filename;
	struct stat file_stat = {};
	if (::lstat(target.c_str(), &file_stat) == 0) {
		if (S_ISREG(file_stat.st_mode)) {
			const std::size_t file_size =
				file_stat.st_size > 0 ? static_cast<std::size_t>(file_stat.st_size) : 0U;
			quarantine_regular_file_locked(target, file_size);
		} else {
			(void)unlink_entry_file_locked(filename);
		}
	}
	if (const auto it = entries_.find(filename); it != entries_.end()) {
		current_bytes_ =
			current_bytes_ >= it->second.size_bytes ? current_bytes_ - it->second.size_bytes : 0U;
		entries_.erase(it);
	}
	return core::Status::success();
}

std::vector<SpoolEntry> SpoolStore::list_entries() const {
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<SpoolEntry> out;
	out.reserve(entries_.size());
	for (const auto &[filename, entry] : entries_) {
		(void)filename;
		out.push_back(entry);
	}
	std::sort(out.begin(), out.end(), replay_order_less);
	return out;
}

std::size_t SpoolStore::current_bytes() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return current_bytes_;
}

std::size_t SpoolStore::entry_count() const noexcept {
	std::lock_guard<std::mutex> lock(mutex_);
	return entries_.size();
}

} // namespace observe::transport
