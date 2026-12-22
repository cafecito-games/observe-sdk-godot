// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "platform/observe_fs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <thread>

#if defined(_WIN32)
#include <aclapi.h>
#include <windows.h>
#include <winioctl.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
using namespace observe::platform;
using observe::core::ErrorCode;
namespace fs = std::filesystem;

#if defined(_WIN32)
// MinGW's recursive remove can loop on names beyond MAX_PATH. Use the same extended path
// throughout cleanup and never descend through a junction left by a failed assertion.
void remove_fixture_tree(const std::wstring &path) {
	WIN32_FIND_DATAW data{};
	const HANDLE stream = ::FindFirstFileW((path + L"\\*").c_str(), &data);
	if (stream != INVALID_HANDLE_VALUE) {
		do {
			const std::wstring_view name(data.cFileName);
			if (name == L"." || name == L"..") {
				continue;
			}
			const auto child = path + L"\\" + data.cFileName;
			if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
				::DeleteFileW(child.c_str());
			} else if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
				::RemoveDirectoryW(child.c_str());
			} else {
				remove_fixture_tree(child);
			}
		} while (::FindNextFileW(stream, &data));
		::FindClose(stream);
	}
	::RemoveDirectoryW(path.c_str());
}
#endif

struct Sandbox {
	fs::path path = fs::temp_directory_path() /
					("observe-fs-" +
					 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	Sandbox() {
		REQUIRE(fs::create_directory(path));
	}
	~Sandbox() {
#if defined(_WIN32)
		remove_fixture_tree(L"\\\\?\\" + path.native());
#else
		std::error_code ec;
		fs::remove_all(path, ec);
#endif
	}
};

constexpr std::array<uint8_t, 5> payload{0, 255, 8, 7, 0};

void require_write(const FileResult &result) {
	REQUIRE_MESSAGE(result.ok(), result.status.message);
	REQUIRE(result.committed);
}

TEST_CASE("path conversions preserve Unicode and reject invalid input before creation") {
	Sandbox box;
	const fs::path path = box.path / fs::path(u8"游戏-🦊");
	std::string text;
	fs::path converted;
	REQUIRE(path_to_utf8(path, text).ok());
	REQUIRE(path_from_utf8(text, converted).ok());
	CHECK(converted == path);
	for (const auto &bad :
		 std::vector<std::string>{"", "a/../b", std::string("a\0b", 3), "\xc0\xaf", "\xe2\x82",
								  "\xed\xa0\x80", "\xf4\x90\x80\x80", "\x80"}) {
		CHECK_FALSE(path_from_utf8(bad, converted).ok());
		CHECK(converted.empty());
	}
	FileDirectory dir;
	CHECK_FALSE(dir.open(path / ".." / "other", true).ok());
	CHECK_FALSE(fs::exists(path));
	REQUIRE(dir.open(path, true).ok());
	for (const auto &bad : std::vector<std::string>{"", ".", "..", "dir/name", "/x", "dir\\name",
													std::string("a\0b", 3), "\xed\xa0\x80"}) {
		CHECK_FALSE(dir.write(bad, payload).ok());
	}
	CHECK(fs::is_empty(path));
	CHECK_FALSE(dir.open(box.path / "missing").ok());
	CHECK_FALSE(dir.write("stale", payload).ok());
}

TEST_CASE("one bounded read of a regular file checks metadata and never exposes partial data") {
	Sandbox box;
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
	FileInfo first;
	CHECK(dir.inspect("missing", first).missing);
	require_write(dir.write("π.bin", payload));
	REQUIRE(dir.inspect("π.bin", first).ok());
	CHECK(first.regular);
	CHECK(first.size == payload.size());
	std::vector<uint8_t> bytes{1};
	CHECK(dir.read("π.bin", 4, bytes).status.code == ErrorCode::SizeLimitExceeded);
	CHECK(bytes.empty());
	FileInfo actual;
	REQUIRE(dir.read("π.bin", 5, bytes, &first, &actual).ok());
	CHECK(actual == first);
	CHECK(bytes == std::vector<uint8_t>(payload.begin(), payload.end()));
	REQUIRE(dir.read("π.bin", 2, bytes, nullptr, nullptr, true).ok());
	CHECK(bytes == std::vector<uint8_t>{7, 0});
	require_write(dir.write("π.bin", payload));
	CHECK(dir.read("π.bin", 5, bytes, &first).changed);
	CHECK(bytes.empty());
	CHECK(dir.remove("π.bin", first).changed);
	require_write(dir.write("empty", {}));
	REQUIRE(dir.read("empty", 0, bytes).ok());
	CHECK(bytes.empty());

	std::vector<FileEntry> entries;
	CHECK(dir.scan(1, entries).status.code == ErrorCode::SizeLimitExceeded);
	CHECK(entries.size() == 1);
	REQUIRE(dir.scan(2, entries).ok());
	REQUIRE(entries.size() == 2);
	for (const auto &entry : entries) {
		REQUIRE(entry.result.ok());
		REQUIRE(dir.inspect(entry.name, actual).ok());
		CHECK(entry.info == actual);
	}
}

TEST_CASE("only the checked source is moved or removed and quarantine collisions never replace") {
	Sandbox box;
	FileDirectory dir, quarantine;
	REQUIRE(dir.open(box.path).ok());
	REQUIRE(quarantine.open(box.path / "quarantine", true).ok());
	require_write(dir.write("source", payload));
	require_write(quarantine.write("taken", {}));
	FileInfo original;
	REQUIRE(dir.inspect("source", original).ok());
	CHECK_FALSE(dir.move("source", original, quarantine, "taken").ok());
	CHECK(fs::file_size(box.path / "quarantine" / "taken") == 0);
	require_write(dir.write("source", payload));
	CHECK(dir.move("source", original, quarantine, "stale").changed);
	CHECK_FALSE(fs::exists(box.path / "quarantine" / "stale"));
	REQUIRE(dir.inspect("source", original).ok());
	CHECK_FALSE(dir.move("source", original, quarantine, "../outside").ok());
	REQUIRE(dir.move("source", original, quarantine, "item").committed);
	CHECK(dir.inspect("source", original).missing);
	FileInfo moved;
	REQUIRE(quarantine.inspect("item", moved).ok());
	CHECK(moved.size == payload.size());
	CHECK(quarantine.remove("item", moved).committed);
	CHECK(quarantine.remove("item", moved).missing);
	FileInfo folder;
	REQUIRE(dir.inspect("quarantine", folder).ok());
	CHECK(folder.directory);
	CHECK_FALSE(dir.remove("quarantine", folder).ok());
	std::vector<uint8_t> bytes;
	CHECK_FALSE(dir.read("quarantine", 16, bytes).ok());
}

TEST_CASE("durable writes distinguish failure before rename from failure after commit") {
	Sandbox box;
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
	REQUIRE(dir.probe().ok());
	CHECK(fs::is_empty(box.path));
	require_write(dir.write("state", payload));
	const auto fail = [] { return observe::core::Status::failure(ErrorCode::IoError, "fault"); };
	FileWriteHooks hooks;
	hooks.before_replace = fail;
	const auto aborted = dir.write("state", {}, hooks);
	CHECK_FALSE(aborted.ok());
	CHECK_FALSE(aborted.committed);
	CHECK(fs::file_size(box.path / "state") == payload.size());
	CHECK(std::distance(fs::directory_iterator(box.path), fs::directory_iterator()) == 1);
	hooks.before_replace = {};
	hooks.after_replace = fail;
	const auto committed = dir.write("state", {}, hooks);
	CHECK_FALSE(committed.ok());
	CHECK(committed.committed);
	CHECK(fs::file_size(box.path / "state") == 0);
}

TEST_CASE("intervening target or temporary replacement leaves the new occupant alone") {
	Sandbox box;
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
	require_write(dir.write("state", payload));
	FileWriteHooks hooks;
	hooks.before_replace = [&] { return dir.write("state", std::array<uint8_t, 1>{9}).status; };
	CHECK(dir.write("state", {}, hooks).changed);
	CHECK(fs::file_size(box.path / "state") == 1);
	fs::path replacement;
	hooks.before_replace = [&] {
		for (const auto &item : fs::directory_iterator(box.path)) {
			if (item.path().filename().string().starts_with(".tmp-")) {
				replacement = item.path();
				fs::rename(replacement, box.path / "moved");
				return atomic_write_file(replacement, payload);
			}
		}
		return observe::core::Status::failure(ErrorCode::IoError, "missing temporary file");
	};
	CHECK(dir.write("state", {}, hooks).changed);
	CHECK(fs::file_size(box.path / "state") == 1);
	REQUIRE_FALSE(replacement.empty());
	CHECK(fs::file_size(replacement) == payload.size());
}

TEST_CASE("discovery returns metadata for consumer files and isolates malformed siblings") {
	Sandbox box;
	// Real external file, independent of the SDK writer, with embedded NUL and non-UTF-8 bytes.
	const auto source = box.path / "external";
	std::ofstream(source, std::ios::binary)
		.write(reinterpret_cast<const char *>(payload.data()), payload.size());
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
#if defined(__linux__)
	std::ofstream(box.path / "\xff").put('x');
#endif
	std::vector<FileEntry> entries;
	REQUIRE(dir.scan(2, entries).ok());
#if defined(__linux__)
	CHECK(std::count_if(entries.begin(), entries.end(),
						[](const FileEntry &entry) { return !entry.result.ok(); }) == 1);
#endif
	const auto good = std::find_if(entries.begin(), entries.end(),
								   [](const FileEntry &entry) { return entry.name == "external"; });
	REQUIRE(good != entries.end());
	REQUIRE(good->result.ok());
	std::vector<uint8_t> bytes;
	REQUIRE(dir.read(good->name, payload.size(), bytes, &good->info).ok());
	CHECK(bytes == std::vector<uint8_t>(payload.begin(), payload.end()));
	std::ofstream(source, std::ios::app | std::ios::binary).put('x');
	CHECK(dir.read(good->name, payload.size(), bytes, &good->info).changed);
	CHECK(bytes.empty());
	CHECK(dir.remove(good->name, good->info).changed);
	REQUIRE(dir.open(box.path).ok());
	FileInfo updated;
	REQUIRE(dir.inspect("external", updated).ok());
	REQUIRE(fs::create_directory(box.path / "destination"));
	FileDirectory destination;
	REQUIRE(destination.open(box.path / "destination").ok());
	const auto moved = dir.move("external", updated, destination, "moved");
	REQUIRE_MESSAGE(moved.ok(), moved.status.message);
	REQUIRE(destination.inspect("moved", updated).ok());
	REQUIRE(destination.remove("moved", updated).ok());
}

TEST_CASE("concurrent readers see complete old or new bytes during replacement") {
	Sandbox box;
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
	const std::vector<uint8_t> a(128 * 1024, 61), b(64 * 1024, 7);
	require_write(dir.write("state", a));
	std::atomic<bool> stop = false;
	std::atomic<unsigned> count = 0;
	std::atomic<bool> invalid = false;
	std::thread reader([&] {
		do {
			std::vector<uint8_t> bytes;
			const auto result = dir.read("state", a.size(), bytes);
			if (result.ok()) {
				if (bytes != a && bytes != b) {
					invalid = true;
				}
				++count;
			} else if (!bytes.empty() || result.missing) {
				invalid = true;
			}
		} while (!stop);
	});
	for (int i = 0; i < 12; ++i) {
		const auto write = dir.write("state", i % 2 ? a : b);
		CHECK_MESSAGE(write.ok(), write.status.message);
	}
	stop = true;
	reader.join();
	CHECK(count > 0);
	CHECK_FALSE(invalid);
}

TEST_CASE("Unicode long paths stay private and readable without changing consumer permissions") {
	Sandbox box;
	fs::path path = box.path / "private";
	while (path.native().size() < 300) {
		path /= fs::path(u8"长-🦊-abcdefghijklmnopqrstuvwxyz");
	}
	FileDirectory dir;
	REQUIRE(dir.open_private(path, true).ok());
	REQUIRE(dir.probe().ok());
	require_write(dir.write("résumé", payload));
	std::vector<uint8_t> bytes;
	REQUIRE(dir.read("résumé", payload.size(), bytes).ok());
	CHECK(bytes == std::vector<uint8_t>(payload.begin(), payload.end()));
	std::vector<FileEntry> entries;
	REQUIRE(dir.scan(1, entries).ok());
	REQUIRE(entries.size() == 1);
	CHECK(entries.front().name == "résumé");
	CHECK(entries.front().result.ok());
	fs::path canonical;
	CHECK(validate_contained_path(path / fs::path(u8"résumé"), {box.path}, canonical).ok());
	CHECK_FALSE(
		validate_contained_path(path / fs::path(u8"résumé"), {box.path / "priv"}, canonical).ok());
}

#if !defined(_WIN32)
TEST_CASE("POSIX operations stay anchored when the parent path is replaced by a link") {
	Sandbox box;
	FileDirectory dir;
	const auto root = box.path / "root";
	const auto other = box.path / "other";
	REQUIRE(fs::create_directory(other));
	REQUIRE(dir.open_private(root, true).ok());
	struct stat st {};
	REQUIRE(::stat(root.c_str(), &st) == 0);
	CHECK((st.st_mode & 0777) == 0700);
	fs::rename(root, box.path / "original");
	fs::create_directory_symlink(other, root);
	require_write(dir.write("local", payload));
	CHECK(fs::is_empty(other));
	CHECK(fs::exists(box.path / "original" / "local"));
	FileDirectory redirected;
	CHECK(redirected.open(root / "child", true).status.code == ErrorCode::PathRejected);
	CHECK_FALSE(atomic_write_file(root / "outside", {}).ok());
	CHECK(fs::is_empty(other));
}

TEST_CASE("POSIX never follows or blocks on untrusted children") {
	Sandbox box;
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
	require_write(dir.write("safe", payload));
	fs::create_symlink("safe", box.path / "link");
	REQUIRE(::mkfifo((box.path / "fifo").c_str(), 0600) == 0);
	for (const auto *name : {"link", "fifo"}) {
		std::vector<uint8_t> bytes;
		CHECK_FALSE(dir.read(name, 100, bytes).ok());
		CHECK_FALSE(dir.write(name, {}).ok());
		FileInfo info;
		REQUIRE(dir.inspect(name, info).ok());
		CHECK_FALSE(info.regular);
		REQUIRE(dir.remove(name, info).ok());
	}
	CHECK(fs::file_size(box.path / "safe") == payload.size());
	REQUIRE(::chmod(box.path.c_str(), 0755) == 0);
	CHECK_FALSE(dir.open_private(box.path).ok());
}
#endif

#if defined(_WIN32)
TEST_CASE("Windows rejects devices, alternate streams, ambiguous names and malformed UTF-16") {
	fs::path path;
	for (const auto *bad : {R"(\\.\C:\data)", R"(\\?\C:\data)", R"(\\server\share)", "C:relative",
							"C:/trailing./x", "aux.log", "NUL", "Com2.txt", "lpt³", "file:stream",
							"dir/evil ", "wild*", "what?", "C:/nul .txt"}) {
		CAPTURE(bad);
		CHECK_FALSE(path_from_utf8(bad, path).ok());
	}
	std::string text;
	CHECK_FALSE(path_to_utf8(std::wstring(1, 0xd800), text).ok());
}

std::vector<uint8_t> security(const fs::path &path) {
	constexpr auto flags = OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
	DWORD size = 0;
	::GetFileSecurityW(path.c_str(), flags, nullptr, 0, &size);
	REQUIRE(size > 0);
	std::vector<uint8_t> buffer(size);
	REQUIRE(::GetFileSecurityW(path.c_str(), flags, buffer.data(), size, &size));
	return buffer;
}

void check_owner_only(const fs::path &path) {
	auto bytes = security(path);
	auto *descriptor = bytes.data();
	SECURITY_DESCRIPTOR_CONTROL control{};
	DWORD revision = 0;
	REQUIRE(::GetSecurityDescriptorControl(descriptor, &control, &revision));
	CHECK((control & SE_DACL_PROTECTED) != 0);
	PSID owner = nullptr;
	BOOL inherited, present;
	REQUIRE(::GetSecurityDescriptorOwner(descriptor, &owner, &inherited));
	PACL acl = nullptr;
	REQUIRE(::GetSecurityDescriptorDacl(descriptor, &present, &acl, &inherited));
	REQUIRE(present);
	REQUIRE(acl != nullptr);
	REQUIRE(acl->AceCount == 1);
	void *ace = nullptr;
	REQUIRE(::GetAce(acl, 0, &ace));
	auto *allowed = static_cast<ACCESS_ALLOWED_ACE *>(ace);
	REQUIRE(allowed->Header.AceType == ACCESS_ALLOWED_ACE_TYPE);
	CHECK((allowed->Header.AceFlags & INHERITED_ACE) == 0);
	CHECK(::EqualSid(owner, &allowed->SidStart));
	CHECK(allowed->Mask == FILE_ALL_ACCESS);
}

TEST_CASE("Windows protects new directories and files without modifying the profile DACL") {
	Sandbox box;
	const auto before = security(box.path);
	const auto root = box.path / "private" / "nested";
	FileDirectory dir;
	REQUIRE(dir.open_private(root, true).ok());
	require_write(dir.write("private.bin", payload));
	require_write(dir.write("private.bin", {}));
	check_owner_only(root.parent_path());
	check_owner_only(root);
	check_owner_only(root / "private.bin");
	CHECK(security(box.path) == before);
	// A file with a permissive null DACL must not qualify for private discovery.
	REQUIRE(::SetNamedSecurityInfoW(const_cast<wchar_t *>((root / "private.bin").c_str()),
									SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
									nullptr, nullptr) == ERROR_SUCCESS);
	FileInfo info;
	CHECK(dir.inspect("private.bin", info).status.code == ErrorCode::PathRejected);
	REQUIRE(::SetNamedSecurityInfoW(const_cast<wchar_t *>(root.c_str()), SE_FILE_OBJECT,
									DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr,
									nullptr) == ERROR_SUCCESS);
	CHECK(dir.open_private(root).status.code == ErrorCode::PathRejected);
}

TEST_CASE("Windows replacement succeeds when a reader releases its lock") {
	using namespace std::chrono_literals;
	Sandbox box;
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
	const auto path = box.path / "locked";
	std::ofstream(path, std::ios::binary).put('x');
	const HANDLE delayed =
		::CreateFileW((L"\\\\?\\" + path.native()).c_str(), GENERIC_READ | GENERIC_WRITE, 0,
					  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	REQUIRE(delayed != INVALID_HANDLE_VALUE);
	std::thread release([delayed] {
		std::this_thread::sleep_for(35ms);
		::CloseHandle(delayed);
	});
	const auto result = dir.write("locked", payload);
	release.join();
	require_write(result);
	CHECK(fs::file_size(path) == payload.size());
}

TEST_CASE("Windows sharing retries succeed after release and exhaust with committed bytes intact") {
	using namespace std::chrono_literals;
	Sandbox box;
	FileDirectory dir;
	REQUIRE(dir.open(box.path).ok());
	const auto path = box.path / "locked";
	std::ofstream(path, std::ios::binary)
		.write(reinterpret_cast<const char *>(payload.data()), payload.size());
	auto lock = [&] {
		return ::CreateFileW((L"\\\\?\\" + path.native()).c_str(), GENERIC_READ | GENERIC_WRITE, 0,
							 nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	};
	const HANDLE handle = lock();
	REQUIRE(handle != INVALID_HANDLE_VALUE);
	std::thread release([handle] {
		std::this_thread::sleep_for(35ms);
		::CloseHandle(handle);
	});
	std::vector<uint8_t> bytes;
	auto result = dir.read("locked", 10, bytes);
	release.join();
	CHECK(result.ok());
	CHECK(bytes == std::vector<uint8_t>(payload.begin(), payload.end()));

	const HANDLE stuck = lock();
	REQUIRE(stuck != INVALID_HANDLE_VALUE);
	const auto start = std::chrono::steady_clock::now();
	result = dir.read("locked", 10, bytes);
	CHECK(result.status.code == ErrorCode::TimedOut);
	CHECK_FALSE(result.missing);
	CHECK(bytes.empty());
	result = dir.write("locked", {});
	CHECK_FALSE(result.ok());
	CHECK_FALSE(result.committed);
	CHECK_FALSE(result.missing);
	CHECK(std::chrono::steady_clock::now() - start < 5s);
	REQUIRE(::CloseHandle(stuck));
	CHECK(fs::file_size(path) == payload.size());
	CHECK(std::distance(fs::directory_iterator(box.path), fs::directory_iterator()) == 1);
	FileInfo info;
	REQUIRE(dir.inspect("locked", info).ok());
	REQUIRE(::SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY));
	const auto denied_start = std::chrono::steady_clock::now();
	result = dir.write("locked", {});
	CHECK_FALSE(result.ok());
	CHECK_FALSE(result.committed);
	CHECK_FALSE(result.missing);
	CHECK(std::chrono::steady_clock::now() - denied_start < 5s);
	CHECK(fs::file_size(path) == payload.size());
	result = dir.remove("locked", info);
	CHECK_FALSE(result.ok());
	CHECK_FALSE(result.missing);
	CHECK(fs::file_size(path) == payload.size());
	REQUIRE(::SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL));
}

void make_junction(const fs::path &junction, const fs::path &target) {
	REQUIRE(fs::create_directory(junction));
	// Mount point reparse buffer, with a native substitute name and an empty print name.
	struct {
		DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
		WORD length = 0, reserved = 0;
		WORD substitute_offset = 0, substitute_size = 0;
		WORD print_offset = 0, print_size = 0;
		wchar_t name[1024]{};
	} buffer;
	const std::wstring name = L"\\??\\" + target.native();
	REQUIRE(name.size() + 2 <= std::size(buffer.name));
	std::copy(name.begin(), name.end(), buffer.name);
	buffer.substitute_size = static_cast<WORD>(name.size() * sizeof(wchar_t));
	buffer.print_offset = buffer.substitute_size + sizeof(wchar_t);
	buffer.length = 8 + buffer.print_offset + sizeof(wchar_t);
	const HANDLE handle =
		::CreateFileW(junction.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
					  FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	REQUIRE(handle != INVALID_HANDLE_VALUE);
	DWORD written = 0;
	const auto result = ::DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &buffer,
										  buffer.length + 8, nullptr, 0, &written, nullptr);
	::CloseHandle(handle);
	REQUIRE(result);
}

TEST_CASE(
	"Windows pinned ancestors block swaps and reject junctions before touching their targets") {
	Sandbox box;
	const auto parent = box.path / "parent";
	const auto other = box.path / "other";
	REQUIRE(fs::create_directory(other));
	FileDirectory dir;
	REQUIRE(fs::create_directories(parent / "child"));
	REQUIRE(dir.open(parent / "child").ok());
	CHECK_FALSE(::MoveFileExW(parent.c_str(), (box.path / "renamed").c_str(), 0));
	REQUIRE(dir.sync().ok());
	dir = {};
	REQUIRE(::MoveFileExW(parent.c_str(), (box.path / "saved").c_str(), 0));
	make_junction(parent, other);
	CHECK(dir.open(parent / "child", true).status.code == ErrorCode::PathRejected);
	CHECK(dir.open_private(parent).status.code == ErrorCode::PathRejected);
	CHECK_FALSE(atomic_write_file(parent / "outside", {}).ok());
	CHECK(fs::is_empty(other));
	CHECK(::RemoveDirectoryW(parent.c_str()));
}
#endif
} // namespace
