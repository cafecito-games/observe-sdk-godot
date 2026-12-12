// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_crash_android.h"

#include "core/observe_ids.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <variant>

#if defined(__ANDROID__)
#include <elf.h>
#include <libunwind.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <sys/syscall.h>
#include <ucontext.h>
#endif

namespace observe::platform {

namespace {

constexpr std::size_t kMaxJsonDepth = 32U;
constexpr std::size_t kMaxAttachmentBytes = std::size_t{1024} * 1024U;
constexpr std::size_t kMaxParsedExceptions = 8U;
constexpr std::size_t kMaxParsedFrames = 256U;
constexpr std::size_t kMaxParsedThreads = 64U;
constexpr std::size_t kMaxParsedImages = 256U;
constexpr char kHexChars[] = "0123456789abcdef";

void append_hex_byte(std::string &out, uint8_t value) {
	out.push_back(kHexChars[(value >> 4U) & 0x0FU]);
	out.push_back(kHexChars[value & 0x0FU]);
}

std::string sanitize_summary_field(std::string_view raw) {
	std::string out;
	out.reserve(raw.size());
	for (char ch : raw) {
		const unsigned char uch = static_cast<unsigned char>(ch);
		if (ch == '|' || uch < 0x20U || uch == 0x7FU) {
			continue;
		}
		out.push_back(ch);
	}
	return out;
}

std::string truncate_utf8(std::string_view input, std::size_t max_bytes) {
	if (input.size() <= max_bytes) {
		return std::string(input);
	}
	std::size_t end = max_bytes;
	while (end > 0U && (static_cast<unsigned char>(input[end]) & 0xC0U) == 0x80U) {
		--end;
	}
	return std::string(input.substr(0U, end));
}

// Minimal self-contained bounded JSON DOM and recursive-descent parser for recovery artifacts.
struct ParsedJson {
	using Array = std::vector<ParsedJson>;
	using Object = std::map<std::string, ParsedJson>;
	using Variant = std::variant<std::monostate, bool, int64_t, double, std::string, Array, Object>;

	Variant data;

	[[nodiscard]] const Object *as_object() const noexcept {
		return std::get_if<Object>(&data);
	}
	[[nodiscard]] const Array *as_array() const noexcept {
		return std::get_if<Array>(&data);
	}
	[[nodiscard]] const std::string *as_string() const noexcept {
		return std::get_if<std::string>(&data);
	}
	[[nodiscard]] const bool *as_bool() const noexcept {
		return std::get_if<bool>(&data);
	}
	[[nodiscard]] std::optional<double> as_double() const noexcept {
		if (const auto *dbl = std::get_if<double>(&data)) {
			return *dbl;
		}
		if (const auto *integer = std::get_if<int64_t>(&data)) {
			return static_cast<double>(*integer);
		}
		return std::nullopt;
	}
	[[nodiscard]] std::optional<int64_t> as_int64() const noexcept {
		if (const auto *integer = std::get_if<int64_t>(&data)) {
			return *integer;
		}
		if (const auto *dbl = std::get_if<double>(&data)) {
			if (std::isfinite(*dbl)) {
				return static_cast<int64_t>(*dbl);
			}
		}
		return std::nullopt;
	}
	[[nodiscard]] std::optional<uint64_t> as_uint64() const noexcept {
		if (const auto *integer = std::get_if<int64_t>(&data)) {
			if (*integer >= 0) {
				return static_cast<uint64_t>(*integer);
			}
			return std::nullopt;
		}
		if (const auto *dbl = std::get_if<double>(&data)) {
			if (std::isfinite(*dbl) && *dbl >= 0.0) {
				return static_cast<uint64_t>(*dbl);
			}
		}
		return std::nullopt;
	}
};

class BoundedJsonParser {
public:
	explicit BoundedJsonParser(std::string_view input) noexcept : input_(input) {}

	[[nodiscard]] core::Status parse(ParsedJson &out) {
		skip_ws();
		const core::Status status = parse_value(out, 0U);
		if (!status.ok()) {
			return status;
		}
		skip_ws();
		if (pos_ != input_.size()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "Unexpected trailing characters after JSON document");
		}
		return core::Status::success();
	}

private:
	void skip_ws() noexcept {
		while (pos_ < input_.size()) {
			const char ch = input_[pos_];
			if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
				++pos_;
			} else {
				break;
			}
		}
	}

	[[nodiscard]] core::Status parse_value(ParsedJson &out, std::size_t depth) {
		if (depth > kMaxJsonDepth) {
			return core::Status::failure(core::ErrorCode::DepthLimitExceeded,
										 "Recovery artifact JSON exceeded nesting limit");
		}
		skip_ws();
		if (pos_ >= input_.size()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "Unexpected end of JSON input");
		}
		const char ch = input_[pos_];
		if (ch == '{') {
			return parse_object(out, depth + 1U);
		}
		if (ch == '[') {
			return parse_array(out, depth + 1U);
		}
		if (ch == '"') {
			std::string str;
			const core::Status st = parse_string(str);
			if (!st.ok()) {
				return st;
			}
			out.data = std::move(str);
			return core::Status::success();
		}
		if (ch == 't') {
			if (input_.substr(pos_, 4U) == "true") {
				pos_ += 4U;
				out.data = true;
				return core::Status::success();
			}
			return core::Status::failure(core::ErrorCode::InvalidArgument, "Invalid JSON token");
		}
		if (ch == 'f') {
			if (input_.substr(pos_, 5U) == "false") {
				pos_ += 5U;
				out.data = false;
				return core::Status::success();
			}
			return core::Status::failure(core::ErrorCode::InvalidArgument, "Invalid JSON token");
		}
		if (ch == 'n') {
			if (input_.substr(pos_, 4U) == "null") {
				pos_ += 4U;
				out.data = std::monostate{};
				return core::Status::success();
			}
			return core::Status::failure(core::ErrorCode::InvalidArgument, "Invalid JSON token");
		}
		if (ch == '-' || (ch >= '0' && ch <= '9')) {
			return parse_number(out);
		}
		return core::Status::failure(core::ErrorCode::InvalidArgument, "Unexpected JSON character");
	}

	[[nodiscard]] core::Status parse_object(ParsedJson &out, std::size_t depth) {
		++pos_; // '{'
		ParsedJson::Object object;
		skip_ws();
		if (pos_ < input_.size() && input_[pos_] == '}') {
			++pos_;
			out.data = std::move(object);
			return core::Status::success();
		}
		while (pos_ < input_.size()) {
			skip_ws();
			if (pos_ >= input_.size() || input_[pos_] != '"') {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "Expected JSON object key string");
			}
			std::string key;
			core::Status st = parse_string(key);
			if (!st.ok()) {
				return st;
			}
			skip_ws();
			if (pos_ >= input_.size() || input_[pos_] != ':') {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "Expected ':' after JSON object key");
			}
			++pos_;
			ParsedJson value;
			st = parse_value(value, depth);
			if (!st.ok()) {
				return st;
			}
			object.insert_or_assign(std::move(key), std::move(value));
			skip_ws();
			if (pos_ < input_.size() && input_[pos_] == ',') {
				++pos_;
				continue;
			}
			if (pos_ < input_.size() && input_[pos_] == '}') {
				++pos_;
				out.data = std::move(object);
				return core::Status::success();
			}
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "Expected ',' or '}' in JSON object");
		}
		return core::Status::failure(core::ErrorCode::InvalidArgument, "Unterminated JSON object");
	}

	[[nodiscard]] core::Status parse_array(ParsedJson &out, std::size_t depth) {
		++pos_; // '['
		ParsedJson::Array array;
		skip_ws();
		if (pos_ < input_.size() && input_[pos_] == ']') {
			++pos_;
			out.data = std::move(array);
			return core::Status::success();
		}
		while (pos_ < input_.size()) {
			ParsedJson element;
			const core::Status st = parse_value(element, depth);
			if (!st.ok()) {
				return st;
			}
			array.push_back(std::move(element));
			skip_ws();
			if (pos_ < input_.size() && input_[pos_] == ',') {
				++pos_;
				continue;
			}
			if (pos_ < input_.size() && input_[pos_] == ']') {
				++pos_;
				out.data = std::move(array);
				return core::Status::success();
			}
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "Expected ',' or ']' in JSON array");
		}
		return core::Status::failure(core::ErrorCode::InvalidArgument, "Unterminated JSON array");
	}

	[[nodiscard]] core::Status parse_string(std::string &out) {
		++pos_; // '"'
		out.clear();
		while (pos_ < input_.size()) {
			const char ch = input_[pos_++];
			if (ch == '"') {
				return core::Status::success();
			}
			if (static_cast<unsigned char>(ch) < 0x20U) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "Unescaped control character in JSON string");
			}
			if (ch != '\\') {
				out.push_back(ch);
				continue;
			}
			if (pos_ >= input_.size()) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "Unterminated escape sequence in JSON string");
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
				if (pos_ + 4U > input_.size()) {
					return core::Status::failure(core::ErrorCode::InvalidArgument,
												 "Incomplete unicode escape in JSON string");
				}
				uint32_t codepoint = 0U;
				for (std::size_t idx = 0; idx < 4U; ++idx) {
					const char hex = input_[pos_++];
					uint32_t nibble = 0U;
					if (hex >= '0' && hex <= '9') {
						nibble = static_cast<uint32_t>(hex - '0');
					} else if (hex >= 'a' && hex <= 'f') {
						nibble = static_cast<uint32_t>(10 + (hex - 'a'));
					} else if (hex >= 'A' && hex <= 'F') {
						nibble = static_cast<uint32_t>(10 + (hex - 'A'));
					} else {
						return core::Status::failure(core::ErrorCode::InvalidArgument,
													 "Invalid hex digit in JSON unicode escape");
					}
					codepoint = (codepoint << 4U) | nibble;
				}
				append_utf8(out, codepoint);
				break;
			}
			default:
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "Unsupported escape character in JSON string");
			}
		}
		return core::Status::failure(core::ErrorCode::InvalidArgument, "Unterminated JSON string");
	}

	static void append_utf8(std::string &out, uint32_t codepoint) {
		if (codepoint <= 0x7FU) {
			out.push_back(static_cast<char>(codepoint));
		} else if (codepoint <= 0x7FFU) {
			out.push_back(static_cast<char>(0xC0U | ((codepoint >> 6U) & 0x1FU)));
			out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
		} else {
			out.push_back(static_cast<char>(0xE0U | ((codepoint >> 12U) & 0x0FU)));
			out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
			out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
		}
	}

	[[nodiscard]] core::Status parse_number(ParsedJson &out) {
		const std::size_t start = pos_;
		if (input_[pos_] == '-') {
			++pos_;
		}
		if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
			return core::Status::failure(core::ErrorCode::InvalidArgument, "Invalid JSON number");
		}
		while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
			++pos_;
		}
		bool is_float = false;
		if (pos_ < input_.size() && input_[pos_] == '.') {
			is_float = true;
			++pos_;
			if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "Invalid JSON fractional number");
			}
			while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				++pos_;
			}
		}
		if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
			is_float = true;
			++pos_;
			if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
				++pos_;
			}
			if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				return core::Status::failure(core::ErrorCode::InvalidArgument,
											 "Invalid JSON exponent");
			}
			while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
				++pos_;
			}
		}

		const std::string token(input_.substr(start, pos_ - start));
		if (!is_float) {
			int64_t integer_value = 0;
			const auto [ptr, ec] =
				std::from_chars(token.data(), token.data() + token.size(), integer_value);
			if (ec == std::errc{} && ptr == token.data() + token.size()) {
				out.data = integer_value;
				return core::Status::success();
			}
		}
		char *end_ptr = nullptr;
		errno = 0;
		const double double_value = std::strtod(token.c_str(), &end_ptr);
		if (errno != 0 || end_ptr != token.c_str() + token.size() || !std::isfinite(double_value)) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "JSON number out of range");
		}
		out.data = double_value;
		return core::Status::success();
	}

	std::string_view input_;
	std::size_t pos_ = 0U;
};

