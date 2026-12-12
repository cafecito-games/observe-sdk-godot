// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_apple_bridge.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <variant>

#ifdef __APPLE__
#include <TargetConditionals.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <sys/sysctl.h>
#include <unistd.h>
#endif

namespace observe::platform {

namespace {

// Strict bounded JSON value representation internal to the Apple bridge parser.
struct ParsedJson {
	using Array = std::vector<ParsedJson>;
	using Object = std::map<std::string, ParsedJson>;
	using Storage =
		std::variant<std::monostate, bool, int64_t, uint64_t, double, std::string, Array, Object>;

	Storage value;

	[[nodiscard]] bool is_object() const noexcept {
		return std::holds_alternative<Object>(value);
	}
	[[nodiscard]] bool is_array() const noexcept {
		return std::holds_alternative<Array>(value);
	}
	[[nodiscard]] bool is_string() const noexcept {
		return std::holds_alternative<std::string>(value);
	}
	[[nodiscard]] bool is_bool() const noexcept {
		return std::holds_alternative<bool>(value);
	}

	[[nodiscard]] const Object *as_object() const noexcept {
		return std::get_if<Object>(&value);
	}
	[[nodiscard]] const Array *as_array() const noexcept {
		return std::get_if<Array>(&value);
	}
	[[nodiscard]] const std::string *as_string() const noexcept {
		return std::get_if<std::string>(&value);
	}
	[[nodiscard]] std::optional<bool> as_bool() const noexcept {
		if (const bool *flag = std::get_if<bool>(&value)) {
			return *flag;
		}
		return std::nullopt;
	}
	[[nodiscard]] std::optional<uint64_t> as_uint64() const noexcept {
		if (const uint64_t *u = std::get_if<uint64_t>(&value)) {
			return *u;
		}
		if (const int64_t *i = std::get_if<int64_t>(&value)) {
			if (*i >= 0) {
				return static_cast<uint64_t>(*i);
			}
		}
		return std::nullopt;
	}
	[[nodiscard]] std::optional<int64_t> as_int64() const noexcept {
		if (const int64_t *i = std::get_if<int64_t>(&value)) {
			return *i;
		}
		if (const uint64_t *u = std::get_if<uint64_t>(&value)) {
			if (*u <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
				return static_cast<int64_t>(*u);
			}
		}
		return std::nullopt;
	}
	[[nodiscard]] std::optional<double> as_double() const noexcept {
		if (const double *d = std::get_if<double>(&value)) {
			return *d;
		}
		if (const int64_t *i = std::get_if<int64_t>(&value)) {
			return static_cast<double>(*i);
		}
		if (const uint64_t *u = std::get_if<uint64_t>(&value)) {
			return static_cast<double>(*u);
		}
		return std::nullopt;
	}
};

class BoundedJsonParser {
public:
	BoundedJsonParser(std::string_view input, std::size_t max_depth) noexcept
		: input_(input), max_depth_(max_depth) {}

	[[nodiscard]] core::Status parse(ParsedJson &out_root) {
		skip_whitespace();
		core::Status status = parse_value(out_root, 0U);
		if (!status.ok()) {
			return status;
		}
		skip_whitespace();
		if (pos_ != input_.size()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "unexpected trailing data after JSON root");
		}
		return core::Status::success();
	}

private:
	void skip_whitespace() noexcept {
		while (pos_ < input_.size()) {
			const char ch = input_[pos_];
			if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
				++pos_;
			} else {
				break;
			}
		}
	}

	[[nodiscard]] bool eof() const noexcept {
		return pos_ >= input_.size();
	}

	[[nodiscard]] core::Status parse_value(ParsedJson &out, std::size_t depth) {
		skip_whitespace();
		if (eof()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "unexpected end of JSON input");
		}
		const char ch = input_[pos_];
		if (ch == '{') {
			return parse_object(out, depth);
		}
		if (ch == '[') {
			return parse_array(out, depth);
		}
		if (ch == '"') {
			std::string text;
			core::Status status = parse_string(text);
			if (!status.ok()) {
				return status;
			}
			out.value = std::move(text);
			return core::Status::success();
		}
		if (ch == 't') {
			return parse_literal("true", out, true);
		}
		if (ch == 'f') {
			return parse_literal("false", out, false);
		}
		if (ch == 'n') {
			if (input_.substr(pos_, 4U) != "null") {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "invalid JSON literal");
			}
			pos_ += 4U;
			out.value = std::monostate{};
			return core::Status::success();
		}
		if (ch == '-' || (ch >= '0' && ch <= '9')) {
			return parse_number(out);
		}
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "unexpected token in JSON input");
	}

	[[nodiscard]] core::Status parse_literal(std::string_view expected, ParsedJson &out,
											 bool bool_value) {
		if (input_.substr(pos_, expected.size()) != expected) {
			return core::Status::failure(core::ErrorCode::InvalidArgument, "invalid JSON literal");
		}
		pos_ += expected.size();
		out.value = bool_value;
		return core::Status::success();
	}

	[[nodiscard]] core::Status parse_object(ParsedJson &out, std::size_t depth) {
		if (depth >= max_depth_) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "JSON nesting depth exceeds maximum");
		}
		++pos_; // consume '{'
		ParsedJson::Object object;
		skip_whitespace();
		if (!eof() && input_[pos_] == '}') {
			++pos_;
			out.value = std::move(object);
			return core::Status::success();
		}

		while (true) {
			skip_whitespace();
			if (eof() || input_[pos_] != '"') {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "expected string key in JSON object");
			}
			std::string key;
			core::Status key_status = parse_string(key);
			if (!key_status.ok()) {
				return key_status;
			}
			skip_whitespace();
			if (eof() || input_[pos_] != ':') {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "expected ':' after JSON object key");
			}
			++pos_;
			ParsedJson member;
			core::Status val_status = parse_value(member, depth + 1U);
			if (!val_status.ok()) {
				return val_status;
			}
			object.insert_or_assign(std::move(key), std::move(member));
			skip_whitespace();
			if (eof()) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "unterminated JSON object");
			}
			if (input_[pos_] == '}') {
				++pos_;
				out.value = std::move(object);
				return core::Status::success();
			}
			if (input_[pos_] != ',') {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "expected ',' or '}' in JSON object");
			}
			++pos_;
		}
	}

	[[nodiscard]] core::Status parse_array(ParsedJson &out, std::size_t depth) {
		if (depth >= max_depth_) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "JSON nesting depth exceeds maximum");
		}
		++pos_; // consume '['
		ParsedJson::Array array;
		skip_whitespace();
		if (!eof() && input_[pos_] == ']') {
			++pos_;
			out.value = std::move(array);
			return core::Status::success();
		}

		while (true) {
			ParsedJson element;
			core::Status elem_status = parse_value(element, depth + 1U);
			if (!elem_status.ok()) {
				return elem_status;
			}
			array.push_back(std::move(element));
			skip_whitespace();
			if (eof()) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "unterminated JSON array");
			}
			if (input_[pos_] == ']') {
				++pos_;
				out.value = std::move(array);
				return core::Status::success();
			}
			if (input_[pos_] != ',') {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "expected ',' or ']' in JSON array");
			}
			++pos_;
		}
	}

	static bool append_utf8_codepoint(uint32_t codepoint, std::string &out) {
		if (codepoint <= 0x7FU) {
			out.push_back(static_cast<char>(codepoint));
			return true;
		}
		if (codepoint <= 0x7FFU) {
			out.push_back(static_cast<char>(0xC0U | (codepoint >> 6U)));
			out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
			return true;
		}
		if (codepoint <= 0xFFFFU) {
			out.push_back(static_cast<char>(0xE0U | (codepoint >> 12U)));
			out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
			out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
			return true;
		}
		if (codepoint <= 0x10FFFFU) {
			out.push_back(static_cast<char>(0xF0U | (codepoint >> 18U)));
			out.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
			out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
			out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
			return true;
		}
		return false;
	}

	[[nodiscard]] bool parse_hex4(uint16_t &out_value) noexcept {
		if (pos_ + 4U > input_.size()) {
			return false;
		}
		uint16_t accum = 0U;
		for (std::size_t idx = 0U; idx < 4U; ++idx) {
			const char ch = input_[pos_ + idx];
			uint16_t digit = 0U;
			if (ch >= '0' && ch <= '9') {
				digit = static_cast<uint16_t>(ch - '0');
			} else if (ch >= 'a' && ch <= 'f') {
				digit = static_cast<uint16_t>(10 + (ch - 'a'));
			} else if (ch >= 'A' && ch <= 'F') {
				digit = static_cast<uint16_t>(10 + (ch - 'A'));
			} else {
				return false;
			}
			accum = static_cast<uint16_t>((accum << 4U) | digit);
		}
		pos_ += 4U;
		out_value = accum;
		return true;
	}

	[[nodiscard]] core::Status parse_string(std::string &out) {
		++pos_; // consume opening '"'
		out.clear();
		while (!eof()) {
			const unsigned char ch = static_cast<unsigned char>(input_[pos_++]);
			if (ch == '"') {
				return core::Status::success();
			}
			if (ch < 0x20U) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "unescaped control character in JSON string");
			}
			if (ch != '\\') {
				out.push_back(static_cast<char>(ch));
				continue;
			}
			if (eof()) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "unterminated escape in JSON string");
			}
			const char esc = input_[pos_++];
			switch (esc) {
			case '"':
				out.push_back('"');
				break;
			case '\\':
				out.push_back('\\');
				break;
			case '/':
				out.push_back('/');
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
				uint16_t first_unit = 0U;
				if (!parse_hex4(first_unit)) {
					return core::Status::failure(core::ErrorCode::InvalidArgument,
												 "invalid unicode escape in JSON string");
				}
				uint32_t codepoint = first_unit;
				if (first_unit >= 0xD800U && first_unit <= 0xDBFFU) {
					if (pos_ + 2U > input_.size() || input_[pos_] != '\\' ||
						input_[pos_ + 1U] != 'u') {
						return core::Status::failure(core::ErrorCode::InvalidArgument,
													 "unpaired high surrogate in JSON string");
					}
					pos_ += 2U;
					uint16_t second_unit = 0U;
					if (!parse_hex4(second_unit) || second_unit < 0xDC00U ||
						second_unit > 0xDFFFU) {
						return core::Status::failure(core::ErrorCode::InvalidArgument,
													 "invalid low surrogate in JSON string");
					}
					codepoint = 0x10000U + ((static_cast<uint32_t>(first_unit - 0xD800U) << 10U) |
											static_cast<uint32_t>(second_unit - 0xDC00U));
				} else if (first_unit >= 0xDC00U && first_unit <= 0xDFFFU) {
					return core::Status::failure(core::ErrorCode::InvalidArgument,
												 "unexpected low surrogate in JSON string");
				}
				if (!append_utf8_codepoint(codepoint, out)) {
					return core::Status::failure(core::ErrorCode::InvalidArgument,
												 "invalid unicode codepoint in JSON string");
				}
				break;
			}
			default:
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "invalid escape character in JSON string");
			}
		}
		return core::Status::failure(core::ErrorCode::InvalidArgument, "unterminated JSON string");
	}

	[[nodiscard]] core::Status parse_number(ParsedJson &out) {
		const std::size_t start = pos_;
		bool negative = false;
		if (input_[pos_] == '-') {
			negative = true;
			++pos_;
		}
		if (eof() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
			return core::Status::failure(core::ErrorCode::InvalidArgument, "invalid JSON number");
		}
		if (input_[pos_] == '0') {
			++pos_;
		} else {
			while (!eof() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				++pos_;
			}
		}
		bool is_float = false;
		if (!eof() && input_[pos_] == '.') {
			is_float = true;
			++pos_;
			if (eof() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "invalid JSON fractional number");
			}
			while (!eof() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				++pos_;
			}
		}
		if (!eof() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
			is_float = true;
			++pos_;
			if (!eof() && (input_[pos_] == '+' || input_[pos_] == '-')) {
				++pos_;
			}
			if (eof() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "invalid JSON exponent");
			}
			while (!eof() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				++pos_;
			}
		}

		const std::string_view token = input_.substr(start, pos_ - start);
		if (!is_float) {
			if (negative) {
				int64_t signed_value = 0;
				const auto [ptr, ec] =
					std::from_chars(token.data(), token.data() + token.size(), signed_value);
				if (ec == std::errc{} && ptr == token.data() + token.size()) {
					out.value = signed_value;
					return core::Status::success();
				}
			} else {
				uint64_t unsigned_value = 0U;
				const auto [ptr, ec] =
					std::from_chars(token.data(), token.data() + token.size(), unsigned_value);
				if (ec == std::errc{} && ptr == token.data() + token.size()) {
					out.value = unsigned_value;
					return core::Status::success();
				}
			}
		}

		std::string copy(token);
		char *end_ptr = nullptr;
		const double number = std::strtod(copy.c_str(), &end_ptr);
		if (end_ptr != copy.c_str() + copy.size() || !std::isfinite(number)) {
			return core::Status::failure(core::ErrorCode::NonFiniteNumber,
										 "JSON number is out of finite range");
		}
		out.value = number;
		return core::Status::success();
	}

	std::string_view input_;
	std::size_t max_depth_;
	std::size_t pos_ = 0U;
};

