// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "core/observe_recovery_ledger.h"

#include "platform/observe_fs.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>

namespace observe::core {
namespace {

constexpr std::array<uint8_t, 8> kArtifactMagic = {'O', 'B', 'S', 'V', 'C', 'R', 'S', 'H'};
constexpr uint32_t kArtifactFormatVersionLegacy = 1U;
constexpr uint32_t kArtifactFormatVersion = 2U;
constexpr std::size_t kArtifactHeaderBytes = 20U;
constexpr std::size_t kMaxRecoveryIdLength = 128U;
constexpr std::size_t kMaxProjectIdentityLength = 64U;
constexpr std::size_t kMaxSourceTokenLength = 512U;
constexpr std::size_t kMaxLedgerFileBytes = std::size_t{2} * 1024U * 1024U;
constexpr std::size_t kMaxDirectoryEntries = 4096U;
constexpr std::size_t kMaxContextLines = 32U;

[[nodiscard]] constexpr uint32_t rotate_right_32(uint32_t value, uint32_t bits) noexcept {
	return (value >> bits) | (value << (32U - bits));
}

[[nodiscard]] std::array<uint8_t, 32> compute_sha256_bytes(std::string_view input) {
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

[[nodiscard]] std::string ascii_lower_copy(std::string_view text) {
	std::string lowered;
	lowered.reserve(text.size());
	for (const char ch : text) {
		lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return lowered;
}

[[nodiscard]] bool has_control_or_whitespace_char(std::string_view text) noexcept {
	for (const char ch : text) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		if (byte <= 0x20U || byte >= 0x7FU) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] std::optional<uint32_t> parse_port_text(std::string_view port_text) noexcept {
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

[[nodiscard]] std::optional<std::string> normalize_endpoint_identity(std::string_view endpoint) {
	if (endpoint.empty() || has_control_or_whitespace_char(endpoint)) {
		return std::nullopt;
	}
	if (endpoint.find('?') != std::string_view::npos ||
		endpoint.find('#') != std::string_view::npos) {
		return std::nullopt;
	}
	const std::size_t scheme_sep = endpoint.find("://");
	if (scheme_sep == std::string_view::npos) {
		return std::nullopt;
	}
	const std::string scheme = ascii_lower_copy(endpoint.substr(0U, scheme_sep));
	if (scheme != "http" && scheme != "https") {
		return std::nullopt;
	}
	const std::string_view remainder = endpoint.substr(scheme_sep + 3U);
	const std::size_t slash_pos = remainder.find('/');
	const std::string_view authority =
		slash_pos == std::string_view::npos ? remainder : remainder.substr(0U, slash_pos);
	std::string_view path =
		slash_pos == std::string_view::npos ? std::string_view{} : remainder.substr(slash_pos);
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
		normalized_host = ascii_lower_copy(authority.substr(0U, close_bracket + 1U));
		const std::string_view after = authority.substr(close_bracket + 1U);
		if (!after.empty()) {
			if (after.front() != ':') {
				return std::nullopt;
			}
			port = parse_port_text(after.substr(1U));
			if (!port.has_value()) {
				return std::nullopt;
			}
		}
	} else {
		const std::size_t colon_pos = authority.find(':');
		std::string_view host_view = authority;
		if (colon_pos != std::string_view::npos) {
			if (authority.find(':', colon_pos + 1U) != std::string_view::npos) {
				return std::nullopt;
			}
			host_view = authority.substr(0U, colon_pos);
			port = parse_port_text(authority.substr(colon_pos + 1U));
			if (!port.has_value()) {
				return std::nullopt;
			}
		}
		if (host_view.empty()) {
			return std::nullopt;
		}
		normalized_host = ascii_lower_copy(host_view);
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

[[nodiscard]] bool is_safe_source_token(std::string_view token) noexcept {
	if (token.size() > kMaxSourceTokenLength) {
		return false;
	}
	return token.find('\0') == std::string_view::npos;
}

[[nodiscard]] uint32_t compute_crc32(std::span<const uint8_t> data) noexcept {
	uint32_t crc = 0xFFFFFFFFU;
	for (const uint8_t byte : data) {
		crc ^= static_cast<uint32_t>(byte);
		for (int bit = 0; bit < 8; ++bit) {
			const uint32_t mask = (crc & 1U) != 0U ? 0xEDB88320U : 0U;
			crc = (crc >> 1U) ^ mask;
		}
	}
	return ~crc;
}

[[nodiscard]] bool is_safe_recovery_id(std::string_view value) noexcept {
	if (value.empty() || value.size() > kMaxRecoveryIdLength || value == "." || value == "..") {
		return false;
	}
	if (value.find("..") != std::string_view::npos) {
		return false;
	}
	for (const char ch : value) {
		const unsigned char uc = static_cast<unsigned char>(ch);
		const bool ok = std::isalnum(uc) != 0 || ch == '-' || ch == '_' || ch == '.';
		if (!ok) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] std::string sanitize_identifier(std::string_view raw) {
	std::string cleaned;
	cleaned.reserve(std::min(raw.size(), kMaxRecoveryIdLength));
	for (const char ch : raw) {
		if (cleaned.size() >= kMaxRecoveryIdLength) {
			break;
		}
		const unsigned char uc = static_cast<unsigned char>(ch);
		if (std::isalnum(uc) != 0 || ch == '-' || ch == '_') {
			cleaned.push_back(ch);
		} else {
			cleaned.push_back('_');
		}
	}
	while (!cleaned.empty() && cleaned.front() == '.') {
		cleaned.erase(cleaned.begin());
	}
	if (!is_safe_recovery_id(cleaned)) {
		return {};
	}
	return cleaned;
}

[[nodiscard]] std::optional<std::string> normalize_uuid_lowercase(std::string_view value) {
	if (value.size() != 36U) {
		return std::nullopt;
	}
	std::string out;
	out.reserve(36U);
	for (std::size_t index = 0U; index < value.size(); ++index) {
		const char ch = value[index];
		if (index == 8U || index == 13U || index == 18U || index == 23U) {
			if (ch != '-') {
				return std::nullopt;
			}
			out.push_back('-');
			continue;
		}
		if (std::isxdigit(static_cast<unsigned char>(ch)) == 0) {
			return std::nullopt;
		}
		out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return out;
}

[[nodiscard]] std::string_view default_mechanism_for_kind(CrashArtifactKind kind) noexcept {
	switch (kind) {
	case CrashArtifactKind::NativeCrash:
		return "signalhandler";
	case CrashArtifactKind::AppleHang:
		return "app_hang";
	case CrashArtifactKind::AppleMetricKit:
		return "metrickit";
	case CrashArtifactKind::AndroidJvmException:
		return "uncaught_exception";
	case CrashArtifactKind::AndroidAnr:
		return "anr";
	case CrashArtifactKind::AndroidNativeExit:
		return "application_exit_info";
	}
	return "generic";
}

[[nodiscard]] bool is_valid_crash_artifact_kind(int32_t raw) noexcept {
	return raw >= static_cast<int32_t>(CrashArtifactKind::NativeCrash) &&
		   raw <= static_cast<int32_t>(CrashArtifactKind::AndroidNativeExit);
}

[[nodiscard]] std::optional<RecoveryLedgerState>
parse_ledger_state(std::string_view name) noexcept {
	if (name == "discovered") {
		return RecoveryLedgerState::Discovered;
	}
	if (name == "accepted") {
		return RecoveryLedgerState::Accepted;
	}
	if (name == "acknowledged") {
		return RecoveryLedgerState::Acknowledged;
	}
	if (name == "quarantined") {
		return RecoveryLedgerState::Quarantined;
	}
	return std::nullopt;
}

[[nodiscard]] bool is_valid_ledger_filename(std::string_view filename) {
	if (filename.empty() || filename == "." || filename == "..") {
		return false;
	}
	if (filename.find('/') != std::string_view::npos ||
		filename.find('\\') != std::string_view::npos ||
		filename.find('\0') != std::string_view::npos ||
		filename.find("..") != std::string_view::npos) {
		return false;
	}
	std::filesystem::path path;
	return platform::path_from_utf8(filename, path).ok();
}

// Strict bounded little-endian binary writer for CrashArtifactRecord.
class BinaryWriter {
public:
	explicit BinaryWriter(std::size_t max_bytes) : max_bytes_(max_bytes) {}

	[[nodiscard]] bool write_u8(uint8_t value) {
		if (!reserve_additional(1U)) {
			return false;
		}
		buffer_.push_back(value);
		return true;
	}

	[[nodiscard]] bool write_bool(bool value) {
		return write_u8(value ? 1U : 0U);
	}

	[[nodiscard]] bool write_u32(uint32_t value) {
		if (!reserve_additional(4U)) {
			return false;
		}
		buffer_.push_back(static_cast<uint8_t>(value & 0xFFU));
		buffer_.push_back(static_cast<uint8_t>((value >> 8U) & 0xFFU));
		buffer_.push_back(static_cast<uint8_t>((value >> 16U) & 0xFFU));
		buffer_.push_back(static_cast<uint8_t>((value >> 24U) & 0xFFU));
		return true;
	}

	[[nodiscard]] bool write_i32(int32_t value) {
		return write_u32(static_cast<uint32_t>(value));
	}

	[[nodiscard]] bool write_u64(uint64_t value) {
		if (!reserve_additional(8U)) {
			return false;
		}
		for (int shift = 0; shift < 64; shift += 8) {
			buffer_.push_back(static_cast<uint8_t>((value >> shift) & 0xFFU));
		}
		return true;
	}

	[[nodiscard]] bool write_double(double value) {
		if (!std::isfinite(value)) {
			status_ =
				Status::failure(ErrorCode::NonFiniteNumber, "artifact timestamp must be finite");
			return false;
		}
		return write_u64(std::bit_cast<uint64_t>(value));
	}

	[[nodiscard]] bool write_string(std::string_view text, std::size_t max_len) {
		if (text.size() > max_len || text.size() > std::numeric_limits<uint32_t>::max()) {
			status_ = Status::failure(ErrorCode::SizeLimitExceeded,
									  "artifact string field exceeds configured limit");
			return false;
		}
		if (!write_u32(static_cast<uint32_t>(text.size()))) {
			return false;
		}
		if (!reserve_additional(text.size())) {
			return false;
		}
		buffer_.insert(buffer_.end(), reinterpret_cast<const uint8_t *>(text.data()),
					   reinterpret_cast<const uint8_t *>(text.data() + text.size()));
		return true;
	}

	[[nodiscard]] bool write_bytes(std::span<const uint8_t> bytes) {
		if (bytes.size() > std::numeric_limits<uint32_t>::max()) {
			status_ = Status::failure(ErrorCode::SizeLimitExceeded,
									  "artifact binary field exceeds 32-bit length bound");
			return false;
		}
		if (!write_u32(static_cast<uint32_t>(bytes.size()))) {
			return false;
		}
		if (!reserve_additional(bytes.size())) {
			return false;
		}
		buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
		return true;
	}

	[[nodiscard]] const Status &status() const noexcept {
		return status_;
	}

	[[nodiscard]] const std::vector<uint8_t> &bytes() const noexcept {
		return buffer_;
	}

private:
	[[nodiscard]] bool reserve_additional(std::size_t count) {
		if (count > max_bytes_ || buffer_.size() > max_bytes_ - count) {
			status_ = Status::failure(ErrorCode::SizeLimitExceeded,
									  "serialized crash artifact exceeds maximum byte limit");
			return false;
		}
		return true;
	}

	std::size_t max_bytes_ = 0U;
	std::vector<uint8_t> buffer_;
	Status status_ = Status::success();
};

// Strict bounds-checked little-endian binary reader for CrashArtifactRecord.
class BinaryReader {
public:
	explicit BinaryReader(std::span<const uint8_t> data) noexcept : data_(data) {}

	[[nodiscard]] std::size_t remaining() const noexcept {
		return data_.size() - pos_;
	}

	[[nodiscard]] bool read_u8(uint8_t &out) {
		if (remaining() < 1U) {
			status_ = Status::failure(ErrorCode::EncodingError, "truncated crash artifact payload");
			return false;
		}
		out = data_[pos_++];
		return true;
	}

	[[nodiscard]] bool read_bool(bool &out) {
		uint8_t raw = 0U;
		if (!read_u8(raw)) {
			return false;
		}
		if (raw > 1U) {
			status_ = Status::failure(ErrorCode::EncodingError,
									  "invalid boolean value in crash artifact");
			return false;
		}
		out = (raw == 1U);
		return true;
	}

	[[nodiscard]] bool read_u32(uint32_t &out) {
		if (remaining() < 4U) {
			status_ = Status::failure(ErrorCode::EncodingError, "truncated crash artifact payload");
			return false;
		}
		out = static_cast<uint32_t>(data_[pos_]) | (static_cast<uint32_t>(data_[pos_ + 1U]) << 8U) |
			  (static_cast<uint32_t>(data_[pos_ + 2U]) << 16U) |
			  (static_cast<uint32_t>(data_[pos_ + 3U]) << 24U);
		pos_ += 4U;
		return true;
	}

	[[nodiscard]] bool read_i32(int32_t &out) {
		uint32_t raw = 0U;
		if (!read_u32(raw)) {
			return false;
		}
		out = static_cast<int32_t>(raw);
		return true;
	}

	[[nodiscard]] bool read_u64(uint64_t &out) {
		if (remaining() < 8U) {
			status_ = Status::failure(ErrorCode::EncodingError, "truncated crash artifact payload");
			return false;
		}
		uint64_t value = 0U;
		for (int byte_index = 0; byte_index < 8; ++byte_index) {
			value |= static_cast<uint64_t>(data_[pos_ + static_cast<std::size_t>(byte_index)])
					 << (byte_index * 8);
		}
		pos_ += 8U;
		out = value;
		return true;
	}

	[[nodiscard]] bool read_double(double &out) {
		uint64_t bits = 0U;
		if (!read_u64(bits)) {
			return false;
		}
		const double value = std::bit_cast<double>(bits);
		if (!std::isfinite(value)) {
			status_ = Status::failure(ErrorCode::NonFiniteNumber,
									  "non-finite timestamp in crash artifact");
			return false;
		}
		out = value;
		return true;
	}

	[[nodiscard]] bool read_string(std::string &out, std::size_t max_len) {
		uint32_t length = 0U;
		if (!read_u32(length)) {
			return false;
		}
		if (length > max_len || length > remaining()) {
			status_ =
				Status::failure(ErrorCode::EncodingError, "artifact string length exceeds bounds");
			return false;
		}
		out.assign(reinterpret_cast<const char *>(data_.data() + pos_), length);
		pos_ += length;
		return true;
	}

	[[nodiscard]] bool read_bytes(std::vector<uint8_t> &out, std::size_t max_len) {
		uint32_t length = 0U;
		if (!read_u32(length)) {
			return false;
		}
		if (length > max_len || length > remaining()) {
			status_ = Status::failure(ErrorCode::EncodingError,
									  "artifact binary payload length exceeds bounds");
			return false;
		}
		out.assign(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
				   data_.begin() + static_cast<std::ptrdiff_t>(pos_ + length));
		pos_ += length;
		return true;
	}

	[[nodiscard]] const Status &status() const noexcept {
		return status_;
	}

private:
	std::span<const uint8_t> data_;
	std::size_t pos_ = 0U;
	Status status_ = Status::success();
};

[[nodiscard]] bool write_stack_frames(BinaryWriter &writer,
									  const std::vector<StackFrameRecord> &frames,
									  const RecoveryLedgerLimits &limits) {
	if (frames.size() > limits.max_frames_per_stack) {
		return false;
	}
	if (!writer.write_u32(static_cast<uint32_t>(frames.size()))) {
		return false;
	}
	for (const StackFrameRecord &frame : frames) {
		if (!writer.write_string(frame.module, limits.max_string_bytes) ||
			!writer.write_string(frame.filename, limits.max_string_bytes) ||
			!writer.write_string(frame.abs_path, limits.max_string_bytes) ||
			!writer.write_string(frame.function, limits.max_string_bytes) ||
			!writer.write_string(frame.raw_function, limits.max_string_bytes) ||
			!writer.write_string(frame.package, limits.max_string_bytes) ||
			!writer.write_string(frame.instruction_address, limits.max_string_bytes) ||
			!writer.write_string(frame.address_mode, limits.max_string_bytes) ||
			!writer.write_string(frame.symbol_address, limits.max_string_bytes) ||
			!writer.write_i32(frame.line_number) || !writer.write_i32(frame.column_number) ||
			!writer.write_bool(frame.in_app) ||
			!writer.write_string(frame.context_line, limits.max_string_bytes)) {
			return false;
		}
		if (frame.pre_context.size() > kMaxContextLines ||
			frame.post_context.size() > kMaxContextLines) {
			return false;
		}
		if (!writer.write_u32(static_cast<uint32_t>(frame.pre_context.size()))) {
			return false;
		}
		for (const std::string &line : frame.pre_context) {
			if (!writer.write_string(line, limits.max_string_bytes)) {
				return false;
			}
		}
		if (!writer.write_u32(static_cast<uint32_t>(frame.post_context.size()))) {
			return false;
		}
		for (const std::string &line : frame.post_context) {
			if (!writer.write_string(line, limits.max_string_bytes)) {
				return false;
			}
		}
	}
	return true;
}

[[nodiscard]] bool read_stack_frames(BinaryReader &reader, std::vector<StackFrameRecord> &frames,
									 const RecoveryLedgerLimits &limits) {
	uint32_t count = 0U;
	if (!reader.read_u32(count) || count > limits.max_frames_per_stack) {
		return false;
	}
	frames.clear();
	frames.reserve(count);
	for (uint32_t index = 0U; index < count; ++index) {
		StackFrameRecord frame;
		if (!reader.read_string(frame.module, limits.max_string_bytes) ||
			!reader.read_string(frame.filename, limits.max_string_bytes) ||
			!reader.read_string(frame.abs_path, limits.max_string_bytes) ||
			!reader.read_string(frame.function, limits.max_string_bytes) ||
			!reader.read_string(frame.raw_function, limits.max_string_bytes) ||
			!reader.read_string(frame.package, limits.max_string_bytes) ||
			!reader.read_string(frame.instruction_address, limits.max_string_bytes) ||
			!reader.read_string(frame.address_mode, limits.max_string_bytes) ||
			!reader.read_string(frame.symbol_address, limits.max_string_bytes) ||
			!reader.read_i32(frame.line_number) || !reader.read_i32(frame.column_number) ||
			!reader.read_bool(frame.in_app) ||
			!reader.read_string(frame.context_line, limits.max_string_bytes)) {
			return false;
		}
		uint32_t pre_count = 0U;
		if (!reader.read_u32(pre_count) || pre_count > kMaxContextLines) {
			return false;
		}
		frame.pre_context.resize(pre_count);
		for (uint32_t pre_index = 0U; pre_index < pre_count; ++pre_index) {
			if (!reader.read_string(frame.pre_context[pre_index], limits.max_string_bytes)) {
				return false;
			}
		}
		uint32_t post_count = 0U;
		if (!reader.read_u32(post_count) || post_count > kMaxContextLines) {
			return false;
		}
		frame.post_context.resize(post_count);
		for (uint32_t post_index = 0U; post_index < post_count; ++post_index) {
			if (!reader.read_string(frame.post_context[post_index], limits.max_string_bytes)) {
				return false;
			}
		}
		frames.push_back(std::move(frame));
	}
	return true;
}

void append_json_escaped(std::string &out, std::string_view text) {
	static constexpr char kHex[] = "0123456789abcdef";
	out.push_back('"');
	for (const char ch : text) {
		const unsigned char byte = static_cast<unsigned char>(ch);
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
				out.push_back(kHex[(byte >> 4U) & 0x0FU]);
				out.push_back(kHex[byte & 0x0FU]);
			} else {
				out.push_back(ch);
			}
			break;
		}
	}
	out.push_back('"');
}

[[nodiscard]] std::string format_double_json(double value) {
	if (!std::isfinite(value)) {
		return "0";
	}
	char buffer[64];
	const int written = std::snprintf(buffer, sizeof(buffer), "%.6f", value);
	if (written <= 0 || static_cast<std::size_t>(written) >= sizeof(buffer)) {
		return "0";
	}
	return std::string(buffer, static_cast<std::size_t>(written));
}

[[nodiscard]] std::string
serialize_ledger_json(const std::map<std::string, RecoveryLedgerEntry> &entries) {
	std::string out;
	out.reserve(128U + entries.size() * 384U);
	out.append("{\"version\":2,\"entries\":[");
	bool first = true;
	for (const auto &[id, entry] : entries) {
		(void)id;
		if (!first) {
			out.push_back(',');
		}
		first = false;
		out.append("{\"recovery_id\":");
		append_json_escaped(out, entry.recovery_id);
		out.append(",\"project_identity\":");
		append_json_escaped(out, entry.project_identity);
		out.append(",\"frozen_event_id\":");
		append_json_escaped(out, entry.frozen_event_id);
		out.append(",\"frozen_session_id\":");
		append_json_escaped(out, entry.frozen_session_id);
		out.append(",\"state\":");
		append_json_escaped(out, recovery_ledger_state_name(entry.state));
		out.append(",\"crashed_session_emitted\":");
		out.append(entry.crashed_session_emitted ? "true" : "false");
		out.append(",\"attempt_count\":");
		out.append(std::to_string(entry.attempt_count));
		out.append(",\"discovered_timestamp_seconds\":");
		out.append(format_double_json(entry.discovered_timestamp_seconds));
		out.append(",\"updated_timestamp_seconds\":");
		out.append(format_double_json(entry.updated_timestamp_seconds));
		out.append(",\"artifact_filename\":");
		append_json_escaped(out, entry.artifact_filename);
		out.append(",\"source_token\":");
		append_json_escaped(out, entry.source_token);
		out.append(",\"quarantine_reason\":");
		append_json_escaped(out, entry.quarantine_reason);
		if (entry.active_intent.has_value()) {
			const RecoveryDeliveryIntent &intent = *entry.active_intent;
			out.append(",\"active_intent\":{\"spool_filename\":");
			append_json_escaped(out, intent.spool_filename);
			out.append(",\"event_id\":");
			append_json_escaped(out, intent.event_id);
			out.append(",\"session_id\":");
			append_json_escaped(out, intent.session_id);
			out.append(",\"includes_crashed_session\":");
			out.append(intent.includes_crashed_session ? "true" : "false");
			out.append(",\"spool_committed\":");
			out.append(intent.spool_committed ? "true" : "false");
			out.append(",\"session_transmitted\":");
			out.append(intent.session_transmitted ? "true" : "false");
			out.append(",\"created_timestamp_seconds\":");
			out.append(format_double_json(intent.created_timestamp_seconds));
			out.push_back('}');
		}
		out.push_back('}');
	}
	out.append("]}\n");
	return out;
}

class LedgerJsonParser {
public:
	explicit LedgerJsonParser(std::string_view input) noexcept : input_(input) {}

	[[nodiscard]] bool parse(std::map<std::string, RecoveryLedgerEntry> &entries_out,
							 std::size_t max_entries) {
		entries_out.clear();
		skip_ws();
		if (!consume('{')) {
			return false;
		}
		bool saw_version = false;
		bool saw_entries = false;
		skip_ws();
		if (peek() != '}') {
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
				if (key == "version") {
					uint64_t version = 0U;
					if (!parse_uint64(version) || (version != 1U && version != 2U)) {
						return false;
					}
					saw_version = true;
				} else if (key == "entries") {
					if (!parse_entries_array(entries_out, max_entries)) {
						return false;
					}
					saw_entries = true;
				} else {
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
		} else {
			++pos_;
		}
		skip_ws();
		return pos_ == input_.size() && saw_version && saw_entries;
	}

private:
	[[nodiscard]] char peek() const noexcept {
		return pos_ < input_.size() ? input_[pos_] : '\0';
	}

	void skip_ws() noexcept {
		while (pos_ < input_.size() && (input_[pos_] == ' ' || input_[pos_] == '\t' ||
										input_[pos_] == '\r' || input_[pos_] == '\n')) {
			++pos_;
		}
	}

	[[nodiscard]] bool consume(char expected) noexcept {
		if (pos_ < input_.size() && input_[pos_] == expected) {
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
		while (pos_ < input_.size()) {
			const unsigned char ch = static_cast<unsigned char>(input_[pos_++]);
			if (ch == '"') {
				return true;
			}
			if (ch < 0x20U) {
				return false;
			}
			if (ch == '\\') {
				if (pos_ >= input_.size()) {
					return false;
				}
				const char esc = input_[pos_++];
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
					if (pos_ + 4U > input_.size()) {
						return false;
					}
					uint32_t codepoint = 0U;
					for (std::size_t i = 0U; i < 4U; ++i) {
						const char hex_ch = input_[pos_ + i];
						codepoint <<= 4U;
						if (hex_ch >= '0' && hex_ch <= '9') {
							codepoint |= static_cast<uint32_t>(hex_ch - '0');
						} else if (hex_ch >= 'a' && hex_ch <= 'f') {
							codepoint |= static_cast<uint32_t>(hex_ch - 'a' + 10);
						} else if (hex_ch >= 'A' && hex_ch <= 'F') {
							codepoint |= static_cast<uint32_t>(hex_ch - 'A' + 10);
						} else {
							return false;
						}
					}
					pos_ += 4U;
					if (codepoint <= 0x7FU) {
						out.push_back(static_cast<char>(codepoint));
					} else {
						out.push_back('?');
					}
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

	[[nodiscard]] bool parse_bool(bool &out) {
		if (input_.substr(pos_, 4U) == "true") {
			pos_ += 4U;
			out = true;
			return true;
		}
		if (input_.substr(pos_, 5U) == "false") {
			pos_ += 5U;
			out = false;
			return true;
		}
		return false;
	}

	[[nodiscard]] bool parse_uint64(uint64_t &out) {
		const std::size_t start = pos_;
		while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
			++pos_;
		}
		if (pos_ == start) {
			return false;
		}
		uint64_t parsed = 0U;
		const auto [ptr, ec] =
			std::from_chars(input_.data() + start, input_.data() + pos_, parsed, 10);
		if (ec != std::errc{} || ptr != input_.data() + pos_) {
			return false;
		}
		out = parsed;
		return true;
	}

	[[nodiscard]] bool parse_double(double &out) {
		const std::size_t start = pos_;
		if (peek() == '-') {
			++pos_;
		}
		bool saw_digit = false;
		while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
			saw_digit = true;
			++pos_;
		}
		if (peek() == '.') {
			++pos_;
			bool saw_frac = false;
			while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
				saw_frac = true;
				++pos_;
			}
			if (!saw_frac) {
				return false;
			}
		}
		if (!saw_digit) {
			return false;
		}
		if (peek() == 'e' || peek() == 'E') {
			++pos_;
			if (peek() == '+' || peek() == '-') {
				++pos_;
			}
			bool saw_exp = false;
			while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
				saw_exp = true;
				++pos_;
			}
			if (!saw_exp) {
				return false;
			}
		}
		const std::string token(input_.substr(start, pos_ - start));
		char *end_ptr = nullptr;
		errno = 0;
		const double parsed = std::strtod(token.c_str(), &end_ptr);
		if (errno != 0 || end_ptr != token.c_str() + token.size() || !std::isfinite(parsed)) {
			return false;
		}
		out = parsed;
		return true;
	}

	[[nodiscard]] bool parse_entries_array(std::map<std::string, RecoveryLedgerEntry> &entries_out,
										   std::size_t max_entries) {
		if (!consume('[')) {
			return false;
		}
		skip_ws();
		if (consume(']')) {
			return true;
		}
		while (true) {
			skip_ws();
			if (entries_out.size() >= max_entries) {
				return false;
			}
			RecoveryLedgerEntry entry;
			if (!parse_entry_object(entry)) {
				return false;
			}
			if (!is_safe_recovery_id(entry.recovery_id)) {
				return false;
			}
			entries_out.insert_or_assign(entry.recovery_id, std::move(entry));
			skip_ws();
			if (consume(',')) {
				continue;
			}
			if (consume(']')) {
				return true;
			}
			return false;
		}
	}

	[[nodiscard]] bool parse_active_intent_object(RecoveryDeliveryIntent &intent) {
		if (!consume('{')) {
			return false;
		}
		skip_ws();
		if (consume('}')) {
			return false;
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
			if (key == "spool_filename") {
				if (!parse_string(intent.spool_filename)) {
					return false;
				}
			} else if (key == "event_id") {
				if (!parse_string(intent.event_id)) {
					return false;
				}
			} else if (key == "session_id") {
				if (!parse_string(intent.session_id)) {
					return false;
				}
			} else if (key == "includes_crashed_session") {
				if (!parse_bool(intent.includes_crashed_session)) {
					return false;
				}
			} else if (key == "spool_committed") {
				if (!parse_bool(intent.spool_committed)) {
					return false;
				}
			} else if (key == "session_transmitted") {
				if (!parse_bool(intent.session_transmitted)) {
					return false;
				}
			} else if (key == "created_timestamp_seconds") {
				if (!parse_double(intent.created_timestamp_seconds)) {
					return false;
				}
			} else {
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
		if (!intent.spool_filename.empty() && !is_valid_ledger_filename(intent.spool_filename)) {
			return false;
		}
		if (!is_valid_event_id(intent.event_id)) {
			return false;
		}
		if (!intent.session_id.empty() && !is_valid_uuid(intent.session_id)) {
			return false;
		}
		if (intent.spool_committed && intent.spool_filename.empty()) {
			return false;
		}
		return true;
	}

	[[nodiscard]] bool parse_entry_object(RecoveryLedgerEntry &entry) {
		if (!consume('{')) {
			return false;
		}
		bool saw_id = false;
		bool saw_state = false;
		skip_ws();
		if (peek() == '}') {
			return false;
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
			if (key == "recovery_id") {
				if (!parse_string(entry.recovery_id)) {
					return false;
				}
				saw_id = true;
			} else if (key == "project_identity") {
				if (!parse_string(entry.project_identity)) {
					return false;
				}
			} else if (key == "frozen_event_id") {
				if (!parse_string(entry.frozen_event_id)) {
					return false;
				}
			} else if (key == "frozen_session_id") {
				if (!parse_string(entry.frozen_session_id)) {
					return false;
				}
			} else if (key == "state") {
				std::string state_name;
				if (!parse_string(state_name)) {
					return false;
				}
				const std::optional<RecoveryLedgerState> parsed_state =
					parse_ledger_state(state_name);
				if (!parsed_state.has_value()) {
					return false;
				}
				entry.state = *parsed_state;
				saw_state = true;
			} else if (key == "crashed_session_emitted") {
				if (!parse_bool(entry.crashed_session_emitted)) {
					return false;
				}
			} else if (key == "attempt_count") {
				uint64_t raw = 0U;
				if (!parse_uint64(raw) || raw > std::numeric_limits<uint32_t>::max()) {
					return false;
				}
				entry.attempt_count = static_cast<uint32_t>(raw);
			} else if (key == "discovered_timestamp_seconds") {
				if (!parse_double(entry.discovered_timestamp_seconds)) {
					return false;
				}
			} else if (key == "updated_timestamp_seconds") {
				if (!parse_double(entry.updated_timestamp_seconds)) {
					return false;
				}
			} else if (key == "artifact_filename") {
				if (!parse_string(entry.artifact_filename)) {
					return false;
				}
			} else if (key == "source_token") {
				if (!parse_string(entry.source_token)) {
					return false;
				}
			} else if (key == "quarantine_reason") {
				if (!parse_string(entry.quarantine_reason)) {
					return false;
				}
			} else if (key == "active_intent") {
				if (input_.substr(pos_, 4U) == "null") {
					pos_ += 4U;
					entry.active_intent.reset();
				} else {
					RecoveryDeliveryIntent intent;
					if (!parse_active_intent_object(intent)) {
						return false;
					}
					entry.active_intent = std::move(intent);
				}
			} else {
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
		if (!saw_id || !saw_state) {
			return false;
		}
		if (!entry.project_identity.empty() && !is_valid_project_identity(entry.project_identity)) {
			return false;
		}
		if (!is_safe_source_token(entry.source_token)) {
			return false;
		}
		if (!entry.artifact_filename.empty() &&
			!is_valid_ledger_filename(entry.artifact_filename)) {
			return false;
		}
		if (entry.state != RecoveryLedgerState::Quarantined) {
			if (!is_valid_event_id(entry.frozen_event_id)) {
				return false;
			}
			if (!entry.frozen_session_id.empty() && !is_valid_uuid(entry.frozen_session_id)) {
				return false;
			}
		}
		if (entry.active_intent.has_value()) {
			if (entry.active_intent->event_id != entry.frozen_event_id) {
				return false;
			}
			if (!entry.active_intent->session_id.empty() &&
				entry.active_intent->session_id != entry.frozen_session_id) {
				return false;
			}
		}
		return true;
	}

	std::string_view input_;
	std::size_t pos_ = 0U;
};

[[nodiscard]] bool entry_order_less(const RecoveryLedgerEntry &lhs,
									const RecoveryLedgerEntry &rhs) noexcept {
	if (lhs.discovered_timestamp_seconds != rhs.discovered_timestamp_seconds) {
		return lhs.discovered_timestamp_seconds < rhs.discovered_timestamp_seconds;
	}
	return lhs.recovery_id < rhs.recovery_id;
}

} // namespace

std::string_view crash_artifact_kind_name(CrashArtifactKind kind) noexcept {
	switch (kind) {
	case CrashArtifactKind::NativeCrash:
		return "native_crash";
	case CrashArtifactKind::AppleHang:
		return "apple_hang";
	case CrashArtifactKind::AppleMetricKit:
		return "apple_metrickit";
	case CrashArtifactKind::AndroidJvmException:
		return "android_jvm_exception";
	case CrashArtifactKind::AndroidAnr:
		return "android_anr";
	case CrashArtifactKind::AndroidNativeExit:
		return "android_native_exit";
	}
	return "native_crash";
}

std::string_view recovery_ledger_state_name(RecoveryLedgerState state) noexcept {
	switch (state) {
	case RecoveryLedgerState::Discovered:
		return "discovered";
	case RecoveryLedgerState::Accepted:
		return "accepted";
	case RecoveryLedgerState::Acknowledged:
		return "acknowledged";
	case RecoveryLedgerState::Quarantined:
		return "quarantined";
	}
	return "discovered";
}

std::string compute_project_identity(std::string_view endpoint, std::string_view project_id) {
	if (endpoint.empty() || project_id.empty() || has_control_or_whitespace_char(project_id)) {
		return {};
	}
	const std::optional<std::string> normalized = normalize_endpoint_identity(endpoint);
	if (!normalized.has_value()) {
		return {};
	}
	std::string combined;
	combined.reserve(normalized->size() + 1U + project_id.size());
	combined.append(*normalized);
	combined.push_back('\n');
	combined.append(project_id);

	const std::array<uint8_t, 32> digest = compute_sha256_bytes(combined);
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.resize(32U);
	for (std::size_t idx = 0U; idx < 16U; ++idx) {
		out[idx * 2U] = kHex[(digest[idx] >> 4U) & 0x0FU];
		out[idx * 2U + 1U] = kHex[digest[idx] & 0x0FU];
	}
	return out;
}

bool is_valid_project_identity(std::string_view identity) noexcept {
	if (identity.empty() || identity.size() > kMaxProjectIdentityLength) {
		return false;
	}
	for (const char ch : identity) {
		const unsigned char uc = static_cast<unsigned char>(ch);
		const bool allowed = (std::isalnum(uc) != 0) || ch == '-' || ch == '_';
		if (!allowed) {
			return false;
		}
	}
	return true;
}

std::pair<Status, std::vector<uint8_t>>
serialize_crash_artifact(const CrashArtifactRecord &artifact, const RecoveryLedgerLimits &limits) {
	if (limits.max_artifact_bytes <= kArtifactHeaderBytes) {
		return {Status::failure(ErrorCode::InvalidConfiguration,
								"max_artifact_bytes must exceed artifact container header size"),
				{}};
	}
	if (!std::isfinite(artifact.timestamp_seconds) || artifact.timestamp_seconds < 0.0 ||
		!std::isfinite(artifact.frozen_metadata.session_started_seconds) ||
		artifact.frozen_metadata.session_started_seconds < 0.0) {
		return {Status::failure(ErrorCode::NonFiniteNumber,
								"crash artifact timestamps must be finite and non-negative"),
				{}};
	}
	if (!artifact.recovery_id.empty() && !is_safe_recovery_id(artifact.recovery_id)) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"crash artifact recovery_id contains forbidden characters"),
				{}};
	}
	if (!artifact.frozen_event_id.empty() && !is_valid_event_id(artifact.frozen_event_id)) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"crash artifact frozen_event_id must be 32 lowercase hex chars"),
				{}};
	}
	if (!artifact.frozen_metadata.session_id.empty() &&
		!is_valid_uuid(artifact.frozen_metadata.session_id)) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"crash artifact session_id must be a canonical lowercase UUID"),
				{}};
	}
	if (!artifact.frozen_metadata.project_identity.empty() &&
		!is_valid_project_identity(artifact.frozen_metadata.project_identity)) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"crash artifact project_identity contains forbidden characters"),
				{}};
	}
	if (artifact.exceptions.size() > limits.max_exceptions ||
		artifact.threads.size() > limits.max_threads ||
		artifact.debug_images.size() > limits.max_debug_images) {
		return {Status::failure(ErrorCode::SizeLimitExceeded,
								"crash artifact exceeds configured collection limits"),
				{}};
	}

	const std::size_t max_payload_bytes = limits.max_artifact_bytes - kArtifactHeaderBytes;
	BinaryWriter payload(max_payload_bytes);

	if (!payload.write_string(artifact.recovery_id, kMaxRecoveryIdLength) ||
		!payload.write_string(artifact.frozen_event_id, 64U) ||
		!payload.write_i32(static_cast<int32_t>(artifact.kind)) ||
		!payload.write_double(artifact.timestamp_seconds) ||
		!payload.write_string(artifact.signal_or_exception_type, limits.max_string_bytes) ||
		!payload.write_string(artifact.message, limits.max_string_bytes) ||
		!payload.write_string(artifact.mechanism_type, limits.max_string_bytes) ||
		!payload.write_bool(artifact.fatal)) {
		return {payload.status(), {}};
	}

	// Frozen session metadata.
	const FrozenSessionMetadata &meta = artifact.frozen_metadata;
	if (!payload.write_string(meta.session_id, 64U) ||
		!payload.write_double(meta.session_started_seconds) ||
		!payload.write_string(meta.common.service, limits.max_string_bytes) ||
		!payload.write_string(meta.common.server_id, limits.max_string_bytes) ||
		!payload.write_string(meta.common.environment, limits.max_string_bytes) ||
		!payload.write_string(meta.common.release, limits.max_string_bytes) ||
		!payload.write_string(meta.common.distribution, limits.max_string_bytes) ||
		!payload.write_string(meta.os_name, limits.max_string_bytes) ||
		!payload.write_string(meta.os_version, limits.max_string_bytes) ||
		!payload.write_string(meta.architecture, limits.max_string_bytes) ||
		!payload.write_string(meta.device_model, limits.max_string_bytes) ||
		!payload.write_string(meta.process_id, limits.max_string_bytes) ||
		!payload.write_string(meta.project_identity, kMaxProjectIdentityLength)) {
		return {payload.status(), {}};
	}

	// Exceptions.
	if (!payload.write_u32(static_cast<uint32_t>(artifact.exceptions.size()))) {
		return {payload.status(), {}};
	}
	for (const ExceptionRecord &exc : artifact.exceptions) {
		if (!payload.write_string(exc.type, limits.max_string_bytes) ||
			!payload.write_string(exc.value, limits.max_string_bytes) ||
			!payload.write_string(exc.module, limits.max_string_bytes) ||
			!payload.write_string(exc.mechanism_type, limits.max_string_bytes) ||
			!payload.write_bool(exc.handled) || !write_stack_frames(payload, exc.frames, limits)) {
			return {payload.status().ok()
						? Status::failure(ErrorCode::SizeLimitExceeded,
										  "exception frame list exceeds configured bounds")
						: payload.status(),
					{}};
		}
	}

	// Threads.
	if (!payload.write_u32(static_cast<uint32_t>(artifact.threads.size()))) {
		return {payload.status(), {}};
	}
	for (const ThreadRecord &thread : artifact.threads) {
		if (!payload.write_string(thread.id, limits.max_string_bytes) ||
			!payload.write_string(thread.name, limits.max_string_bytes) ||
			!payload.write_bool(thread.crashed) || !payload.write_bool(thread.current) ||
			!write_stack_frames(payload, thread.frames, limits)) {
			return {payload.status().ok()
						? Status::failure(ErrorCode::SizeLimitExceeded,
										  "thread frame list exceeds configured bounds")
						: payload.status(),
					{}};
		}
	}

	// Debug images.
	if (!payload.write_u32(static_cast<uint32_t>(artifact.debug_images.size()))) {
		return {payload.status(), {}};
	}
	for (const DebugImageRecord &image : artifact.debug_images) {
		if (!payload.write_string(image.type, limits.max_string_bytes) ||
			!payload.write_string(image.debug_id, 64U) ||
			!payload.write_string(image.code_id, limits.max_string_bytes) ||
			!payload.write_string(image.code_file, limits.max_string_bytes) ||
			!payload.write_u64(image.image_address) || !payload.write_u64(image.image_size) ||
			!payload.write_u64(image.image_vm_address)) {
			return {payload.status(), {}};
		}
	}

	// Raw crash attachment metadata & bytes.
	if (!payload.write_string(artifact.raw_attachment_filename, limits.max_string_bytes) ||
		!payload.write_string(artifact.raw_attachment_content_type, limits.max_string_bytes) ||
		!payload.write_string(artifact.raw_attachment_type, limits.max_string_bytes) ||
		!payload.write_bytes(artifact.raw_attachment_bytes)) {
		return {payload.status(), {}};
	}

	const std::vector<uint8_t> &payload_bytes = payload.bytes();
	const uint32_t crc = compute_crc32(payload_bytes);

	std::vector<uint8_t> framed;
	framed.reserve(kArtifactHeaderBytes + payload_bytes.size());
	framed.insert(framed.end(), kArtifactMagic.begin(), kArtifactMagic.end());
	const auto append_u32 = [&](uint32_t v) {
		framed.push_back(static_cast<uint8_t>(v & 0xFFU));
		framed.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
		framed.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
		framed.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
	};
	append_u32(kArtifactFormatVersion);
	append_u32(static_cast<uint32_t>(payload_bytes.size()));
	append_u32(crc);
	framed.insert(framed.end(), payload_bytes.begin(), payload_bytes.end());
	return {Status::success(), std::move(framed)};
}