std::string get_string_field(const ParsedJson::Object &obj, const std::string &key) {
	const auto it = obj.find(key);
	if (it == obj.end()) {
		return {};
	}
	if (const auto *str = it->second.as_string()) {
		return *str;
	}
	return {};
}

bool get_bool_field(const ParsedJson::Object &obj, const std::string &key, bool fallback) {
	const auto it = obj.find(key);
	if (it == obj.end()) {
		return fallback;
	}
	if (const auto *flag = it->second.as_bool()) {
		return *flag;
	}
	return fallback;
}

double get_double_field(const ParsedJson::Object &obj, const std::string &key, double fallback) {
	const auto it = obj.find(key);
	if (it == obj.end()) {
		return fallback;
	}
	if (const auto value = it->second.as_double(); value.has_value() && std::isfinite(*value)) {
		return *value;
	}
	return fallback;
}

int64_t get_int64_field(const ParsedJson::Object &obj, const std::string &key, int64_t fallback) {
	const auto it = obj.find(key);
	if (it == obj.end()) {
		return fallback;
	}
	if (const auto value = it->second.as_int64(); value.has_value()) {
		return *value;
	}
	return fallback;
}

uint64_t get_uint64_field(const ParsedJson::Object &obj, const std::string &key,
						  uint64_t fallback) {
	const auto it = obj.find(key);
	if (it == obj.end()) {
		return fallback;
	}
	if (const auto value = it->second.as_uint64(); value.has_value()) {
		return *value;
	}
	if (const auto *str = it->second.as_string()) {
		if (str->size() > 2U && (*str)[0] == '0' && ((*str)[1] == 'x' || (*str)[1] == 'X')) {
			uint64_t parsed = 0U;
			const auto [ptr, ec] =
				std::from_chars(str->data() + 2U, str->data() + str->size(), parsed, 16);
			if (ec == std::errc{} && ptr == str->data() + str->size()) {
				return parsed;
			}
		}
	}
	return fallback;
}

bool decode_base64_bounded(std::string_view input, std::size_t max_bytes,
						   std::vector<uint8_t> &out) {
	out.clear();
	if (input.empty()) {
		return true;
	}
	if ((input.size() % 4U) != 0U) {
		return false;
	}
	auto decode_char = [](char ch) -> int {
		if (ch >= 'A' && ch <= 'Z') {
			return ch - 'A';
		}
		if (ch >= 'a' && ch <= 'z') {
			return 26 + (ch - 'a');
		}
		if (ch >= '0' && ch <= '9') {
			return 52 + (ch - '0');
		}
		if (ch == '+') {
			return 62;
		}
		if (ch == '/') {
			return 63;
		}
		return -1;
	};

	const std::size_t estimated = (input.size() / 4U) * 3U;
	if (estimated > max_bytes + 3U) {
		return false;
	}
	out.reserve(std::min(estimated, max_bytes));

	for (std::size_t index = 0; index < input.size(); index += 4U) {
		const int c0 = decode_char(input[index]);
		const int c1 = decode_char(input[index + 1U]);
		if (c0 < 0 || c1 < 0) {
			return false;
		}
		const bool pad2 = input[index + 2U] == '=';
		const bool pad3 = input[index + 3U] == '=';
		if (pad2 && !pad3) {
			return false;
		}
		if ((pad2 || pad3) && (index + 4U != input.size())) {
			return false;
		}
		const int c2 = pad2 ? 0 : decode_char(input[index + 2U]);
		const int c3 = pad3 ? 0 : decode_char(input[index + 3U]);
		if ((!pad2 && c2 < 0) || (!pad3 && c3 < 0)) {
			return false;
		}

		const uint32_t triple = (static_cast<uint32_t>(c0) << 18U) |
								(static_cast<uint32_t>(c1) << 12U) |
								(static_cast<uint32_t>(c2) << 6U) | static_cast<uint32_t>(c3);
		if (out.size() >= max_bytes) {
			return false;
		}
		out.push_back(static_cast<uint8_t>((triple >> 16U) & 0xFFU));
		if (!pad2) {
			if (out.size() >= max_bytes) {
				return false;
			}
			out.push_back(static_cast<uint8_t>((triple >> 8U) & 0xFFU));
		}
		if (!pad3) {
			if (out.size() >= max_bytes) {
				return false;
			}
			out.push_back(static_cast<uint8_t>(triple & 0xFFU));
		}
	}
	return true;
}