[[nodiscard]] const ParsedJson *find_field(const ParsedJson::Object &object,
										   std::string_view key) noexcept {
	const auto iter = object.find(std::string(key));
	if (iter == object.end()) {
		return nullptr;
	}
	return &iter->second;
}

[[nodiscard]] std::string get_string_field(const ParsedJson::Object &object, std::string_view key,
										   std::string_view fallback = {}) {
	const ParsedJson *field = find_field(object, key);
	if (field != nullptr) {
		if (const std::string *str = field->as_string()) {
			if (!str->empty()) {
				return *str;
			}
		}
	}
	return std::string(fallback);
}

[[nodiscard]] std::optional<uint64_t> get_uint64_field(const ParsedJson::Object &object,
													   std::string_view key) noexcept {
	const ParsedJson *field = find_field(object, key);
	if (field == nullptr) {
		return std::nullopt;
	}
	return field->as_uint64();
}

[[nodiscard]] std::optional<int64_t> get_int64_field(const ParsedJson::Object &object,
													 std::string_view key) noexcept {
	const ParsedJson *field = find_field(object, key);
	if (field == nullptr) {
		return std::nullopt;
	}
	return field->as_int64();
}

[[nodiscard]] std::optional<double> get_double_field(const ParsedJson::Object &object,
													 std::string_view key) noexcept {
	const ParsedJson *field = find_field(object, key);
	if (field == nullptr) {
		return std::nullopt;
	}
	return field->as_double();
}

[[nodiscard]] std::optional<bool> get_bool_field(const ParsedJson::Object &object,
												 std::string_view key) noexcept {
	const ParsedJson *field = find_field(object, key);
	if (field == nullptr) {
		return std::nullopt;
	}
	return field->as_bool();
}

