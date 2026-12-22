// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_spool.h"

#include "core/observe_ids.h"
#include "platform/observe_fs.h"
#include "platform/observe_random.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <limits>
#include <set>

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

[[nodiscard]] core::Status check_root(const std::filesystem::path &directory) {
	if (directory.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidConfiguration,
									 "spool directory must not be empty");
	}
	if (directory.lexically_normal() == ".") {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "spool directory must resolve to a concrete directory path");
	}
	std::string checked;
	return platform::path_to_utf8(directory, checked);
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
	result.status = check_root(base_root);
	if (!result.ok()) {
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

	// Check every existing ancestor without creating any part of the default path.
	const auto candidate = base_root.lexically_normal() / "observe" / "spool" / destination_hash;
	platform::FileDirectory directory;
	const auto checked = directory.open_private(candidate);
	if (!checked.ok() && !checked.missing) {
		result.status = checked.status;
		return result;
	}
	result.path = candidate;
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

namespace {

// Bound startup and quarantine enumeration independently of the byte cap (empty files exist).
// A partial scan must never select deduplication or eviction winners.
constexpr std::size_t kMaxDirectoryEntries = 262144U;

core::Status scan_checked(const platform::FileDirectory &directory,
						  std::vector<platform::FileEntry> &files) {
	const auto scanned = directory.scan(kMaxDirectoryEntries, files);
	if (!scanned.ok()) {
		return scanned.status;
	}
	for (const auto &file : files) {
		if (!file.result.ok()) {
			return file.result.status;
		}
	}
	return {};
}

core::Status changed_entry() {
	return core::Status::failure(core::ErrorCode::PathRejected, "spool entry changed");
}

core::Status make_quarantine_space(const platform::FileDirectory &directory, uint64_t available) {
	std::vector<platform::FileEntry> files;
	auto status = scan_checked(directory, files);
	if (!status.ok()) {
		return status;
	}
	uint64_t total = 0;
	for (const auto &file : files) {
		if (!file.info.regular) {
			continue;
		}
		if (file.info.size > std::numeric_limits<uint64_t>::max() - total) {
			return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
										 "quarantine byte count overflow");
		}
		total += file.info.size;
	}
	if (total <= available) {
		return {};
	}
	std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
		if (a.info.modified_seconds != b.info.modified_seconds) {
			return a.info.modified_seconds < b.info.modified_seconds;
		}
		return a.name < b.name;
	});
	for (const auto &file : files) {
		if (!file.info.regular || !file.name.starts_with("q-") || !file.name.ends_with(".bad")) {
			continue;
		}
		const auto removed = directory.remove(file.name, file.info);
		if (!removed.ok()) {
			return removed.status;
		}
		total -= file.info.size;
		if (total <= available) {
			return {};
		}
	}
	return core::Status::failure(core::ErrorCode::SizeLimitExceeded, "quarantine is full");
}

} // namespace

core::Status SpoolStore::recheck_root_locked() const {
	// Keep using the pinned directory for actual I/O. Recheck the configured path as well:
	// POSIX permits its permissions or an ancestor link to change while the handle is open.
	platform::FileDirectory checked;
	return checked.open_private(config_.directory).status;
}

platform::FileResult SpoolStore::quarantine_locked(const std::string &name,
												   const platform::FileInfo &file) {
	const auto cap = effective_quarantine_cap();
	if (!file.regular || file.size > cap) {
		// Never follow a link or read an oversized entry.
		return directory_.remove(name, file);
	}

	// Quarantine is resolved by path. Make sure that path still refers to the pinned
	// source before creating its child or pruning any earlier quarantined files.
	platform::FileDirectory root;
	const auto reopened = root.open_private(config_.directory);
	if (!reopened.ok()) {
		return reopened;
	}
	platform::FileInfo current;
	const auto checked = root.inspect(name, current);
	if (!checked.ok() || current != file) {
		return checked.ok() ? platform::FileResult{changed_entry()} : checked;
	}
	platform::FileDirectory quarantine;
	const auto opened = quarantine.open_private(quarantine_directory(), true);
	if (!opened.ok()) {
		return opened;
	}
	std::array<uint8_t, 8> random{};
	const auto generated = platform::fill_secure_random_bytes(random);
	if (!generated.ok()) {
		return {generated};
	}
	const auto space = make_quarantine_space(quarantine, cap - file.size);
	if (!space.ok()) {
		return {space};
	}
	return directory_.move(name, file, quarantine, "q-" + to_hex_lower(random) + ".bad");
}