std::optional<core::CrashArtifactKind> parse_artifact_kind(std::string_view raw) noexcept {
	if (raw == "native_crash") {
		return core::CrashArtifactKind::NativeCrash;
	}
	if (raw == "android_jvm_exception") {
		return core::CrashArtifactKind::AndroidJvmException;
	}
	if (raw == "android_anr") {
		return core::CrashArtifactKind::AndroidAnr;
	}
	if (raw == "android_native_exit") {
		return core::CrashArtifactKind::AndroidNativeExit;
	}
	return std::nullopt;
}

core::StackFrameRecord parse_stack_frame(const ParsedJson::Object &obj) {
	core::StackFrameRecord frame;
	frame.module = get_string_field(obj, "module");
	frame.filename = get_string_field(obj, "filename");
	frame.abs_path = get_string_field(obj, "abs_path");
	frame.function = get_string_field(obj, "function");
	frame.raw_function = get_string_field(obj, "raw_function");
	frame.package = get_string_field(obj, "package");
	frame.instruction_address = get_string_field(obj, "instruction_addr");
	if (frame.instruction_address.empty()) {
		frame.instruction_address = get_string_field(obj, "instruction_address");
	}
	frame.address_mode = get_string_field(obj, "addr_mode");
	frame.symbol_address = get_string_field(obj, "symbol_addr");
	frame.line_number =
		static_cast<int32_t>(std::max<int64_t>(0, get_int64_field(obj, "line_number", 0)));
	frame.column_number =
		static_cast<int32_t>(std::max<int64_t>(0, get_int64_field(obj, "column_number", 0)));
	frame.in_app = get_bool_field(obj, "in_app", false);
	return frame;
}

#if defined(__ANDROID__)

// Async-signal-safe Android crash handler state in static BSS (zero heap allocation in signal
// context, cooperating cleanly with ART's libsigchain).
constexpr std::size_t kAltStackSize = 65536U;
constexpr std::size_t kPathBufferCap = 512U;
constexpr std::size_t kFieldBufferCap = 128U;
constexpr std::size_t kCodeFileBufferCap = 256U;
constexpr std::size_t kSignalListCount = 6U;
constexpr int kHandledSignals[kSignalListCount] = {
	SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL, SIGTRAP,
};

struct StaticElfImage {
	uint64_t image_addr = 0U;
	uint64_t image_size = 0U;
	uint64_t image_vmaddr = 0U;
	char debug_id[40] = {};
	char code_id[68] = {};
	char code_file[kCodeFileBufferCap] = {};
};

struct StaticFrozenState {
	char recovery_dir[kPathBufferCap] = {};
	char recovery_id[64] = {};
	char frozen_event_id[40] = {};
	char project_identity[64] = {};
	char session_id[kFieldBufferCap] = {};
	double session_started_seconds = 0.0;
	char service[kFieldBufferCap] = {};
	char server_id[kFieldBufferCap] = {};
	char environment[kFieldBufferCap] = {};
	char release[kFieldBufferCap] = {};
	char distribution[kFieldBufferCap] = {};
	char os_version[64] = {};
	char device_model[kFieldBufferCap] = {};
	int32_t pid = 0;
};

constexpr std::size_t kMinUsableAltStackBytes = std::size_t{32} * 1024U;
alignas(16) uint8_t g_alt_stack_storage[kAltStackSize] = {};
stack_t g_previous_alt_stack{};
pthread_t g_alt_stack_owner_thread{};
bool g_alt_stack_installed = false;

struct sigaction g_previous_actions[kSignalListCount] = {};
std::atomic<bool> g_handler_installed{false};
std::atomic<bool> g_in_signal_handler{false};

// Double-buffered frozen state and ELF image snapshots for lock-free signal reads.
StaticFrozenState g_frozen_slots[2] = {};
std::atomic<uint32_t> g_active_frozen_slot{0U};

StaticElfImage g_image_slots[2][kMaxAndroidDebugImages] = {};
std::size_t g_image_counts[2] = {0U, 0U};
std::atomic<uint32_t> g_active_image_slot{0U};

void copy_cstr_bounded(char *dest, std::size_t dest_cap, std::string_view src) noexcept {
	if (dest_cap == 0U) {
		return;
	}
	const std::size_t count = std::min(src.size(), dest_cap - 1U);
	if (count > 0U) {
		std::memcpy(dest, src.data(), count);
	}
	dest[count] = '\0';
}

// Async-signal-safe bounded buffer writer flushing directly to a POSIX file descriptor.
class SignalJsonWriter {
public:
	explicit SignalJsonWriter(int fd) noexcept : fd_(fd) {}

	void write_raw(const char *data, std::size_t len) noexcept {
		std::size_t offset = 0U;
		while (offset < len) {
			const std::size_t space = sizeof(buf_) - used_;
			const std::size_t chunk = std::min(space, len - offset);
			std::memcpy(buf_ + used_, data + offset, chunk);
			used_ += chunk;
			offset += chunk;
			if (used_ == sizeof(buf_)) {
				flush();
			}
		}
	}

	void write_cstr(const char *text) noexcept {
		if (text == nullptr) {
			return;
		}
		std::size_t len = 0U;
		while (text[len] != '\0') {
			++len;
		}
		write_raw(text, len);
	}

	void write_char(char ch) noexcept {
		write_raw(&ch, 1U);
	}

	void write_json_escaped(const char *text) noexcept {
		write_char('"');
		if (text != nullptr) {
			for (std::size_t idx = 0U; text[idx] != '\0'; ++idx) {
				const unsigned char ch = static_cast<unsigned char>(text[idx]);
				if (ch == '"') {
					write_raw("\\\"", 2U);
				} else if (ch == '\\') {
					write_raw("\\\\", 2U);
				} else if (ch == '\n') {
					write_raw("\\n", 2U);
				} else if (ch == '\r') {
					write_raw("\\r", 2U);
				} else if (ch == '\t') {
					write_raw("\\t", 2U);
				} else if (ch >= 0x20U && ch < 0x7FU) {
					const char safe = static_cast<char>(ch);
					write_raw(&safe, 1U);
				}
			}
		}
		write_char('"');
	}

	void write_uint64_dec(uint64_t value) noexcept {
		char digits[32];
		std::size_t count = 0U;
		if (value == 0U) {
			digits[count++] = '0';
		} else {
			while (value > 0U && count < sizeof(digits)) {
				digits[count++] = static_cast<char>('0' + (value % 10U));
				value /= 10U;
			}
		}
		for (std::size_t idx = 0U; idx < count / 2U; ++idx) {
			const char tmp = digits[idx];
			digits[idx] = digits[count - 1U - idx];
			digits[count - 1U - idx] = tmp;
		}
		write_raw(digits, count);
	}

	void write_hex_addr(uint64_t value) noexcept {
		char digits[20];
		digits[0] = '0';
		digits[1] = 'x';
		std::size_t pos = 2U;
		bool started = false;
		for (int shift = 60; shift >= 0; shift -= 4) {
			const uint8_t nibble =
				static_cast<uint8_t>((value >> static_cast<unsigned>(shift)) & 0x0FU);
			if (nibble != 0U || started || shift == 0) {
				digits[pos++] = kHexChars[nibble];
				started = true;
			}
		}
		write_raw(digits, pos);
	}

	void flush() noexcept {
		if (fd_ < 0 || used_ == 0U) {
			used_ = 0U;
			return;
		}
		std::size_t written = 0U;
		while (written < used_) {
			const ssize_t res = ::write(fd_, buf_ + written, used_ - written);
			if (res > 0) {
				written += static_cast<std::size_t>(res);
				continue;
			}
			if (res == -1 && errno == EINTR) {
				continue;
			}
			break;
		}
		used_ = 0U;
	}

private:
	int fd_ = -1;
	char buf_[2048] = {};
	std::size_t used_ = 0U;
};

const char *signal_name_cstr(int sig) noexcept {
	switch (sig) {
	case SIGSEGV:
		return "SIGSEGV";
	case SIGBUS:
		return "SIGBUS";
	case SIGABRT:
		return "SIGABRT";
	case SIGFPE:
		return "SIGFPE";
	case SIGILL:
		return "SIGILL";
	case SIGTRAP:
		return "SIGTRAP";
	default:
		return "SIGNAL";
	}
}