[[nodiscard]] std::string ascii_lower(std::string_view text) {
	std::string lowered;
	lowered.reserve(text.size());
	for (const char ch : text) {
		lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return lowered;
}

[[nodiscard]] std::string strip_hyphens(std::string_view uuid) {
	std::string compact;
	compact.reserve(32U);
	for (const char ch : uuid) {
		if (ch != '-') {
			compact.push_back(ch);
		}
	}
	return compact;
}

[[nodiscard]] std::optional<double> parse_utc_timestamp_string(std::string_view text) {
	// Handles "YYYY-MM-DDTHH:MM:SS(.fff)Z" and "YYYY-MM-DD HH:MM:SS +0000".
	if (text.size() < 19U) {
		return std::nullopt;
	}
	int year = 0;
	int month = 0;
	int day = 0;
	int hour = 0;
	int minute = 0;
	int second = 0;
	char sep = '\0';
	const std::string copy(text);
	if (std::sscanf(copy.c_str(), "%4d-%2d-%2d%c%2d:%2d:%2d", &year, &month, &day, &sep, &hour,
					&minute, &second) != 7) {
		return std::nullopt;
	}
	if ((sep != 'T' && sep != ' ') || month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 ||
		hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60) {
		return std::nullopt;
	}

	double fractional = 0.0;
	if (text.size() > 19U && text[19U] == '.') {
		std::size_t idx = 20U;
		double scale = 0.1;
		while (idx < text.size() && std::isdigit(static_cast<unsigned char>(text[idx]))) {
			fractional += static_cast<double>(text[idx] - '0') * scale;
			scale *= 0.1;
			++idx;
		}
	}

	std::tm utc_tm{};
	utc_tm.tm_year = year - 1900;
	utc_tm.tm_mon = month - 1;
	utc_tm.tm_mday = day;
	utc_tm.tm_hour = hour;
	utc_tm.tm_min = minute;
	utc_tm.tm_sec = second;

#ifdef _WIN32
	const std::time_t epoch_secs = _mkgmtime(&utc_tm);
#else
	const std::time_t epoch_secs = timegm(&utc_tm);
#endif
	if (epoch_secs < 0) {
		return std::nullopt;
	}
	return static_cast<double>(epoch_secs) + fractional;
}

[[nodiscard]] double extract_kscrash_timestamp(const ParsedJson::Object &report_obj) {
	const ParsedJson *ts_field = find_field(report_obj, "timestamp");
	if (ts_field == nullptr) {
		return 0.0;
	}
	if (const std::optional<int64_t> micros = ts_field->as_int64()) {
		if (*micros > 0) {
			return static_cast<double>(*micros) / 1'000'000.0;
		}
	}
	if (const std::string *str = ts_field->as_string()) {
		if (const std::optional<double> parsed = parse_utc_timestamp_string(*str)) {
			return *parsed;
		}
	}
	return 0.0;
}

[[nodiscard]] std::pair<std::string, std::string> parse_metrickit_os(std::string_view raw) {
	while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) {
		raw.remove_prefix(1U);
	}
	while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) {
		raw.remove_suffix(1U);
	}
	if (raw.empty()) {
		return {{}, {}};
	}
	std::vector<std::string> tokens;
	std::size_t idx = 0U;
	while (idx < raw.size()) {
		while (idx < raw.size() && std::isspace(static_cast<unsigned char>(raw[idx]))) {
			++idx;
		}
		const std::size_t start = idx;
		while (idx < raw.size() && !std::isspace(static_cast<unsigned char>(raw[idx]))) {
			++idx;
		}
		if (idx > start) {
			tokens.emplace_back(raw.substr(start, idx - start));
		}
	}
	if (tokens.size() < 2U) {
		return {{}, std::string(raw)};
	}
	if ((tokens[0U] == "iPhone" || tokens[0U] == "iPad") && tokens.size() >= 3U &&
		tokens[1U] == "OS") {
		return {"iOS", tokens[2U]};
	}
	return {tokens[0U], tokens[1U]};
}

[[nodiscard]] core::Status flatten_metrickit_frames(const ParsedJson::Array &frames,
													std::size_t depth, std::size_t max_depth,
													std::vector<core::StackFrameRecord> &out_frames,
													std::vector<core::DebugImageRecord> &out_images,
													std::set<std::string> &seen_uuids) {
	if (depth >= max_depth) {
		return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
									 "MetricKit call stack frame depth exceeds maximum");
	}
	for (const ParsedJson &entry : frames) {
		const ParsedJson::Object *frame_obj = entry.as_object();
		if (frame_obj == nullptr) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "MetricKit frame must be an object");
		}
		const std::optional<uint64_t> address = get_uint64_field(*frame_obj, "address");
		if (!address.has_value()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "MetricKit frame missing numeric address");
		}
		const std::string binary_name = get_string_field(*frame_obj, "binaryName");
		const std::string raw_uuid = get_string_field(*frame_obj, "binaryUUID");

		std::string normalized_uuid;
		if (!raw_uuid.empty()) {
			const std::optional<std::string> candidate = normalize_apple_debug_uuid(raw_uuid);
			if (!candidate.has_value()) {
				return core::Status::failure(
					core::ErrorCode::InvalidArgument,
					"MetricKit frame contains invalid binaryUUID (expected 36-char UUID)");
			}
			normalized_uuid = *candidate;
		}

		// Preserve raw instruction address verbatim; never pre-subtract 1.
		core::StackFrameRecord frame_record;
		frame_record.instruction_address = format_apple_instruction_address(*address);
		frame_record.address_mode = "abs";
		frame_record.package = binary_name;
		out_frames.push_back(std::move(frame_record));

		if (!normalized_uuid.empty() && seen_uuids.insert(normalized_uuid).second) {
			const uint64_t offset =
				get_uint64_field(*frame_obj, "offsetIntoBinaryTextSegment").value_or(0U);
			const uint64_t image_addr = (*address >= offset) ? (*address - offset) : 0U;

			core::DebugImageRecord image;
			image.type = "macho";
			image.debug_id = normalized_uuid;
			image.code_id = strip_hyphens(normalized_uuid);
			image.code_file = binary_name.empty() ? "unknown" : binary_name;
			image.image_address = image_addr;
			image.image_size = 0U;
			image.image_vm_address = 0U;
			out_images.push_back(std::move(image));
		}

		if (const ParsedJson *sub_field = find_field(*frame_obj, "subFrames")) {
			if (const ParsedJson::Array *sub_array = sub_field->as_array()) {
				core::Status sub_status = flatten_metrickit_frames(
					*sub_array, depth + 1U, max_depth, out_frames, out_images, seen_uuids);
				if (!sub_status.ok()) {
					return sub_status;
				}
			}
		}
	}
	return core::Status::success();
}

[[nodiscard]] core::Status
extract_metrickit_call_stack_tree(const ParsedJson::Object &diagnostic_obj, std::size_t max_depth,
								  std::vector<core::ThreadRecord> &out_threads,
								  std::vector<core::DebugImageRecord> &out_images) {
	const ParsedJson *tree_field = find_field(diagnostic_obj, "callStackTree");
	if (tree_field == nullptr) {
		return core::Status::success();
	}
	const ParsedJson::Object *tree_obj = tree_field->as_object();
	if (tree_obj == nullptr) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "MetricKit callStackTree must be an object");
	}
	const ParsedJson *stacks_field = find_field(*tree_obj, "callStacks");
	if (stacks_field == nullptr) {
		return core::Status::success();
	}
	const ParsedJson::Array *stacks = stacks_field->as_array();
	if (stacks == nullptr) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "MetricKit callStacks must be an array");
	}

	std::set<std::string> seen_uuids;
	for (std::size_t idx = 0U; idx < stacks->size(); ++idx) {
		const ParsedJson::Object *stack_obj = (*stacks)[idx].as_object();
		if (stack_obj == nullptr) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "MetricKit callStack entry must be an object");
		}
		core::ThreadRecord thread;
		thread.id = std::to_string(idx);
		const bool attributed = get_bool_field(*stack_obj, "threadAttributed").value_or(false);
		thread.crashed = attributed;
		thread.current = attributed;

		if (const ParsedJson *roots_field = find_field(*stack_obj, "callStackRootFrames")) {
			const ParsedJson::Array *roots = roots_field->as_array();
			if (roots == nullptr) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "MetricKit callStackRootFrames must be an array");
			}
			core::Status frame_status = flatten_metrickit_frames(
				*roots, 0U, max_depth, thread.frames, out_images, seen_uuids);
			if (!frame_status.ok()) {
				return frame_status;
			}
		}
		out_threads.push_back(std::move(thread));
	}
	return core::Status::success();
}

[[nodiscard]] std::vector<core::StackFrameRecord>
select_primary_thread_frames(const std::vector<core::ThreadRecord> &threads) {
	for (const core::ThreadRecord &thread : threads) {
		if (thread.crashed) {
			return thread.frames;
		}
	}
	for (const core::ThreadRecord &thread : threads) {
		if (thread.current) {
			return thread.frames;
		}
	}
	if (!threads.empty()) {
		return threads.front().frames;
	}
	return {};
}

[[nodiscard]] core::FrozenSessionMetadata
build_metrickit_metadata(const ParsedJson::Object &diag_obj) {
	core::FrozenSessionMetadata metadata;
	metadata.common.release = get_string_field(diag_obj, "applicationVersion");

	if (const ParsedJson *meta_field = find_field(diag_obj, "diagnosticMetaData")) {
		if (const ParsedJson::Object *meta_obj = meta_field->as_object()) {
			metadata.common.distribution = get_string_field(*meta_obj, "appBuildVersion");
			metadata.device_model = get_string_field(*meta_obj, "deviceType");
			metadata.architecture = get_string_field(*meta_obj, "platformArchitecture");
			const auto [os_name, os_version] =
				parse_metrickit_os(get_string_field(*meta_obj, "osVersion"));
			metadata.os_name = os_name;
			metadata.os_version = os_version;
			if (const std::optional<int64_t> pid = get_int64_field(*meta_obj, "pid")) {
				metadata.process_id = std::to_string(*pid);
			}
		}
	}
	return metadata;
}