std::pair<Status, CrashArtifactRecord>
deserialize_crash_artifact(std::span<const uint8_t> bytes, const RecoveryLedgerLimits &limits) {
	if (bytes.size() < kArtifactHeaderBytes) {
		return {Status::failure(ErrorCode::EncodingError,
								"crash artifact is shorter than container header"),
				{}};
	}
	if (bytes.size() > limits.max_artifact_bytes) {
		return {Status::failure(ErrorCode::SizeLimitExceeded,
								"crash artifact exceeds maximum allowed byte limit"),
				{}};
	}
	if (std::memcmp(bytes.data(), kArtifactMagic.data(), kArtifactMagic.size()) != 0) {
		return {Status::failure(ErrorCode::EncodingError, "crash artifact magic header mismatch"),
				{}};
	}

	const auto read_header_u32 = [&](std::size_t offset) -> uint32_t {
		return static_cast<uint32_t>(bytes[offset]) |
			   (static_cast<uint32_t>(bytes[offset + 1U]) << 8U) |
			   (static_cast<uint32_t>(bytes[offset + 2U]) << 16U) |
			   (static_cast<uint32_t>(bytes[offset + 3U]) << 24U);
	};

	const uint32_t version = read_header_u32(8U);
	const uint32_t payload_length = read_header_u32(12U);
	const uint32_t expected_crc = read_header_u32(16U);

	if (version != kArtifactFormatVersionLegacy && version != kArtifactFormatVersion) {
		return {Status::failure(ErrorCode::EncodingError,
								"unsupported crash artifact container version"),
				{}};
	}
	if (static_cast<std::size_t>(payload_length) != bytes.size() - kArtifactHeaderBytes) {
		return {Status::failure(ErrorCode::EncodingError,
								"crash artifact payload length does not match container size"),
				{}};
	}

	const std::span<const uint8_t> payload_span = bytes.subspan(kArtifactHeaderBytes);
	const uint32_t actual_crc = compute_crc32(payload_span);
	if (actual_crc != expected_crc) {
		return {Status::failure(ErrorCode::EncodingError, "crash artifact checksum mismatch"), {}};
	}

	BinaryReader reader(payload_span);
	CrashArtifactRecord artifact;
	int32_t raw_kind = 0;

	if (!reader.read_string(artifact.recovery_id, kMaxRecoveryIdLength) ||
		!reader.read_string(artifact.frozen_event_id, 64U) || !reader.read_i32(raw_kind) ||
		!reader.read_double(artifact.timestamp_seconds) ||
		!reader.read_string(artifact.signal_or_exception_type, limits.max_string_bytes) ||
		!reader.read_string(artifact.message, limits.max_string_bytes) ||
		!reader.read_string(artifact.mechanism_type, limits.max_string_bytes) ||
		!reader.read_bool(artifact.fatal)) {
		return {reader.status(), {}};
	}
	if (!is_valid_crash_artifact_kind(raw_kind)) {
		return {Status::failure(ErrorCode::EncodingError, "invalid crash artifact kind value"), {}};
	}
	artifact.kind = static_cast<CrashArtifactKind>(raw_kind);

	if (artifact.timestamp_seconds < 0.0) {
		return {Status::failure(ErrorCode::EncodingError, "negative crash artifact timestamp"), {}};
	}
	if (!artifact.recovery_id.empty() && !is_safe_recovery_id(artifact.recovery_id)) {
		return {Status::failure(ErrorCode::EncodingError, "invalid recovery_id in crash artifact"),
				{}};
	}
	if (!artifact.frozen_event_id.empty() && !is_valid_event_id(artifact.frozen_event_id)) {
		return {
			Status::failure(ErrorCode::EncodingError, "invalid frozen_event_id in crash artifact"),
			{}};
	}

	FrozenSessionMetadata &meta = artifact.frozen_metadata;
	if (!reader.read_string(meta.session_id, 64U) ||
		!reader.read_double(meta.session_started_seconds) ||
		!reader.read_string(meta.common.service, limits.max_string_bytes) ||
		!reader.read_string(meta.common.server_id, limits.max_string_bytes) ||
		!reader.read_string(meta.common.environment, limits.max_string_bytes) ||
		!reader.read_string(meta.common.release, limits.max_string_bytes) ||
		!reader.read_string(meta.common.distribution, limits.max_string_bytes) ||
		!reader.read_string(meta.os_name, limits.max_string_bytes) ||
		!reader.read_string(meta.os_version, limits.max_string_bytes) ||
		!reader.read_string(meta.architecture, limits.max_string_bytes) ||
		!reader.read_string(meta.device_model, limits.max_string_bytes) ||
		!reader.read_string(meta.process_id, limits.max_string_bytes)) {
		return {reader.status(), {}};
	}
	if (version >= kArtifactFormatVersion) {
		if (!reader.read_string(meta.project_identity, kMaxProjectIdentityLength)) {
			return {reader.status(), {}};
		}
		if (!meta.project_identity.empty() && !is_valid_project_identity(meta.project_identity)) {
			return {Status::failure(ErrorCode::EncodingError,
									"invalid project_identity in crash artifact"),
					{}};
		}
	}
	if (meta.session_started_seconds < 0.0) {
		return {Status::failure(ErrorCode::EncodingError, "negative session_started_seconds"), {}};
	}
	if (!meta.session_id.empty() && !is_valid_uuid(meta.session_id)) {
		return {Status::failure(ErrorCode::EncodingError, "invalid session_id in crash artifact"),
				{}};
	}

	uint32_t exception_count = 0U;
	if (!reader.read_u32(exception_count) || exception_count > limits.max_exceptions) {
		return {Status::failure(ErrorCode::EncodingError, "invalid exception count in artifact"),
				{}};
	}
	artifact.exceptions.reserve(exception_count);
	for (uint32_t index = 0U; index < exception_count; ++index) {
		ExceptionRecord exc;
		if (!reader.read_string(exc.type, limits.max_string_bytes) ||
			!reader.read_string(exc.value, limits.max_string_bytes) ||
			!reader.read_string(exc.module, limits.max_string_bytes) ||
			!reader.read_string(exc.mechanism_type, limits.max_string_bytes) ||
			!reader.read_bool(exc.handled) || !read_stack_frames(reader, exc.frames, limits)) {
			return {reader.status().ok()
						? Status::failure(ErrorCode::EncodingError,
										  "malformed exception record in crash artifact")
						: reader.status(),
					{}};
		}
		artifact.exceptions.push_back(std::move(exc));
	}

	uint32_t thread_count = 0U;
	if (!reader.read_u32(thread_count) || thread_count > limits.max_threads) {
		return {Status::failure(ErrorCode::EncodingError, "invalid thread count in artifact"), {}};
	}
	artifact.threads.reserve(thread_count);
	for (uint32_t index = 0U; index < thread_count; ++index) {
		ThreadRecord thread;
		if (!reader.read_string(thread.id, limits.max_string_bytes) ||
			!reader.read_string(thread.name, limits.max_string_bytes) ||
			!reader.read_bool(thread.crashed) || !reader.read_bool(thread.current) ||
			!read_stack_frames(reader, thread.frames, limits)) {
			return {reader.status().ok()
						? Status::failure(ErrorCode::EncodingError,
										  "malformed thread record in crash artifact")
						: reader.status(),
					{}};
		}
		artifact.threads.push_back(std::move(thread));
	}

	uint32_t image_count = 0U;
	if (!reader.read_u32(image_count) || image_count > limits.max_debug_images) {
		return {Status::failure(ErrorCode::EncodingError, "invalid debug image count in artifact"),
				{}};
	}
	artifact.debug_images.reserve(image_count);
	for (uint32_t index = 0U; index < image_count; ++index) {
		DebugImageRecord image;
		if (!reader.read_string(image.type, limits.max_string_bytes) ||
			!reader.read_string(image.debug_id, 64U) ||
			!reader.read_string(image.code_id, limits.max_string_bytes) ||
			!reader.read_string(image.code_file, limits.max_string_bytes) ||
			!reader.read_u64(image.image_address) || !reader.read_u64(image.image_size) ||
			!reader.read_u64(image.image_vm_address)) {
			return {reader.status(), {}};
		}
		artifact.debug_images.push_back(std::move(image));
	}

	if (!reader.read_string(artifact.raw_attachment_filename, limits.max_string_bytes) ||
		!reader.read_string(artifact.raw_attachment_content_type, limits.max_string_bytes) ||
		!reader.read_string(artifact.raw_attachment_type, limits.max_string_bytes) ||
		!reader.read_bytes(artifact.raw_attachment_bytes, limits.max_artifact_bytes)) {
		return {reader.status(), {}};
	}

	if (reader.remaining() != 0U) {
		return {Status::failure(ErrorCode::EncodingError,
								"unexpected trailing bytes in crash artifact payload"),
				{}};
	}

	return {Status::success(), std::move(artifact)};
}

