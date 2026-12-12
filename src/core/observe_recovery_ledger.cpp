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
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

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

[[nodiscard]] bool sync_directory(const std::filesystem::path &dir) noexcept {
	const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	bool synced = false;
#if defined(__APPLE__)
	if (::fcntl(fd, F_FULLFSYNC) == 0) {
		synced = true;
	} else if (errno == ENOTSUP || errno == EINVAL || errno == ENOTTY) {
		synced = (::fsync(fd) == 0);
	}
#else
	synced = (::fsync(fd) == 0);
#endif
	::close(fd);
	return synced;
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

[[nodiscard]] bool is_valid_ledger_filename(std::string_view filename) noexcept {
	if (filename.empty() || filename == "." || filename == "..") {
		return false;
	}
	if (filename.find('/') != std::string_view::npos ||
		filename.find('\\') != std::string_view::npos ||
		filename.find('\0') != std::string_view::npos ||
		filename.find("..") != std::string_view::npos) {
		return false;
	}
	return true;
}

[[nodiscard]] bool has_parent_traversal(const std::filesystem::path &path) {
	for (const auto &part : path) {
		if (part == "..") {
			return true;
		}
	}
	return false;
}

[[nodiscard]] Status read_regular_file_bounded(const std::filesystem::path &path,
											   std::size_t max_bytes,
											   std::vector<uint8_t> &bytes_out) {
	bytes_out.clear();
	const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ELOOP) {
			return Status::failure(ErrorCode::PathRejected, "artifact path is a symbolic link");
		}
		return Status::failure(ErrorCode::IoError, "failed to open artifact file");
	}

	struct stat st = {};
	if (::fstat(fd, &st) != 0) {
		::close(fd);
		return Status::failure(ErrorCode::IoError, "failed to stat opened artifact file");
	}
	if (!S_ISREG(st.st_mode)) {
		::close(fd);
		return Status::failure(ErrorCode::PathRejected, "artifact path is not a regular file");
	}
	if (st.st_size < 0) {
		::close(fd);
		return Status::failure(ErrorCode::IoError, "artifact file has invalid size");
	}
	const std::size_t expected_size = static_cast<std::size_t>(st.st_size);
	if (expected_size == 0U) {
		::close(fd);
		return Status::failure(ErrorCode::EncodingError, "artifact file is empty");
	}
	if (expected_size > max_bytes) {
		::close(fd);
		return Status::failure(ErrorCode::SizeLimitExceeded,
							   "artifact file exceeds maximum allowed byte limit");
	}

	bytes_out.reserve(expected_size);
	std::array<uint8_t, 8192> chunk{};
	while (true) {
		const ssize_t count = ::read(fd, chunk.data(), chunk.size());
		if (count > 0) {
			const std::size_t read_bytes = static_cast<std::size_t>(count);
			if (read_bytes > max_bytes - bytes_out.size()) {
				::close(fd);
				bytes_out.clear();
				return Status::failure(ErrorCode::SizeLimitExceeded,
									   "artifact file grew past maximum allowed byte limit");
			}
			bytes_out.insert(bytes_out.end(), chunk.begin(),
							 chunk.begin() + static_cast<std::ptrdiff_t>(read_bytes));
			continue;
		}
		if (count == 0) {
			break;
		}
		if (errno == EINTR) {
			continue;
		}
		::close(fd);
		bytes_out.clear();
		return Status::failure(ErrorCode::IoError, "failed while reading artifact file");
	}
	::close(fd);
	return Status::success();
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
		return "0000000000000000";
	}
	std::string out;
	out.reserve(byte_count * 2U);
	for (const uint8_t b : bytes) {
		out.push_back(kHex[(b >> 4U) & 0x0FU]);
		out.push_back(kHex[b & 0x0FU]);
	}
	return out;
}

Status RecoveryLedger::ensure_directories_locked() const {
	if (recovery_dir_.empty()) {
		return Status::failure(ErrorCode::InvalidConfiguration,
							   "recovery directory must not be empty");
	}
	std::error_code ec;
	std::filesystem::create_directories(recovery_dir_, ec);
	if (ec) {
		return Status::failure(ErrorCode::IoError, "failed to create recovery directory");
	}
	::chmod(recovery_dir_.c_str(), 0700);

	const std::filesystem::path artifacts_dir = artifacts_directory();
	std::filesystem::create_directories(artifacts_dir, ec);
	if (ec) {
		return Status::failure(ErrorCode::IoError, "failed to create recovery artifacts directory");
	}
	::chmod(artifacts_dir.c_str(), 0700);

	const std::filesystem::path quarantine_dir = quarantine_directory();
	std::filesystem::create_directories(quarantine_dir, ec);
	if (ec) {
		return Status::failure(ErrorCode::IoError,
							   "failed to create recovery quarantine directory");
	}
	::chmod(quarantine_dir.c_str(), 0700);

	return Status::success();
}