[[nodiscard]] std::string make_metrickit_recovery_id(std::string_view category,
													 double timestamp_seconds, std::size_t index,
													 std::string_view pid,
													 std::string_view primary_address) {
	const auto millis = static_cast<int64_t>(std::llround(timestamp_seconds * 1000.0));
	std::string id = "metrickit-";
	id.append(category);
	id.push_back('-');
	id.append(std::to_string(millis));
	id.push_back('-');
	id.append(std::to_string(index));
	id.push_back('-');
	id.append(pid);
	id.push_back('-');
	id.append(primary_address.empty() ? "0x0" : primary_address);
	return id;
}

#ifdef __APPLE__
[[nodiscard]] std::string read_sysctl_string(const char *name) {
	std::size_t length = 0U;
	if (sysctlbyname(name, nullptr, &length, nullptr, 0U) != 0 || length <= 1U) {
		return {};
	}
	std::string buffer(length, '\0');
	if (sysctlbyname(name, buffer.data(), &length, nullptr, 0U) != 0) {
		return {};
	}
	while (!buffer.empty() && buffer.back() == '\0') {
		buffer.pop_back();
	}
	return buffer;
}

[[nodiscard]] bool is_apple_debugger_attached() noexcept {
	struct kinfo_proc proc_info = {};
	int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(getpid())};
	std::size_t size = sizeof(proc_info);
	if (sysctl(mib, 4U, &proc_info, &size, nullptr, 0U) != 0) {
		return false;
	}
	return (proc_info.kp_proc.p_flag & P_TRACED) != 0;
}

[[nodiscard]] std::string format_uuid_bytes(const uint8_t bytes[16]) {
	char buffer[37]{};
	std::snprintf(buffer, sizeof(buffer),
				  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", bytes[0],
				  bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7], bytes[8],
				  bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
	return std::string(buffer, 36U);
}
#endif

} // namespace

std::optional<std::string> normalize_apple_debug_uuid(std::string_view raw) {
	while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) {
		raw.remove_prefix(1U);
	}
	while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) {
		raw.remove_suffix(1U);
	}

	auto lower_hex = [](char ch) -> std::optional<char> {
		if (ch >= '0' && ch <= '9') {
			return ch;
		}
		if (ch >= 'a' && ch <= 'f') {
			return ch;
		}
		if (ch >= 'A' && ch <= 'F') {
			return static_cast<char>(ch + ('a' - 'A'));
		}
		return std::nullopt;
	};

	if (raw.size() == 36U) {
		std::string normalized;
		normalized.reserve(36U);
		for (std::size_t idx = 0U; idx < 36U; ++idx) {
			if (idx == 8U || idx == 13U || idx == 18U || idx == 23U) {
				if (raw[idx] != '-') {
					return std::nullopt;
				}
				normalized.push_back('-');
			} else {
				const std::optional<char> hex = lower_hex(raw[idx]);
				if (!hex.has_value()) {
					return std::nullopt;
				}
				normalized.push_back(*hex);
			}
		}
		return normalized;
	}

	if (raw.size() == 32U) {
		std::string normalized;
		normalized.reserve(36U);
		for (std::size_t idx = 0U; idx < 32U; ++idx) {
			if (idx == 8U || idx == 12U || idx == 16U || idx == 20U) {
				normalized.push_back('-');
			}
			const std::optional<char> hex = lower_hex(raw[idx]);
			if (!hex.has_value()) {
				return std::nullopt;
			}
			normalized.push_back(*hex);
		}
		return normalized;
	}

	return std::nullopt;
}

bool is_canonical_apple_debug_uuid(std::string_view uuid) noexcept {
	if (uuid.size() != 36U) {
		return false;
	}
	for (std::size_t idx = 0U; idx < 36U; ++idx) {
		const char ch = uuid[idx];
		if (idx == 8U || idx == 13U || idx == 18U || idx == 23U) {
			if (ch != '-') {
				return false;
			}
		} else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
			return false;
		}
	}
	return true;
}

std::string format_apple_instruction_address(uint64_t address) {
	char buffer[24]{};
	const int written =
		std::snprintf(buffer, sizeof(buffer), "0x%llx", static_cast<unsigned long long>(address));
	if (written <= 0) {
		return "0x0";
	}
	return std::string(buffer, static_cast<std::size_t>(written));
}

AppleBridgeCapabilities query_apple_bridge_capabilities() noexcept {
	AppleBridgeCapabilities caps;
	caps.bridge_version = "0.1.0";
	caps.crash_backend = "KSCrash";
	caps.crash_backend_version = "2.6.1";
	caps.swiftgodot_embedding_owner = kSwiftGodotSoleEmbeddingOwner;
	caps.bundles_swiftgodot_framework = false;

#ifdef __APPLE__
#if TARGET_OS_IPHONE
	caps.platform_name = "iOS";
#else
	caps.platform_name = "macOS";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
	caps.architecture = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	caps.architecture = "x86_64";
#else
	caps.architecture = "unknown";
#endif
	caps.kscrash_supported = true;
	caps.metrickit_supported = true;
	caps.macho_enumeration_supported = true;
#else
	caps.platform_name = "non-apple";
	caps.architecture = "unknown";
#endif
	return caps;
}

AppleHostMetadata query_apple_host_metadata() {
	AppleHostMetadata meta;
#ifdef __APPLE__
	meta.available = true;
#if TARGET_OS_IPHONE
	meta.os_name = "iOS";
#else
	meta.os_name = "macOS";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
	meta.architecture = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	meta.architecture = "x86_64";
#else
	meta.architecture = "unknown";
#endif
	meta.os_version = read_sysctl_string("kern.osproductversion");
	meta.os_build = read_sysctl_string("kern.osversion");
#if TARGET_OS_IPHONE
	meta.device_model = read_sysctl_string("hw.machine");
#else
	meta.device_model = read_sysctl_string("hw.model");
	if (meta.device_model.empty()) {
		meta.device_model = read_sysctl_string("hw.machine");
	}
#endif
	uint64_t memsize = 0U;
	std::size_t memsize_len = sizeof(memsize);
	if (sysctlbyname("hw.memsize", &memsize, &memsize_len, nullptr, 0U) == 0) {
		meta.physical_memory_bytes = memsize;
	}
	int32_t ncpu = 0;
	std::size_t ncpu_len = sizeof(ncpu);
	if (sysctlbyname("hw.ncpu", &ncpu, &ncpu_len, nullptr, 0U) == 0 && ncpu > 0) {
		meta.processor_count = static_cast<uint32_t>(ncpu);
	}
	meta.process_id = static_cast<int64_t>(getpid());
	meta.debugger_attached = is_apple_debugger_attached();
#endif
	return meta;
}

std::vector<core::DebugImageRecord> enumerate_apple_macho_images() {
	std::vector<core::DebugImageRecord> images;
#ifdef __APPLE__
	const uint32_t count = _dyld_image_count();
	images.reserve(count);
	for (uint32_t idx = 0U; idx < count; ++idx) {
		const struct mach_header *header = _dyld_get_image_header(idx);
		if (header == nullptr) {
			continue;
		}
		if (header->magic != MH_MAGIC_64 && header->magic != MH_CIGAM_64) {
			continue;
		}
		const auto *header64 = reinterpret_cast<const struct mach_header_64 *>(header);
		const auto *cursor = reinterpret_cast<const uint8_t *>(header64 + 1);

		std::string debug_id;
		uint64_t text_size = 0U;
		uint64_t text_vmaddr = 0U;

		for (uint32_t cmd_idx = 0U; cmd_idx < header64->ncmds; ++cmd_idx) {
			const auto *load_cmd = reinterpret_cast<const struct load_command *>(cursor);
			if (load_cmd->cmdsize < sizeof(struct load_command)) {
				break;
			}
			if (load_cmd->cmd == LC_UUID && load_cmd->cmdsize >= sizeof(struct uuid_command)) {
				const auto *uuid_cmd = reinterpret_cast<const struct uuid_command *>(cursor);
				debug_id = format_uuid_bytes(uuid_cmd->uuid);
			} else if (load_cmd->cmd == LC_SEGMENT_64 &&
					   load_cmd->cmdsize >= sizeof(struct segment_command_64)) {
				const auto *seg_cmd = reinterpret_cast<const struct segment_command_64 *>(cursor);
				if (std::strncmp(seg_cmd->segname, "__TEXT", sizeof(seg_cmd->segname)) == 0) {
					text_size = seg_cmd->vmsize;
					text_vmaddr = seg_cmd->vmaddr;
				}
			}
			cursor += load_cmd->cmdsize;
		}

		if (debug_id.empty()) {
			continue;
		}
		const char *raw_name = _dyld_get_image_name(idx);
		core::DebugImageRecord record;
		record.type = "macho";
		record.debug_id = debug_id;
		record.code_id = strip_hyphens(debug_id);
		record.code_file = raw_name != nullptr ? std::string(raw_name) : std::string{};
		record.image_address = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(header));
		record.image_size = text_size;
		record.image_vm_address = text_vmaddr;
		images.push_back(std::move(record));
	}
