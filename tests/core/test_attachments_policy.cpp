// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_attachment_policy.h"
#include "platform/observe_fs.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include "../windows/filesystem_fixture.h"
#else
#include <sys/stat.h>
#endif

namespace {
namespace fs = std::filesystem;
using observe::core::ErrorCode;
using observe::core::read_bounded_recent_log;
using observe::platform::ContainedFile;
using observe::platform::validate_contained_path;

class TempDirGuard {
public:
	TempDirGuard() {
		static std::atomic<uint64_t> counter{0U};
		const uint64_t seq = counter.fetch_add(1U, std::memory_order_relaxed);
		const auto stamp =
			static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
		path_ = std::filesystem::temp_directory_path() /
				("observe-att-policy-test-" + std::to_string(stamp) + "-" + std::to_string(seq));
		REQUIRE(fs::create_directory(path_));
	}

	~TempDirGuard() {
#if defined(_WIN32)
		observe::test::remove_fixture_tree(L"\\\\?\\" + path_.native());
#else
		std::error_code ec;
		std::filesystem::remove_all(path_, ec);
#endif
	}

	TempDirGuard(const TempDirGuard &) = delete;
	TempDirGuard &operator=(const TempDirGuard &) = delete;

	[[nodiscard]] const std::filesystem::path &path() const noexcept {
		return path_;
	}

private:
	std::filesystem::path path_;
};

void write_text_file(const std::filesystem::path &file_path, std::string_view content) {
	std::filesystem::create_directories(file_path.parent_path());
	std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
	REQUIRE(out.is_open());
	out.write(content.data(), static_cast<std::streamsize>(content.size()));
	REQUIRE(out.good());
}

[[nodiscard]] std::string bytes_to_string(const std::vector<uint8_t> &bytes) {
	return std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}

// Lightweight balanced-delimiter and string-escape sanity checker for serialized JSON objects.
[[nodiscard]] bool has_balanced_json_structure(std::string_view json) {
	if (json.size() < 2U || json.front() != '{' || json.back() != '}') {
		return false;
	}
	std::vector<char> stack;
	bool in_string = false;
	bool escaped = false;
	for (const char ch : json) {
		if (in_string) {
			if (escaped) {
				escaped = false;
			} else if (ch == '\\') {
				escaped = true;
			} else if (ch == '"') {
				in_string = false;
			}
			continue;
		}
		if (ch == '"') {
			in_string = true;
		} else if (ch == '{' || ch == '[') {
			stack.push_back(ch);
		} else if (ch == '}') {
			if (stack.empty() || stack.back() != '{') {
				return false;
			}
			stack.pop_back();
		} else if (ch == ']') {
			if (stack.empty() || stack.back() != '[') {
				return false;
			}
			stack.pop_back();
		}
	}
	return !in_string && stack.empty();
}

} // namespace

TEST_CASE("Attachment inputs are validated before resolving virtual paths") {
	TempDirGuard temp;
	std::string root;
	REQUIRE(observe::platform::path_to_utf8(temp.path(), root).ok());
	int calls = 0;
	auto globalize = [&](std::string_view) {
		++calls;
		return root;
	};
	fs::path resolved;
	for (const auto &bad : std::vector<std::string>{
			 "", "logs\\..\\file", "logs/..\\file", "user://../log", "res://a/../log",
			 "user://a\\..\\log", "res://\xc0\xaf", std::string("user://a\0b", 10)}) {
		CHECK(observe::core::resolve_attachment_path(bad, globalize, resolved).code ==
			  ErrorCode::PathRejected);
		CHECK(resolved.empty());
	}
	CHECK(calls == 0);
	REQUIRE(observe::core::resolve_attachment_path("user://", globalize, resolved).ok());
	CHECK(resolved == temp.path());
	CHECK(calls == 1);
}