Status RecoveryLedger::load_ledger_locked() {
	entries_.clear();
	const std::filesystem::path ledger_path = ledger_file_path();

	struct stat st = {};
	if (::lstat(ledger_path.c_str(), &st) != 0) {
		if (errno == ENOENT) {
			return Status::success();
		}
		return Status::failure(ErrorCode::IoError, "failed to stat recovery ledger file");
	}

	if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
		::unlink(ledger_path.c_str());
		(void)sync_directory(recovery_dir_);
		return Status::success();
	}

	std::filesystem::path canonical_ledger;
	const Status contain_status =
		platform::validate_contained_path(ledger_path, {recovery_dir_}, canonical_ledger);
	if (!contain_status.ok()) {
		::unlink(ledger_path.c_str());
		(void)sync_directory(recovery_dir_);
		return Status::success();
	}

	std::vector<uint8_t> raw_bytes;
	const Status read_status =
		read_regular_file_bounded(canonical_ledger, kMaxLedgerFileBytes, raw_bytes);
	if (!read_status.ok()) {
		const std::size_t file_size = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0U;
		quarantine_regular_file_locked(canonical_ledger, file_size, "corrupt_ledger_file");
		return Status::success();
	}

	const std::string_view text(reinterpret_cast<const char *>(raw_bytes.data()), raw_bytes.size());
	LedgerJsonParser parser(text);
	std::map<std::string, RecoveryLedgerEntry> parsed;
	if (!parser.parse(parsed, limits_.max_ledger_entries)) {
		quarantine_regular_file_locked(canonical_ledger, raw_bytes.size(), "malformed_ledger_json");
		return Status::success();
	}

	entries_ = std::move(parsed);
	return Status::success();
}

void RecoveryLedger::prune_terminal_entries_locked() {
	while (entries_.size() > limits_.max_ledger_entries) {
		auto victim = entries_.end();
		for (auto it = entries_.begin(); it != entries_.end(); ++it) {
			if (it->second.state != RecoveryLedgerState::Acknowledged &&
				it->second.state != RecoveryLedgerState::Quarantined) {
				continue;
			}
			if (victim == entries_.end() ||
				it->second.updated_timestamp_seconds < victim->second.updated_timestamp_seconds) {
				victim = it;
			}
		}
		if (victim == entries_.end()) {
			break;
		}
		entries_.erase(victim);
	}
}

Status RecoveryLedger::persist_ledger_locked() const {
	const std::string json = serialize_ledger_json(entries_);
	const std::span<const uint8_t> span(reinterpret_cast<const uint8_t *>(json.data()),
										json.size());
	if (hooks_.atomic_write_override) {
		return hooks_.atomic_write_override(ledger_file_path(), span);
	}
	return platform::atomic_write_file(ledger_file_path(), span);
}

void RecoveryLedger::enforce_quarantine_cap_locked(std::size_t incoming_bytes) {
	const std::size_t cap = limits_.max_quarantine_bytes;
	if (cap == 0U) {
		return;
	}

	const std::filesystem::path qdir = quarantine_directory();
	DIR *dir = ::opendir(qdir.c_str());
	if (dir == nullptr) {
		return;
	}

	struct QuarantineFile {
		std::filesystem::path path;
		std::size_t size = 0U;
		std::time_t mtime = 0;
	};
	std::vector<QuarantineFile> files;
	std::size_t total_size = 0U;

	while (struct dirent *ent = ::readdir(dir)) {
		const std::string_view name(ent->d_name);
		if (name == "." || name == "..") {
			continue;
		}
		const std::filesystem::path full = qdir / std::string(name);
		struct stat st = {};
		if (::lstat(full.c_str(), &st) != 0) {
			continue;
		}
		if (!S_ISREG(st.st_mode)) {
			::unlink(full.c_str());
			continue;
		}
		const std::size_t sz = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0U;
		total_size += sz;
		files.push_back(QuarantineFile{.path = full, .size = sz, .mtime = st.st_mtime});
	}
	::closedir(dir);

	if (total_size + incoming_bytes <= cap) {
		return;
	}

	std::sort(files.begin(), files.end(), [](const QuarantineFile &a, const QuarantineFile &b) {
		if (a.mtime != b.mtime) {
			return a.mtime < b.mtime;
		}
		return a.path < b.path;
	});

	for (const QuarantineFile &file : files) {
		if (total_size + incoming_bytes <= cap) {
			break;
		}
		::unlink(file.path.c_str());
		total_size = total_size >= file.size ? total_size - file.size : 0U;
	}
}