void push_frame_unique(uint64_t *frames, std::size_t &count, uint64_t pc) noexcept {
	if (pc == 0U || count >= kMaxAndroidNativeFrames) {
		return;
	}
	if (count > 0U && frames[count - 1U] == pc) {
		return;
	}
	frames[count++] = pc;
}

// Stage 1 (ucontext faulting PC/LR) + Stage 2 (NDK LLVM libunwind + FP-chain fallback).
std::size_t capture_signal_backtrace(const ucontext_t *uc, uint64_t *frames) noexcept {
	std::size_t count = 0U;
	uint64_t fault_pc = 0U;
	uint64_t fault_lr = 0U;
	uint64_t fault_fp = 0U;
	uint64_t fault_sp = 0U;

	if (uc != nullptr) {
#if defined(__aarch64__)
		fault_pc = static_cast<uint64_t>(uc->uc_mcontext.pc);
		fault_lr = static_cast<uint64_t>(uc->uc_mcontext.regs[30]);
		fault_fp = static_cast<uint64_t>(uc->uc_mcontext.regs[29]);
		fault_sp = static_cast<uint64_t>(uc->uc_mcontext.sp);
#elif defined(__x86_64__)
		fault_pc = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RIP]);
		fault_fp = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RBP]);
		fault_sp = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RSP]);
#endif
	}

	// Stage 1: always preserve the exact faulting instruction pointer (and LR on arm64).
	push_frame_unique(frames, count, fault_pc);
	if (fault_lr != 0U && fault_lr != fault_pc) {
		push_frame_unique(frames, count, fault_lr);
	}

	// Stage 2a: NDK 29 built-in LLVM libunwind local unwinding.
	unw_context_t unw_ctx{};
	unw_cursor_t cursor{};
	if (::unw_getcontext(&unw_ctx) == 0 && ::unw_init_local(&cursor, &unw_ctx) == 0) {
		bool passed_signal_frame = false;
		for (std::size_t step = 0U;
			 step < kMaxAndroidNativeFrames * 2U && count < kMaxAndroidNativeFrames; ++step) {
			const int step_res = ::unw_step(&cursor);
			if (step_res <= 0) {
				break;
			}
			unw_word_t ip = 0U;
			if (::unw_get_reg(&cursor, UNW_REG_IP, &ip) != 0 || ip == 0U) {
				break;
			}
			if (!passed_signal_frame) {
				if (::unw_is_signal_frame(&cursor) > 0 || static_cast<uint64_t>(ip) == fault_pc) {
					passed_signal_frame = true;
				}
				continue;
			}
			push_frame_unique(frames, count, static_cast<uint64_t>(ip));
		}
	}

	// Stage 2b: bounded frame-pointer chain fallback when DWARF unwind stopped at the signal frame.
	if (count <= 2U && fault_fp != 0U && fault_sp != 0U && (fault_fp & 0x7U) == 0U &&
		fault_fp >= fault_sp && (fault_fp - fault_sp) < (512U * 1024U)) {
		uint64_t current_fp = fault_fp;
		const uint64_t stack_limit = fault_sp + (512U * 1024U);
		for (std::size_t hop = 0U; hop < 32U && count < kMaxAndroidNativeFrames; ++hop) {
			if (current_fp < fault_sp || current_fp + 16U > stack_limit ||
				(current_fp & 0x7U) != 0U) {
				break;
			}
			const auto *pair =
				reinterpret_cast<const uint64_t *>(static_cast<uintptr_t>(current_fp));
			const uint64_t next_fp = pair[0];
			const uint64_t saved_ret = pair[1];
			if (saved_ret != 0U) {
				push_frame_unique(frames, count, saved_ret);
			}
			if (next_fp <= current_fp || next_fp >= stack_limit) {
				break;
			}
			current_fp = next_fp;
		}
	}

	return count;
}

void write_crash_artifact_in_signal(int sig, const siginfo_t *info, const ucontext_t *uc) noexcept {
	const uint32_t frozen_idx = g_active_frozen_slot.load(std::memory_order_acquire) & 1U;
	const StaticFrozenState &frozen = g_frozen_slots[frozen_idx];
	if (frozen.recovery_dir[0] == '\0' || frozen.recovery_id[0] == '\0') {
		return;
	}

	uint64_t frames[kMaxAndroidNativeFrames] = {};
	const std::size_t frame_count = capture_signal_backtrace(uc, frames);

	char temp_path[kPathBufferCap + 96U] = {};
	char final_path[kPathBufferCap + 96U] = {};
	std::size_t dir_len = 0U;
	while (dir_len < kPathBufferCap - 1U && frozen.recovery_dir[dir_len] != '\0') {
		temp_path[dir_len] = frozen.recovery_dir[dir_len];
		final_path[dir_len] = frozen.recovery_dir[dir_len];
		++dir_len;
	}
	if (dir_len == 0U) {
		return;
	}
	if (temp_path[dir_len - 1U] != '/') {
		temp_path[dir_len] = '/';
		final_path[dir_len] = '/';
		++dir_len;
	}

	auto append_to = [](char *dst, std::size_t &pos, std::size_t cap, const char *src) noexcept {
		for (std::size_t i = 0U; src[i] != '\0' && pos + 1U < cap; ++i) {
			dst[pos++] = src[i];
		}
		dst[pos] = '\0';
	};

	std::size_t tpos = dir_len;
	append_to(temp_path, tpos, sizeof(temp_path), ".tmp-native-");
	append_to(temp_path, tpos, sizeof(temp_path), frozen.recovery_id);

	std::size_t fpos = dir_len;
	append_to(final_path, fpos, sizeof(final_path), frozen.recovery_id);
	append_to(final_path, fpos, sizeof(final_path), ".observe-recovery.json");

	const int fd = ::open(temp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		return;
	}

	const char *sig_name = signal_name_cstr(sig);
	const uint64_t fault_addr =
		(info != nullptr) ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(info->si_addr)) : 0U;

	SignalJsonWriter writer(fd);
	writer.write_cstr("{\"schema_version\":1,\"recovery_id\":");
	writer.write_json_escaped(frozen.recovery_id);
	writer.write_cstr(",\"frozen_event_id\":");
	writer.write_json_escaped(frozen.frozen_event_id);
	writer.write_cstr(",\"dedupe_key\":\"native:");
	writer.write_cstr(frozen.session_id);
	writer.write_char(':');
	writer.write_uint64_dec(static_cast<uint64_t>(frozen.pid > 0 ? frozen.pid : 0));
	writer.write_cstr("\",\"kind\":\"native_crash\",\"signal_or_exception_type\":");
	writer.write_json_escaped(sig_name);
	writer.write_cstr(",\"message\":\"Fatal native signal ");
	writer.write_cstr(sig_name);
	writer.write_cstr(" at ");
	writer.write_hex_addr(fault_addr);
	writer.write_cstr(
		"\",\"mechanism_type\":\"signalhandler\",\"fatal\":true,\"frozen_metadata\":{");
	writer.write_cstr("\"project_identity\":");
	writer.write_json_escaped(frozen.project_identity);
	writer.write_cstr(",\"session_id\":");
	writer.write_json_escaped(frozen.session_id);
	writer.write_cstr(",\"service\":");
	writer.write_json_escaped(frozen.service);
	writer.write_cstr(",\"server_id\":");
	writer.write_json_escaped(frozen.server_id);
	writer.write_cstr(",\"environment\":");
	writer.write_json_escaped(frozen.environment);
	writer.write_cstr(",\"release\":");
	writer.write_json_escaped(frozen.release);
	writer.write_cstr(",\"distribution\":");
	writer.write_json_escaped(frozen.distribution);
	writer.write_cstr(",\"os_name\":\"Android\",\"os_version\":");
	writer.write_json_escaped(frozen.os_version);
#if defined(__aarch64__)
	writer.write_cstr(",\"architecture\":\"arm64-v8a\"");
#elif defined(__x86_64__)
	writer.write_cstr(",\"architecture\":\"x86_64\"");
#else
	writer.write_cstr(",\"architecture\":\"unknown\"");
