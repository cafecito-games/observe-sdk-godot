// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_fs_native.h"
#include "platform/observe_random.h"

#include <algorithm>
#include <array>
#include <limits>
#if defined(_WIN32)
#include <windows.h>
#endif

namespace observe::platform {

using namespace fs_detail;

namespace {

#if defined(_WIN32)
bool safe_component(std::wstring_view name) {
	if (name.empty() || name == L".") {
		return true;
	}
	if (name.back() == L'.' || name.back() == L' ' || name.size() > 255 ||
		name.find_first_of(L"<>:\"|?*") != name.npos ||
		std::any_of(name.begin(), name.end(), [](wchar_t c) { return c < 32; })) {
		return false;
	}
	auto base = name.substr(0, name.find_first_of(L". "));
	auto matches = [base](const wchar_t *device) {
		return ::CompareStringOrdinal(base.data(), static_cast<int>(base.size()), device, -1,
									  TRUE) == CSTR_EQUAL;
	};
	if (matches(L"CON") || matches(L"PRN") || matches(L"AUX") || matches(L"NUL") ||
		matches(L"CONIN$") || matches(L"CONOUT$")) {
		return false;
	}
	if (base.size() == 4 && std::wstring_view(L"0123456789¹²³").find(base.back()) != base.npos) {
		const auto prefix = base.substr(0, 3);
		return ::CompareStringOrdinal(prefix.data(), 3, L"COM", 3, TRUE) != CSTR_EQUAL &&
			   ::CompareStringOrdinal(prefix.data(), 3, L"LPT", 3, TRUE) != CSTR_EQUAL;
	}
	return true;
}
#else
// Strict UTF-8, independent of the process locale. Exclude overlong forms and surrogate values.
bool valid_utf8(std::string_view value) {
	while (!value.empty()) {
		const auto first = static_cast<uint8_t>(value.front());
		value.remove_prefix(1);
		if (first < 0x80) {
			continue;
		}
		const unsigned count = first < 0xe0 ? 1 : (first < 0xf0 ? 2 : 3);
		if (first < 0xc2 || first > 0xf4 || value.size() < count) {
			return false;
		}
		const auto second = static_cast<uint8_t>(value.front());
		if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
			(first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) {
			return false;
		}
		for (unsigned i = 0; i < count; ++i) {
			if ((value[i] & 0xc0) != 0x80) {
				return false;
			}
		}
		value.remove_prefix(count);
	}
	return true;
}
#endif

bool safe_path(const Path &path) {
	const auto &value = path.native();
	if (value.empty() || value.find(Path::value_type{}) != value.npos) {
		return false;
	}
#if defined(_WIN32)
	if (value.size() >= 32763 || path.has_root_name() != path.has_root_directory() ||
		(path.has_root_name() && (value[1] != L':' || !((value[0] >= L'A' && value[0] <= L'Z') ||
														(value[0] >= L'a' && value[0] <= L'z'))))) {
		return false;
	}
	for (const auto &component : path.relative_path()) {
		if (!safe_component(component.native())) {
			return false;
		}
	}
#else
	if (!valid_utf8(value)) {
		return false;
	}
#endif
	return std::none_of(path.begin(), path.end(), [](const Path &part) { return part == ".."; });
}

bool child_path(std::string_view name, Path &out) {
	return name != "." && name.find_first_of("/\\") == name.npos && path_from_utf8(name, out).ok();
}

FileResult make_temp(const Directory &directory, std::span<const uint8_t> bytes, Path &name,
					 FileInfo &created) {
	std::array<uint8_t, 16> random{};
	const auto status = fill_secure_random_bytes(random);
	if (!status.ok()) {
		return {status};
	}
	std::string temp = ".tmp-";
	constexpr char digits[] = "0123456789abcdef";
	for (uint8_t byte : random) {
		temp += digits[byte >> 4];
		temp += digits[byte & 15];
	}
	name = temp;
	return create_temp(directory, name, bytes, created);
}

FileResult sync_committed(const Directory &directory) {
	auto result = sync_directory(directory);
	result.committed = true;
	return result;
}

bool contained(const Path &path, const Path &root) {
	auto it = path.begin();
	for (const auto &part : root) {
		if (part.empty()) {
			continue;
		}
		if (it == path.end() || part != *it++) {
			return false;
		}
	}
	return it != path.end();
}

} // namespace

Status path_from_utf8(std::string_view input, Path &out) {
	out.clear();
#if defined(_WIN32)
	if (input.empty() || input.size() > std::numeric_limits<int>::max()) {
		return rejected().status;
	}
	const auto size = static_cast<int>(input.size());
	const int count =
		::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), size, nullptr, 0);
	if (count <= 0 || count >= 32763) {
		return rejected().status;
	}
	std::wstring value(count, 0);
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), size, value.data(),
							  count) != count) {
		return rejected().status;
	}
	Path path(std::move(value));