void RecoveryLedger::quarantine_regular_file_locked(const std::filesystem::path &source_path,
													std::size_t file_size,
													std::string_view reason) {
	const std::filesystem::path qdir = quarantine_directory();
	std::error_code ec;
	std::filesystem::create_directories(qdir, ec);
	if (ec) {
		::unlink(source_path.c_str());
		return;
	}
	::chmod(qdir.c_str(), 0700);

	const std::string suffix = generate_safe_random_hex(8U);

	if (limits_.max_quarantine_bytes == 0U || file_size > limits_.max_quarantine_bytes) {
		// Oversized entry cannot fit inside the bounded quarantine cap; remove source and leave
		// a bounded diagnostic tombstone marker when the cap permits.
		::unlink(source_path.c_str());
		(void)sync_directory(source_path.parent_path());

		const std::string marker = "quarantined_oversized_bytes=" + std::to_string(file_size) +
								   " reason=" + std::string(reason) + "\n";
		if (marker.size() <= limits_.max_quarantine_bytes) {
			enforce_quarantine_cap_locked(marker.size());
			const std::filesystem::path marker_path = qdir / ("q-" + suffix + ".marker");
			const std::span<const uint8_t> marker_span(
				reinterpret_cast<const uint8_t *>(marker.data()), marker.size());
			(void)platform::atomic_write_file(marker_path, marker_span);
		}
		return;
	}

	enforce_quarantine_cap_locked(file_size);

	const std::filesystem::path dest = qdir / ("q-" + suffix + ".bad");
	if (::rename(source_path.c_str(), dest.c_str()) != 0) {
		::unlink(source_path.c_str());
		return;
	}
	(void)sync_directory(qdir);
	(void)sync_directory(source_path.parent_path());
}

void RecoveryLedger::record_quarantined_entry_locked(const std::string &recovery_id,
													 const std::string &artifact_filename,
													 const std::string &reason,
													 RecoveryLedgerEntry *entry_out) {
	const double now = now_epoch_seconds();
	std::string safe_id = sanitize_identifier(recovery_id);
	if (safe_id.empty()) {
		safe_id = "quarantined-" + generate_safe_random_hex(8U);
	}
	if (entries_.find(safe_id) != entries_.end()) {
		safe_id = safe_id.substr(0U, std::min<std::size_t>(safe_id.size(), 96U)) + "-" +
				  generate_safe_random_hex(6U);
	}

	RecoveryLedgerEntry entry;
	entry.recovery_id = safe_id;
	entry.state = RecoveryLedgerState::Quarantined;
	entry.crashed_session_emitted = false;
	entry.attempt_count = 0U;
	entry.discovered_timestamp_seconds = now;
	entry.updated_timestamp_seconds = now;
	entry.artifact_filename =
		is_valid_ledger_filename(artifact_filename) ? artifact_filename : std::string{};
	entry.quarantine_reason = reason;

	entries_.insert_or_assign(entry.recovery_id, entry);
	prune_terminal_entries_locked();
	(void)persist_ledger_locked();
	if (entry_out != nullptr) {
		*entry_out = entry;
	}
}

Status RecoveryLedger::remove_staged_artifact_locked(const std::string &artifact_filename) const {
	if (artifact_filename.empty()) {
		return Status::success();
	}
	if (!is_valid_ledger_filename(artifact_filename)) {
		return Status::failure(ErrorCode::PathRejected, "invalid artifact filename in ledger");
	}
	const std::filesystem::path target = artifacts_directory() / artifact_filename;
	if (::unlink(target.c_str()) != 0 && errno != ENOENT) {
		return Status::failure(ErrorCode::IoError, "failed to remove acknowledged crash artifact");
	}
	(void)sync_directory(artifacts_directory());
	return Status::success();
}