#endif
	writer.write_cstr(",\"device_model\":");
	writer.write_json_escaped(frozen.device_model);
	writer.write_cstr(",\"process_id\":\"");
	writer.write_uint64_dec(static_cast<uint64_t>(frozen.pid > 0 ? frozen.pid : 0));
	writer.write_cstr("\"},\"exceptions\":[{\"type\":");
	writer.write_json_escaped(sig_name);
	writer.write_cstr(
		",\"value\":\"Fatal native "
		"signal\",\"mechanism_type\":\"signalhandler\",\"handled\":false,\"frames\":[");
	for (std::size_t idx = 0U; idx < frame_count; ++idx) {
		if (idx > 0U) {
			writer.write_char(',');
		}
		writer.write_cstr("{\"instruction_addr\":\"");
		writer.write_hex_addr(frames[idx]);
		writer.write_cstr("\"}");
	}
	writer.write_cstr("]}],\"debug_images\":[");

	const uint32_t img_slot = g_active_image_slot.load(std::memory_order_acquire) & 1U;
	const std::size_t img_count = g_image_counts[img_slot];
	for (std::size_t idx = 0U; idx < img_count; ++idx) {
		const StaticElfImage &img = g_image_slots[img_slot][idx];
		if (idx > 0U) {
			writer.write_char(',');
		}
		writer.write_cstr("{\"type\":\"elf\",\"debug_id\":");
		writer.write_json_escaped(img.debug_id);
		writer.write_cstr(",\"code_id\":");
		writer.write_json_escaped(img.code_id);
		writer.write_cstr(",\"code_file\":");
		writer.write_json_escaped(img.code_file);
		writer.write_cstr(",\"image_addr\":\"");
		writer.write_hex_addr(img.image_addr);
		writer.write_cstr("\",\"image_size\":");
		writer.write_uint64_dec(img.image_size);
		writer.write_cstr(",\"image_vmaddr\":\"");
		writer.write_hex_addr(img.image_vmaddr);
		writer.write_cstr("\"}");
	}
	writer.write_cstr("]}");
	writer.flush();

	(void)::fsync(fd);
	(void)::close(fd);
	if (::rename(temp_path, final_path) != 0) {
		(void)::unlink(temp_path);
	}
}

void android_posix_signal_handler(int sig, siginfo_t *info, void *ucontext_raw) noexcept {
	const bool first = !g_in_signal_handler.exchange(true, std::memory_order_acq_rel);
	if (first) {
		write_crash_artifact_in_signal(sig, info, static_cast<const ucontext_t *>(ucontext_raw));
	}

	// Restore and chain to the previous handler (cooperating with ART libsigchain and debuggerd).
	for (std::size_t idx = 0U; idx < kSignalListCount; ++idx) {
		if (kHandledSignals[idx] != sig) {
			continue;
		}
		const struct sigaction &prev = g_previous_actions[idx];
		::sigaction(sig, &prev, nullptr);
		if ((prev.sa_flags & SA_SIGINFO) != 0 && prev.sa_sigaction != nullptr) {
			prev.sa_sigaction(sig, info, ucontext_raw);
			return;
		}
		if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN &&
			prev.sa_handler != nullptr) {
			prev.sa_handler(sig);
			return;
		}
		break;
	}
	::raise(sig);
}

struct ImageCollectorContext {
	StaticElfImage *images = nullptr;
	std::size_t count = 0U;
};

int dl_iterate_callback(struct dl_phdr_info *info, std::size_t /*size*/, void *data) {
	auto *ctx = static_cast<ImageCollectorContext *>(data);
	if (ctx == nullptr || info == nullptr || ctx->count >= kMaxAndroidDebugImages) {
		return 0;
	}

	bool found_load = false;
	uint64_t min_vaddr = std::numeric_limits<uint64_t>::max();
	uint64_t max_vaddr = 0U;
	std::vector<uint8_t> build_id;

	for (ElfW(Half) idx = 0U; idx < info->dlpi_phnum; ++idx) {
		const ElfW(Phdr) &phdr = info->dlpi_phdr[idx];
		if (phdr.p_type == PT_LOAD) {
			found_load = true;
			const uint64_t vaddr = static_cast<uint64_t>(phdr.p_vaddr);
			const uint64_t end = vaddr + static_cast<uint64_t>(phdr.p_memsz);
			if (vaddr < min_vaddr) {
				min_vaddr = vaddr;
			}
			if (end > max_vaddr) {
				max_vaddr = end;
			}
		} else if (phdr.p_type == PT_NOTE && build_id.empty()) {
			const auto *note_start = reinterpret_cast<const uint8_t *>(
				static_cast<uintptr_t>(info->dlpi_addr + phdr.p_vaddr));
			const std::size_t note_bytes = static_cast<std::size_t>(phdr.p_memsz);
			std::size_t offset = 0U;
			while (offset + sizeof(ElfW(Nhdr)) <= note_bytes) {
				ElfW(Nhdr) nhdr{};
				std::memcpy(&nhdr, note_start + offset, sizeof(nhdr));
				offset += sizeof(nhdr);
				const std::size_t name_aligned = (nhdr.n_namesz + 3U) & ~std::size_t{3U};
				const std::size_t desc_aligned = (nhdr.n_descsz + 3U) & ~std::size_t{3U};
				if (offset + name_aligned + desc_aligned > note_bytes) {
					break;
				}
				if (nhdr.n_type == NT_GNU_BUILD_ID && nhdr.n_namesz == 4U &&
					std::memcmp(note_start + offset, "GNU", 4U) == 0 && nhdr.n_descsz >= 16U &&
					nhdr.n_descsz <= 32U) {
					const uint8_t *desc = note_start + offset + name_aligned;
					build_id.assign(desc, desc + nhdr.n_descsz);
					break;
				}
				offset += name_aligned + desc_aligned;
			}
		}
	}

	if (!found_load || build_id.size() < 16U) {
		return 0;
	}

	StaticElfImage &entry = ctx->images[ctx->count++];
	entry = StaticElfImage{};
	entry.image_addr = static_cast<uint64_t>(info->dlpi_addr) + min_vaddr;
	entry.image_vmaddr = min_vaddr;
	entry.image_size = max_vaddr > min_vaddr ? (max_vaddr - min_vaddr) : 0U;

	const std::string debug_id = format_elf_build_id_as_debug_id(build_id);
	const std::string code_id = format_hex_bytes_lower(build_id);
	copy_cstr_bounded(entry.debug_id, sizeof(entry.debug_id), debug_id);
	copy_cstr_bounded(entry.code_id, sizeof(entry.code_id), code_id);
	copy_cstr_bounded(entry.code_file, sizeof(entry.code_file),
					  info->dlpi_name != nullptr ? info->dlpi_name : "");
	return 0;
}

#endif // defined(__ANDROID__)

} // namespace

std::string format_elf_build_id_as_debug_id(std::span<const uint8_t> build_id) {
	if (build_id.size() < 16U) {
		return {};
	}
	std::string out;
	out.reserve(36U);

	// First 4 bytes little-endian (bytes 3, 2, 1, 0).
	append_hex_byte(out, build_id[3]);
	append_hex_byte(out, build_id[2]);
	append_hex_byte(out, build_id[1]);
	append_hex_byte(out, build_id[0]);
	out.push_back('-');
	// Next 2 bytes little-endian (bytes 5, 4).
	append_hex_byte(out, build_id[5]);
	append_hex_byte(out, build_id[4]);
	out.push_back('-');
	// Next 2 bytes little-endian (bytes 7, 6).
	append_hex_byte(out, build_id[7]);
	append_hex_byte(out, build_id[6]);
	out.push_back('-');
	// Bytes [8..9] big-endian.
	append_hex_byte(out, build_id[8]);
	append_hex_byte(out, build_id[9]);
	out.push_back('-');
	// Bytes [10..15] big-endian.
	for (std::size_t idx = 10U; idx < 16U; ++idx) {
		append_hex_byte(out, build_id[idx]);
	}
	return out;
}

std::string format_hex_bytes_lower(std::span<const uint8_t> bytes) {
	std::string out;
	out.reserve(bytes.size() * 2U);
	for (uint8_t byte : bytes) {
		append_hex_byte(out, byte);
	}
	return out;
}