#else
	Path path(input);
#endif
	if (!safe_path(path)) {
		return rejected().status;
	}
	out = std::move(path);
	return {};
}

Status path_to_utf8(const Path &input, std::string &out) {
	out.clear();
	if (!safe_path(input)) {
		return rejected().status;
	}
#if defined(_WIN32)
	const int length = static_cast<int>(input.native().size());
	const int size = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.c_str(), length,
										   nullptr, 0, nullptr, nullptr);
	if (!size) {
		return rejected().status;
	}
	out.resize(size);
	if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.c_str(), length, out.data(),
							  size, nullptr, nullptr) != size) {
		out.clear();
		return rejected().status;
	}
#else
	out = input.native();
#endif
	return {};
}

FileResult FileDirectory::open_impl(const Path &path, bool create, bool require_private) {
	directory_.reset();
	std::string checked;
	if (!path_to_utf8(path, checked).ok()) {
		return rejected();
	}
	std::error_code ec;
	const auto absolute = std::filesystem::absolute(path, ec).lexically_normal();
	if (ec || !absolute.is_absolute() || !safe_path(absolute)) {
		return rejected();
	}
	return open_directory(absolute, create, require_private, directory_);
}

FileResult FileDirectory::open(const Path &path, bool create) {
	return open_impl(path, create, false);
}

FileResult FileDirectory::open_private(const Path &path, bool create) {
	return open_impl(path, create, true);
}

FileResult FileDirectory::sync() const {
	return directory_ ? sync_directory(*directory_) : rejected();
}

#if defined(_WIN32)
FileResult FileDirectory::preopen_crash(std::string_view name, void *&handle) const {
	handle = nullptr;
	Path path;
	if (!directory_ || !child_path(name, path))
		return rejected();
	return create_crash(*directory_, path, handle);
}
#endif

FileResult FileDirectory::inspect(std::string_view name, FileInfo &out) const {
	out = {};
	Path path;
	if (!directory_ || !child_path(name, path)) {
		return rejected();
	}
	return metadata(*directory_, path, out);
}

FileResult FileDirectory::scan(std::size_t limit, std::vector<FileEntry> &out) const {
	out.clear();
	if (!directory_) {
		return rejected();
	}
	std::vector<Path> names;
	auto result = list_names(*directory_, limit, names);
	if (!result.ok() && result.status.code != ErrorCode::SizeLimitExceeded) {
		return result;
	}
	for (const auto &path : names) {
		auto &entry = out.emplace_back();
		entry.result =
			path_to_utf8(path, entry.name).ok() ? inspect(entry.name, entry.info) : rejected();
	}
	return result;
}

FileResult FileDirectory::read(std::string_view name, std::size_t limit,
							   std::vector<uint8_t> &bytes, const FileInfo *expected,
							   FileInfo *actual, bool tail) const {
	bytes.clear();
	Path path;
	FileInfo info;
	std::vector<uint8_t> buffer;
	auto result = directory_ && child_path(name, path)
					  ? read_file(*directory_, path, expected, tail, limit, buffer, info)
					  : rejected();
	if (result.ok()) {
		bytes = std::move(buffer);
	}
	if (actual) {
		*actual = result.ok() ? info : FileInfo{};
	}
	return result;
}

FileResult FileDirectory::probe() const {
	if (!directory_) {
		return rejected();
	}
	Path temp;
	FileInfo info;
	auto result = make_temp(*directory_, {}, temp, info);
	return result.ok() ? remove_file(*directory_, temp, info) : result;
}