TEST_CASE("Contained attachments use the validated Unicode file and enforce the byte limit") {
	TempDirGuard temp;
	const auto root = temp.path() / fs::path(u8"存档");
	const auto path = root / "nested" / fs::path(u8"résumé-🦊.bin");
	const std::string content("A\0\xff\r\n", 5);
	write_text_file(path, content);

	ContainedFile file;
	REQUIRE(validate_contained_path(path, {temp.path() / "missing", root}, file).ok());
	std::vector<uint8_t> bytes;
	REQUIRE(file.read(content.size(), bytes).ok());
	CHECK(bytes_to_string(bytes) == content);
	CHECK(file.read(content.size() - 1, bytes).status.code == ErrorCode::SizeLimitExceeded);
	CHECK(bytes.empty());

	const auto log = read_bounded_recent_log(path, {root}, content.size(), true);
	REQUIRE(log.ok());
	CHECK_FALSE(log.truncated);
	CHECK(bytes_to_string(log.attachment.bytes) == content);

	CHECK(validate_contained_path(path, {}, file).status.code == ErrorCode::PathRejected);
	CHECK_FALSE(file.read(content.size(), bytes).ok());
	CHECK(bytes.empty());
}

TEST_CASE("Attachment snapshots reject changes to size, identity or last write time") {
	TempDirGuard temp;
	const auto path = temp.path() / "data";
	write_text_file(path, "first");

	ContainedFile file;
	REQUIRE(validate_contained_path(path, {temp.path()}, file).ok());
	SUBCASE("same size, different identity") {
		fs::rename(path, temp.path() / "old");
		write_text_file(path, "other");
	}
	SUBCASE("growth") {
		write_text_file(path, "growth");
	}
	SUBCASE("truncation") {
		write_text_file(path, "cut");
	}
	SUBCASE("same file and size, different write time") {
		fs::last_write_time(path, fs::last_write_time(path) - std::chrono::hours(1));
	}
	for (bool tail : {false, true}) {
		std::vector<uint8_t> bytes{1};
		const auto result = file.read(5, bytes, tail);
		CHECK(result.changed);
		CHECK(result.status.code == ErrorCode::PathRejected);
		CHECK(bytes.empty());
	}
}

TEST_CASE("Attachment paths reject malformed input and parent escapes") {
	TempDirGuard temp;
	const auto root = temp.path() / "root";
	const auto other = temp.path() / "root-private";
	write_text_file(root / "log", "allowed");
	write_text_file(other / "log", "private");
	auto reject = [&](const fs::path &path) {
		const auto result = read_bounded_recent_log(path, {root}, 10, true);
		CHECK(result.status.code == ErrorCode::PathRejected);
		CHECK_FALSE(result.missing);
		CHECK(result.attachment.bytes.empty());
		CHECK(result.status.message.find("private") == std::string::npos);
	};
	reject(other / "log");
	reject(root / ".." / "root" / "log");
	reject(root / fs::path(std::string("log\0suffix", 10)));
#if defined(_WIN32)
	reject(root / "NUL.txt");
	reject(root / "log:stream");
	reject(root / fs::path(std::wstring(1, 0xd800)));
	observe::test::make_junction(root / "alias", other);
#else
	reject(root / "\xc0\xaf");
	fs::create_directory_symlink(other, root / "alias");
	fs::create_symlink("absent", root / "dangling");
	reject(root / "dangling");
	fs::create_symlink("log", root / "internal");
	const auto internal = read_bounded_recent_log(root / "internal", {root}, 10, true);
	REQUIRE(internal.ok());
	CHECK(bytes_to_string(internal.attachment.bytes) == "allowed");
#endif
	reject(root / "alias" / "log");
	const auto outside = read_bounded_recent_log(other / "log", {other}, 10, true);
	REQUIRE(outside.ok());
	CHECK(bytes_to_string(outside.attachment.bytes) == "private");
}

