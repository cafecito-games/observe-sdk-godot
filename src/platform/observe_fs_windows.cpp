// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#if defined(_WIN32)

#include "platform/observe_fs_native.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <thread>
#include <windows.h>

#include <aclapi.h>

namespace observe::platform::fs_detail {

namespace {

struct Close {
	void operator()(HANDLE handle) const {
		::CloseHandle(handle);
	}
};
using Handle = std::unique_ptr<void, Close>;

FileResult failure(const char *operation, DWORD error = ::GetLastError()) {
	const auto code = error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION
						  ? ErrorCode::TimedOut
						  : ErrorCode::IoError;
	return {Status::failure(code, std::string(operation) + " failed, Windows error " +
									  std::to_string(error)),
			error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND};
}

template <typename Operation> FileResult retry_sharing(Operation operation) {
	using namespace std::chrono;
	const auto deadline = steady_clock::now() + milliseconds(200);
	for (;;) {
		bool retry_denied = false;
		auto result = operation(retry_denied);
		if ((!retry_denied && result.status.code != ErrorCode::TimedOut) ||
			steady_clock::now() >= deadline) {
			return result;
		}
		std::this_thread::sleep_for(milliseconds(10));
	}
}

template <typename Operation> FileResult retry(const char *name, Operation operation) {
	return retry_sharing([&](bool &) { return operation() ? FileResult{} : failure(name); });
}

// Keep the SID, ACL and absolute security descriptor alive for the entire creation call.
struct PrivateAccess {
	alignas(TOKEN_USER) std::array<BYTE, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> user{};
	alignas(ACL)
		std::array<BYTE, sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE> acl{};
	SECURITY_DESCRIPTOR descriptor{};
	SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};

	PSID sid() {
		return reinterpret_cast<TOKEN_USER *>(user.data())->User.Sid;
	}

	bool load_user() {
		HANDLE raw = nullptr;
		if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &raw)) {
			return false;
		}
		Handle token(raw);
		DWORD size = 0;
		return ::GetTokenInformation(raw, TokenUser, user.data(), user.size(), &size);
	}

	bool initialize() {
		auto *permissions = reinterpret_cast<ACL *>(acl.data());
		return load_user() && ::InitializeAcl(permissions, acl.size(), ACL_REVISION) &&
			   ::AddAccessAllowedAce(permissions, ACL_REVISION, FILE_ALL_ACCESS, sid()) &&
			   ::InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) &&
			   ::SetSecurityDescriptorOwner(&descriptor, sid(), FALSE) &&
			   ::SetSecurityDescriptorDacl(&descriptor, TRUE, permissions, FALSE) &&
			   ::SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED);
	}
};

FileResult check_private(HANDLE file) {
	PrivateAccess user;
	if (!user.load_user()) {
		return failure("query owner");
	}
	PSECURITY_DESCRIPTOR raw = nullptr;
	PSID owner = nullptr;
	PACL acl = nullptr;
	const auto error = ::GetSecurityInfo(file, SE_FILE_OBJECT,
										 OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
										 &owner, nullptr, &acl, nullptr, &raw);
	if (error != ERROR_SUCCESS) {
		return failure("query permissions", error);
	}
	std::unique_ptr<void, decltype(&::LocalFree)> descriptor(raw, &::LocalFree);
	SECURITY_DESCRIPTOR_CONTROL control{};
	DWORD revision = 0;
	void *ace = nullptr;
	if (!owner || !::EqualSid(owner, user.sid()) || !acl || acl->AceCount != 1 ||
		!::GetSecurityDescriptorControl(raw, &control, &revision) ||
		!(control & SE_DACL_PROTECTED) || !::GetAce(acl, 0, &ace)) {
		return rejected();
	}
	auto *allowed = static_cast<ACCESS_ALLOWED_ACE *>(ace);
	if (allowed->Header.AceType != ACCESS_ALLOWED_ACE_TYPE || allowed->Header.AceFlags != 0 ||
		allowed->Mask != FILE_ALL_ACCESS || !::EqualSid(owner, &allowed->SidStart)) {
		return rejected();
	}
	return {};
}