TelemetryBatch build_recovery_batch(const CrashArtifactRecord &artifact,
									const ObserveConfig &config, bool include_crashed_session) {
	TelemetryBatch batch;
	batch.priority = PriorityClass::Crash;
	batch.envelope_event_id = artifact.frozen_event_id;
	batch.sent_at_seconds = artifact.timestamp_seconds;

	EventRecord event;
	event.event_id = artifact.frozen_event_id;
	event.timestamp_seconds = artifact.timestamp_seconds;
	event.level = artifact.fatal ? SeverityLevel::Fatal : SeverityLevel::Error;
	event.is_crash = true;
	event.message = artifact.message;

	const CommonFields &frozen = artifact.frozen_metadata.common;
	event.common.service = !frozen.service.empty() ? frozen.service : config.common.service;
	event.common.server_id = !frozen.server_id.empty() ? frozen.server_id : config.common.server_id;
	event.common.environment =
		!frozen.environment.empty() ? frozen.environment : config.common.environment;
	event.common.release = !frozen.release.empty() ? frozen.release : config.common.release;
	event.common.distribution =
		!frozen.distribution.empty() ? frozen.distribution : config.common.distribution;

	// Frozen OS and device metadata contexts.
	JsonValue::Object os_context;
	if (!artifact.frozen_metadata.os_name.empty()) {
		os_context.emplace("name", JsonValue(artifact.frozen_metadata.os_name));
	}
	if (!artifact.frozen_metadata.os_version.empty()) {
		os_context.emplace("version", JsonValue(artifact.frozen_metadata.os_version));
	}
	if (!os_context.empty()) {
		event.contexts.emplace("os", std::move(os_context));
	}

	JsonValue::Object device_context;
	if (!artifact.frozen_metadata.architecture.empty()) {
		device_context.emplace("arch", JsonValue(artifact.frozen_metadata.architecture));
	}
	if (!artifact.frozen_metadata.device_model.empty()) {
		device_context.emplace("model", JsonValue(artifact.frozen_metadata.device_model));
	}
	if (!device_context.empty()) {
		event.contexts.emplace("device", std::move(device_context));
	}

	JsonValue::Object recovery_context;
	if (!artifact.recovery_id.empty()) {
		recovery_context.emplace("recovery_id", JsonValue(artifact.recovery_id));
	}
	recovery_context.emplace("artifact_kind",
							 JsonValue(std::string(crash_artifact_kind_name(artifact.kind))));
	if (!artifact.frozen_metadata.process_id.empty()) {
		recovery_context.emplace("process_id", JsonValue(artifact.frozen_metadata.process_id));
	}
	event.contexts.emplace("recovery", std::move(recovery_context));

	event.tags.emplace("recovery.kind", std::string(crash_artifact_kind_name(artifact.kind)));

	// Preserve raw unwound instruction_address values verbatim (Observe performs return-address
	// adjustment server-side for non-leaf frames).
	const std::string fallback_mechanism =
		artifact.mechanism_type.empty() ? std::string(default_mechanism_for_kind(artifact.kind))
										: artifact.mechanism_type;

	event.exceptions = artifact.exceptions;
	if (event.exceptions.empty() &&
		(!artifact.signal_or_exception_type.empty() || !artifact.message.empty())) {
		ExceptionRecord synthetic;
		synthetic.type = artifact.signal_or_exception_type.empty()
							 ? std::string(crash_artifact_kind_name(artifact.kind))
							 : artifact.signal_or_exception_type;
		synthetic.value = artifact.message;
		synthetic.mechanism_type = fallback_mechanism;
		synthetic.handled = !artifact.fatal;
		event.exceptions.push_back(std::move(synthetic));
	} else {
		for (ExceptionRecord &exc : event.exceptions) {
			if (exc.mechanism_type.empty()) {
				exc.mechanism_type = fallback_mechanism;
			}
			if (artifact.fatal) {
				exc.handled = false;
			}
		}
	}

	event.threads = artifact.threads;

	// Validate and canonicalize debug images to 36-char lowercase hyphenated UUIDs (capped at
	// 1024).
	event.debug_images.reserve(std::min<std::size_t>(artifact.debug_images.size(), 1024U));
	for (const DebugImageRecord &image : artifact.debug_images) {
		if (event.debug_images.size() >= 1024U) {
			break;
		}
		if (image.image_size == 0U) {
			continue;
		}
		const std::optional<std::string> normalized_id = normalize_uuid_lowercase(image.debug_id);
		if (!normalized_id.has_value()) {
			continue;
		}
		DebugImageRecord validated = image;
		validated.debug_id = *normalized_id;
		event.debug_images.push_back(std::move(validated));
	}

	// Attach bounded raw crash evidence when present.
	if (!artifact.raw_attachment_bytes.empty() &&
		artifact.raw_attachment_bytes.size() <= config.max_attachment_bytes) {
		AttachmentRecord attachment;
		attachment.filename = artifact.raw_attachment_filename.empty()
								  ? std::string("crash_artifact.bin")
								  : artifact.raw_attachment_filename;
		attachment.content_type = artifact.raw_attachment_content_type.empty()
									  ? std::string("application/octet-stream")
									  : artifact.raw_attachment_content_type;
		attachment.attachment_type = artifact.raw_attachment_type.empty()
										 ? std::string("event.attachment")
										 : artifact.raw_attachment_type;
		attachment.bytes = artifact.raw_attachment_bytes;
		event.attachments.push_back(std::move(attachment));
	}

	batch.events.push_back(std::move(event));

	if (include_crashed_session && is_valid_uuid(artifact.frozen_metadata.session_id)) {
		SessionRecord session;
		session.session_id = artifact.frozen_metadata.session_id;
		session.started_timestamp_seconds = artifact.frozen_metadata.session_started_seconds > 0.0
												? artifact.frozen_metadata.session_started_seconds
												: artifact.timestamp_seconds;
		session.timestamp_seconds = artifact.timestamp_seconds;
		session.status = SessionStatus::Crashed;
		session.error_count = 1U;
		session.common = batch.events.front().common;
		batch.sessions.push_back(std::move(session));
	}

	return batch;
}