std::pair<Status, RecoveryLedgerEntry>
RecoveryLedger::discover_path_locked(const std::filesystem::path &artifact_path,
									 bool allow_outside_quarantine, std::string_view source_token) {
	const std::string raw_basename = artifact_path.filename().string();

	if (artifact_path.empty() || has_parent_traversal(artifact_path)) {
		RecoveryLedgerEntry q_entry;
		if (allow_outside_quarantine) {
			record_quarantined_entry_locked("path-traversal-" + generate_safe_random_hex(6U), {},
											"path_traversal_rejected", &q_entry);
		}
		return {Status::failure(ErrorCode::PathRejected,
								"crash artifact path contains forbidden traversal"),
				q_entry};
	}

	struct stat raw_stat = {};
	if (::lstat(artifact_path.c_str(), &raw_stat) != 0) {
		return {Status::failure(ErrorCode::PathRejected, "crash artifact path does not exist"), {}};
	}

	// Check whether raw parent directory is inside our approved directories before unlinking
	// any symlink or non-regular entry.
	std::error_code parent_ec;
	const std::filesystem::path canonical_parent =
		std::filesystem::canonical(artifact_path.parent_path(), parent_ec);
	const std::filesystem::path canonical_artifacts =
		std::filesystem::canonical(artifacts_directory(), parent_ec);
	const bool inside_artifacts = !parent_ec && !canonical_parent.empty() &&
								  !canonical_artifacts.empty() &&
								  canonical_parent == canonical_artifacts;

	if (S_ISLNK(raw_stat.st_mode)) {
		if (inside_artifacts) {
			::unlink(artifact_path.c_str());
			(void)sync_directory(artifacts_directory());
		}
		RecoveryLedgerEntry q_entry;
		record_quarantined_entry_locked("symlink-" + raw_basename, {}, "symlink_rejected",
										&q_entry);
		return {Status::failure(ErrorCode::PathRejected,
								"crash artifact path must not be a symbolic link"),
				q_entry};
	}

	if (!S_ISREG(raw_stat.st_mode)) {
		if (inside_artifacts && !S_ISDIR(raw_stat.st_mode)) {
			::unlink(artifact_path.c_str());
			(void)sync_directory(artifacts_directory());
		}
		RecoveryLedgerEntry q_entry;
		record_quarantined_entry_locked("nonregular-" + raw_basename, {}, "non_regular_file",
										&q_entry);
		return {
			Status::failure(ErrorCode::PathRejected, "crash artifact path must be a regular file"),
			q_entry};
	}

	std::filesystem::path canonical_path;
	const Status contain_status = platform::validate_contained_path(
		artifact_path, {artifacts_directory(), recovery_dir_}, canonical_path);
	if (!contain_status.ok()) {
		RecoveryLedgerEntry q_entry;
		if (allow_outside_quarantine) {
			record_quarantined_entry_locked("outside-root-" + generate_safe_random_hex(6U), {},
											"path_outside_recovery_root", &q_entry);
		}
		return {contain_status, q_entry};
	}

	const std::size_t file_size =
		raw_stat.st_size > 0 ? static_cast<std::size_t>(raw_stat.st_size) : 0U;
	if (file_size == 0U || file_size > limits_.max_artifact_bytes) {
		const std::string reason = (file_size == 0U) ? "empty_artifact" : "oversized_artifact";
		quarantine_regular_file_locked(canonical_path, file_size, reason);
		RecoveryLedgerEntry q_entry;
		record_quarantined_entry_locked("badsize-" + raw_basename, {}, reason, &q_entry);
		return {Status::failure(file_size == 0U ? ErrorCode::EncodingError
												: ErrorCode::SizeLimitExceeded,
								file_size == 0U ? "crash artifact is empty"
												: "crash artifact exceeds maximum byte limit"),
				q_entry};
	}

	std::vector<uint8_t> raw_bytes;
	const Status read_status =
		read_regular_file_bounded(canonical_path, limits_.max_artifact_bytes, raw_bytes);
	if (!read_status.ok()) {
		quarantine_regular_file_locked(canonical_path, file_size, "unreadable_artifact");
		RecoveryLedgerEntry q_entry;
		record_quarantined_entry_locked("unreadable-" + raw_basename, {}, "unreadable_artifact",
										&q_entry);
		return {read_status, q_entry};
	}

	auto [decode_status, artifact] = deserialize_crash_artifact(raw_bytes, limits_);
	if (!decode_status.ok()) {
		quarantine_regular_file_locked(canonical_path, raw_bytes.size(), decode_status.message);
		RecoveryLedgerEntry q_entry;
		record_quarantined_entry_locked("malformed-" + raw_basename, {}, decode_status.message,
										&q_entry);
		return {decode_status, q_entry};
	}

	std::string recovery_id = artifact.recovery_id;
	if (recovery_id.empty()) {
		recovery_id = sanitize_identifier(canonical_path.stem().string());
	}
	if (!is_safe_recovery_id(recovery_id)) {
		recovery_id = "rec-" + generate_safe_random_hex(8U);
	}

	const std::string artifact_filename = canonical_path.filename().string();

	// Reconcile against any existing ledger entry for this recovery_id.
	auto existing_it = entries_.find(recovery_id);
	if (existing_it != entries_.end()) {
		const RecoveryLedgerEntry &existing = existing_it->second;
		if (!existing.project_identity.empty() &&
			!artifact.frozen_metadata.project_identity.empty() &&
			existing.project_identity != artifact.frozen_metadata.project_identity) {
			return {Status::failure(ErrorCode::InvalidProjectId,
									"recovery_id collides with a foreign project identity"),
					existing};
		}
		if (existing.state == RecoveryLedgerState::Acknowledged) {
			::unlink(canonical_path.c_str());
			(void)sync_directory(canonical_path.parent_path());
			return {Status::success(), existing};
		}
		if (existing.state == RecoveryLedgerState::Quarantined) {
			quarantine_regular_file_locked(canonical_path, raw_bytes.size(),
										   "duplicate_quarantined_recovery_id");
			return {
				Status::failure(ErrorCode::FilteredOut, "recovery_id was previously quarantined"),
				existing};
		}
		// Existing Discovered or Accepted entry: preserve frozen IDs and session emission flag.
		bool dirty = false;
		if (!source_token.empty() && is_safe_source_token(source_token) &&
			existing_it->second.source_token.empty()) {
			existing_it->second.source_token = std::string(source_token);
			dirty = true;
		}
		if (!existing.artifact_filename.empty() &&
			existing.artifact_filename != artifact_filename) {
			const std::filesystem::path existing_path =
				artifacts_directory() / existing.artifact_filename;
			struct stat existing_stat = {};
			if (::lstat(existing_path.c_str(), &existing_stat) == 0 &&
				S_ISREG(existing_stat.st_mode)) {
				quarantine_regular_file_locked(canonical_path, raw_bytes.size(),
											   "duplicate_recovery_id_artifact");
			} else {
				existing_it->second.artifact_filename = artifact_filename;
				dirty = true;
			}
		}
		if (dirty) {
			existing_it->second.updated_timestamp_seconds = now_epoch_seconds();
			(void)persist_ledger_locked();
		}
		return {Status::success(), existing_it->second};
	}

	// Ensure staged file lives under artifacts_directory() with a canonical safe filename.
	std::string canonical_filename = artifact_filename;
	if (!inside_artifacts || !is_valid_ledger_filename(canonical_filename)) {
		canonical_filename = recovery_id + ".crash";
		const std::filesystem::path dest_path = artifacts_directory() / canonical_filename;
		const Status copy_status = platform::atomic_write_file(dest_path, raw_bytes);
		if (!copy_status.ok()) {
			return {copy_status, {}};
		}
		if (canonical_path != dest_path) {
			::unlink(canonical_path.c_str());
			(void)sync_directory(canonical_path.parent_path());
		}
	}

	// Freeze event_id on discovery so retries/relaunches always reuse it.
	// Preserve frozen session_id only when an active tracked session existed; never invent one.
	std::string frozen_event_id = artifact.frozen_event_id;
	if (!is_valid_event_id(frozen_event_id)) {
		auto [id_status, generated_id] = generate_event_id(hooks_.random_fill);
		if (!id_status.ok()) {
			return {id_status, {}};
		}
		frozen_event_id = std::move(generated_id);
	}

	std::string frozen_session_id;
	if (is_valid_uuid(artifact.frozen_metadata.session_id)) {
		frozen_session_id = artifact.frozen_metadata.session_id;
	}

	const double now = now_epoch_seconds();
	RecoveryLedgerEntry entry;
	entry.recovery_id = recovery_id;
	entry.project_identity = artifact.frozen_metadata.project_identity;
	entry.frozen_event_id = std::move(frozen_event_id);
	entry.frozen_session_id = std::move(frozen_session_id);
	entry.state = RecoveryLedgerState::Discovered;
	entry.crashed_session_emitted = false;
	entry.attempt_count = 0U;
	entry.discovered_timestamp_seconds = now;
	entry.updated_timestamp_seconds = now;
	entry.artifact_filename = canonical_filename;
	if (is_safe_source_token(source_token)) {
		entry.source_token = std::string(source_token);
	}

	entries_.insert_or_assign(entry.recovery_id, entry);
	prune_terminal_entries_locked();
	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entries_.erase(entry.recovery_id);
		return {persist_status, {}};
	}

	return {Status::success(), entry};
}