#endif
	return images;
}

AppleEmbeddingCheckResult
validate_swiftgodot_single_embedding(const std::vector<std::string> &paths) {
	AppleEmbeddingCheckResult result;
	result.expected_owner = std::string(kSwiftGodotSoleEmbeddingOwner);
	result.valid = true;

	std::set<std::string> unique_normalized;
	for (const std::string &path : paths) {
		const std::string lowered = ascii_lower(path);
		const bool is_swiftgodot = lowered.find("swiftgodot.framework") != std::string::npos ||
								   lowered.find("swiftgodot.xcframework") != std::string::npos ||
								   lowered.ends_with("/libswiftgodot.dylib");
		if (!is_swiftgodot) {
			continue;
		}
		result.detected_paths.push_back(path);
		if (lowered.find("addons/observe") != std::string::npos ||
			lowered.find("observeapple") != std::string::npos) {
			result.valid = false;
			result.violation_reason =
				"Observe artifact must never bundle SwiftGodot.framework; sole owner is "
				"SwiftGodotEmbed";
			return result;
		}
		unique_normalized.insert(lowered);
	}

	if (unique_normalized.size() > 1U) {
		result.valid = false;
		result.violation_reason =
			"Detected multiple SwiftGodot.framework embeddings; sole owner must be SwiftGodotEmbed";
	}
	return result;
}