RecoveryLedger::RecoveryLedger(std::filesystem::path recovery_dir, RecoveryLedgerLimits limits,
							   RecoveryLedgerHooks hooks)
	: recovery_dir_(std::move(recovery_dir)), limits_(limits), hooks_(std::move(hooks)) {}

double RecoveryLedger::now_epoch_seconds() const {
	if (hooks_.wall_clock_seconds) {
		const double custom = hooks_.wall_clock_seconds();
		if (std::isfinite(custom) && custom >= 0.0) {
			return custom;
		}
	}
	const auto now = std::chrono::system_clock::now().time_since_epoch();
	return std::chrono::duration<double>(now).count();
}

std::string RecoveryLedger::generate_safe_random_hex(std::size_t byte_count) const {
	static constexpr char kHex[] = "0123456789abcdef";
	std::vector<uint8_t> bytes(byte_count, 0U);
	Status random_status =
		hooks_.random_fill ? hooks_.random_fill(bytes) : fill_secure_random_bytes(bytes);
	if (!random_status.ok()) {
		return {};
	}
	std::string out;
	out.reserve(byte_count * 2U);
	for (const uint8_t b : bytes) {
		out.push_back(kHex[(b >> 4U) & 0x0FU]);
		out.push_back(kHex[b & 0x0FU]);
	}
	return out;
}