void SpoolStore::forget_locked(Entries::iterator it) {
	current_bytes_ -= it->second.entry.size_bytes;
	entries_.erase(it);
}

core::Status SpoolStore::evict_locked(std::size_t target_bytes, const std::string &keep,
									  std::vector<SpoolEntry> &evicted) {
	if (current_bytes_ <= target_bytes) {
		return {};
	}
	std::vector<Entries::iterator> victims;
	for (auto it = entries_.begin(); it != entries_.end(); ++it) {
		if (it->first != keep) {
			victims.push_back(it);
		}
	}
	std::sort(victims.begin(), victims.end(), [](const auto &a, const auto &b) {
		const auto &left = a->second.entry;
		const auto &right = b->second.entry;
		if (left.priority != right.priority) {
			return priority_rank(left.priority) > priority_rank(right.priority);
		}
		return replay_order_less(left, right);
	});
	for (auto victim : victims) {
		const auto removed = directory_.remove(victim->first, victim->second.file);
		if (removed.committed) {
			evicted.push_back(victim->second.entry);
			forget_locked(victim);
		}
		if (!removed.ok()) {
			return removed.status;
		}
		if (current_bytes_ <= target_bytes) {
			break;
		}
	}
	return {};
}

SpoolReconcileResult SpoolStore::reconcile() {
	std::lock_guard<std::mutex> lock(mutex_);
	SpoolReconcileResult result;
	result.status = check_root(config_.directory);
	if (!result.status.ok()) {
		return result;
	}
	platform::FileDirectory root;
	result.status = root.open_private(config_.directory, true).status;
	if (!result.status.ok()) {
		return result;
	}
	result.status = root.probe().status;
	if (!result.status.ok()) {
		return result;
	}
	platform::FileDirectory quarantine;
	const auto checked = quarantine.open_private(quarantine_directory());
	if (!checked.ok() && !checked.missing) {
		result.status = checked.status;
		return result;
	}

	std::vector<platform::FileEntry> files;
	result.status = scan_checked(root, files);
	if (!result.status.ok()) {
		return result;
	}
	std::sort(files.begin(), files.end(),
			  [](const auto &a, const auto &b) { return a.name < b.name; });

	// Resolve every read before mutating the directory. An inaccessible or changed file is
	// neither evidence of corruption nor permission to evict another candidate.
	std::vector<ActiveEntry> candidates;
	std::vector<const platform::FileEntry *> invalid;
	for (const auto &file : files) {
		const auto &name = file.name;
		// Only spool envelopes and interrupted SDK writes belong to this store.
		if (file.info.directory || (!name.ends_with(".env") && !name.starts_with(".tmp-"))) {
			continue;
		}
		if (!file.info.regular || name.starts_with(".tmp-")) {
			invalid.push_back(&file);
			continue;
		}
		auto parsed = parse_spool_filename(name);
		if (!parsed || file.info.size == 0 || file.info.size > config_.max_envelope_bytes) {
			invalid.push_back(&file);
			continue;
		}
		std::vector<uint8_t> payload;
		const auto read = root.read(name, config_.max_envelope_bytes, payload, &file.info);
		if (!read.ok()) {
			result.status = read.status;
			return result;
		}
		parsed->size_bytes = payload.size();
		if (!validate_envelope_structure(
				payload, config_.max_envelope_bytes, &parsed->categories,
				&parsed->has_client_report, &parsed->is_client_report_only,
				parsed->priority == core::PriorityClass::Crash ? &parsed->recovery_id : nullptr,
				&parsed->has_session)) {
			invalid.push_back(&file);
			continue;
		}
		candidates.push_back({std::move(*parsed), file.info});
	}

	directory_ = std::move(root);
	opened_ = true;
	for (const auto *file : invalid) {
		const bool temp = file->name.starts_with(".tmp-");
		const auto removed = temp ? directory_.remove(file->name, file->info)
								  : quarantine_locked(file->name, file->info);
		if (removed.committed) {
			if (temp) {
				++result.orphan_temp_removed;
			} else {
				++result.quarantined_count;
			}
		}
		if (!removed.ok()) {
			result.status = removed.status;
			return result;
		}
	}

	std::sort(candidates.begin(), candidates.end(), [](const auto &a, const auto &b) {
		return candidate_priority_order_less(a.entry, b.entry);
	});
	std::set<uint64_t> seen_sequences;
	std::set<std::string> seen_event_ids;
	Entries unique;
	std::size_t total = 0;
	for (auto &candidate : candidates) {
		const auto &entry = candidate.entry;
		if (!seen_sequences.insert(entry.sequence).second ||
			(core::is_valid_event_id(entry.event_id) &&
			 !seen_event_ids.insert(entry.event_id).second)) {
			const auto moved = quarantine_locked(entry.filename, candidate.file);
			if (moved.committed) {
				++result.quarantined_count;
			}
			if (!moved.ok()) {
				result.status = moved.status;
				return result;
			}
			continue;
		}
		total += entry.size_bytes;
		unique.try_emplace(entry.filename, std::move(candidate));
	}
	entries_ = std::move(unique);
	current_bytes_ = total;
	result.status = evict_locked(config_.max_spool_bytes, {}, result.evicted);
	if (!result.status.ok()) {
		return result;
	}
	result.recovered.reserve(entries_.size());
	for (const auto &[name, active] : entries_) {
		result.recovered.push_back(active.entry);
	}
	std::sort(result.recovered.begin(), result.recovered.end(), replay_order_less);
	return result;
}