uint64_t combine(DWORD high, DWORD low) {
	return (static_cast<uint64_t>(high) << 32) | low;
}

FileResult describe(HANDLE handle, bool require_private, FileInfo &out) {
	BY_HANDLE_FILE_INFORMATION info{};
	if (!::GetFileInformationByHandle(handle, &info)) {
		return failure("query metadata");
	}
	if (::GetFileType(handle) != FILE_TYPE_DISK ||
		(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
		return rejected();
	}
	const bool directory = info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
	if (require_private) {
		if (!directory && info.nNumberOfLinks != 1) {
			return rejected();
		}
		const auto result = check_private(handle);
		if (!result.ok()) {
			return result;
		}
	}
	out.volume = info.dwVolumeSerialNumber;
	out.index = combine(info.nFileIndexHigh, info.nFileIndexLow);
	out.size = combine(info.nFileSizeHigh, info.nFileSizeLow);
	out.modified = combine(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime);
	out.changed = combine(info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime);
	out.modified_seconds = static_cast<int64_t>(out.modified / 10000000) - 11644473600LL;
	out.directory = directory;
	out.regular = !directory;
	return {};
}

FileResult open_checked(const Path &path, DWORD access, DWORD share, bool require_private,
						Handle &handle, FileInfo &info) {
	auto result = retry("open", [&] {
		const auto raw = ::CreateFileW(
			path.c_str(), access | FILE_READ_ATTRIBUTES | (require_private ? READ_CONTROL : 0),
			share, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (raw == INVALID_HANDLE_VALUE) {
			return false;
		}
		handle.reset(raw);
		return true;
	});
	return result.ok() ? describe(handle.get(), require_private, info) : result;
}

FileResult discard(HANDLE file) {
	FILE_DISPOSITION_INFO disposition{TRUE};
	return retry("remove", [&] {
		return ::SetFileInformationByHandle(file, FileDispositionInfo, &disposition,
											sizeof(disposition));
	});
}

} // namespace

struct Directory {
	Path path;
	std::vector<Handle> ancestors;
	bool require_private = false;
};

FileResult open_directory(const Path &absolute, bool create, bool require_private,
						  std::shared_ptr<const Directory> &out) {
	auto dir = std::make_shared<Directory>();
	dir->require_private = require_private;
	dir->path = L"\\\\?\\" + absolute.root_path().native();
	// Request traversal access so the share mask is enforced. Windows opens the destination
	// directory for write during both rename operations. Deny delete sharing on every ancestor
	// so it cannot be removed or swapped while the directory is pinned.
	constexpr DWORD directory_share = FILE_SHARE_READ | FILE_SHARE_WRITE;
	auto pin = [&](bool final) {
		Handle handle;
		FileInfo info;
		auto result = open_checked(dir->path, FILE_TRAVERSE, directory_share,
								   final && require_private, handle, info);
		if (result.missing && create) {
			PrivateAccess security;
			if (!security.initialize()) {
				return failure("initialize directory permissions");
			}
			const auto made = ::CreateDirectoryW(dir->path.c_str(), &security.attributes);
			if (!made && ::GetLastError() != ERROR_ALREADY_EXISTS) {
				return failure("create directory");
			}
			result = open_checked(dir->path, FILE_TRAVERSE, directory_share,
								  made || (final && require_private), handle, info);
		}
		if (!result.ok() || !info.directory) {
			return result.ok() ? rejected() : result;
		}
		dir->ancestors.push_back(std::move(handle));
		return FileResult{};
	};
	const Path relative = absolute.relative_path();
	auto result = pin(relative.empty());
	for (auto it = relative.begin(); result.ok() && it != relative.end(); ++it) {
		if (!it->empty()) {
			dir->path /= *it;
			const auto next = std::next(it);
			result = pin(next == relative.end() || next->empty());
		}
	}
	if (result.ok()) {
		out = std::move(dir);
	}
	return result;
}

FileResult sync_directory(const Directory &) {
	// Win32 has no directory fsync. Replacement requests write-through at the commit point.
	return {};
}

FileResult list_names(const Directory &dir, std::size_t limit, std::vector<Path> &names) {
	WIN32_FIND_DATAW entry{};
	const Path pattern = dir.path / L"*";
	HANDLE stream = INVALID_HANDLE_VALUE;
	DWORD find_error = ERROR_SUCCESS;
	auto result = retry("enumerate", [&] {
		stream = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch,
									nullptr, 0);
		find_error = ::GetLastError();
		return stream != INVALID_HANDLE_VALUE;
	});
	if (!result.ok()) {
		// The directory itself is pinned. No match for '*' denotes an empty directory.
		return find_error == ERROR_FILE_NOT_FOUND ? FileResult{} : result;
	}
	for (;;) {
		const std::wstring_view name(entry.cFileName);
		if (name != L"." && name != L"..") {
			if (names.size() == limit) {
				result = too_large();
				break;
			}
			names.emplace_back(name);
		}
		if (!::FindNextFileW(stream, &entry)) {
			if (::GetLastError() != ERROR_NO_MORE_FILES) {
				result = failure("enumerate next");
			}
			break;
		}
	}
	::FindClose(stream);
	return result;
}