RecoveryScanResult RecoveryLedger::initialize() {
	std::lock_guard<std::mutex> lock(mutex_);
	RecoveryScanResult result;

	const Status dir_status = ensure_directories_locked();
	if (!dir_status.ok()) {
		result.status = dir_status;
		return result;
	}

	const Status load_status = load_ledger_locked();
	if (!load_status.ok()) {
		result.status = load_status;
		return result;
	}

	// Clean orphaned temporary writes in both recovery root and artifacts directory.
	const auto clean_orphans = [&](const std::filesystem::path &dir_path) {
		DIR *dir = ::opendir(dir_path.c_str());
		if (dir == nullptr) {
			return;
		}
		while (struct dirent *ent = ::readdir(dir)) {
			const std::string name(ent->d_name);
			if (name.rfind(".tmp-", 0U) == 0U) {
				const std::filesystem::path target = dir_path / name;
				struct stat st = {};
				if (::lstat(target.c_str(), &st) == 0 &&
					(S_ISREG(st.st_mode) || S_ISLNK(st.st_mode))) {
					if (::unlink(target.c_str()) == 0) {
						++result.orphan_temp_removed;
					}
				}
			}
		}
		::closedir(dir);
	};
	clean_orphans(recovery_dir_);
	clean_orphans(artifacts_directory());

	// Track IDs already present before scanning so we can distinguish newly discovered entries.
	std::set<std::string> preexisting_ids;
	for (const auto &[id, entry] : entries_) {
		(void)entry;
		preexisting_ids.insert(id);
	}

	// Scan artifacts directory in deterministic sorted order.
	const std::filesystem::path artifacts_dir = artifacts_directory();
	std::vector<std::string> names;
	if (DIR *dir = ::opendir(artifacts_dir.c_str()); dir != nullptr) {
		while (struct dirent *ent = ::readdir(dir)) {
			const std::string name(ent->d_name);
			if (name == "." || name == "..") {
				continue;
			}
			names.push_back(name);
		}
		::closedir(dir);
	}
	std::sort(names.begin(), names.end());

	for (const std::string &name : names) {
		const std::filesystem::path candidate = artifacts_dir / name;
		auto [status, entry] = discover_path_locked(candidate, true);
		if (!status.ok()) {
			if (entry.state == RecoveryLedgerState::Quarantined) {
				result.quarantined.push_back(std::move(entry));
			}
			continue;
		}
		if (entry.state == RecoveryLedgerState::Acknowledged) {
			++result.acknowledged_leftovers_removed;
			continue;
		}
		if (preexisting_ids.find(entry.recovery_id) == preexisting_ids.end()) {
			preexisting_ids.insert(entry.recovery_id);
			result.newly_discovered.push_back(std::move(entry));
		}
	}

	// Verify pending entries still have valid backing files (if a staged file vanished externally,
	// transition to Quarantined rather than silently losing it).
	bool ledger_dirty = false;
	for (auto &[id, entry] : entries_) {
		(void)id;
		if (entry.state == RecoveryLedgerState::Discovered ||
			entry.state == RecoveryLedgerState::Accepted) {
			if (entry.artifact_filename.empty()) {
				entry.state = RecoveryLedgerState::Quarantined;
				entry.quarantine_reason = "missing_artifact_filename";
				entry.updated_timestamp_seconds = now_epoch_seconds();
				result.quarantined.push_back(entry);
				ledger_dirty = true;
				continue;
			}
			const std::filesystem::path staged = artifacts_dir / entry.artifact_filename;
			struct stat st = {};
			if (::lstat(staged.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
				entry.state = RecoveryLedgerState::Quarantined;
				entry.quarantine_reason = "missing_staged_artifact_file";
				entry.updated_timestamp_seconds = now_epoch_seconds();
				result.quarantined.push_back(entry);
				ledger_dirty = true;
			}
		} else if (entry.state == RecoveryLedgerState::Acknowledged &&
				   !entry.artifact_filename.empty()) {
			const std::filesystem::path staged = artifacts_dir / entry.artifact_filename;
			struct stat st = {};
			if (::lstat(staged.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
				if (::unlink(staged.c_str()) == 0) {
					++result.acknowledged_leftovers_removed;
				}
			}
		}
	}

	if (ledger_dirty) {
		(void)persist_ledger_locked();
	}

	initialized_ = true;
	result.status = Status::success();
	return result;
}

std::pair<Status, RecoveryLedgerEntry>
RecoveryLedger::stage_artifact(const CrashArtifactRecord &artifact, std::string_view source_token) {
	std::lock_guard<std::mutex> lock(mutex_);
	const Status dir_status = ensure_directories_locked();
	if (!dir_status.ok()) {
		return {dir_status, {}};
	}
	if (!initialized_) {
		const Status load_status = load_ledger_locked();
		if (!load_status.ok()) {
			return {load_status, {}};
		}
		initialized_ = true;
	}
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

	// Reconcile against an existing entry before overwriting anything on disk.
	if (const auto it = entries_.find(prepared.recovery_id); it != entries_.end()) {
		if (!it->second.project_identity.empty() &&
			!prepared.frozen_metadata.project_identity.empty() &&
			it->second.project_identity != prepared.frozen_metadata.project_identity) {
			return {Status::failure(ErrorCode::InvalidProjectId,
									"recovery_id belongs to a foreign project"),
					it->second};
		}
		if (it->second.state == RecoveryLedgerState::Acknowledged) {
			return {Status::failure(ErrorCode::FilteredOut,
									"recovery_id has already been acknowledged"),
					it->second};
		}
		if (it->second.state == RecoveryLedgerState::Quarantined) {
			return {
				Status::failure(ErrorCode::FilteredOut, "recovery_id was previously quarantined"),
				it->second};
		}
		if (!it->second.artifact_filename.empty()) {
			const std::filesystem::path existing_staged =
				artifacts_directory() / it->second.artifact_filename;
			struct stat existing_stat = {};
			if (::lstat(existing_staged.c_str(), &existing_stat) == 0 &&
				S_ISREG(existing_stat.st_mode)) {
				if (!source_token.empty() && it->second.source_token.empty()) {
					it->second.source_token = std::string(source_token);
					it->second.updated_timestamp_seconds = now_epoch_seconds();
					(void)persist_ledger_locked();
				}
				return {Status::success(), it->second};
			}
		}
	}

	auto [ser_status, serialized] = serialize_crash_artifact(prepared, limits_);
	if (!ser_status.ok()) {
		return {ser_status, {}};
	}

	const std::filesystem::path staged_path =
		artifacts_directory() / (prepared.recovery_id + ".crash");
	const Status write_status = platform::atomic_write_file(staged_path, serialized);
	if (!write_status.ok()) {
		return {write_status, {}};
	}

	return discover_path_locked(staged_path, true, source_token);
}

std::pair<Status, RecoveryLedgerEntry>
RecoveryLedger::discover_artifact_file(const std::filesystem::path &artifact_path) {
	std::lock_guard<std::mutex> lock(mutex_);
	const Status dir_status = ensure_directories_locked();
	if (!dir_status.ok()) {
		return {dir_status, {}};
	}
	if (!initialized_) {
		const Status load_status = load_ledger_locked();
		if (!load_status.ok()) {
			return {load_status, {}};
		}
		initialized_ = true;
	}
	return discover_path_locked(artifact_path, true);
}

std::pair<Status, CrashArtifactRecord>
RecoveryLedger::load_and_validate_entry_artifact_locked(RecoveryLedgerEntry &entry) {
	if (!is_valid_ledger_filename(entry.artifact_filename)) {
		entry.state = RecoveryLedgerState::Quarantined;
		entry.quarantine_reason = "invalid_artifact_filename";
		entry.active_intent.reset();
		entry.updated_timestamp_seconds = now_epoch_seconds();
		(void)persist_ledger_locked();
		return {Status::failure(ErrorCode::PathRejected, "invalid artifact filename"), {}};
	}

	const std::filesystem::path staged_path = artifacts_directory() / entry.artifact_filename;
	struct stat raw_stat = {};
	if (::lstat(staged_path.c_str(), &raw_stat) != 0 || S_ISLNK(raw_stat.st_mode) ||
		!S_ISREG(raw_stat.st_mode)) {
		if (S_ISLNK(raw_stat.st_mode)) {
			::unlink(staged_path.c_str());
			(void)sync_directory(artifacts_directory());
		}
		entry.state = RecoveryLedgerState::Quarantined;
		entry.quarantine_reason = "staged_artifact_unavailable_or_symlink";
		entry.active_intent.reset();
		entry.updated_timestamp_seconds = now_epoch_seconds();
		(void)persist_ledger_locked();
		return {
			Status::failure(ErrorCode::PathRejected, "staged crash artifact is missing or unsafe"),
			{}};
	}

	std::filesystem::path canonical_path;
	const Status contain_status =
		platform::validate_contained_path(staged_path, {artifacts_directory()}, canonical_path);
	if (!contain_status.ok()) {
		entry.state = RecoveryLedgerState::Quarantined;
		entry.quarantine_reason = "staged_artifact_escaped_containment";
		entry.active_intent.reset();
		entry.updated_timestamp_seconds = now_epoch_seconds();
		(void)persist_ledger_locked();
		return {contain_status, {}};
	}

	std::vector<uint8_t> raw_bytes;
	const Status read_status =
		read_regular_file_bounded(canonical_path, limits_.max_artifact_bytes, raw_bytes);
	if (!read_status.ok()) {
		const std::size_t sz =
			raw_stat.st_size > 0 ? static_cast<std::size_t>(raw_stat.st_size) : 0U;
		quarantine_regular_file_locked(canonical_path, sz, read_status.message);
		entry.state = RecoveryLedgerState::Quarantined;
		entry.quarantine_reason = read_status.message;
		entry.active_intent.reset();
		entry.updated_timestamp_seconds = now_epoch_seconds();
		(void)persist_ledger_locked();
		return {read_status, {}};
	}

	auto [decode_status, artifact] = deserialize_crash_artifact(raw_bytes, limits_);
	if (!decode_status.ok()) {
		quarantine_regular_file_locked(canonical_path, raw_bytes.size(), decode_status.message);
		entry.state = RecoveryLedgerState::Quarantined;
		entry.quarantine_reason = decode_status.message;
		entry.active_intent.reset();
		entry.updated_timestamp_seconds = now_epoch_seconds();
		(void)persist_ledger_locked();
		return {decode_status, {}};
	}

	// Verify frozen identities have not drifted or been tampered with on disk.
	if (!artifact.recovery_id.empty() && artifact.recovery_id != entry.recovery_id) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"staged crash artifact recovery_id disagrees with ledger entry"),
				{}};
	}
	if (!artifact.frozen_event_id.empty() && artifact.frozen_event_id != entry.frozen_event_id) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"staged crash artifact frozen_event_id disagrees with ledger"),
				{}};
	}
	if (!artifact.frozen_metadata.session_id.empty() &&
		artifact.frozen_metadata.session_id != entry.frozen_session_id) {
		return {Status::failure(ErrorCode::InvalidArgument,
								"staged crash artifact session_id disagrees with ledger"),
				{}};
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

	RecoveryLedgerEntry &entry = it->second;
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
	const RecoveryLedgerEntry previous = entry;
	entry.active_intent = intent;
	entry.updated_timestamp_seconds = now;
	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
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
	RecoveryLedgerEntry &entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		return Status::failure(ErrorCode::FilteredOut, "recovery_id has already been acknowledged");
	}
	if (entry.state == RecoveryLedgerState::Quarantined) {
		return Status::failure(ErrorCode::FilteredOut, "recovery_id is quarantined");
	}

	const RecoveryLedgerEntry previous = entry;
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

	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
		return persist_status;
	}
	return Status::success();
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

	RecoveryLedgerEntry &entry = it->second;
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

	const RecoveryLedgerEntry previous = entry;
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

	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
		return persist_status;
	}
	return Status::success();
}