platform::FileResult SpoolStore::write_locked(const std::string &name,
											  std::span<const uint8_t> bytes,
											  const platform::FileInfo *expected,
											  platform::FileInfo &written) {
	const auto root = recheck_root_locked();
	if (!root.ok()) {
		return {root};
	}
	// Bridge the store's snapshot to the platform's checked replacement. A new spool name must
	// still be absent, even if an unrelated file appeared before write() inspected its target.
	const auto check_expected = [&]() -> core::Status {
		platform::FileInfo actual;
		const auto checked = directory_.inspect(name, actual);
		if (!checked.ok()) {
			return checked.missing && !expected ? core::Status::success() : checked.status;
		}
		return expected && actual == *expected ? core::Status::success() : changed_entry();
	};

	platform::FileResult result;
	if (config_.atomic_write_override) {
		// Legacy test writers return only a status, including after an injected sync failure.
		result.status = check_expected();
		if (!result.ok()) {
			return result;
		}
		result.status = config_.atomic_write_override(config_.directory / name, bytes);
	} else {
		platform::FileWriteHooks hooks;
		hooks.before_replace = check_expected;
		result = directory_.write(name, bytes, hooks);
		if (!result.committed) {
			return result;
		}
	}

	const auto checked = directory_.inspect(name, written);
	if (!checked.ok() || !written.regular || written.size != bytes.size() ||
		(expected && written == *expected)) {
		written = {};
		if (result.ok()) {
			result.status = checked.ok() ? changed_entry() : checked.status;
		}
		return result;
	}
	// A status-only writer or failed sync cannot establish that the current occupant is our
	// envelope. Never roll back a file merely because its size matches.
	if (config_.atomic_write_override || !result.ok()) {
		std::vector<uint8_t> observed;
		const auto read = directory_.read(name, bytes.size(), observed, &written);
		if (!read.ok() ||
			!std::equal(observed.begin(), observed.end(), bytes.begin(), bytes.end())) {
			written = {};
			result.status = read.ok() ? changed_entry() : read.status;
			return result;
		}
	}
	result.committed = true;
	return result;
}