std::string format_instruction_address(uint64_t address) {
	std::string out = "0x";
	bool started = false;
	for (int shift = 60; shift >= 0; shift -= 4) {
		const uint8_t nibble =
			static_cast<uint8_t>((address >> static_cast<unsigned>(shift)) & 0x0FU);
		if (nibble != 0U || started || shift == 0) {
			out.push_back(kHexChars[nibble]);
			started = true;
		}
	}
	return out;
}

std::vector<uint8_t>
encode_android_process_state_summary(const AndroidProcessStateSummary &summary) {
	const std::string pid_text = std::to_string(std::max<int32_t>(0, summary.process_id));
	const std::string safe_session_raw = sanitize_summary_field(summary.session_id);
	const std::string safe_release_raw = sanitize_summary_field(summary.release);
	const std::string safe_env_raw = sanitize_summary_field(summary.environment);

	constexpr std::string_view kPrefix = "v1|";
	constexpr std::size_t kDelimiters = 3U;
	const std::size_t fixed_len = kPrefix.size() + pid_text.size() + kDelimiters;

	std::string encoded;
	if (fixed_len >= kMaxAndroidProcessStateSummaryBytes) {
		encoded = truncate_utf8("v1||" + pid_text + "||", kMaxAndroidProcessStateSummaryBytes);
	} else {
		std::size_t remaining = kMaxAndroidProcessStateSummaryBytes - fixed_len;
		const std::string safe_session =
			truncate_utf8(safe_session_raw, std::min<std::size_t>(remaining, 48U));
		remaining -= safe_session.size();
		const std::size_t env_reserve = std::min<std::size_t>(remaining, 16U);
		const std::string safe_release = truncate_utf8(safe_release_raw, remaining - env_reserve);
		remaining -= safe_release.size();
		const std::string safe_env = truncate_utf8(safe_env_raw, remaining);

		encoded.reserve(kMaxAndroidProcessStateSummaryBytes);
		encoded.append(kPrefix);
		encoded.append(safe_session);
		encoded.push_back('|');
		encoded.append(pid_text);
		encoded.push_back('|');
		encoded.append(safe_release);
		encoded.push_back('|');
		encoded.append(safe_env);
	}

	return std::vector<uint8_t>(encoded.begin(), encoded.end());
}

std::optional<AndroidProcessStateSummary>
parse_android_process_state_summary(std::span<const uint8_t> bytes) {
	if (bytes.empty() || bytes.size() > kMaxAndroidProcessStateSummaryBytes) {
		return std::nullopt;
	}
	const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
	if (!text.starts_with("v1|")) {
		return std::nullopt;
	}

	std::array<std::string_view, 5> parts{};
	std::size_t part_idx = 0U;
	std::size_t start = 0U;
	for (std::size_t pos = 0U; pos <= text.size(); ++pos) {
		if (pos == text.size() || text[pos] == '|') {
			if (part_idx >= parts.size()) {
				return std::nullopt;
			}
			parts[part_idx++] = text.substr(start, pos - start);
			start = pos + 1U;
		}
	}
	if (part_idx != 5U || parts[0] != "v1" || parts[2].empty()) {
		return std::nullopt;
	}

	int32_t pid = 0;
	const auto [ptr, ec] = std::from_chars(parts[2].data(), parts[2].data() + parts[2].size(), pid);
	if (ec != std::errc{} || ptr != parts[2].data() + parts[2].size() || pid < 0) {
		return std::nullopt;
	}

	AndroidProcessStateSummary summary;
	summary.version = 1;
	summary.session_id = std::string(parts[1]);
	summary.process_id = pid;
	summary.release = std::string(parts[3]);
	summary.environment = std::string(parts[4]);
	return summary;
}

core::Status parse_android_recovery_artifact_json(std::string_view json_text,
												  core::CrashArtifactRecord &out) {
	out = core::CrashArtifactRecord{};
	if (json_text.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Recovery artifact JSON must not be empty");
	}
	if (json_text.size() > kMaxAndroidRecoveryArtifactJsonBytes) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "Recovery artifact JSON exceeded maximum allowed size");
	}

	ParsedJson root_value;
	BoundedJsonParser parser(json_text);
	const core::Status parse_status = parser.parse(root_value);
	if (!parse_status.ok()) {
		return parse_status;
	}

	const auto *root = root_value.as_object();
	if (root == nullptr) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Recovery artifact root must be a JSON object");
	}

	const int64_t schema_version = get_int64_field(*root, "schema_version", 0);
	if (schema_version != 1) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Unsupported Android recovery artifact schema_version");
	}

	const std::string recovery_id = get_string_field(*root, "recovery_id");
	if (recovery_id.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Recovery artifact missing recovery_id");
	}

	const std::string kind_str = get_string_field(*root, "kind");
	const auto kind = parse_artifact_kind(kind_str);
	if (!kind.has_value()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Unsupported Android recovery artifact kind");
	}

	const std::string frozen_event_id = get_string_field(*root, "frozen_event_id");
	if (!frozen_event_id.empty() && !core::is_valid_event_id(frozen_event_id)) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Recovery artifact contains invalid frozen_event_id");
	}

	out.recovery_id = recovery_id;
	out.frozen_event_id = frozen_event_id;
	out.kind = *kind;
	out.timestamp_seconds = std::max(0.0, get_double_field(*root, "timestamp_seconds", 0.0));
	out.signal_or_exception_type = get_string_field(*root, "signal_or_exception_type");
	out.message = get_string_field(*root, "message");
	out.mechanism_type = get_string_field(*root, "mechanism_type");
	out.fatal = get_bool_field(*root, "fatal", true);

	if (const auto it = root->find("frozen_metadata"); it != root->end()) {
		if (const auto *meta = it->second.as_object()) {
			out.frozen_metadata.project_identity = get_string_field(*meta, "project_identity");
			out.frozen_metadata.session_id = get_string_field(*meta, "session_id");
			out.frozen_metadata.session_started_seconds =
				std::max(0.0, get_double_field(*meta, "session_started_seconds", 0.0));
			out.frozen_metadata.common.service = get_string_field(*meta, "service");
			out.frozen_metadata.common.server_id = get_string_field(*meta, "server_id");
			out.frozen_metadata.common.environment = get_string_field(*meta, "environment");
			out.frozen_metadata.common.release = get_string_field(*meta, "release");
			out.frozen_metadata.common.distribution = get_string_field(*meta, "distribution");
			out.frozen_metadata.os_name = get_string_field(*meta, "os_name");
			out.frozen_metadata.os_version = get_string_field(*meta, "os_version");
			out.frozen_metadata.architecture = get_string_field(*meta, "architecture");
			out.frozen_metadata.device_model = get_string_field(*meta, "device_model");
			out.frozen_metadata.process_id = get_string_field(*meta, "process_id");
		}
	}

	if (const auto it = root->find("exceptions"); it != root->end()) {
		if (const auto *exceptions = it->second.as_array()) {
			const std::size_t limit = std::min(exceptions->size(), kMaxParsedExceptions);
			out.exceptions.reserve(limit);
			for (std::size_t idx = 0U; idx < limit; ++idx) {
				const auto *exc_obj = (*exceptions)[idx].as_object();
				if (exc_obj == nullptr) {
					continue;
				}
				core::ExceptionRecord exc;
				exc.type = get_string_field(*exc_obj, "type");
				exc.value = get_string_field(*exc_obj, "value");
				exc.module = get_string_field(*exc_obj, "module");
				exc.mechanism_type = get_string_field(*exc_obj, "mechanism_type");
				exc.handled = get_bool_field(*exc_obj, "handled", false);
				if (const auto frames_it = exc_obj->find("frames"); frames_it != exc_obj->end()) {
					if (const auto *frames = frames_it->second.as_array()) {
						const std::size_t flimit = std::min(frames->size(), kMaxParsedFrames);
						exc.frames.reserve(flimit);
						for (std::size_t fidx = 0U; fidx < flimit; ++fidx) {
							if (const auto *fobj = (*frames)[fidx].as_object()) {
								exc.frames.push_back(parse_stack_frame(*fobj));
							}
						}
					}
				}
				out.exceptions.push_back(std::move(exc));
			}
		}
	}

	if (const auto it = root->find("threads"); it != root->end()) {
		if (const auto *threads = it->second.as_array()) {
			const std::size_t limit = std::min(threads->size(), kMaxParsedThreads);
			out.threads.reserve(limit);
			for (std::size_t idx = 0U; idx < limit; ++idx) {
				const auto *thread_obj = (*threads)[idx].as_object();
				if (thread_obj == nullptr) {
					continue;
				}
				core::ThreadRecord thread;
				const std::string str_id = get_string_field(*thread_obj, "id");
				thread.id =
					str_id.empty() ? std::to_string(get_int64_field(*thread_obj, "id", 0)) : str_id;
				thread.name = get_string_field(*thread_obj, "name");
				thread.crashed = get_bool_field(*thread_obj, "crashed", false);
				thread.current = get_bool_field(*thread_obj, "current", false);
				if (const auto frames_it = thread_obj->find("frames");
					frames_it != thread_obj->end()) {
					if (const auto *frames = frames_it->second.as_array()) {
						const std::size_t flimit = std::min(frames->size(), kMaxParsedFrames);
						thread.frames.reserve(flimit);
						for (std::size_t fidx = 0U; fidx < flimit; ++fidx) {
							if (const auto *fobj = (*frames)[fidx].as_object()) {
								thread.frames.push_back(parse_stack_frame(*fobj));
							}
						}
					}
				}
				out.threads.push_back(std::move(thread));
			}
		}
	}

	if (const auto it = root->find("debug_images"); it != root->end()) {
		if (const auto *images = it->second.as_array()) {
			const std::size_t limit = std::min(images->size(), kMaxParsedImages);
			out.debug_images.reserve(limit);
			for (std::size_t idx = 0U; idx < limit; ++idx) {
				const auto *img_obj = (*images)[idx].as_object();
				if (img_obj == nullptr) {
					continue;
				}
				const std::string debug_id = get_string_field(*img_obj, "debug_id");
				if (!debug_id.empty() && !core::is_valid_uuid(debug_id)) {
					return core::Status::failure(core::ErrorCode::InvalidArgument,
												 "Recovery artifact contains invalid debug_id");
				}
				core::DebugImageRecord img;
				img.type = get_string_field(*img_obj, "type");
				img.debug_id = debug_id;
				img.code_id = get_string_field(*img_obj, "code_id");
				img.code_file = get_string_field(*img_obj, "code_file");
				img.image_address = get_uint64_field(*img_obj, "image_addr", 0U);
				img.image_size = get_uint64_field(*img_obj, "image_size", 0U);
				img.image_vm_address = get_uint64_field(*img_obj, "image_vmaddr", 0U);
				out.debug_images.push_back(std::move(img));
			}
		}
	}

	out.raw_attachment_filename = get_string_field(*root, "raw_attachment_filename");
	out.raw_attachment_content_type = get_string_field(*root, "raw_attachment_content_type");
	const std::string base64_payload = get_string_field(*root, "raw_attachment_base64");
	if (!base64_payload.empty()) {
		if (!decode_base64_bounded(base64_payload, kMaxAttachmentBytes, out.raw_attachment_bytes)) {
			return core::Status::failure(
				core::ErrorCode::InvalidArgument,
				"Recovery artifact contains invalid or oversized attachment");
		}
	}

	return core::Status::success();
}