#if defined(_WIN32)
TEST_CASE("Windows recent log reads a stable redacted tail while the writer stays open") {
	TempDirGuard temp;
	const auto path = temp.path() / "godot.log";
	const std::string tail = "Contact player@example.invalid\r\n";
	const std::string content = "earlier entry\r\n" + tail;
	const HANDLE raw = ::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
									 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	REQUIRE(raw != INVALID_HANDLE_VALUE);
	const std::unique_ptr<void, decltype(&::CloseHandle)> writer(raw, &::CloseHandle);
	DWORD written = 0;
	REQUIRE(::WriteFile(writer.get(), content.data(), static_cast<DWORD>(content.size()), &written,
						nullptr));
	REQUIRE(written == content.size());
	REQUIRE(::FlushFileBuffers(writer.get()));

	for (int attempt = 0; attempt < 2; ++attempt) {
		const auto log = read_bounded_recent_log(path, {temp.path()}, tail.size(), false);
		REQUIRE_MESSAGE(log.ok(), log.status.message);
		CHECK(log.truncated);
		CHECK(bytes_to_string(log.attachment.bytes) == "Contact [REDACTED_EMAIL]\r\n");
	}

	// Complete attachments and tails without a validated snapshot still exclude writers.
	ContainedFile file;
	REQUIRE(validate_contained_path(path, {temp.path()}, file).ok());
	std::vector<uint8_t> bytes{1};
	CHECK(file.read(content.size(), bytes).status.code == ErrorCode::TimedOut);
	CHECK(bytes.empty());
	bytes = {1};
	const auto unchecked =
		file.directory.read(file.name, tail.size(), bytes, nullptr, nullptr, true);
	CHECK(unchecked.status.code == ErrorCode::TimedOut);
	CHECK(bytes.empty());
}

TEST_CASE("Windows locked attachments report bounded sharing failure and recover") {
	TempDirGuard temp;
	const auto path = temp.path() / "log";
	write_text_file(path, "first");
	const HANDLE lock = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
									  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	REQUIRE(lock != INVALID_HANDLE_VALUE);
	const auto start = std::chrono::steady_clock::now();
	const auto result = read_bounded_recent_log(path, {temp.path()}, 4, true);
	REQUIRE(::CloseHandle(lock));
	CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
	CHECK(result.status.code == ErrorCode::TimedOut);
	CHECK_FALSE(result.missing);
	CHECK(result.attachment.bytes.empty());
	const auto retry = read_bounded_recent_log(path, {temp.path()}, 5, true);
	REQUIRE(retry.ok());
	CHECK(bytes_to_string(retry.attachment.bytes) == "first");
}
#endif

TEST_CASE("Recent log reader reads valid contained file and populates attachment metadata") {
	TempDirGuard temp;
	const std::filesystem::path root = temp.path() / "user_data";
	const std::filesystem::path log_file = root / "logs" / "godot.log";
	const std::string content = "Line 1: engine started\nLine 2: scene loaded\n";
	write_text_file(log_file, content);

	std::filesystem::path canonical;
	CHECK(observe::platform::validate_contained_path(log_file, {root}, canonical).ok());

	const observe::core::RecentLogReadResult result =
		observe::core::read_bounded_recent_log(log_file, {root}, 4096U, false);
	REQUIRE(result.ok());
	CHECK_FALSE(result.truncated);
	CHECK(result.attachment.filename == "godot.log");
	CHECK(result.attachment.content_type == "text/plain");
	CHECK(result.attachment.attachment_type == "event.attachment");
	CHECK(bytes_to_string(result.attachment.bytes) == content);
}

TEST_CASE("Recent log reader tails large files cleanly without exceeding max_bytes") {
	TempDirGuard temp;
	const std::filesystem::path root = temp.path() / "user_data";
	const std::filesystem::path log_file = root / "logs" / "large.log";

	std::string content;
	for (int i = 0; i < 200; ++i) {
		content += "entry-" + std::to_string(i) + ": payload-data-0123456789\n";
	}
	content += "FINAL_TAIL_MARKER\n";
	write_text_file(log_file, content);

	constexpr std::size_t kMaxBytes = 128U;
	const observe::core::RecentLogReadResult result =
		observe::core::read_bounded_recent_log(log_file, {root}, kMaxBytes, true);
	REQUIRE(result.ok());
	CHECK(result.truncated);
	CHECK(result.attachment.bytes.size() <= kMaxBytes);

	const std::string tail = bytes_to_string(result.attachment.bytes);
	CHECK(tail == content.substr(content.size() - kMaxBytes));
	CHECK(tail.find("FINAL_TAIL_MARKER") != std::string::npos);
	CHECK(tail.find("entry-0:") == std::string::npos);
}