Status RecoveryLedger::open_locked() {
	if (initialized_) {
		return Status::success();
	}
	if (recovery_dir_.empty()) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "recovery directory must not be empty");
	}
	auto result = root_.open_private(recovery_dir_, true);
	if (result.ok()) {
		result = artifacts_.open_private(artifacts_directory(), true);
	}
	if (result.ok()) {
		result = quarantine_.open_private(quarantine_directory(), true);
	}
	if (!result.ok()) {
		return result.status;
	}
	const auto status = load_ledger_locked();
	initialized_ = status.ok();
	return status;
}

Status RecoveryLedger::load_ledger_locked() {
	platform::FileEntry ledger;
	ledger.name = "ledger.json";
	ledger.result = root_.inspect(ledger.name, ledger.info);
	if (!ledger.result.ok()) {
		return ledger.result.missing ? Status::success() : ledger.result.status;
	}
	std::vector<uint8_t> bytes;
	const auto read = root_.read(ledger.name, kMaxLedgerFileBytes, bytes, &ledger.info);
	if (!read.ok() && read.status.code != ErrorCode::SizeLimitExceeded) {
		return read.status;
	}
	if (!bytes.empty()) {
		const std::string_view json(reinterpret_cast<const char *>(bytes.data()), bytes.size());
		std::map<std::string, RecoveryLedgerEntry> parsed;
		if (LedgerJsonParser(json).parse(parsed, limits_.max_ledger_entries)) {
			entries_ = std::move(parsed);
			ledger_info_ = ledger.info;
			return Status::success();
		}
	}
	// Only confirmed corrupt or oversized content permits recovery by rediscovery.
	return quarantine_file_locked(root_, ledger, "corrupt_ledger_file");
}

Status RecoveryLedger::check_capacity_locked(std::string *evict) const {
	if (entries_.size() < limits_.max_ledger_entries) {
		return Status::success();
	}
	const RecoveryLedgerEntry *victim = nullptr;
	for (const auto &[id, entry] : entries_) {
		if ((entry.state == RecoveryLedgerState::Acknowledged ||
			 entry.state == RecoveryLedgerState::Quarantined) &&
			(!victim || entry.updated_timestamp_seconds < victim->updated_timestamp_seconds)) {
			victim = &entry;
		}
	}
	if (!victim) {
		return Status::failure(ErrorCode::SizeLimitExceeded, "recovery ledger is full");
	}
	// A terminal record with outstanding cleanup must still suppress replay on restart.
	if (!victim->artifact_filename.empty()) {
		platform::FileInfo info;
		const auto check = artifacts_.inspect(victim->artifact_filename, info);
		if (!check.missing) {
			return check.ok() ? Status::failure(ErrorCode::SizeLimitExceeded,
												"terminal recovery cleanup pending")
							  : check.status;
		}
	}
	if (evict) {
		*evict = victim->recovery_id;
	}
	return Status::success();
}