FileResult metadata(const Directory &dir, const Path &name, FileInfo &out) {
	Handle handle;
	return open_checked(dir.path / name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
						dir.require_private, handle, out);
}

FileResult read_file(const Directory &dir, const Path &name, const FileInfo *expected, bool tail,
					 std::size_t limit, std::vector<uint8_t> &out, FileInfo &actual) {
	Handle file;
	DWORD share = FILE_SHARE_READ | FILE_SHARE_DELETE;
	// Godot keeps the log open for writing. Only a validated, non-private tail may coexist
	// with that writer, and the snapshot must still match before and after the read.
	if (tail && expected && !dir.require_private) {
		share |= FILE_SHARE_WRITE;
	}
	auto result =
		open_checked(dir.path / name, GENERIC_READ, share, dir.require_private, file, actual);
	if (!result.ok()) {
		return result;
	}
	result = prepare_read(actual, expected, tail, limit, out);
	if (!result.ok()) {
		return result;
	}
	LARGE_INTEGER start{};
	start.QuadPart = static_cast<LONGLONG>(actual.size - out.size());
	if (start.QuadPart && !::SetFilePointerEx(file.get(), start, nullptr, FILE_BEGIN)) {
		return failure("seek");
	}
	std::size_t offset = 0;
	while (offset < out.size()) {
		DWORD count = 0;
		const auto size =
			static_cast<DWORD>(std::min<std::size_t>(out.size() - offset, 1024 * 1024));
		if (!::ReadFile(file.get(), out.data() + offset, size, &count, nullptr)) {
			return failure("read");
		}
		if (!count) {
			return changed();
		}
		offset += count;
	}
	FileInfo after;
	result = describe(file.get(), dir.require_private, after);
	return result.ok() && after != actual ? changed() : result;
}

FileResult create_crash(const Directory &dir, const Path &name, void *&handle) {
	if (!dir.require_private)
		return rejected();
	PrivateAccess security;
	if (!security.initialize())
		return failure("initialize crash file permissions");
	auto path = dir.path / name;
	auto raw = ::CreateFileW(
		path.c_str(), GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES | READ_CONTROL, 0,
		&security.attributes, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH, nullptr);
	if (raw == INVALID_HANDLE_VALUE)
		return failure("preopen crash file");
	Handle file(raw);
	FileInfo info;
	auto result = describe(raw, true, info);
	if (!result.ok() || !info.regular || info.size) {
		(void)discard(raw);
		return result.ok() ? rejected() : result;
	}
	handle = file.release();
	return {};
}