SpoolPersistResult SpoolStore::persist(uint64_t sequence, core::PriorityClass priority,
									   std::string_view event_id, std::span<const uint8_t> bytes,
									   std::vector<CategoryCount> categories, bool allow_eviction,
									   std::string_view recovery_id, bool has_session) {
	SpoolPersistResult result;
	result.status = check_root(config_.directory);
	if (!result.status.ok()) {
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
	const auto filename = format_spool_filename(priority, sequence, event_id);
	auto parsed = parse_spool_filename(filename);
	if (!parsed || parsed->priority != priority) {
		result.status = core::Status::failure(core::ErrorCode::InvalidArgument,
											  "invalid spool priority or filename");
		return result;
	}

	std::lock_guard<std::mutex> lock(mutex_);
	if (!opened_) {
		result.status = directory_.open_private(config_.directory, true).status;
		if (!result.status.ok()) {
			return result;
		}
		opened_ = true;
	}
	const auto existing = entries_.find(filename);
	const auto *previous = existing == entries_.end() ? nullptr : &existing->second;
	const std::size_t remaining = current_bytes_ - (previous ? previous->entry.size_bytes : 0);
	std::size_t protected_bytes = remaining;
	if (allow_eviction && remaining > config_.max_spool_bytes - bytes.size()) {
		for (const auto &[name, active] : entries_) {
			if (name != filename &&
				priority_rank(active.entry.priority) >= priority_rank(priority)) {
				protected_bytes -= active.entry.size_bytes;
			}
		}
	}
	if (protected_bytes > config_.max_spool_bytes - bytes.size()) {
		result.rejected_due_to_cap = true;
		result.status =
			core::Status::failure(core::ErrorCode::SizeLimitExceeded,
								  allow_eviction ? "spool cap occupied by higher-priority entries"
												 : "spool cap reached and eviction is disabled");
		return result;
	}

	// If cleanup and rollback both failed, require reconciliation before taking more work.
	if (current_bytes_ > config_.max_spool_bytes) {
		result.status = core::Status::failure(core::ErrorCode::IoError, "spool cleanup pending");
		return result;
	}
	platform::FileInfo written;
	const auto write = write_locked(filename, bytes, previous ? &previous->file : nullptr, written);
	result.status = write.status;
	if (!write.committed) {
		return result;
	}

	// Evict only after commit. Roll back the newly landed file on a failed sync or eviction
	// when no older work has been removed. Replacements cannot be rolled back by unlinking.
	const std::size_t available = config_.max_spool_bytes - bytes.size();
	if (write.ok() && remaining > available) {
		const std::size_t excess = remaining - available;
		result.status = evict_locked(current_bytes_ - excess, filename, result.evicted);
	}
	if (!result.status.ok() && !previous && written.regular && result.evicted.empty()) {
		bool rolled_back;
		if (config_.rollback_unlink_override) {
			rolled_back = config_.rollback_unlink_override(config_.directory / filename);
		} else {
			const auto removed = directory_.remove(filename, written);
			rolled_back = removed.committed || removed.missing;
		}
		if (rolled_back) {
			return result;
		}
	}

	parsed->size_bytes = bytes.size();
	parsed->categories = std::move(categories);
	parsed->recovery_id = std::string(recovery_id);
	(void)validate_envelope_structure(bytes, config_.max_envelope_bytes, nullptr,
									  &parsed->has_client_report, &parsed->is_client_report_only,
									  nullptr, &parsed->has_session);
	parsed->has_session = has_session || parsed->has_session;
	result.entry = *parsed;
	result.committed_on_disk = true;
	if (previous) {
		current_bytes_ -= previous->entry.size_bytes;
	}
	entries_.insert_or_assign(filename, ActiveEntry{std::move(*parsed), written});
	current_bytes_ += bytes.size();
	return result;
}

core::Status SpoolStore::read_entry(const std::string &filename,
									std::vector<uint8_t> &bytes_out) const {
	bytes_out.clear();
	if (!parse_spool_filename(filename)) {
		return core::Status::failure(core::ErrorCode::PathRejected, "invalid spool filename");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const auto root = recheck_root_locked();
	if (!root.ok()) {
		return root;
	}
	const auto it = entries_.find(filename);
	if (it == entries_.end()) {
		return core::Status::failure(core::ErrorCode::Unavailable, "spool entry not found");
	}
	platform::FileInfo actual;
	const auto read =
		directory_.read(filename, config_.max_envelope_bytes, bytes_out, nullptr, &actual);
	if (!read.ok()) {
		return read.missing
				   ? core::Status::failure(core::ErrorCode::Unavailable, "spool file missing")
				   : read.status;
	}
	const auto &expected = it->second.file;
	if (expected.volume != actual.volume || expected.index != actual.index) {
		bytes_out.clear();
		return changed_entry();
	}
	if (!validate_envelope_structure(bytes_out, config_.max_envelope_bytes)) {
		bytes_out.clear();
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "spooled envelope failed structure validation");
	}
	if (expected != actual) {
		bytes_out.clear();
		return changed_entry();
	}
	return {};
}

core::Status SpoolStore::remove(const std::string &filename) {
	if (!parse_spool_filename(filename)) {
		return core::Status::failure(core::ErrorCode::PathRejected, "invalid spool filename");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const auto root = recheck_root_locked();
	if (!root.ok()) {
		return root;
	}
	const auto it = entries_.find(filename);
	if (it == entries_.end()) {
		platform::FileInfo actual;
		const auto checked = directory_.inspect(filename, actual);
		if (checked.missing) {
			return {};
		}
		return checked.ok() ? changed_entry() : checked.status;
	}
	const auto removed = directory_.remove(filename, it->second.file);
	if (removed.committed || removed.missing) {
		forget_locked(it);
	}
	return removed.missing ? core::Status::success() : removed.status;
}

core::Status SpoolStore::replace_envelope_bytes(const std::string &filename,
												std::span<const uint8_t> new_bytes,
												bool has_session) {
	if (!parse_spool_filename(filename) || new_bytes.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "invalid spool filename or empty envelope replacement");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(filename);
	if (it == entries_.end()) {
		return core::Status::failure(core::ErrorCode::Unavailable, "spool entry not found");
	}
	auto &active = it->second;
	const auto remaining = current_bytes_ - active.entry.size_bytes;
	if (new_bytes.size() > config_.max_envelope_bytes ||
		new_bytes.size() > config_.max_spool_bytes ||
		remaining > config_.max_spool_bytes - new_bytes.size()) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "replacement exceeds spool limits");
	}
	platform::FileInfo written;
	const auto write = write_locked(filename, new_bytes, &active.file, written);
	if (write.committed) {
		active.file = written;
		active.entry.size_bytes = new_bytes.size();
		active.entry.has_session = has_session;
		current_bytes_ = remaining + new_bytes.size();
	}
	return write.status;
}