Status RecoveryLedger::store_entry_locked(const RecoveryLedgerEntry &entry) {
	// Publish additions, terminal eviction and updates together. On a failed sync after the
	// rename, retain the committed state but return the failure before any source cleanup.
	auto next = entries_;
	if (!next.contains(entry.recovery_id)) {
		std::string evict;
		const auto capacity = check_capacity_locked(&evict);
		if (!capacity.ok()) {
			return capacity;
		}
		if (!evict.empty()) {
			next.erase(evict);
		}
	}
	next.insert_or_assign(entry.recovery_id, entry);
	const std::string json = serialize_ledger_json(next);
	if (json.size() > kMaxLedgerFileBytes) {
		return Status::failure(ErrorCode::SizeLimitExceeded, "recovery ledger exceeds byte limit");
	}
	const auto check_snapshot = [this] {
		platform::FileInfo current;
		const auto check = root_.inspect("ledger.json", current);
		if (!check.ok() && !check.missing) {
			return check.status;
		}
		if (ledger_info_ ? (!check.ok() || current != *ledger_info_) : !check.missing) {
			return Status::failure(ErrorCode::PathRejected, "recovery ledger changed since load");
		}
		return Status::success();
	};
	const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(json.data()),
										 json.size());
	platform::FileResult result;
	if (hooks_.atomic_write_override) {
		result.status = check_snapshot();
		if (result.ok()) {
			result.status = hooks_.atomic_write_override(ledger_file_path(), bytes);
		}
	} else {
		auto hooks = hooks_.ledger_write_hooks;
		hooks.before_replace = [&] {
			if (hooks_.ledger_write_hooks.before_replace) {
				auto status = hooks_.ledger_write_hooks.before_replace();
				if (!status.ok()) {
					return status;
				}
			}
			return check_snapshot();
		};
		result = root_.write("ledger.json", bytes, hooks);
	}
	if (result.ok() || result.committed) {
		entries_.swap(next);
		platform::FileInfo current;
		const auto check = root_.inspect("ledger.json", current);
		if (!check.ok()) {
			return check.status;
		}
		ledger_info_ = current;
	}
	return result.status;
}

Status RecoveryLedger::enforce_quarantine_cap_locked(std::size_t incoming_bytes) {
	const auto available = limits_.max_quarantine_bytes - incoming_bytes;
	std::vector<platform::FileEntry> files;
	const auto scan = quarantine_.scan(kMaxDirectoryEntries, files);
	if (!scan.ok()) {
		return scan.status;
	}
	uint64_t total = 0;
	for (const auto &file : files) {
		if (!file.result.ok()) {
			return file.result.status;
		}
		if (!file.info.regular) {
			return Status::failure(ErrorCode::PathRejected, "unsafe quarantine entry");
		}
		if (file.info.size > std::numeric_limits<uint64_t>::max() - total) {
			return Status::failure(ErrorCode::SizeLimitExceeded, "quarantine size overflow");
		}
		total += file.info.size;
	}
	if (total > available) {
		std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
			return a.info.modified_seconds == b.info.modified_seconds
					   ? a.name < b.name
					   : a.info.modified_seconds < b.info.modified_seconds;
		});
		for (const auto &file : files) {
			const auto removed = quarantine_.remove(file.name, file.info);
			if (!removed.ok()) {
				return removed.status;
			}
			total -= file.info.size;
			if (total <= available) {
				break;
			}
		}
	}
	return Status::success();
}

Status RecoveryLedger::quarantine_file_locked(const platform::FileDirectory &source,
											  const platform::FileEntry &file,
											  std::string_view reason) {
	if (!file.info.regular) {
		return Status::failure(ErrorCode::PathRejected, "unsafe quarantine source");
	}
	const auto cap = limits_.max_quarantine_bytes;
	const bool oversized = cap == 0 || file.info.size > cap;
	std::string marker;
	if (oversized) {
		marker = "quarantined_oversized_bytes=" + std::to_string(file.info.size) +
				 " reason=" + std::string(reason) + "\n";
		if (marker.size() > cap) {
			return source.remove(file.name, file.info).status;
		}
	}
	const auto suffix = generate_safe_random_hex(8U);
	if (suffix.empty()) {
		return Status::failure(ErrorCode::Unavailable, "no random quarantine name available");
	}
	const auto name = "q-" + suffix + (oversized ? ".marker" : ".bad");
	platform::FileInfo occupied;
	const auto check = quarantine_.inspect(name, occupied);
	if (!check.missing) {
		return check.ok() ? Status::failure(ErrorCode::IoError, "quarantine name collision")
						  : check.status;
	}
	const auto status = enforce_quarantine_cap_locked(oversized ? marker.size() : file.info.size);
	if (!status.ok()) {
		return status;
	}
	if (!oversized) {
		return source.move(file.name, file.info, quarantine_, name).status;
	}
	const auto written =
		quarantine_.write(name, {reinterpret_cast<const uint8_t *>(marker.data()), marker.size()});
	if (!written.ok()) {
		return written.status;
	}
	return source.remove(file.name, file.info).status;
}

namespace {

platform::FileEntry inspect_file(const platform::FileDirectory &directory, std::string_view name) {
	platform::FileEntry file;
	file.name = name;
	file.result = directory.inspect(name, file.info);
	return file;
}

Status check_identity(const CrashArtifactRecord &artifact, const RecoveryLedgerEntry &entry) {
	if (artifact.frozen_metadata.project_identity != entry.project_identity) {
		return Status::failure(ErrorCode::InvalidProjectId,
							   "staged crash artifact belongs to a foreign project");
	}
	if ((!artifact.recovery_id.empty() && artifact.recovery_id != entry.recovery_id) ||
		(!artifact.frozen_event_id.empty() && artifact.frozen_event_id != entry.frozen_event_id) ||
		artifact.frozen_metadata.session_id != entry.frozen_session_id) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "staged crash artifact identity disagrees with recovery ledger");
	}
	return Status::success();
}

std::pair<Status, CrashArtifactRecord> read_record(const platform::FileDirectory &source,
												   const platform::FileEntry &file,
												   const RecoveryLedgerLimits &limits,
												   std::vector<uint8_t> &bytes) {
	const auto read = source.read(file.name, limits.max_artifact_bytes, bytes, &file.info);
	if (!read.ok()) {
		return {read.status, {}};
	}
	return deserialize_crash_artifact(bytes, limits);
}

bool corrupt(const Status &status) {
	return status.code == ErrorCode::EncodingError || status.code == ErrorCode::SizeLimitExceeded;
}

} // namespace

std::pair<Status, RecoveryLedgerEntry>
RecoveryLedger::discover_locked(const platform::FileDirectory &source,
								const platform::FileEntry &file, std::string_view source_token,
								const CrashArtifactRecord *expected) {
	if (!file.result.ok()) {
		return {file.result.status, {}};
	}
	const bool staged = &source == &artifacts_;
	const auto reject = [&](Status failure,
							const std::string &reason) -> std::pair<Status, RecoveryLedgerEntry> {
		RecoveryLedgerEntry entry;
		if (staged) {
			for (const auto &[id, known] : entries_) {
				if (known.artifact_filename == file.name) {
					entry = known;
					break;
				}
			}
		}
		if (entry.state == RecoveryLedgerState::Acknowledged) {
			return {failure, {}};
		}
		if (entry.recovery_id.empty()) {
			entry.recovery_id = sanitize_identifier("malformed-" + file.name);
			if (entries_.contains(entry.recovery_id)) {
				const auto suffix = generate_safe_random_hex(8U);
				if (suffix.empty()) {
					return {Status::failure(ErrorCode::Unavailable,
											"no random quarantine ID available"),
							{}};
				}
				entry.recovery_id = "quarantined-" + suffix;
				if (entries_.contains(entry.recovery_id)) {
					return {Status::failure(ErrorCode::IoError, "duplicate quarantine ID"), {}};
				}
			}
			if (staged && is_valid_ledger_filename(file.name)) {
				entry.artifact_filename = file.name;
			}
			entry.discovered_timestamp_seconds = now_epoch_seconds();
		}
		if (entry.state != RecoveryLedgerState::Quarantined) {
			entry.state = RecoveryLedgerState::Quarantined;
			entry.active_intent.reset();
			entry.quarantine_reason = reason;
			entry.updated_timestamp_seconds = now_epoch_seconds();
			const auto stored = store_entry_locked(entry);
			if (!stored.ok()) {
				return {stored, {}};
			}
		}
		const auto cleanup = file.info.regular ? quarantine_file_locked(source, file, reason)
											   : source.remove(file.name, file.info).status;
		if (!cleanup.ok()) {
			return {cleanup, {}};
		}
		return {failure, entry};
	};
	if (!file.info.regular) {
		auto status = Status::failure(ErrorCode::PathRejected, "artifact must be a regular file");
		if (!staged || file.info.directory) {
			return {status, {}};
		}
		return reject(status, file.info.symlink ? "symlink_rejected" : "non_regular_file");
	}

	std::vector<uint8_t> bytes;
	auto [status, artifact] = read_record(source, file, limits_, bytes);
	if (!status.ok()) {
		if (!corrupt(status) || expected) {
			return {status, {}};
		}
		return reject(status, file.info.size == 0							? "empty_artifact"
							  : file.info.size > limits_.max_artifact_bytes ? "oversized_artifact"
																			: status.message);
	}

	std::string recovery_id = artifact.recovery_id;
	if (recovery_id.empty()) {
		recovery_id =
			sanitize_identifier(std::string_view(file.name).substr(0, file.name.rfind('.')));
		if (recovery_id.empty()) {
			const auto suffix = generate_safe_random_hex(8U);
			if (suffix.empty()) {
				return {Status::failure(ErrorCode::Unavailable, "no random recovery ID available"),
						{}};
			}
			recovery_id = "rec-" + suffix;
		}
	}
	if (expected) {
		if (expected->frozen_metadata.project_identity !=
			artifact.frozen_metadata.project_identity) {
			return {Status::failure(ErrorCode::InvalidProjectId, "foreign staged artifact"), {}};
		}
		if (expected->recovery_id != recovery_id ||
			expected->frozen_metadata.session_id != artifact.frozen_metadata.session_id ||
			(!expected->frozen_event_id.empty() && !artifact.frozen_event_id.empty() &&
			 expected->frozen_event_id != artifact.frozen_event_id)) {
			return {
				Status::failure(ErrorCode::InvalidArgument, "staged artifact identity collision"),
				{}};
		}
	}
	if (staged) {
		for (const auto &[id, known] : entries_) {
			if (known.artifact_filename == file.name && id != recovery_id &&
				(known.state == RecoveryLedgerState::Discovered ||
				 known.state == RecoveryLedgerState::Accepted)) {
				return {Status::failure(ErrorCode::InvalidArgument,
										"staged name belongs to another pending recovery"),
						{}};
			}
		}
	}

	RecoveryLedgerEntry entry;
	const auto existing = entries_.find(recovery_id);
	if (existing != entries_.end()) {
		entry = existing->second;
		const auto identity = check_identity(artifact, entry);
		if (!identity.ok()) {
			return {identity, {}};
		}
		if (entry.state == RecoveryLedgerState::Acknowledged) {
			const auto removed = source.remove(file.name, file.info);
			return {removed.status, entry};
		}
		if (entry.state == RecoveryLedgerState::Quarantined) {
			const auto moved =
				quarantine_file_locked(source, file, "duplicate_quarantined_recovery_id");
			if (!moved.ok()) {
				return {moved, {}};
			}
			return {
				Status::failure(ErrorCode::FilteredOut, "recovery_id was previously quarantined"),
				entry};
		}
		if (!entry.artifact_filename.empty() && (!staged || entry.artifact_filename != file.name)) {
			platform::FileEntry primary;
			const auto loaded = read_staged_locked(entry, primary);
			if (loaded.first.ok()) {
				// An alternate spelling on a case-insensitive volume may name this same file.
				if (primary.info == file.info) {
					return {Status::success(), entry};
				}
				const auto moved =
					quarantine_file_locked(source, file, "duplicate_recovery_id_artifact");
				return {moved, entry};
			}
			if (!primary.result.missing) {
				return {loaded.first, {}};
			}
		}
	} else {
		if (const auto capacity = check_capacity_locked(); !capacity.ok()) {
			return {capacity, {}};
		}
		entry.recovery_id = recovery_id;
		entry.project_identity = artifact.frozen_metadata.project_identity;
		entry.frozen_event_id = artifact.frozen_event_id;
		if (!is_valid_event_id(entry.frozen_event_id)) {
			auto [generated, id] = generate_event_id(hooks_.random_fill);
			if (!generated.ok()) {
				return {generated, {}};
			}
			entry.frozen_event_id = std::move(id);
		}
		entry.frozen_session_id = artifact.frozen_metadata.session_id;
		entry.discovered_timestamp_seconds = now_epoch_seconds();
	}
	bool copy = !staged || !is_valid_ledger_filename(file.name);
	entry.artifact_filename = copy ? recovery_id + ".crash" : file.name;
	if (!is_valid_ledger_filename(entry.artifact_filename)) {
		return {Status::failure(ErrorCode::PathRejected, "invalid generated artifact name"), {}};
	}
	if (entry.source_token.empty()) {
		entry.source_token = source_token;
	}
	if (copy) {
		const auto target = inspect_file(artifacts_, entry.artifact_filename);
		if (target.result.missing) {
			const auto written = artifacts_.write(entry.artifact_filename, bytes);
			if (!written.ok()) {
				return {written.status, {}};
			}
		} else if (target.result.ok() && target.info == file.info) {
			copy = false;
		} else {
			if (!target.result.ok()) {
				return {target.result.status, {}};
			}
			// An interrupted import may have staged exactly these bytes already.
			std::vector<uint8_t> prior;
			const auto read =
				artifacts_.read(target.name, limits_.max_artifact_bytes, prior, &target.info);
			if (!read.ok() || prior != bytes) {
				return {read.ok()
							? Status::failure(ErrorCode::PathRejected, "staged name collision")
							: read.status,
						{}};
			}
		}
	}
	if (existing == entries_.end() || entry != existing->second) {
		entry.updated_timestamp_seconds = now_epoch_seconds();
		const auto stored = store_entry_locked(entry);
		if (!stored.ok()) {
			return {stored, {}};
		}
	}
	if (copy) {
		const auto removed = source.remove(file.name, file.info);
		if (!removed.ok()) {
			return {removed.status, entry};
		}
	}
	return {Status::success(), entry};
}