TEST_CASE("Recent log reader avoids splitting leading UTF-8 continuation bytes when tailing") {
	TempDirGuard temp;
	const std::filesystem::path root = temp.path() / "user_data";
	const std::filesystem::path log_file = root / "logs" / "utf8.log";

	// 4-byte UTF-8 character repeated so tail boundary lands mid-codepoint.
	const std::string emoji = "\xF0\x9F\x9A\x80";
	std::string content = "A";
	for (int i = 0; i < 20; ++i) {
		content += emoji;
	}
	write_text_file(log_file, content);

	const observe::core::RecentLogReadResult result =
		observe::core::read_bounded_recent_log(log_file, {root}, 15U, true);
	REQUIRE(result.ok());
	CHECK(result.truncated);
	CHECK(result.attachment.bytes.size() <= 15U);
	CHECK(bytes_to_string(result.attachment.bytes) == emoji + emoji + emoji);
	REQUIRE_FALSE(result.attachment.bytes.empty());
	// First byte must NOT be a UTF-8 continuation byte (0x80..0xBF).
	CHECK((result.attachment.bytes.front() & 0xC0U) != 0x80U);
}

TEST_CASE("Recent log reader scrubs secrets, headers, emails, and home paths when PII is off") {
	TempDirGuard temp;
	const std::filesystem::path root = temp.path() / "user_data";
	const std::filesystem::path log_file = root / "logs" / "secrets.log";

	const std::string raw =
		"Authorization: Bearer super-secret-jwt-token\n"
		"X-Observe-Auth: custom_key=secret-key-999\n"
		"X-Observe-Key: key-value-12345\n"
		"POST https://alice:hunter2@ingest.example.invalid/api/1/envelope?project_key=pk_live_abc\n"
		"Loaded /Users/alice/Documents/save.dat and /home/bob/config.cfg\n"
		"WinPath C:\\Users\\charlie\\AppData\\Local\\game.log\n"
		"Contact aria.tester@example.invalid with token=tok_987654\n";
	write_text_file(log_file, raw);

	const observe::core::RecentLogReadResult scrubbed =
		observe::core::read_bounded_recent_log(log_file, {root}, 4096U, false);
	REQUIRE(scrubbed.ok());
	const std::string scrubbed_text = bytes_to_string(scrubbed.attachment.bytes);
	CHECK(scrubbed_text.find("super-secret-jwt-token") == std::string::npos);
	CHECK(scrubbed_text.find("secret-key-999") == std::string::npos);
	CHECK(scrubbed_text.find("key-value-12345") == std::string::npos);
	CHECK(scrubbed_text.find("hunter2") == std::string::npos);
	CHECK(scrubbed_text.find("pk_live_abc") == std::string::npos);
	CHECK(scrubbed_text.find("/Users/alice/") == std::string::npos);
	CHECK(scrubbed_text.find("/home/bob/") == std::string::npos);
	CHECK(scrubbed_text.find("C:\\Users\\charlie\\") == std::string::npos);
	CHECK(scrubbed_text.find("aria.tester@example.invalid") == std::string::npos);
	CHECK(scrubbed_text.find("tok_987654") == std::string::npos);
	CHECK(scrubbed_text.find("[REDACTED]") != std::string::npos);
	CHECK(scrubbed_text.find("[REDACTED_EMAIL]") != std::string::npos);

	const observe::core::RecentLogReadResult unscrubbed =
		observe::core::read_bounded_recent_log(log_file, {root}, 4096U, true);
	REQUIRE(unscrubbed.ok());
	CHECK(bytes_to_string(unscrubbed.attachment.bytes) == raw);
}