AndroidCrashDiscoveryResult
discover_android_recovery_artifacts_bounded(const std::filesystem::path &recovery_directory,
											const std::filesystem::path &quarantine_directory,
											std::size_t max_files) {
	AndroidCrashDiscoveryResult result;
	if (recovery_directory.empty() || max_files == 0U) {
		return result;
	}

	std::error_code ec;
	if (!std::filesystem::exists(recovery_directory, ec) || ec ||
		!std::filesystem::is_directory(recovery_directory, ec) || ec) {
		return result;
	}

	auto quarantine_file = [&](const std::filesystem::path &source_path, std::string_view reason) {
		if (result.diagnostics.size() < 16U) {
			result.diagnostics.push_back("Quarantined Android recovery artifact '" +
										 source_path.filename().string() +
										 "': " + std::string(reason));
		}
		if (quarantine_directory.empty()) {
			return;
		}
		std::error_code qec;
		std::filesystem::create_directories(quarantine_directory, qec);
		if (qec) {
			return;
		}
		const std::filesystem::path destination = quarantine_directory / source_path.filename();
		std::filesystem::rename(source_path, destination, qec);
		if (!qec) {
			++result.quarantined_count;
		}
	};

	std::vector<std::filesystem::path> candidate_files;
	for (const std::filesystem::directory_entry &entry :
		 std::filesystem::directory_iterator(recovery_directory, ec)) {
		if (ec) {
			break;
		}
		const std::filesystem::path entry_path = entry.path();
		const std::string filename = entry_path.filename().string();
		if (filename.starts_with(".tmp-") || !filename.ends_with(kAndroidRecoveryArtifactSuffix)) {
			continue;
		}
		candidate_files.push_back(entry_path);
	}

	std::sort(candidate_files.begin(), candidate_files.end());

	std::size_t inspected = 0U;
	for (const std::filesystem::path &file_path : candidate_files) {
		if (inspected >= max_files) {
			if (result.diagnostics.size() < 16U) {
				result.diagnostics.push_back(
					"Android recovery discovery reached per-launch inspection limit");
			}
			break;
		}
		++inspected;

		struct stat file_stat = {};
		if (::lstat(file_path.c_str(), &file_stat) != 0) {
			continue;
		}
		if (!S_ISREG(file_stat.st_mode)) {
			if (result.diagnostics.size() < 16U) {
				result.diagnostics.push_back("Skipped non-regular Android recovery artifact '" +
											 file_path.filename().string() + "'");
			}
			continue;
		}
		if (file_stat.st_size <= 0 ||
			static_cast<uint64_t>(file_stat.st_size) > kMaxAndroidRecoveryArtifactJsonBytes) {
			quarantine_file(file_path, "file size outside allowed bounds");
			continue;
		}

		const int fd = ::open(file_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0) {
			continue;
		}

		struct stat opened_stat = {};
		if (::fstat(fd, &opened_stat) != 0 || !S_ISREG(opened_stat.st_mode) ||
			opened_stat.st_size <= 0 ||
			static_cast<uint64_t>(opened_stat.st_size) > kMaxAndroidRecoveryArtifactJsonBytes) {
			::close(fd);
			quarantine_file(file_path, "opened artifact size or type invalid");
			continue;
		}

		std::string json_text(static_cast<std::size_t>(opened_stat.st_size), '\0');
		std::size_t total_read = 0U;
		bool read_ok = true;
		while (total_read < json_text.size()) {
			const ssize_t count =
				::read(fd, json_text.data() + total_read, json_text.size() - total_read);
			if (count > 0) {
				total_read += static_cast<std::size_t>(count);
				continue;
			}
			if (count == -1 && errno == EINTR) {
				continue;
			}
			read_ok = false;
			break;
		}
		::close(fd);

		if (!read_ok || total_read != json_text.size()) {
			quarantine_file(file_path, "incomplete read");
			continue;
		}

		core::CrashArtifactRecord artifact{};
		const core::Status parse_status = parse_android_recovery_artifact_json(json_text, artifact);
		if (!parse_status.ok()) {
			quarantine_file(file_path, parse_status.message);
			continue;
		}

		DiscoveredAndroidCrashArtifact item{};
		item.artifact = std::move(artifact);
		item.source_filename = file_path.filename().string();
		result.artifacts.push_back(std::move(item));
	}

	return result;
}

core::Status cleanup_android_recovery_artifact_file(const std::filesystem::path &recovery_directory,
													std::string_view source_filename) noexcept {
	if (recovery_directory.empty() || source_filename.empty()) {
		return core::Status::success();
	}
	if (!source_filename.ends_with(kAndroidRecoveryArtifactSuffix) ||
		source_filename.find('/') != std::string_view::npos ||
		source_filename.find('\\') != std::string_view::npos ||
		source_filename.find('\0') != std::string_view::npos || source_filename == "." ||
		source_filename == ".." || source_filename.find("..") != std::string_view::npos) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Invalid Android recovery artifact filename");
	}
	const std::filesystem::path target_path = recovery_directory / std::string(source_filename);
	struct stat target_stat = {};
	if (::lstat(target_path.c_str(), &target_stat) != 0) {
		if (errno == ENOENT) {
			return core::Status::success();
		}
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to stat Android recovery artifact for cleanup");
	}
	if (!S_ISREG(target_stat.st_mode)) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "Refusing to unlink non-regular Android recovery artifact");
	}
	if (::unlink(target_path.c_str()) != 0 && errno != ENOENT) {
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to unlink acknowledged Android recovery artifact");
	}
	return core::Status::success();
}