FileResult FileDirectory::write(std::string_view name, std::span<const uint8_t> bytes,
								const FileWriteHooks &hooks) const {
	Path target;
	if (!directory_ || !child_path(name, target)) {
		return rejected();
	}
	FileInfo original;
	auto before = metadata(*directory_, target, original);
	if (!before.ok() && !before.missing) {
		return before;
	}
	if (before.ok() && !original.regular) {
		return original.directory
				   ? FileResult{Status::failure(ErrorCode::IoError, "Target is a directory")}
				   : rejected();
	}
	Path temp;
	FileInfo info;
	auto result = make_temp(*directory_, bytes, temp, info);
	if (!result.ok()) {
		return result;
	}
	if (hooks.before_replace) {
		result.status = hooks.before_replace();
	}
	if (result.ok()) {
		result = move_file(*directory_, temp, info, *directory_, target, &original);
	}
	if (!result.ok()) {
		const auto cleanup = remove_file(*directory_, temp, info);
		if (!cleanup.ok() && !cleanup.missing) {
			result.status.message += " (temporary cleanup failed)";
		}
		return result;
	}
	result = sync_committed(*directory_);
	if (result.ok() && hooks.after_replace) {
		result.status = hooks.after_replace();
	}
	return result;
}

FileResult FileDirectory::move(std::string_view name, const FileInfo &expected,
							   const FileDirectory &destination, std::string_view new_name) const {
	Path source, target;
	if (!directory_ || !destination.directory_ || !expected.regular || !child_path(name, source) ||
		!child_path(new_name, target)) {
		return rejected();
	}
	auto result =
		move_file(*directory_, source, expected, *destination.directory_, target, nullptr);
	if (!result.ok()) {
		return result;
	}
	auto dest_sync = sync_committed(*destination.directory_);
	auto source_sync = sync_committed(*directory_);
	return dest_sync.ok() ? source_sync : dest_sync;
}

FileResult FileDirectory::remove(std::string_view name, const FileInfo &expected) const {
	Path path;
	if (!directory_ || expected.directory || !child_path(name, path)) {
		return rejected();
	}
	auto result = remove_file(*directory_, path, expected);
	return result.ok() ? sync_committed(*directory_) : result;
}

Status atomic_write_file(const Path &target_path, std::span<const uint8_t> data) {
	std::string name;
	if (!path_to_utf8(target_path.filename(), name).ok() || name == ".") {
		return Status::failure(ErrorCode::InvalidArgument, "Target must specify a valid file name");
	}
	FileDirectory directory;
	const auto result =
		directory.open(target_path.has_parent_path() ? target_path.parent_path() : ".");
	return result.ok() ? directory.write(name, data).status : result.status;
}

FileResult validate_contained_path(const Path &candidate, const std::vector<Path> &approved_roots,
								   ContainedFile &out) {
	out = {};
	std::string name;
	if (approved_roots.empty() || !path_to_utf8(candidate, name).ok()) {
		return rejected();
	}
	std::error_code ec;
#if defined(_WIN32)
	const auto resolved = std::filesystem::absolute(candidate, ec).lexically_normal();
#else
	const auto resolved = std::filesystem::canonical(candidate, ec);
	if (ec == std::errc::no_such_file_or_directory) {
		// A dangling link is an untrusted entry, not an absent optional log.
		auto result = rejected();
		result.missing = std::filesystem::symlink_status(candidate, ec).type() ==
						 std::filesystem::file_type::not_found;
		return result;
	}
#endif
	if (ec == std::errc::permission_denied) {
		return {Status::failure(ErrorCode::IoError, "Cannot access attachment path")};
	}
	if (ec || !path_to_utf8(resolved.filename(), name).ok()) {
		return rejected();
	}
	for (const auto &root : approved_roots) {
		if (!safe_path(root)) {
			continue;
		}
#if defined(_WIN32)
		const auto base = std::filesystem::absolute(root, ec).lexically_normal();
#else
		const auto base = std::filesystem::canonical(root, ec);
#endif
		if (!ec && contained(resolved, base)) {
			FileDirectory dir;
			FileInfo info;
			auto result = dir.open(resolved.parent_path());
			if (result.ok()) {
				result = dir.inspect(name, info);
			}
			if (!result.ok()) {
				if (result.missing) {
					result.status = rejected().status;
				}
				return result;
			}
			if (!info.regular) {
				return rejected();
			}
			out = {resolved, std::move(dir), std::move(name), info};
			return {};
		}
	}
	return rejected();
}

Status validate_contained_path(const Path &candidate, const std::vector<Path> &approved_roots,
							   Path &canonical_out) {
	ContainedFile file;
	const auto result = validate_contained_path(candidate, approved_roots, file);
	canonical_out = std::move(file.canonical);
	return result.ok() ? Status::success() : rejected().status;
}

} // namespace observe::platform
