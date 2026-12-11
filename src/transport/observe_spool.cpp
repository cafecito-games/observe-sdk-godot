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
									std::map<std::string, uint64_t> *uint_fields = nullptr) {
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
			if (!parse_value(&key, string_fields, uint_fields, 0U)) {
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
								   std::map<std::string, uint64_t> *uint_fields,
								   std::size_t depth) {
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
				if (!parse_value(nullptr, nullptr, nullptr, depth + 1U)) {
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
				if (!parse_value(nullptr, nullptr, nullptr, depth + 1U)) {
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

	struct stat st {};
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

[[nodiscard]] bool entry_order_less(const SpoolEntry &lhs, const SpoolEntry &rhs) noexcept {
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

} // namespace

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
								 std::vector<CategoryCount> *categories_out) {
	if (categories_out != nullptr) {
		categories_out->clear();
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

		const auto length_it = uint_fields.find("length");
		if (length_it != uint_fields.end()) {
			const uint64_t payload_length = length_it->second;
			if (payload_length > static_cast<uint64_t>(view.size() - pos)) {
				return false;
			}
			pos += static_cast<std::size_t>(payload_length);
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
				pos = view.size();
			} else {
				if (payload_end == pos) {
					return false;
				}
				pos = payload_end + 1U;
			}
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

	if (categories_out != nullptr) {
		categories_out->reserve(category_totals.size());
		for (const auto &[category, quantity] : category_totals) {
			categories_out->push_back(CategoryCount{.category = category, .quantity = quantity});
		}
	}
	return true;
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

	DIR *dir = ::opendir(qdir.c_str());
	if (dir == nullptr) {
		return;
	}

	struct QuarantineFile {
		std::filesystem::path path;
		std::size_t size = 0U;
		time_t mtime = 0;
	};
	std::vector<QuarantineFile> files;
	std::size_t total_size = 0U;

	while (struct dirent *ent = ::readdir(dir)) {
		const std::string_view name(ent->d_name);
		if (name == "." || name == "..") {
			continue;
		}
		const std::filesystem::path full = qdir / std::string(name);
		struct stat st {};
		if (::lstat(full.c_str(), &st) != 0) {
			continue;
		}
		if (!S_ISREG(st.st_mode)) {
			::unlink(full.c_str());
			continue;
		}
		const auto sz = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0U;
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

void SpoolStore::quarantine_regular_file_locked(const std::filesystem::path &source_path,
												std::size_t file_size) {
	const std::size_t cap = effective_quarantine_cap();
	if (file_size > cap) {
		// Oversized entry cannot fit inside the bounded quarantine cap; remove without delivering.
		::unlink(source_path.c_str());
		return;
	}

	const std::filesystem::path qdir = quarantine_directory();
	std::error_code ec;
	std::filesystem::create_directories(qdir, ec);
	if (ec) {
		::unlink(source_path.c_str());
		return;
	}
	::chmod(qdir.c_str(), 0700);

	enforce_quarantine_cap_locked(file_size);

	std::array<uint8_t, 8> random_bytes{};
	std::string suffix;
	if (platform::fill_secure_random_bytes(random_bytes).ok()) {
		suffix = to_hex_lower(random_bytes);
	} else {
		suffix = std::to_string(file_size);
	}
	const std::filesystem::path dest = qdir / ("q-" + suffix + ".bad");
	if (::rename(source_path.c_str(), dest.c_str()) != 0) {
		::unlink(source_path.c_str());
		return;
	}
	(void)sync_directory(qdir);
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

	if (config_.directory.empty()) {
		result.status = core::Status::failure(core::ErrorCode::InvalidConfiguration,
											  "spool directory must not be empty");
		return result;
	}

	std::error_code ec;
	std::filesystem::create_directories(config_.directory, ec);
	if (ec) {
		result.status =
			core::Status::failure(core::ErrorCode::IoError, "failed to create spool directory");
		return result;
	}
	::chmod(config_.directory.c_str(), 0700);

	DIR *dir = ::opendir(config_.directory.c_str());
	if (dir == nullptr) {
		result.status =
			core::Status::failure(core::ErrorCode::IoError, "failed to open spool directory");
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
		struct stat st {};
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
		if (!validate_envelope_structure(payload, config_.max_envelope_bytes, &categories)) {
			quarantine_regular_file_locked(full_path, file_size);
			++result.quarantined_count;
			continue;
		}

		SpoolEntry valid_entry = *parsed;
		valid_entry.size_bytes = payload.size();
		valid_entry.categories = std::move(categories);
		candidates.push_back(std::move(valid_entry));
	}

	std::sort(candidates.begin(), candidates.end(), entry_order_less);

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
	std::sort(result.recovered.begin(), result.recovered.end(), entry_order_less);
	result.status = core::Status::success();
	return result;
}

SpoolPersistResult SpoolStore::persist(uint64_t sequence, core::PriorityClass priority,
									   std::string_view event_id, std::span<const uint8_t> bytes,
									   std::vector<CategoryCount> categories) {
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

	std::error_code ec;
	std::filesystem::create_directories(config_.directory, ec);
	if (ec) {
		result.status =
			core::Status::failure(core::ErrorCode::IoError, "failed to ensure spool directory");
		return result;
	}
	::chmod(config_.directory.c_str(), 0700);

	// Check whether evicting lower-or-equal priority entries can satisfy max_spool_bytes.
	const int incoming_rank = priority_rank(priority);
	if (current_bytes_ + bytes.size() > config_.max_spool_bytes) {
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

	const core::Status write_status =
		platform::atomic_write_file(config_.directory / filename, bytes);
	if (!write_status.ok()) {
		result.status = write_status;
		return result;
	}

	SpoolEntry stored = *parsed;
	stored.size_bytes = bytes.size();
	stored.categories = std::move(categories);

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
	if (const auto it = entries_.find(filename); it != entries_.end()) {
		current_bytes_ =
			current_bytes_ >= it->second.size_bytes ? current_bytes_ - it->second.size_bytes : 0U;
		entries_.erase(it);
	}
	return unlink_status;
}

std::vector<SpoolEntry> SpoolStore::list_entries() const {
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<SpoolEntry> out;
	out.reserve(entries_.size());
	for (const auto &[filename, entry] : entries_) {
		(void)filename;
		out.push_back(entry);
	}
	std::sort(out.begin(), out.end(), entry_order_less);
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