core::Status parse_apple_kscrash_report_json(std::string_view json_payload,
											 core::CrashArtifactRecord &out_record,
											 const AppleKSCrashParseOptions &options) {
	out_record = core::CrashArtifactRecord{};
	if (json_payload.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "KSCrash JSON payload is empty");
	}
	if (json_payload.size() > options.max_report_bytes) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "KSCrash JSON payload exceeds configured size cap");
	}

	ParsedJson root;
	BoundedJsonParser parser(json_payload, options.max_json_depth);
	core::Status parse_status = parser.parse(root);
	if (!parse_status.ok()) {
		return parse_status;
	}
	const ParsedJson::Object *root_obj = root.as_object();
	if (root_obj == nullptr) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "KSCrash JSON root must be an object");
	}

	const ParsedJson *report_field = find_field(*root_obj, "report");
	const ParsedJson *crash_field = find_field(*root_obj, "crash");
	if (report_field == nullptr || !report_field->is_object() || crash_field == nullptr ||
		!crash_field->is_object()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "KSCrash report missing required 'report' or 'crash' object");
	}
	const ParsedJson::Object &report_obj = *report_field->as_object();
	const ParsedJson::Object &crash_obj = *crash_field->as_object();

	const ParsedJson *error_field = find_field(crash_obj, "error");
	if (error_field == nullptr || !error_field->is_object()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "KSCrash report missing required 'crash.error' object");
	}
	const ParsedJson::Object &error_obj = *error_field->as_object();

	const std::string error_type = get_string_field(error_obj, "type");
	const std::string monitor_id = ascii_lower(get_string_field(report_obj, "monitor_id"));
	if (monitor_id.find("metrickit") != std::string::npos) {
		out_record.kind = core::CrashArtifactKind::AppleMetricKit;
	} else if (error_type == "hang" || error_type == "deadlock") {
		out_record.kind = core::CrashArtifactKind::AppleHang;
	} else {
		out_record.kind = core::CrashArtifactKind::NativeCrash;
	}

	// Determine fatality and enforce hang timeout threshold for non-fatal hangs.
	bool is_fatal = (error_type != "user");
	if (const std::optional<bool> explicit_fatal = get_bool_field(error_obj, "is_fatal")) {
		is_fatal = *explicit_fatal;
	} else if (out_record.kind == core::CrashArtifactKind::AppleHang) {
		if (const ParsedJson *hang_field = find_field(error_obj, "hang")) {
			if (const ParsedJson::Object *hang_obj = hang_field->as_object()) {
				is_fatal = !get_bool_field(*hang_obj, "hang_recovered").value_or(false);
			}
		}
	}

	if (out_record.kind == core::CrashArtifactKind::AppleHang && !is_fatal) {
		if (const ParsedJson *hang_field = find_field(error_obj, "hang")) {
			if (const ParsedJson::Object *hang_obj = hang_field->as_object()) {
				const uint64_t start_ns =
					get_uint64_field(*hang_obj, "hang_start_nanos").value_or(0U);
				const uint64_t end_ns = get_uint64_field(*hang_obj, "hang_end_nanos").value_or(0U);
				const uint64_t duration_ms =
					(end_ns >= start_ns) ? ((end_ns - start_ns) / 1'000'000ULL) : 0ULL;
				if (duration_ms < options.hang_timeout_milliseconds) {
					return core::Status::failure(core::ErrorCode::FilteredOut,
												 "Non-fatal hang duration is below threshold");
				}
			}
		}
	}

	out_record.fatal = is_fatal;
	out_record.recovery_id = get_string_field(report_obj, "id");
	if (out_record.recovery_id.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "KSCrash report missing non-empty 'report.id'");
	}
	out_record.timestamp_seconds = extract_kscrash_timestamp(report_obj);

	// Binary images with strict 36-char lowercase UUID normalization & validation.
	if (const ParsedJson *images_field = find_field(*root_obj, "binary_images")) {
		const ParsedJson::Array *images_array = images_field->as_array();
		if (images_array == nullptr) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "KSCrash 'binary_images' must be an array");
		}
		out_record.debug_images.reserve(images_array->size());
		for (const ParsedJson &img_entry : *images_array) {
			const ParsedJson::Object *img_obj = img_entry.as_object();
			if (img_obj == nullptr) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "KSCrash binary image entry must be an object");
			}
			const std::string raw_uuid = get_string_field(*img_obj, "uuid");
			if (raw_uuid.empty()) {
				continue;
			}
			const std::optional<std::string> normalized = normalize_apple_debug_uuid(raw_uuid);
			if (!normalized.has_value()) {
				return core::Status::failure(
					core::ErrorCode::InvalidArgument,
					"KSCrash binary image contains invalid UUID (expected 36-char UUID)");
			}
			core::DebugImageRecord image;
			image.type = "macho";
			image.debug_id = *normalized;
			image.code_id = strip_hyphens(*normalized);
			image.code_file = get_string_field(*img_obj, "name");
			image.image_address = get_uint64_field(*img_obj, "image_addr").value_or(0U);
			image.image_size = get_uint64_field(*img_obj, "image_size").value_or(0U);
			image.image_vm_address = get_uint64_field(*img_obj, "image_vmaddr").value_or(0U);
			out_record.debug_images.push_back(std::move(image));
		}
	}

	// Threads and stack frames (preserving raw instruction_addr without subtracting 1).
	if (const ParsedJson *threads_field = find_field(crash_obj, "threads")) {
		const ParsedJson::Array *threads_array = threads_field->as_array();
		if (threads_array == nullptr) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "KSCrash 'crash.threads' must be an array");
		}
		out_record.threads.reserve(threads_array->size());
		for (const ParsedJson &thread_entry : *threads_array) {
			const ParsedJson::Object *thread_obj = thread_entry.as_object();
			if (thread_obj == nullptr) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "KSCrash thread entry must be an object");
			}
			core::ThreadRecord thread;
			const int64_t thread_idx = get_int64_field(*thread_obj, "index").value_or(0);
			thread.id = std::to_string(thread_idx);
			thread.name = get_string_field(*thread_obj, "name",
										   get_string_field(*thread_obj, "dispatch_queue"));
			thread.crashed = get_bool_field(*thread_obj, "crashed").value_or(false);
			thread.current = get_bool_field(*thread_obj, "current_thread").value_or(false);

			if (const ParsedJson *bt_field = find_field(*thread_obj, "backtrace")) {
				if (const ParsedJson::Object *bt_obj = bt_field->as_object()) {
					if (const ParsedJson *contents_field = find_field(*bt_obj, "contents")) {
						const ParsedJson::Array *contents = contents_field->as_array();
						if (contents == nullptr) {
							return core::Status::failure(
								core::ErrorCode::InvalidArgument,
								"KSCrash backtrace 'contents' must be an array");
						}
						thread.frames.reserve(contents->size());
						for (const ParsedJson &frame_entry : *contents) {
							const ParsedJson::Object *frame_obj = frame_entry.as_object();
							if (frame_obj == nullptr) {
								return core::Status::failure(
									core::ErrorCode::InvalidArgument,
									"KSCrash frame entry must be an object");
							}
							const std::optional<uint64_t> instr_addr =
								get_uint64_field(*frame_obj, "instruction_addr");
							if (!instr_addr.has_value()) {
								return core::Status::failure(
									core::ErrorCode::InvalidArgument,
									"KSCrash frame missing numeric 'instruction_addr'");
							}
							core::StackFrameRecord frame;
							frame.instruction_address =
								format_apple_instruction_address(*instr_addr);
							frame.address_mode = "abs";
							frame.package = get_string_field(*frame_obj, "object_name");
							frame.function = get_string_field(*frame_obj, "symbol_name");
							if (const std::optional<uint64_t> sym_addr =
									get_uint64_field(*frame_obj, "symbol_addr")) {
								if (*sym_addr != 0U) {
									frame.symbol_address =
										format_apple_instruction_address(*sym_addr);
								}
							}
							thread.frames.push_back(std::move(frame));
						}
					}
				}
			}
			out_record.threads.push_back(std::move(thread));
		}
	}

	// Error classification & primary exception record.
	std::string exc_type = "UnknownCrash";
	std::string exc_message = get_string_field(error_obj, "reason");
	std::string mechanism = "apple_kscrash";

	if (error_type == "mach") {
		mechanism = "mach";
		exc_type = "EXC_BAD_ACCESS";
		if (const ParsedJson *mach_field = find_field(error_obj, "mach")) {
			if (const ParsedJson::Object *mach_obj = mach_field->as_object()) {
				exc_type = get_string_field(*mach_obj, "exception_name", exc_type);
				if (exc_message.empty()) {
					exc_message = get_string_field(*mach_obj, "code_name", exc_type);
				}
			}
		}
	} else if (error_type == "signal") {
		mechanism = "signal";
		exc_type = "SIGABRT";
		if (const ParsedJson *sig_field = find_field(error_obj, "signal")) {
			if (const ParsedJson::Object *sig_obj = sig_field->as_object()) {
				exc_type = get_string_field(*sig_obj, "name", exc_type);
				if (exc_message.empty()) {
					exc_message = get_string_field(*sig_obj, "code_name", exc_type);
				}
			}
		}
	} else if (error_type == "nsexception") {
		mechanism = "nsexception";
		exc_type = "NSException";
		if (const ParsedJson *ns_field = find_field(error_obj, "nsexception")) {
			if (const ParsedJson::Object *ns_obj = ns_field->as_object()) {
				exc_type = get_string_field(*ns_obj, "name", exc_type);
				if (exc_message.empty()) {
					exc_message = get_string_field(*ns_obj, "reason", exc_type);
				}
			}
		}
	} else if (error_type == "cpp_exception") {
		mechanism = "cpp_exception";
		exc_type = "C++Exception";
		if (const ParsedJson *cpp_field = find_field(error_obj, "cpp_exception")) {
			if (const ParsedJson::Object *cpp_obj = cpp_field->as_object()) {
				exc_type = get_string_field(*cpp_obj, "name", exc_type);
			}
		}
	} else if (error_type == "user") {
		mechanism = "user_reported";
		exc_type = "UserException";
		if (const ParsedJson *usr_field = find_field(error_obj, "user_reported")) {
			if (const ParsedJson::Object *usr_obj = usr_field->as_object()) {
				exc_type = get_string_field(*usr_obj, "name", exc_type);
			}
		}
	} else if (error_type == "hang" || error_type == "deadlock") {
		mechanism = "apple_watchdog";
		exc_type = "AppHang";
		if (exc_message.empty()) {
			exc_message = "Main thread app hang detected";
		}
	} else if (error_type == "termination" || error_type == "memory_termination" ||
			   error_type == "resource_termination") {
		mechanism = "apple_termination";
		exc_type = "OSTermination";
	} else if (!error_type.empty()) {
		exc_type = error_type;
	}
	if (exc_message.empty()) {
		exc_message = exc_type;
	}

	out_record.signal_or_exception_type = exc_type;
	out_record.message = exc_message;
	out_record.mechanism_type = mechanism;

	const ParsedJson::Object *system_obj = nullptr;
	if (const ParsedJson *sys_field = find_field(*root_obj, "system")) {
		system_obj = sys_field->as_object();
	}
	const ParsedJson::Object *user_obj = nullptr;
	if (const ParsedJson *user_field = find_field(*root_obj, "user")) {
		user_obj = user_field->as_object();
	}

	// Frozen session/common/device metadata from KSCrash+UserInfo with system fallback.
	auto read_user_or_system = [&](std::string_view user_key,
								   std::string_view fallback) -> std::string {
		if (user_obj != nullptr) {
			std::string val = get_string_field(*user_obj, user_key);
			if (!val.empty()) {
				return val;
			}
		}
		return std::string(fallback);
	};

	const std::string sys_release =
		system_obj != nullptr ? get_string_field(*system_obj, "CFBundleShortVersionString")
							  : std::string{};
	const std::string sys_dist =
		system_obj != nullptr ? get_string_field(*system_obj, "CFBundleVersion") : std::string{};
	const std::string sys_os_name =
		system_obj != nullptr ? get_string_field(*system_obj, "system_name") : std::string{};
	const std::string sys_os_version =
		system_obj != nullptr ? get_string_field(*system_obj, "system_version") : std::string{};
	const std::string sys_arch =
		system_obj != nullptr ? get_string_field(*system_obj, "cpu_arch") : std::string{};
	const std::string sys_model =
		system_obj != nullptr
			? get_string_field(*system_obj, "machine", get_string_field(*system_obj, "model"))
			: std::string{};
	std::string sys_pid;
	if (system_obj != nullptr) {
		if (const std::optional<int64_t> pid = get_int64_field(*system_obj, "process_id")) {
			sys_pid = std::to_string(*pid);
		}
	}

	out_record.frozen_metadata.project_identity =
		read_user_or_system("observe_project_identity", {});
	out_record.frozen_metadata.session_id = read_user_or_system("observe_session_id", {});
	if (user_obj != nullptr) {
		out_record.frozen_metadata.session_started_seconds =
			get_double_field(*user_obj, "observe_session_started_seconds").value_or(0.0);
	}
	out_record.frozen_metadata.common.service = read_user_or_system("observe_service", {});
	out_record.frozen_metadata.common.server_id = read_user_or_system("observe_server_id", {});
	out_record.frozen_metadata.common.environment = read_user_or_system("observe_environment", {});
	out_record.frozen_metadata.common.release = read_user_or_system("observe_release", sys_release);
	out_record.frozen_metadata.common.distribution =
		read_user_or_system("observe_distribution", sys_dist);
	out_record.frozen_metadata.os_name = read_user_or_system("observe_os_name", sys_os_name);
	out_record.frozen_metadata.os_version =
		read_user_or_system("observe_os_version", sys_os_version);
	out_record.frozen_metadata.architecture = read_user_or_system("observe_architecture", sys_arch);
	out_record.frozen_metadata.device_model =
		read_user_or_system("observe_device_model", sys_model);
	out_record.frozen_metadata.process_id = read_user_or_system("observe_process_id", sys_pid);

	core::ExceptionRecord exception;
	exception.type = exc_type;
	exception.value = exc_message;
	exception.module =
		system_obj != nullptr ? get_string_field(*system_obj, "CFBundleIdentifier") : std::string{};
	exception.mechanism_type = mechanism;
	exception.handled = !is_fatal;
	exception.frames = select_primary_thread_frames(out_record.threads);
	out_record.exceptions.push_back(std::move(exception));

	out_record.raw_attachment_filename = "kscrash-report.json";
	out_record.raw_attachment_content_type = "application/json";
	out_record.raw_attachment_type = "observe.apple.kscrash";
	out_record.raw_attachment_bytes.assign(reinterpret_cast<const uint8_t *>(json_payload.data()),
										   reinterpret_cast<const uint8_t *>(json_payload.data()) +
											   json_payload.size());

	return core::Status::success();
}