Status RecoveryLedger::abort_uncommitted_intent(std::string_view recovery_id) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	RecoveryLedgerEntry &entry = it->second;
	if (!entry.active_intent.has_value() || entry.active_intent->spool_committed) {
		return Status::success();
	}
	const RecoveryLedgerEntry previous = entry;
	entry.active_intent.reset();
	entry.updated_timestamp_seconds = now_epoch_seconds();
	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
		return persist_status;
	}
	return Status::success();
}

Status RecoveryLedger::clear_committed_intent_for_retry(std::string_view recovery_id,
														std::string_view spool_filename) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	RecoveryLedgerEntry &entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged ||
		entry.state == RecoveryLedgerState::Quarantined || !entry.active_intent.has_value()) {
		return Status::success();
	}
	if (!spool_filename.empty() && !entry.active_intent->spool_filename.empty() &&
		entry.active_intent->spool_filename != spool_filename) {
		return Status::success();
	}
	const RecoveryLedgerEntry previous = entry;
	entry.active_intent.reset();
	entry.updated_timestamp_seconds = now_epoch_seconds();
	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
		return persist_status;
	}
	return Status::success();
}

Status RecoveryLedger::mark_session_transmitted(std::string_view recovery_id,
												std::string_view expected_project_identity) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}
	RecoveryLedgerEntry &entry = it->second;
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

	const RecoveryLedgerEntry previous = entry;
	entry.crashed_session_emitted = true;
	if (entry.active_intent.has_value()) {
		entry.active_intent->session_transmitted = true;
	}
	entry.updated_timestamp_seconds = now_epoch_seconds();

	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
		return persist_status;
	}
	return Status::success();
}