TEST_CASE("Recent log reader rejects traversal, symlink escapes, non-regular files, and bad args") {
	TempDirGuard temp;
	const std::filesystem::path approved_root = temp.path() / "approved";
	const std::filesystem::path outside_dir = temp.path() / "outside";
	std::filesystem::create_directories(approved_root / "logs");
	std::filesystem::create_directories(outside_dir);

	const std::filesystem::path outside_secret = outside_dir / "secret.txt";
	write_text_file(outside_secret, "do-not-read");

	const std::filesystem::path traversal_path =
		approved_root / "logs" / ".." / ".." / "outside" / "secret.txt";
	const auto traversal_res =
		observe::core::read_bounded_recent_log(traversal_path, {approved_root}, 1024U, false);
	CHECK_FALSE(traversal_res.ok());
	CHECK(traversal_res.status.code == observe::core::ErrorCode::PathRejected);

#if !defined(_WIN32)
	const std::filesystem::path escape_symlink = approved_root / "logs" / "escape.log";
	std::filesystem::create_symlink(outside_secret, escape_symlink);
	const auto symlink_res =
		observe::core::read_bounded_recent_log(escape_symlink, {approved_root}, 1024U, false);
	CHECK_FALSE(symlink_res.ok());
	CHECK(symlink_res.status.code == observe::core::ErrorCode::PathRejected);

#endif
	const auto dir_res = observe::core::read_bounded_recent_log(approved_root / "logs",
																{approved_root}, 1024U, false);
	CHECK_FALSE(dir_res.ok());
	CHECK(dir_res.status.code == observe::core::ErrorCode::PathRejected);

#if !defined(_WIN32)
	const std::filesystem::path fifo_path = approved_root / "logs" / "pipe.log";
	REQUIRE(::mkfifo(fifo_path.c_str(), 0600) == 0);
	const auto fifo_res =
		observe::core::read_bounded_recent_log(fifo_path, {approved_root}, 1024U, false);
	CHECK_FALSE(fifo_res.ok());
	CHECK(fifo_res.status.code == observe::core::ErrorCode::PathRejected);

#endif
	const auto missing_res = observe::core::read_bounded_recent_log(
		approved_root / "logs" / "deleted.log", {approved_root}, 1024U, false);
	CHECK_FALSE(missing_res.ok());
	CHECK(missing_res.missing);
	CHECK(missing_res.status.code == observe::core::ErrorCode::PathRejected);

	const std::filesystem::path valid_file = approved_root / "logs" / "ok.log";
	write_text_file(valid_file, "ok");

	const auto empty_roots_res =
		observe::core::read_bounded_recent_log(valid_file, {}, 1024U, false);
	CHECK_FALSE(empty_roots_res.ok());
	CHECK(empty_roots_res.status.code == observe::core::ErrorCode::PathRejected);

	const auto zero_max_res =
		observe::core::read_bounded_recent_log(valid_file, {approved_root}, 0U, false);
	CHECK_FALSE(zero_max_res.ok());
	CHECK(zero_max_res.status.code == observe::core::ErrorCode::InvalidArgument);
}