core::Status
parse_apple_metrickit_diagnostic_json(std::string_view json_payload,
									  std::vector<core::CrashArtifactRecord> &out_records,
									  const AppleMetricKitParseOptions &options) {
	out_records.clear();
	if (json_payload.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "MetricKit diagnostic JSON payload is empty");
	}
	if (json_payload.size() > options.max_payload_bytes) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "MetricKit diagnostic JSON exceeds configured size cap");
	}

	ParsedJson root;
	BoundedJsonParser parser(json_payload, options.max_json_depth);
	core::Status parse_status = parser.parse(root);
	if (!parse_status.ok()) {
		return parse_status;
	}
	const ParsedJson::Object *root_obj = root.as_object();
	if (root_obj == nullptr) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "MetricKit diagnostic JSON root must be an object");
	}

	double timestamp_seconds = 0.0;
	if (const std::optional<double> end_ts =
			parse_utc_timestamp_string(get_string_field(*root_obj, "timeStampEnd"))) {
		timestamp_seconds = *end_ts;
	} else if (const std::optional<double> begin_ts =
				   parse_utc_timestamp_string(get_string_field(*root_obj, "timeStampBegin"))) {
		timestamp_seconds = *begin_ts;
	}

	const std::vector<uint8_t> raw_bytes(reinterpret_cast<const uint8_t *>(json_payload.data()),
										 reinterpret_cast<const uint8_t *>(json_payload.data()) +
											 json_payload.size());

	auto append_category = [&](std::string_view array_key, std::string_view category,
							   std::string_view mechanism, std::string_view filename_prefix,
							   bool is_fatal) -> core::Status {
		const ParsedJson *field = find_field(*root_obj, array_key);
		if (field == nullptr) {
			return core::Status::success();
		}
		const ParsedJson::Array *items = field->as_array();
		if (items == nullptr) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "MetricKit diagnostic array field has non-array type");
		}
		for (std::size_t idx = 0U; idx < items->size(); ++idx) {
			const ParsedJson::Object *diag_obj = (*items)[idx].as_object();
			if (diag_obj == nullptr) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "MetricKit diagnostic entry must be an object");
			}
			core::CrashArtifactRecord record;
			record.kind = core::CrashArtifactKind::AppleMetricKit;
			record.timestamp_seconds = timestamp_seconds;
			record.mechanism_type = std::string(mechanism);
			record.fatal = is_fatal;
			record.frozen_metadata = build_metrickit_metadata(*diag_obj);

			core::Status stack_status = extract_metrickit_call_stack_tree(
				*diag_obj, options.max_json_depth, record.threads, record.debug_images);
			if (!stack_status.ok()) {
				return stack_status;
			}
			const std::vector<core::StackFrameRecord> primary_frames =
				select_primary_thread_frames(record.threads);

			std::string type_name;
			std::string message;
			if (category == "crash") {
				std::optional<int64_t> sig = get_int64_field(*diag_obj, "signal");
				std::optional<int64_t> exc = get_int64_field(*diag_obj, "exceptionType");
				message = get_string_field(*diag_obj, "terminationReason");
				if (const ParsedJson *data_field = find_field(*diag_obj, "diagnosticData")) {
					if (const ParsedJson::Object *data_obj = data_field->as_object()) {
						if (!sig.has_value()) {
							sig = get_int64_field(*data_obj, "signal");
						}
						if (!exc.has_value()) {
							exc = get_int64_field(*data_obj, "exceptionType");
						}
						if (message.empty()) {
							message = get_string_field(*data_obj, "terminationReason");
						}
					}
				}
				if (sig.has_value()) {
					type_name = "MetricKitCrash(SIG" + std::to_string(*sig) + ")";
				} else if (exc.has_value()) {
					type_name = "MetricKitCrash(EXC_" + std::to_string(*exc) + ")";
				} else {
					type_name = "MetricKitCrash";
				}
				if (message.empty()) {
					message = "Apple MetricKit crash diagnostic";
				}
			} else if (category == "hang") {
				type_name = "MetricKitHang";
				const std::string duration = get_string_field(*diag_obj, "hangDuration");
				message = duration.empty() ? "Apple MetricKit hang diagnostic"
										   : ("Apple MetricKit hang diagnostic (" + duration + ")");
			} else if (category == "cpu") {
				type_name = "MetricKitCPUException";
				const std::string cpu_time = get_string_field(*diag_obj, "totalCPUTime");
				message = cpu_time.empty()
							  ? "Apple MetricKit CPU exception diagnostic"
							  : ("Apple MetricKit CPU exception diagnostic (cpu=" + cpu_time + ")");
			} else {
				type_name = "MetricKitDiskWriteException";
				const std::string writes = get_string_field(*diag_obj, "totalWritesCaused");
				message =
					writes.empty()
						? "Apple MetricKit disk write exception diagnostic"
						: ("Apple MetricKit disk write exception diagnostic (writes=" + writes +
						   ")");
			}

			record.signal_or_exception_type = type_name;
			record.message = message;
			const std::string primary_addr =
				primary_frames.empty() ? "0x0" : primary_frames.front().instruction_address;
			record.recovery_id = make_metrickit_recovery_id(
				category, timestamp_seconds, idx, record.frozen_metadata.process_id, primary_addr);

			core::ExceptionRecord exception;
			exception.type = type_name;
			exception.value = message;
			if (const ParsedJson *meta_field = find_field(*diag_obj, "diagnosticMetaData")) {
				if (const ParsedJson::Object *meta_obj = meta_field->as_object()) {
					exception.module = get_string_field(*meta_obj, "bundleIdentifier");
				}
			}
			exception.mechanism_type = std::string(mechanism);
			exception.handled = !is_fatal;
			exception.frames = primary_frames;
			record.exceptions.push_back(std::move(exception));

			record.raw_attachment_filename =
				std::string(filename_prefix) + "-" + std::to_string(idx) + ".json";
			record.raw_attachment_content_type = "application/json";
			record.raw_attachment_type = "observe.apple.metrickit";
			record.raw_attachment_bytes = raw_bytes;
			out_records.push_back(std::move(record));
		}
		return core::Status::success();
	};

	core::Status status = append_category("crashDiagnostics", "crash", "apple_metrickit_crash",
										  "metrickit-crash", true);
	if (!status.ok()) {
		out_records.clear();
		return status;
	}

	const bool suppress_hangs =
		options.watchdog_hang_tracking_enabled && options.deduplicate_hangs_with_watchdog;
	if (!suppress_hangs) {
		status = append_category("hangDiagnostics", "hang", "apple_metrickit_hang",
								 "metrickit-hang", false);
		if (!status.ok()) {
			out_records.clear();
			return status;
		}
	}

	status = append_category("cpuExceptionDiagnostics", "cpu", "apple_metrickit_cpu",
							 "metrickit-cpu", false);
	if (!status.ok()) {
		out_records.clear();
		return status;
	}

	status = append_category("diskWriteExceptionDiagnostics", "disk_write",
							 "apple_metrickit_disk_write", "metrickit-disk-write", false);
	if (!status.ok()) {
		out_records.clear();
		return status;
	}

	return core::Status::success();
}

namespace {

void append_json_escaped_string(std::string &out, std::string_view value) {
	out.push_back('"');
	for (const unsigned char ch : value) {
		switch (ch) {
		case '"':
			out.append("\\\"");
			break;
		case '\\':
			out.append("\\\\");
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
			if (ch >= 0x20U) {
				out.push_back(static_cast<char>(ch));
			}
			break;
		}
	}
	out.push_back('"');
}

std::string serialize_apple_frozen_metadata_json(const core::FrozenSessionMetadata &metadata) {
	std::string out;
	out.reserve(512U);
	out.push_back('{');
	out.append("\"project_identity\":");
	append_json_escaped_string(out, metadata.project_identity);
	out.append(",\"session_id\":");
	append_json_escaped_string(out, metadata.session_id);
	out.append(",\"session_started_seconds\":");
	if (std::isfinite(metadata.session_started_seconds) && metadata.session_started_seconds > 0.0) {
		char buffer[64]{};
		const int len =
			std::snprintf(buffer, sizeof(buffer), "%.6f", metadata.session_started_seconds);
		out.append(len > 0 ? std::string_view(buffer, static_cast<std::size_t>(len))
						   : std::string_view("0"));
	} else {
		out.push_back('0');
	}
	out.append(",\"service\":");
	append_json_escaped_string(out, metadata.common.service);
	out.append(",\"server_id\":");
	append_json_escaped_string(out, metadata.common.server_id);
	out.append(",\"environment\":");
	append_json_escaped_string(out, metadata.common.environment);
	out.append(",\"release\":");
	append_json_escaped_string(out, metadata.common.release);
	out.append(",\"distribution\":");
	append_json_escaped_string(out, metadata.common.distribution);
	out.append(",\"os_name\":");
	append_json_escaped_string(out, metadata.os_name);
	out.append(",\"os_version\":");
	append_json_escaped_string(out, metadata.os_version);
	out.append(",\"architecture\":");
	append_json_escaped_string(out, metadata.architecture);
	out.append(",\"device_model\":");
	append_json_escaped_string(out, metadata.device_model);
	out.append(",\"process_id\":");
	append_json_escaped_string(out, metadata.process_id);
	out.push_back('}');
	return out;
}

#ifdef __APPLE__
template <typename FnPtr> FnPtr resolve_apple_cabi_symbol(const char *symbol_name) noexcept {
	void *symbol = ::dlsym(RTLD_DEFAULT, symbol_name);
	if (symbol == nullptr) {
		return nullptr;
	}
	FnPtr fn = nullptr;
	std::memcpy(&fn, &symbol, sizeof(fn));
	return fn;
}
#endif

} // namespace