FileResult create_temp(const Directory &dir, const Path &name, std::span<const uint8_t> bytes,
					   FileInfo &created) {
	PrivateAccess security;
	if (!security.initialize()) {
		return failure("initialize file permissions");
	}
	const Path path = dir.path / name;
	const HANDLE raw =
		::CreateFileW(path.c_str(), GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES | READ_CONTROL, 0,
					  &security.attributes, CREATE_NEW,
					  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	if (raw == INVALID_HANDLE_VALUE) {
		return failure("create temporary file");
	}
	Handle file(raw);
	FileInfo initial;
	auto result = describe(raw, true, initial);
	const auto size = bytes.size();
	while (result.ok() && !bytes.empty()) {
		DWORD count = 0;
		const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 1024 * 1024));
		if (!::WriteFile(raw, bytes.data(), chunk, &count, nullptr)) {
			result = failure("write");
			break;
		}
		if (count == 0) {
			result = failure("write", ERROR_WRITE_FAULT);
			break;
		}
		bytes = bytes.subspan(count);
	}
	if (result.ok() && !::FlushFileBuffers(raw)) {
		result = failure("flush");
	}
	if (!result.ok()) {
		if (!discard(raw).ok()) {
			result.status.message += " (temporary cleanup failed)";
		}
		return result;
	}
	if (!::CloseHandle(file.release())) {
		return failure("close temporary file");
	}
	// Last-write time only becomes final after closing the writer.
	Handle checked;
	result = open_checked(path, 0, FILE_SHARE_READ, true, checked, created);
	if (!result.ok()) {
		return result;
	}
	if (initial.volume != created.volume || initial.index != created.index ||
		initial.changed != created.changed || created.size != size || !created.regular) {
		return changed();
	}
	return {};
}

FileResult remove_file(const Directory &dir, const Path &name, const FileInfo &expected) {
	Handle file;
	FileInfo current;
	const auto result =
		open_checked(dir.path / name, DELETE, FILE_SHARE_READ, dir.require_private, file, current);
	if (!result.ok()) {
		return result;
	}
	return current == expected && current.regular ? discard(file.get()) : changed();
}

FileResult move_file(const Directory &dir, const Path &name, const FileInfo &expected,
					 const Directory &destination, const Path &new_name, const FileInfo *original) {
	const Path source = dir.path / name;
	const Path target = destination.path / new_name;
	if (original) {
		return retry_sharing([&](bool &retry_denied) {
			const auto check = verify_target(destination, new_name, *original);
			if (!check.ok()) {
				return check;
			}
			Handle file;
			FileInfo current;
			const auto result =
				open_checked(source, GENERIC_READ, FILE_SHARE_READ, true, file, current);
			if (!result.ok() || current != expected) {
				return result.ok() ? changed() : result;
			}
			// MoveFileExW with write-through reopens the source. Close the validation
			// handle first, retaining all pinned ancestors across the entire operation.
			if (!::CloseHandle(file.release())) {
				return failure("close checked temporary file");
			}
			const DWORD flags =
				MOVEFILE_WRITE_THROUGH | (original->regular ? MOVEFILE_REPLACE_EXISTING : 0);
			if (::MoveFileExW(source.c_str(), target.c_str(), flags)) {
				return FileResult{};
			}
			// Windows can report access denied instead of a sharing violation when a reader
			// holds the old destination. Retain the actual error if the deadline expires.
			const auto error = ::GetLastError();
			retry_denied = original->regular && error == ERROR_ACCESS_DENIED;
			return failure("replace", error);
		});
	}
	Handle file;
	FileInfo current;
	const auto result =
		open_checked(source, DELETE, FILE_SHARE_READ,
					 dir.require_private || destination.require_private, file, current);
	if (!result.ok() || current != expected) {
		return result.ok() ? changed() : result;
	}
	// Quarantine never reopens the source by name and never replaces an occupied target.
	const auto length = target.native().size() * sizeof(wchar_t);
	std::vector<uint8_t> storage(sizeof(FILE_RENAME_INFO) + length);
	auto *rename = reinterpret_cast<FILE_RENAME_INFO *>(storage.data());
	rename->ReplaceIfExists = FALSE;
	rename->RootDirectory = nullptr;
	rename->FileNameLength = static_cast<DWORD>(length);
	std::memcpy(rename->FileName, target.c_str(), length);
	return retry("quarantine", [&] {
		return ::SetFileInformationByHandle(file.get(), FileRenameInfo, rename,
											static_cast<DWORD>(storage.size()));
	});
}

} // namespace observe::platform::fs_detail

#endif