std::pair<Status, TelemetryBatch>
RecoveryLedger::prepare_recovery_batch(std::string_view recovery_id, const ObserveConfig &config) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return {Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id"), {}};
	}

	RecoveryLedgerEntry &entry = it->second;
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

	const RecoveryLedgerEntry previous = entry;
	entry.state = RecoveryLedgerState::Accepted;
	entry.attempt_count += 1U;
	if (include_crashed_session) {
		entry.crashed_session_emitted = true;
	}
	entry.updated_timestamp_seconds = now_epoch_seconds();

	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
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

	RecoveryLedgerEntry &entry = it->second;
	if (!entry.project_identity.empty() && !expected_project_identity.empty() &&
		entry.project_identity != expected_project_identity) {
		return Status::failure(ErrorCode::InvalidProjectId,
							   "recovery entry belongs to a foreign project");
	}
	if (entry.state == RecoveryLedgerState::Quarantined) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "quarantined recovery entry cannot be acknowledged");
	}
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		return remove_staged_artifact_locked(entry.artifact_filename);
	}

	const RecoveryLedgerEntry previous = entry;
	entry.state = RecoveryLedgerState::Acknowledged;
	entry.active_intent.reset();
	entry.updated_timestamp_seconds = now_epoch_seconds();

	// Persist Acknowledged state BEFORE unlinking the staged file so a crash in between will
	// cleanly remove the leftover file on next startup without re-emitting.
	const Status persist_status = persist_ledger_locked();
	if (!persist_status.ok()) {
		entry = previous;
		return persist_status;
	}

	return remove_staged_artifact_locked(entry.artifact_filename);
}