AppleBridgeRuntimeStatus query_apple_bridge_runtime_status() {
	AppleBridgeRuntimeStatus status{};
#ifdef __APPLE__
	using VersionFn = char *(*)();
	using FreeFn = void (*)(char *);
	using VerifyEmbeddingFn = int32_t (*)();
	const auto version_fn = resolve_apple_cabi_symbol<VersionFn>("observe_apple_bridge_version");
	const auto free_fn = resolve_apple_cabi_symbol<FreeFn>("observe_apple_free_string");
	const auto verify_fn = resolve_apple_cabi_symbol<VerifyEmbeddingFn>(
		"observe_apple_verify_single_swiftgodot_embedding");
	if (version_fn == nullptr || free_fn == nullptr || verify_fn == nullptr) {
		return status;
	}
	status.loaded = true;
	if (verify_fn() != 1) {
		status.diagnostic =
			"ObserveApple bridge failed single SwiftGodot.framework embedding verification";
		return status;
	}
	char *raw_version = version_fn();
	if (raw_version == nullptr || raw_version[0] == '\0') {
		if (raw_version != nullptr) {
			free_fn(raw_version);
		}
		status.diagnostic = "ObserveApple bridge returned an empty bridge version";
		return status;
	}
	status.bridge_version.assign(raw_version);
	free_fn(raw_version);
	status.valid = true;
#endif
	return status;
}

core::Status install_apple_crash_handler(const AppleCrashHandlerConfig &config) {
	if (config.running_in_editor && !config.crash_capture_in_editor) {
		return core::Status::failure(
			core::ErrorCode::Disabled,
			"Apple native crash capture is disabled in the editor by default");
	}
	if (config.install_path.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Apple KSCrash install_path must not be empty");
	}
#ifdef __APPLE__
	using InstallFn =
		int32_t (*)(const char *, bool, bool, uint32_t, bool, const char *, std::size_t);
	const auto install_fn = resolve_apple_cabi_symbol<InstallFn>("observe_apple_install_kscrash");
	if (install_fn == nullptr) {
		return core::Status::failure(
			core::ErrorCode::Unavailable,
			"ObserveApple Swift bridge is not loaded; Apple crash capture unavailable");
	}
	const std::string metadata_json = serialize_apple_frozen_metadata_json(config.frozen_metadata);
	const int32_t result =
		install_fn(config.install_path.c_str(), true, config.app_hang_tracking_enabled,
				   config.app_hang_timeout_milliseconds, config.suppress_under_debugger,
				   metadata_json.data(), metadata_json.size());
	if (result == 1) {
		return core::Status::failure(
			core::ErrorCode::Disabled,
			"Apple native crash capture is suppressed while a debugger is attached");
	}
	if (result != 0) {
		return core::Status::failure(core::ErrorCode::InternalError,
									 "Apple KSCrash installation failed");
	}
	return core::Status::success();
#else
	(void)serialize_apple_frozen_metadata_json;
	return core::Status::failure(core::ErrorCode::Unavailable,
								 "Apple KSCrash bridge is only available on Apple targets");
#endif
}

core::Status update_apple_crash_frozen_metadata(const core::FrozenSessionMetadata &metadata) {
#ifdef __APPLE__
	using UpdateFn = int32_t (*)(const char *, std::size_t);
	const auto update_fn =
		resolve_apple_cabi_symbol<UpdateFn>("observe_apple_update_frozen_metadata");
	if (update_fn == nullptr) {
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "ObserveApple Swift bridge is not loaded");
	}
	const std::string metadata_json = serialize_apple_frozen_metadata_json(metadata);
	return update_fn(metadata_json.data(), metadata_json.size()) == 0
			   ? core::Status::success()
			   : core::Status::failure(core::ErrorCode::InternalError,
									   "Failed to update Apple frozen crash metadata");
#else
	(void)metadata;
	return core::Status::failure(core::ErrorCode::Unavailable,
								 "Apple KSCrash bridge is only available on Apple targets");
#endif
}

core::Status uninstall_apple_crash_handler() noexcept {
#ifdef __APPLE__
	using DetachFn = int32_t (*)();
	const auto detach_fn = resolve_apple_cabi_symbol<DetachFn>("observe_apple_detach_kscrash");
	if (detach_fn != nullptr) {
		(void)detach_fn();
	}
#endif
	return core::Status::success();
}

AppleCrashDiscoveryResult discover_apple_crash_artifacts(const AppleKSCrashParseOptions &options) {
	AppleCrashDiscoveryResult result;
#ifdef __APPLE__
	using DiscoverFn = char *(*)();
	using FreeFn = void (*)(char *);
	const auto discover_fn = resolve_apple_cabi_symbol<DiscoverFn>(
		"observe_apple_discover_pending_kscrash_reports_json");
	const auto free_fn = resolve_apple_cabi_symbol<FreeFn>("observe_apple_free_string");
	if (discover_fn == nullptr || free_fn == nullptr) {
		return result;
	}
	char *raw_json = discover_fn();
	if (raw_json == nullptr) {
		return result;
	}
	const std::string payload(raw_json);
	free_fn(raw_json);

	ParsedJson root;
	BoundedJsonParser parser(payload, options.max_json_depth);
	const core::Status parse_status = parser.parse(root);
	if (!parse_status.ok()) {
		result.diagnostics.push_back("Failed to parse pending Apple KSCrash discovery payload");
		return result;
	}
	const ParsedJson::Array *items = root.as_array();
	if (items == nullptr) {
		return result;
	}
	for (const ParsedJson &entry : *items) {
		const ParsedJson::Object *obj = entry.as_object();
		if (obj == nullptr) {
			continue;
		}
		const std::optional<int64_t> report_id = get_int64_field(*obj, "report_id");
		const std::string raw_report = get_string_field(*obj, "raw_report_json");
		if (!report_id.has_value() || raw_report.empty()) {
			continue;
		}
		core::CrashArtifactRecord record{};
		const core::Status report_status =
			parse_apple_kscrash_report_json(raw_report, record, options);
		if (report_status.ok()) {
			DiscoveredAppleCrashArtifact discovered{};
			discovered.artifact = std::move(record);
			discovered.source_token = std::to_string(*report_id);
			result.artifacts.push_back(std::move(discovered));
		} else if (report_status.code != core::ErrorCode::FilteredOut &&
				   result.diagnostics.size() < 16U) {
			result.diagnostics.push_back("Rejected malformed Apple KSCrash report " +
										 std::to_string(*report_id) + ": " + report_status.message);
		}
	}
#else
	(void)options;
#endif
	return result;
}

core::Status delete_apple_crash_artifact_by_token(std::string_view source_token) noexcept {
	if (source_token.empty()) {
		return core::Status::success();
	}
	int64_t report_id = 0;
	const auto [ptr, ec] =
		std::from_chars(source_token.data(), source_token.data() + source_token.size(), report_id);
	if (ec != std::errc{} || ptr != source_token.data() + source_token.size() || report_id < 0) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Invalid Apple KSCrash report identifier");
	}
#ifdef __APPLE__
	using DeleteFn = int32_t (*)(int64_t);
	const auto delete_fn =
		resolve_apple_cabi_symbol<DeleteFn>("observe_apple_delete_kscrash_report");
	if (delete_fn == nullptr) {
		return core::Status::failure(core::ErrorCode::Unavailable,
									 "ObserveApple Swift bridge is not loaded");
	}
	return delete_fn(report_id) == 0
			   ? core::Status::success()
			   : core::Status::failure(core::ErrorCode::IoError,
									   "Failed to delete Apple KSCrash report");
#else
	return core::Status::success();
#endif
}

} // namespace observe::platform