core::Status SpoolStore::quarantine_entry(const std::string &filename) {
	if (!parse_spool_filename(filename)) {
		return core::Status::failure(core::ErrorCode::PathRejected, "invalid spool filename");
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const auto root = recheck_root_locked();
	if (!root.ok()) {
		return root;
	}
	const auto it = entries_.find(filename);
	platform::FileInfo actual;
	const auto checked = directory_.inspect(filename, actual);
	if (!checked.ok()) {
		if (checked.missing && it != entries_.end()) {
			forget_locked(it);
		}
		return checked.status;
	}
	if (it != entries_.end() &&
		(actual.volume != it->second.file.volume || actual.index != it->second.file.index)) {
		return changed_entry();
	}
	// A reconciled file may have been truncated in place. Recheck that exact snapshot before
	// quarantining it, so a repaired file is never moved on a stale read failure.
	if (actual.regular && actual.size <= config_.max_envelope_bytes) {
		std::vector<uint8_t> bytes;
		const auto read = directory_.read(filename, config_.max_envelope_bytes, bytes, &actual);
		if (!read.ok()) {
			return read.status;
		}
		if (validate_envelope_structure(bytes, config_.max_envelope_bytes)) {
			return changed_entry();
		}
	}
	platform::FileInfo target;
	const auto inspected = directory_.inspect("quarantine", target);
	if (!inspected.ok() && !inspected.missing) {
		return inspected.status;
	}
	// Preserve POSIX cleanup of a verified corrupt entry if a quarantine link appeared after
	// startup. Never descend into that link or use this fallback for denied access.
	const auto moved = inspected.ok() && target.symlink ? directory_.remove(filename, actual)
														: quarantine_locked(filename, actual);
	if (moved.committed && it != entries_.end()) {
		forget_locked(it);
	}
	return moved.status;
}

std::vector<SpoolEntry> SpoolStore::list_entries() const {
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<SpoolEntry> out;
	out.reserve(entries_.size());
	for (const auto &[filename, active] : entries_) {
		out.push_back(active.entry);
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