TEST_CASE("SceneTreeSnapshotBuilder serializes structured hierarchy with escaping and metadata") {
	observe::core::SceneTreeNodeDescriptor root;
	root.name = "root";
	root.class_name = "Window";

	observe::core::SceneTreeNodeDescriptor world;
	world.name = "Main\"World\\1\n";
	world.class_name = "Node2D";
	world.scene_file_path = "res://scenes/main.tscn";
	world.script_path = "res://scripts/main.gd";

	observe::core::SceneTreeNodeDescriptor player;
	player.name = "Player";
	player.class_name = "CharacterBody2D";
	player.script_path = "/Users/alice/dev/player.gd";
	world.children.push_back(player);
	root.children.push_back(world);

	observe::core::SceneTreeSnapshotOptions options;
	options.send_default_pii = false;
	const observe::core::SceneTreeSnapshotBuilder builder(options);
	const observe::core::SceneTreeSnapshotResult result = builder.build(root);

	REQUIRE(result.ok());
	CHECK_FALSE(result.truncated);
	CHECK(result.node_count == 3U);
	CHECK(result.max_depth_reached == 3U);
	CHECK(result.attachment.filename == "view-hierarchy.json");
	CHECK(result.attachment.content_type == "application/json");
	CHECK(result.attachment.attachment_type == "event.view_hierarchy");

	const std::string json = bytes_to_string(result.attachment.bytes);
	CHECK(has_balanced_json_structure(json));
	CHECK(json.find(R"("rendering_system":"Godot")") != std::string::npos);
	CHECK(json.find(R"("windows":[)") != std::string::npos);
	CHECK(json.find(R"("name":"Main\"World\\1\n")") != std::string::npos);
	CHECK(json.find(R"("scene":"res://scenes/main.tscn")") != std::string::npos);
	CHECK(json.find(R"("script":"res://scripts/main.gd")") != std::string::npos);
	CHECK(json.find("/Users/alice/") == std::string::npos);
	CHECK(json.find("/Users/[REDACTED]/dev/player.gd") != std::string::npos);
	CHECK(json.find(R"("truncated":true)") == std::string::npos);
}

TEST_CASE("SceneTreeSnapshotBuilder enforces max_nodes, max_depth, and max_bytes caps cleanly") {
	observe::core::SceneTreeNodeDescriptor root{"root", "Window", "", "", {}};
	observe::core::SceneTreeNodeDescriptor *cursor = &root;
	for (int d = 1; d <= 10; ++d) {
		observe::core::SceneTreeNodeDescriptor child;
		child.name = "Depth_" + std::to_string(d);
		child.class_name = "Node";
		child.scene_file_path = "res://depth_" + std::to_string(d) + ".tscn";
		cursor->children.push_back(child);
		cursor = &cursor->children.back();
	}

	SUBCASE("node limit truncates and emits truncated marker") {
		observe::core::SceneTreeSnapshotOptions opts;
		opts.max_nodes = 4U;
		opts.max_depth = 64U;
		const auto res = observe::core::SceneTreeSnapshotBuilder(opts).build(root);
		REQUIRE(res.ok());
		CHECK(res.truncated);
		CHECK(res.truncated_by_nodes);
		CHECK_FALSE(res.truncated_by_depth);
		CHECK(res.node_count == 4U);
		const std::string json = bytes_to_string(res.attachment.bytes);
		CHECK(has_balanced_json_structure(json));
		CHECK(json.find(R"("truncated":true)") != std::string::npos);
	}

	SUBCASE("depth limit truncates and emits truncated marker") {
		observe::core::SceneTreeSnapshotOptions opts;
		opts.max_nodes = 2000U;
		opts.max_depth = 3U;
		const auto res = observe::core::SceneTreeSnapshotBuilder(opts).build(root);
		REQUIRE(res.ok());
		CHECK(res.truncated);
		CHECK(res.truncated_by_depth);
		CHECK(res.max_depth_reached == 3U);
		CHECK(res.node_count == 3U);
		const std::string json = bytes_to_string(res.attachment.bytes);
		CHECK(has_balanced_json_structure(json));
		CHECK(json.find(R"("truncated":true)") != std::string::npos);
		CHECK(json.find("Depth_3") == std::string::npos);
	}

	SUBCASE("tight byte budgets always produce valid JSON <= max_bytes") {
		for (std::size_t budget : {std::size_t{64}, std::size_t{96}, std::size_t{140},
								   std::size_t{200}, std::size_t{320}}) {
			observe::core::SceneTreeSnapshotOptions opts;
			opts.max_bytes = budget;
			const auto res = observe::core::SceneTreeSnapshotBuilder(opts).build(root);
			REQUIRE(res.ok());
			CHECK(res.truncated);
			CHECK(res.truncated_by_bytes);
			CHECK(res.attachment.bytes.size() <= budget);
			const std::string json = bytes_to_string(res.attachment.bytes);
			CHECK(has_balanced_json_structure(json));
			CHECK(json.find(R"("truncated":true)") != std::string::npos);
		}
	}

	SUBCASE("invalid builder options fail closed") {
		observe::core::SceneTreeSnapshotOptions zero_nodes;
		zero_nodes.max_nodes = 0U;
		CHECK(observe::core::SceneTreeSnapshotBuilder(zero_nodes).build(root).status.code ==
			  observe::core::ErrorCode::InvalidArgument);

		observe::core::SceneTreeSnapshotOptions zero_depth;
		zero_depth.max_depth = 0U;
		CHECK(observe::core::SceneTreeSnapshotBuilder(zero_depth).build(root).status.code ==
			  observe::core::ErrorCode::InvalidArgument);

		observe::core::SceneTreeSnapshotOptions tiny_bytes;
		tiny_bytes.max_bytes = 32U;
		CHECK(observe::core::SceneTreeSnapshotBuilder(tiny_bytes).build(root).status.code ==
			  observe::core::ErrorCode::SizeLimitExceeded);
	}
}

TEST_CASE("should_capture_screenshot enforces opt-in, level, crash, headless, thread, and frame") {
	observe::core::ObserveConfig config;
	config.attach_screenshot = false;
	config.screenshot_level = observe::core::SeverityLevel::Error;

	// Disabled by default
	CHECK_FALSE(observe::core::should_capture_screenshot(
		config, observe::core::SeverityLevel::Fatal, false, false, true, 10U, std::nullopt));

	config.attach_screenshot = true;

	// Below configured screenshot_level
	CHECK_FALSE(observe::core::should_capture_screenshot(
		config, observe::core::SeverityLevel::Warning, false, false, true, 10U, std::nullopt));

	// Equal and above screenshot_level pass
	CHECK(observe::core::should_capture_screenshot(config, observe::core::SeverityLevel::Error,
												   false, false, true, 0U, std::nullopt));
	CHECK(observe::core::should_capture_screenshot(config, observe::core::SeverityLevel::Fatal,
												   false, false, true, 10U, 9U));

	// Prior-session crash skipped
	CHECK_FALSE(observe::core::should_capture_screenshot(
		config, observe::core::SeverityLevel::Fatal, true, false, true, 10U, std::nullopt));

	// Headless skipped
	CHECK_FALSE(observe::core::should_capture_screenshot(
		config, observe::core::SeverityLevel::Fatal, false, true, true, 10U, std::nullopt));

	// Background thread skipped
	CHECK_FALSE(observe::core::should_capture_screenshot(
		config, observe::core::SeverityLevel::Fatal, false, false, false, 10U, std::nullopt));

	// Same frame deduplicated (including frame 0)
	CHECK_FALSE(observe::core::should_capture_screenshot(
		config, observe::core::SeverityLevel::Error, false, false, true, 0U, 0U));
	CHECK_FALSE(observe::core::should_capture_screenshot(
		config, observe::core::SeverityLevel::Fatal, false, false, true, 42U, 42U));
	// Next frame allowed
	CHECK(observe::core::should_capture_screenshot(config, observe::core::SeverityLevel::Fatal,
												   false, false, true, 43U, 42U));
}

TEST_CASE("Attachment policy helpers are safe under concurrent multi-threaded execution") {
	TempDirGuard temp;
	const std::filesystem::path root = temp.path() / "concurrent";
	const std::filesystem::path log_file = root / "godot.log";
	write_text_file(log_file, "Authorization: Bearer secret123\n/Users/alice/test.log\nhello\n");

	observe::core::SceneTreeNodeDescriptor tree{"root", "Window", "", "", {}};
	for (int i = 0; i < 20; ++i) {
		tree.children.push_back({"Child_" + std::to_string(i), "Node", "res://child.tscn", "", {}});
	}

	std::atomic<int> failures{0};
	std::vector<std::thread> threads;
	for (int t = 0; t < 4; ++t) {
		threads.emplace_back([&]() {
			const observe::core::SceneTreeSnapshotBuilder builder;
			for (int iter = 0; iter < 50; ++iter) {
				const auto log_res =
					observe::core::read_bounded_recent_log(log_file, {root}, 512U, false);
				if (!log_res.ok() || bytes_to_string(log_res.attachment.bytes).find("secret123") !=
										 std::string::npos) {
					failures.fetch_add(1, std::memory_order_relaxed);
				}
				const auto tree_res = builder.build(tree);
				if (!tree_res.ok() || tree_res.node_count != 21U) {
					failures.fetch_add(1, std::memory_order_relaxed);
				}
			}
		});
	}
	for (std::thread &worker : threads) {
		worker.join();
	}
	CHECK(failures.load() == 0);
}