#if defined(__ANDROID__)

core::Status install_android_native_crash_handler(const AndroidCrashHandlerConfig &config) {
	if (config.recovery_directory.empty()) {
		return core::Status::failure(core::ErrorCode::InvalidArgument,
									 "recovery_directory must not be empty");
	}
	if (g_handler_installed.load(std::memory_order_acquire)) {
		update_android_crash_frozen_metadata(config.frozen_metadata);
		refresh_android_debug_images();
		return core::Status::success();
	}

	const auto [uuid_status, recovery_id] = core::generate_uuid_v4();
	if (!uuid_status.ok()) {
		return uuid_status;
	}
	const auto [event_status, frozen_event_id] = core::generate_event_id();
	if (!event_status.ok()) {
		return event_status;
	}

	const uint32_t next_slot = (g_active_frozen_slot.load(std::memory_order_relaxed) + 1U) & 1U;
	StaticFrozenState &slot = g_frozen_slots[next_slot];
	slot = StaticFrozenState{};
	copy_cstr_bounded(slot.recovery_dir, sizeof(slot.recovery_dir), config.recovery_directory);
	copy_cstr_bounded(slot.recovery_id, sizeof(slot.recovery_id), recovery_id);
	copy_cstr_bounded(slot.frozen_event_id, sizeof(slot.frozen_event_id), frozen_event_id);
	copy_cstr_bounded(slot.project_identity, sizeof(slot.project_identity),
					  config.frozen_metadata.project_identity);
	copy_cstr_bounded(slot.session_id, sizeof(slot.session_id), config.frozen_metadata.session_id);
	slot.session_started_seconds = config.frozen_metadata.session_started_seconds;
	copy_cstr_bounded(slot.service, sizeof(slot.service), config.frozen_metadata.common.service);
	copy_cstr_bounded(slot.server_id, sizeof(slot.server_id),
					  config.frozen_metadata.common.server_id);
	copy_cstr_bounded(slot.environment, sizeof(slot.environment),
					  config.frozen_metadata.common.environment);
	copy_cstr_bounded(slot.release, sizeof(slot.release), config.frozen_metadata.common.release);
	copy_cstr_bounded(slot.distribution, sizeof(slot.distribution),
					  config.frozen_metadata.common.distribution);
	copy_cstr_bounded(slot.os_version, sizeof(slot.os_version), config.frozen_metadata.os_version);
	copy_cstr_bounded(slot.device_model, sizeof(slot.device_model),
					  config.frozen_metadata.device_model);
	slot.pid = static_cast<int32_t>(::getpid());
	g_active_frozen_slot.store(next_slot, std::memory_order_release);

	refresh_android_debug_images();

	g_previous_alt_stack = stack_t{};
	g_alt_stack_installed = false;
	stack_t existing_alt_stack{};
	const bool has_usable_existing_alt_stack =
		(::sigaltstack(nullptr, &existing_alt_stack) == 0) &&
		((existing_alt_stack.ss_flags & SS_DISABLE) == 0) &&
		(existing_alt_stack.ss_size >= kMinUsableAltStackBytes);
	if (!has_usable_existing_alt_stack) {
		stack_t alt_stack{};
		alt_stack.ss_sp = g_alt_stack_storage;
		alt_stack.ss_size = kAltStackSize;
		alt_stack.ss_flags = 0;
		if (::sigaltstack(&alt_stack, &g_previous_alt_stack) == 0) {
			g_alt_stack_owner_thread = ::pthread_self();
			g_alt_stack_installed = true;
		}
	}

	struct sigaction action = {};
	action.sa_sigaction = &android_posix_signal_handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;

	for (std::size_t idx = 0U; idx < kSignalListCount; ++idx) {
		if (::sigaction(kHandledSignals[idx], &action, &g_previous_actions[idx]) != 0) {
			for (std::size_t rollback = 0U; rollback < idx; ++rollback) {
				(void)::sigaction(kHandledSignals[rollback], &g_previous_actions[rollback],
								  nullptr);
			}
			if (g_alt_stack_installed) {
				if (::pthread_equal(::pthread_self(), g_alt_stack_owner_thread) != 0) {
					(void)::sigaltstack(&g_previous_alt_stack, nullptr);
				}
				g_alt_stack_installed = false;
			}
			return core::Status::failure(core::ErrorCode::IoError,
										 "Failed to install Android POSIX signal handler");
		}
	}

	g_handler_installed.store(true, std::memory_order_release);
	return core::Status::success();
}

void update_android_crash_frozen_metadata(const core::FrozenSessionMetadata &metadata) {
	const uint32_t cur_slot = g_active_frozen_slot.load(std::memory_order_acquire) & 1U;
	const uint32_t next_slot = (cur_slot + 1U) & 1U;
	g_frozen_slots[next_slot] = g_frozen_slots[cur_slot];
	StaticFrozenState &slot = g_frozen_slots[next_slot];
	copy_cstr_bounded(slot.project_identity, sizeof(slot.project_identity),
					  metadata.project_identity);
	copy_cstr_bounded(slot.session_id, sizeof(slot.session_id), metadata.session_id);
	slot.session_started_seconds = metadata.session_started_seconds;
	copy_cstr_bounded(slot.service, sizeof(slot.service), metadata.common.service);
	copy_cstr_bounded(slot.server_id, sizeof(slot.server_id), metadata.common.server_id);
	copy_cstr_bounded(slot.environment, sizeof(slot.environment), metadata.common.environment);
	copy_cstr_bounded(slot.release, sizeof(slot.release), metadata.common.release);
	copy_cstr_bounded(slot.distribution, sizeof(slot.distribution), metadata.common.distribution);
	copy_cstr_bounded(slot.os_version, sizeof(slot.os_version), metadata.os_version);
	copy_cstr_bounded(slot.device_model, sizeof(slot.device_model), metadata.device_model);
	slot.pid = static_cast<int32_t>(::getpid());
	g_active_frozen_slot.store(next_slot, std::memory_order_release);
}

void refresh_android_debug_images() {
	const uint32_t next_slot = (g_active_image_slot.load(std::memory_order_relaxed) + 1U) & 1U;
	ImageCollectorContext ctx{g_image_slots[next_slot], 0U};
	::dl_iterate_phdr(&dl_iterate_callback, &ctx);
	g_image_counts[next_slot] = ctx.count;
	g_active_image_slot.store(next_slot, std::memory_order_release);
}

void uninstall_android_native_crash_handler() {
	if (!g_handler_installed.exchange(false, std::memory_order_acq_rel)) {
		return;
	}
	for (std::size_t idx = 0U; idx < kSignalListCount; ++idx) {
		(void)::sigaction(kHandledSignals[idx], &g_previous_actions[idx], nullptr);
	}
	if (g_alt_stack_installed) {
		if (::pthread_equal(::pthread_self(), g_alt_stack_owner_thread) != 0) {
			(void)::sigaltstack(&g_previous_alt_stack, nullptr);
		}
		g_alt_stack_installed = false;
	}
}

bool is_android_native_crash_handler_installed() noexcept {
	return g_handler_installed.load(std::memory_order_acquire);
}

#else

core::Status install_android_native_crash_handler(const AndroidCrashHandlerConfig & /*config*/) {
	return core::Status::failure(core::ErrorCode::Unavailable,
								 "Android native crash handler is only available on Android");
}

void update_android_crash_frozen_metadata(const core::FrozenSessionMetadata & /*metadata*/) {}

void refresh_android_debug_images() {}

void uninstall_android_native_crash_handler() {}

bool is_android_native_crash_handler_installed() noexcept {
	return false;
}

#endif // defined(__ANDROID__)

} // namespace observe::platform