Status RecoveryLedger::quarantine_entry(std::string_view recovery_id, std::string_view reason) {
	std::lock_guard<std::mutex> lock(mutex_);
	const auto it = entries_.find(std::string(recovery_id));
	if (it == entries_.end()) {
		return Status::failure(ErrorCode::InvalidArgument, "unknown recovery_id");
	}

	RecoveryLedgerEntry &entry = it->second;
	if (entry.state == RecoveryLedgerState::Acknowledged) {
		return Status::failure(ErrorCode::InvalidArgument,
							   "acknowledged recovery entry cannot be quarantined");
	}

	if (!entry.artifact_filename.empty() && is_valid_ledger_filename(entry.artifact_filename)) {
		const std::filesystem::path staged = artifacts_directory() / entry.artifact_filename;
		struct stat st = {};
		if (::lstat(staged.c_str(), &st) == 0) {
			if (S_ISREG(st.st_mode)) {
				const std::size_t sz = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0U;
				quarantine_regular_file_locked(staged, sz, reason);
			} else if (S_ISLNK(st.st_mode)) {
				::unlink(staged.c_str());
				(void)sync_directory(artifacts_directory());
			}
		}
	}

	entry.state = RecoveryLedgerState::Quarantined;
	entry.quarantine_reason = std::string(reason);
	entry.updated_timestamp_seconds = now_epoch_seconds();
	return persist_ledger_locked();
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
	if (!is_valid_ledger_filename(it->second.artifact_filename)) {
		return {Status::failure(ErrorCode::PathRejected, "artifact filename is invalid"), {}};
	}

	const std::filesystem::path staged = artifacts_directory() / it->second.artifact_filename;
	struct stat raw_stat = {};
	if (::lstat(staged.c_str(), &raw_stat) != 0 || S_ISLNK(raw_stat.st_mode) ||
		!S_ISREG(raw_stat.st_mode)) {
		return {Status::failure(ErrorCode::PathRejected, "staged artifact is missing or unsafe"),
				{}};
	}

	std::filesystem::path canonical_path;
	const Status contain_status =
		platform::validate_contained_path(staged, {artifacts_directory()}, canonical_path);
	if (!contain_status.ok()) {
		return {contain_status, {}};
	}

	std::vector<uint8_t> raw_bytes;
	const Status read_status =
		read_regular_file_bounded(canonical_path, limits_.max_artifact_bytes, raw_bytes);
	if (!read_status.ok()) {
		return {read_status, {}};
	}

	return deserialize_crash_artifact(raw_bytes, limits_);
}

} // namespace observe::core
