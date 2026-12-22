// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#if defined(_WIN32)
#include <doctest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <windows.h>
#include <winioctl.h>

namespace observe::test {

// MinGW's recursive remove can loop on names beyond MAX_PATH. Use the same extended path
// throughout cleanup and never descend through a junction left by a failed assertion.
inline void remove_fixture_tree(const std::wstring &path) {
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

inline void make_junction(const std::filesystem::path &junction,
						  const std::filesystem::path &target) {
	REQUIRE(std::filesystem::create_directory(junction));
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

} // namespace observe::test
#endif