RecoveryScanResult RecoveryLedger::initialize() {
	std::lock_guard<std::mutex> lock(mutex_);
	RecoveryScanResult result;
	initialized_ = false;
	entries_.clear();
	ledger_info_.reset();
	result.status = open_locked();
	if (!result.status.ok()) {
		return result;
	}

	std::vector<platform::FileEntry> files;
	for (const auto *directory : {&root_, &artifacts_}) {
		const auto scan = directory->scan(kMaxDirectoryEntries, files);
		if (!scan.ok()) {
			result.status = scan.status;
			return result;
		}
		for (const auto &file : files) {
			if (!file.name.starts_with(".tmp-") || file.name.ends_with(".crash")) {
				continue;
			}
			if (!file.result.ok()) {
				result.status = file.result.status;
				return result;
			}
			const auto cleanup = directory->remove(file.name, file.info);
			if (cleanup.committed) {
				++result.orphan_temp_removed;
			}
			if (!cleanup.ok()) {
				result.status = cleanup.status;
				return result;
			}
		}
	}

	std::set<std::string> previous_ids;
	for (const auto &[id, entry] : entries_) {
		previous_ids.insert(id);
	}
	std::sort(files.begin(), files.end(),
			  [](const auto &a, const auto &b) { return a.name < b.name; });
	for (const auto &file : files) {
		if (file.name.starts_with(".tmp-") && !file.name.ends_with(".crash")) {
			continue;
		}
		const auto [status, entry] = discover_locked(artifacts_, file);
		if (!status.ok()) {
			if (entry.state == RecoveryLedgerState::Quarantined) {
				result.quarantined.push_back(entry);
			} else if (result.status.ok()) {
				result.status = status;
			}
			continue;
		}
		if (entry.state == RecoveryLedgerState::Acknowledged) {
			++result.acknowledged_leftovers_removed;
		} else if (!previous_ids.contains(entry.recovery_id)) {
			previous_ids.insert(entry.recovery_id);
			result.newly_discovered.push_back(entry);
		}
	}
	if (!result.status.ok()) {
		return result;
	}
	const auto snapshot = entries_;
	for (const auto &[id, tracked] : snapshot) {
		if (tracked.state != RecoveryLedgerState::Discovered &&
			tracked.state != RecoveryLedgerState::Accepted) {
			continue;
		}
		auto entry = tracked;
		if (!entry.artifact_filename.empty()) {
			const auto file = inspect_file(artifacts_, entry.artifact_filename);
			if (!file.result.missing) {
				if (!file.result.ok() || !file.info.regular) {
					result.status = file.result.ok() ? Status::failure(ErrorCode::PathRejected,
																	   "unsafe staged artifact")
													 : file.result.status;
					return result;
				}
				continue;
			}
		}
		entry.state = RecoveryLedgerState::Quarantined;
		entry.active_intent.reset();
		entry.quarantine_reason = entry.artifact_filename.empty() ? "missing_artifact_filename"
																  : "missing_staged_artifact_file";
		entry.updated_timestamp_seconds = now_epoch_seconds();
		result.status = store_entry_locked(entry);
		if (!result.status.ok()) {
			return result;
		}
		result.quarantined.push_back(std::move(entry));
	}
	return result;
}

std::pair<Status, RecoveryLedgerEntry>
RecoveryLedger::stage_artifact(const CrashArtifactRecord &artifact, std::string_view source_token) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (!is_safe_source_token(source_token)) {
		return {Status::failure(ErrorCode::InvalidArgument, "invalid source_token"), {}};
	}
	CrashArtifactRecord prepared = artifact;
	if (prepared.recovery_id.empty()) {
		auto [uuid_status, generated_id] = generate_uuid_v4(hooks_.random_fill);
		if (!uuid_status.ok()) {
			return {uuid_status, {}};
		}
		prepared.recovery_id = std::move(generated_id);
	}
	if (!is_safe_recovery_id(prepared.recovery_id)) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"recovery_id contains forbidden characters"),
				{}};
	}
	const auto opened = open_locked();
	if (!opened.ok()) {
		return {opened, {}};
	}
	auto name = prepared.recovery_id + ".crash";
	if (const auto it = entries_.find(prepared.recovery_id); it != entries_.end()) {
		const auto &entry = it->second;
		if (entry.project_identity != prepared.frozen_metadata.project_identity) {
			return {Status::failure(ErrorCode::InvalidProjectId, "foreign recovery_id"), entry};
		}
		if (entry.state == RecoveryLedgerState::Acknowledged ||
			entry.state == RecoveryLedgerState::Quarantined) {
			return {Status::failure(ErrorCode::FilteredOut, "terminal recovery entry"), entry};
		}
		if (!entry.artifact_filename.empty()) {
			name = entry.artifact_filename;
		}
	} else if (const auto capacity = check_capacity_locked(); !capacity.ok()) {
		return {capacity, {}};
	}

	if (!is_valid_ledger_filename(name)) {
		return {Status::failure(ErrorCode::PathRejected, "invalid generated artifact name"), {}};
	}
	auto file = inspect_file(artifacts_, name);
	if (file.result.missing) {
		auto [status, bytes] = serialize_crash_artifact(prepared, limits_);
		if (!status.ok()) {
			return {status, {}};
		}
		const auto written = artifacts_.write(name, bytes);
		if (!written.ok()) {
			return {written.status, {}};
		}
		file = inspect_file(artifacts_, name);
	}
	return discover_locked(artifacts_, file, source_token, &prepared);
}

std::pair<Status, RecoveryLedgerEntry>
RecoveryLedger::discover_artifact_file(const std::filesystem::path &artifact_path) {
	std::lock_guard<std::mutex> lock(mutex_);
	std::string name;
	std::string checked;
	std::error_code ec;
	const auto reject = [] {
		RecoveryLedgerEntry rejected;
		rejected.state = RecoveryLedgerState::Quarantined;
		rejected.quarantine_reason = "path_traversal_rejected";
		return std::pair{
			Status::failure(ErrorCode::PathRejected, "artifact outside recovery storage"),
			rejected};
	};
	if (!platform::path_to_utf8(artifact_path, checked).ok() ||
		!platform::path_to_utf8(artifact_path.filename(), name).ok() ||
		!platform::path_to_utf8(recovery_dir_, checked).ok()) {
		return reject();
	}
	const auto absolute = std::filesystem::absolute(artifact_path, ec).lexically_normal();
	if (ec) {
		return reject();
	}
	const auto root = std::filesystem::absolute(recovery_dir_, ec).lexically_normal();
	if (ec) {
		return reject();
	}
	const auto relative = absolute.lexically_relative(root);
	if (!platform::path_to_utf8(relative, checked).ok() || relative == "." ||
		*relative.begin() == "quarantine" ||
		(name.starts_with(".tmp-") && !name.ends_with(".crash"))) {
		return reject();
	}
	const auto opened = open_locked();
	if (!opened.ok()) {
		return {opened, {}};
	}
	const auto parent = relative.parent_path();
	if (parent == "artifacts") {
		return discover_locked(artifacts_, inspect_file(artifacts_, name));
	}
	if (parent.empty()) {
		const auto file = inspect_file(root_, name);
		if (name == "ledger.json" || (ledger_info_ && file.info == *ledger_info_)) {
			return reject();
		}
		return discover_locked(root_, file);
	}
	platform::FileDirectory source;
	const auto result = source.open_private(absolute.parent_path());
	if (!result.ok()) {
		return {result.status, {}};
	}
	return discover_locked(source, inspect_file(source, name));
}

std::pair<Status, CrashArtifactRecord>
RecoveryLedger::read_staged_locked(const RecoveryLedgerEntry &entry,
								   platform::FileEntry &file) const {
	if (!is_valid_ledger_filename(entry.artifact_filename)) {
		return {Status::failure(ErrorCode::PathRejected, "invalid artifact filename"), {}};
	}
	file = inspect_file(artifacts_, entry.artifact_filename);
	if (!file.result.ok()) {
		return {file.result.status, {}};
	}
	std::vector<uint8_t> bytes;
	auto [status, artifact] = read_record(artifacts_, file, limits_, bytes);
	if (status.ok()) {
		status = check_identity(artifact, entry);
	}
	if (!status.ok()) {
		return {status, {}};
	}
	return {Status::success(), std::move(artifact)};
}

std::pair<Status, CrashArtifactRecord>
RecoveryLedger::load_and_validate_entry_artifact_locked(const RecoveryLedgerEntry &entry) {
	platform::FileEntry file;
	auto [status, artifact] = read_staged_locked(entry, file);
	if (!status.ok()) {
		if (file.result.missing || corrupt(status)) {
			auto invalid = entry;
			invalid.state = RecoveryLedgerState::Quarantined;
			invalid.active_intent.reset();
			invalid.quarantine_reason =
				file.result.missing ? "missing_staged_artifact_file" : status.message;
			invalid.updated_timestamp_seconds = now_epoch_seconds();
			auto stored = store_entry_locked(invalid);
			if (stored.ok() && !file.result.missing) {
				stored = quarantine_file_locked(artifacts_, file, invalid.quarantine_reason);
			}
			if (!stored.ok()) {
				return {stored, {}};
			}
		}
		return {status, {}};
	}
	artifact.recovery_id = entry.recovery_id;
	artifact.frozen_event_id = entry.frozen_event_id;
	artifact.frozen_metadata.session_id = entry.frozen_session_id;
	return {Status::success(), std::move(artifact)};
}

RecoveryDeliveryPreparation RecoveryLedger::begin_delivery_intent(std::string_view recovery_id,
																  const ObserveConfig &config) {
	std::lock_guard<std::mutex> lock(mutex_);
	RecoveryDeliveryPreparation result;
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		result.status = Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
		return result;
	}

	auto entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		result.status =
			Status::failure(ErrorCode::FilteredOut, "recovery_id has already been acknowledged");
		return result;
	}
	if (entry.state == RecoveryLedgerState::Quarantined) {
		result.status = Status::failure(ErrorCode::FilteredOut, "recovery_id is quarantined");
		return result;
	}

	const std::string expected_project =
		compute_project_identity(config.endpoint, config.project_id);
	if (!entry.project_identity.empty() && !expected_project.empty() &&
		entry.project_identity != expected_project) {
		result.status = Status::failure(ErrorCode::InvalidProjectId,
										"recovery entry belongs to a foreign project");
		return result;
	}

	auto [load_status, artifact] = load_and_validate_entry_artifact_locked(entry);
	if (!load_status.ok()) {
		result.status = load_status;
		return result;
	}

	if (!artifact.frozen_metadata.project_identity.empty() && !expected_project.empty() &&
		artifact.frozen_metadata.project_identity != expected_project) {
		result.status = Status::failure(ErrorCode::InvalidProjectId,
										"staged crash artifact belongs to a foreign project");
		return result;
	}

	const bool has_tracked_session = is_valid_uuid(entry.frozen_session_id);
	const bool include_crashed_session =
		artifact.fatal && has_tracked_session && !entry.crashed_session_emitted;

	const double now = now_epoch_seconds();
	RecoveryDeliveryIntent intent;
	intent.event_id = entry.frozen_event_id;
	intent.session_id = include_crashed_session ? entry.frozen_session_id : std::string{};
	intent.includes_crashed_session = include_crashed_session;
	intent.spool_committed = false;
	intent.created_timestamp_seconds = now;

	// Persist the uncommitted delivery intent WITHOUT marking crashed_session_emitted = true yet
	// so process death, queue rejection, or pre-commit spool failure keeps session recovery intact.
	entry.active_intent = intent;
	entry.updated_timestamp_seconds = now;
	const Status persist_status = store_entry_locked(entry);
	if (!persist_status.ok()) {
		result.status = persist_status;
		return result;
	}

	result.status = Status::success();
	result.intent = std::move(intent);
	result.batch = build_recovery_batch(artifact, config, include_crashed_session);
	return result;
}

Status RecoveryLedger::commit_delivery_intent(std::string_view recovery_id,
											  std::string_view spool_filename,
											  bool includes_crashed_session) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (!is_valid_ledger_filename(spool_filename)) {
		return Status::failure(ErrorCode::PathRejected,
							   "invalid spool filename in delivery intent");
	}
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	auto entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		return Status::failure(ErrorCode::FilteredOut, "recovery_id has already been acknowledged");
	}
	if (entry.state == RecoveryLedgerState::Quarantined) {
		return Status::failure(ErrorCode::FilteredOut, "recovery_id is quarantined");
	}

	const double now = now_epoch_seconds();
	const bool tracked_session = is_valid_uuid(entry.frozen_session_id);
	const bool effective_session = includes_crashed_session && tracked_session;

	RecoveryDeliveryIntent committed = entry.active_intent.value_or(RecoveryDeliveryIntent{});
	committed.spool_filename = std::string(spool_filename);
	committed.event_id = entry.frozen_event_id;
	committed.session_id = effective_session ? entry.frozen_session_id : std::string{};
	committed.includes_crashed_session = effective_session;
	committed.spool_committed = true;
	if (committed.created_timestamp_seconds <= 0.0) {
		committed.created_timestamp_seconds = now;
	}

	entry.state = RecoveryLedgerState::Accepted;
	entry.attempt_count += 1U;
	if (effective_session) {
		entry.crashed_session_emitted = true;
	}
	entry.active_intent = std::move(committed);
	entry.updated_timestamp_seconds = now;

	return store_entry_locked(entry);
}

Status RecoveryLedger::reconcile_spooled_intent(std::string_view recovery_id,
												std::string_view expected_project_identity,
												std::string_view spool_filename,
												std::string_view event_id,
												bool includes_crashed_session) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (!is_valid_ledger_filename(spool_filename)) {
		return Status::failure(ErrorCode::PathRejected, "invalid spool filename");
	}
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}

	auto entry = it->second;
	if (!entry.project_identity.empty() && !expected_project_identity.empty() &&
		entry.project_identity != expected_project_identity) {
		return Status::failure(ErrorCode::InvalidProjectId,
							   "spooled recovery entry belongs to a foreign project");
	}
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		return Status::failure(ErrorCode::FilteredOut, "recovery_id has already been acknowledged");
	}
	if (entry.state == RecoveryLedgerState::Quarantined) {
		return Status::failure(ErrorCode::FilteredOut, "recovery_id is quarantined");
	}
	if (!event_id.empty() && event_id != entry.frozen_event_id) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "spooled recovery event_id disagrees with ledger entry");
	}

	const bool tracked_session = is_valid_uuid(entry.frozen_session_id);
	const bool effective_session = includes_crashed_session && tracked_session;
	const bool already_reconciled = entry.state == RecoveryLedgerState::Accepted &&
									entry.active_intent.has_value() &&
									entry.active_intent->spool_committed &&
									entry.active_intent->spool_filename == spool_filename &&
									(!effective_session || entry.crashed_session_emitted);
	if (already_reconciled) {
		return Status::success();
	}

	const double now = now_epoch_seconds();
	RecoveryDeliveryIntent reconciled = entry.active_intent.value_or(RecoveryDeliveryIntent{});
	reconciled.spool_filename = std::string(spool_filename);
	reconciled.event_id = entry.frozen_event_id;
	reconciled.session_id = effective_session ? entry.frozen_session_id : std::string{};
	reconciled.includes_crashed_session = effective_session;
	reconciled.spool_committed = true;
	if (reconciled.created_timestamp_seconds <= 0.0) {
		reconciled.created_timestamp_seconds = now;
	}

	entry.state = RecoveryLedgerState::Accepted;
	if (entry.attempt_count == 0U) {
		entry.attempt_count = 1U;
	}
	if (effective_session) {
		entry.crashed_session_emitted = true;
	}
	entry.active_intent = std::move(reconciled);
	entry.updated_timestamp_seconds = now;

	return store_entry_locked(entry);
}

Status RecoveryLedger::abort_uncommitted_intent(std::string_view recovery_id) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	auto entry = it->second;
	if (!entry.active_intent.has_value() || entry.active_intent->spool_committed) {
		return Status::success();
	}
	entry.active_intent.reset();
	entry.updated_timestamp_seconds = now_epoch_seconds();
	return store_entry_locked(entry);
}

Status RecoveryLedger::clear_committed_intent_for_retry(std::string_view recovery_id,
														std::string_view spool_filename) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	auto entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged ||
		entry.state == RecoveryLedgerState::Quarantined || !entry.active_intent.has_value()) {
		return Status::success();
	}
	if (!spool_filename.empty() && !entry.active_intent->spool_filename.empty() &&
		entry.active_intent->spool_filename != spool_filename) {
		return Status::success();
	}
	entry.active_intent.reset();
	entry.updated_timestamp_seconds = now_epoch_seconds();
	return store_entry_locked(entry);
}

Status RecoveryLedger::mark_session_transmitted(std::string_view recovery_id,
												std::string_view expected_project_identity) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	auto entry = it->second;
	if (!entry.project_identity.empty() && !expected_project_identity.empty() &&
		entry.project_identity != expected_project_identity) {
		return Status::failure(ErrorCode::InvalidProjectId,
							   "recovery entry belongs to a foreign project");
	}
	if (entry.state == RecoveryLedgerState::Acknowledged ||
		entry.state == RecoveryLedgerState::Quarantined) {
		return Status::success();
	}
	const bool intent_already_marked =
		!entry.active_intent.has_value() || entry.active_intent->session_transmitted;
	if (entry.crashed_session_emitted && intent_already_marked) {
		return Status::success();
	}

	entry.crashed_session_emitted = true;
	if (entry.active_intent.has_value()) {
		entry.active_intent->session_transmitted = true;
	}
	entry.updated_timestamp_seconds = now_epoch_seconds();

	return store_entry_locked(entry);
}

std::pair<Status, TelemetryBatch>
RecoveryLedger::prepare_recovery_batch(std::string_view recovery_id, const ObserveConfig &config) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return {Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id"), {}};
	}

	auto entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		return {
			Status::failure(ErrorCode::FilteredOut, "recovery_id has already been acknowledged"),
			{}};
	}
	if (entry.state == RecoveryLedgerState::Quarantined) {
		return {Status::failure(ErrorCode::FilteredOut, "recovery_id is quarantined"), {}};
	}

	const std::string expected_project =
		compute_project_identity(config.endpoint, config.project_id);
	if (!entry.project_identity.empty() && !expected_project.empty() &&
		entry.project_identity != expected_project) {
		return {Status::failure(ErrorCode::InvalidProjectId,
								"recovery entry belongs to a foreign project"),
				{}};
	}

	auto [load_status, artifact] = load_and_validate_entry_artifact_locked(entry);
	if (!load_status.ok()) {
		return {load_status, {}};
	}
	if (!artifact.frozen_metadata.project_identity.empty() && !expected_project.empty() &&
		artifact.frozen_metadata.project_identity != expected_project) {
		return {Status::failure(ErrorCode::InvalidProjectId,
								"staged crash artifact belongs to a foreign project"),
				{}};
	}

	const bool include_crashed_session =
		artifact.fatal && is_valid_uuid(entry.frozen_session_id) && !entry.crashed_session_emitted;

	entry.state = RecoveryLedgerState::Accepted;
	entry.attempt_count += 1U;
	if (include_crashed_session) {
		entry.crashed_session_emitted = true;
	}
	entry.updated_timestamp_seconds = now_epoch_seconds();

	const Status persist_status = store_entry_locked(entry);
	if (!persist_status.ok()) {
		return {persist_status, {}};
	}

	TelemetryBatch batch = build_recovery_batch(artifact, config, include_crashed_session);
	return {Status::success(), std::move(batch)};
}

Status RecoveryLedger::mark_acknowledged(std::string_view recovery_id,
										 std::string_view expected_project_identity) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	auto entry = it->second;
	if (!entry.project_identity.empty() && !expected_project_identity.empty() &&
		entry.project_identity != expected_project_identity) {
		return Status::failure(ErrorCode::InvalidProjectId,
							   "recovery entry belongs to a foreign project");
	}
	if (entry.state == RecoveryLedgerState::Quarantined) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "quarantined recovery entry cannot be acknowledged");
	}
	platform::FileEntry file;
	const auto loaded = read_staged_locked(entry, file);
	if (!loaded.first.ok() && !file.result.missing) {
		return loaded.first;
	}
	if (entry.state != RecoveryLedgerState::Acknowledged) {
		entry.state = RecoveryLedgerState::Acknowledged;
		entry.active_intent.reset();
		entry.updated_timestamp_seconds = now_epoch_seconds();
		const auto stored = store_entry_locked(entry);
		if (!stored.ok()) {
			return stored;
		}
	}
	// The persisted acknowledgement authorizes removing only this checked artifact.
	return file.result.missing ? Status::success() : artifacts_.remove(file.name, file.info).status;
}

Status RecoveryLedger::quarantine_entry(std::string_view recovery_id, std::string_view reason) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	auto entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "acknowledged recovery entry cannot be quarantined");
	}
	if (entry.state == RecoveryLedgerState::Quarantined && entry.artifact_filename.empty()) {
		return Status::success();
	}
	platform::FileEntry file;
	const auto loaded = read_staged_locked(entry, file);
	if (!loaded.first.ok() && !file.result.missing && !corrupt(loaded.first)) {
		return loaded.first;
	}
	if (entry.state != RecoveryLedgerState::Quarantined) {
		entry.state = RecoveryLedgerState::Quarantined;
		entry.active_intent.reset();
		entry.quarantine_reason = std::string(reason);
		entry.updated_timestamp_seconds = now_epoch_seconds();
		const auto stored = store_entry_locked(entry);
		if (!stored.ok()) {
			return stored;
		}
	}
	return file.result.missing ? Status::success()
							   : quarantine_file_locked(artifacts_, file, entry.quarantine_reason);
}

std::vector<RecoveryLedgerEntry> RecoveryLedger::list_pending() const {
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<RecoveryLedgerEntry> pending;
	for (const auto &[id, entry] : entries_) {
		(void)id;
		if (entry.state == RecoveryLedgerState::Discovered ||
			entry.state == RecoveryLedgerState::Accepted) {
			pending.push_back(entry);
		}
	}
	std::sort(pending.begin(), pending.end(), entry_order_less);
	return pending;
}

std::vector<RecoveryLedgerEntry> RecoveryLedger::list_all() const {
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<RecoveryLedgerEntry> all;
	all.reserve(entries_.size());
	for (const auto &[id, entry] : entries_) {
		(void)id;
		all.push_back(entry);
	}
	std::sort(all.begin(), all.end(), entry_order_less);
	return all;
}

std::optional<RecoveryLedgerEntry> RecoveryLedger::find_entry(std::string_view recovery_id) const {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return std::nullopt;
	}
	return it->second;
}

std::pair<Status, CrashArtifactRecord>
RecoveryLedger::load_artifact(std::string_view recovery_id) const {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return {Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id"), {}};
	}
	platform::FileEntry file;
	return read_staged_locked(it->second, file);
}

} // namespace observe::core
