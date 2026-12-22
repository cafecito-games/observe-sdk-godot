// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#if !defined(_WIN32)

#include "platform/observe_fs_native.h"

#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include <unistd.h>
#include <utility>

namespace observe::platform::fs_detail {

namespace {

FileResult failure(const char *operation, int error = errno) {
	if (error == ELOOP || error == ENOTDIR) {
		return rejected();
	}
	return {Status::failure(ErrorCode::IoError,
							std::string(operation) + " failed, errno " + std::to_string(error)),
			error == ENOENT};
}

struct Descriptor {
	int value = -1;

	explicit Descriptor(int fd) : value(fd) {}
	Descriptor(const Descriptor &) = delete;
	Descriptor &operator=(const Descriptor &) = delete;
	~Descriptor() {
		if (value >= 0) {
			::close(value);
		}
	}
};

bool durable(int fd) {
#if defined(__APPLE__)
	if (::fcntl(fd, F_FULLFSYNC) == 0) {
		return true;
	}
	if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY) {
		return false;
	}
#endif
	return ::fsync(fd) == 0;
}

bool private_mode(const struct stat &st) {
	return st.st_uid == ::geteuid() && (st.st_mode & 0077) == 0;
}

uint64_t timestamp(const timespec &value) {
	return static_cast<uint64_t>(value.tv_sec) * 1000000000ULL + value.tv_nsec;
}

FileResult describe(const struct stat &st, bool require_private, FileInfo &out) {
	if (require_private && S_ISREG(st.st_mode) && (!private_mode(st) || st.st_nlink != 1)) {
		return rejected();
	}
	out.volume = st.st_dev;
	out.index = st.st_ino;
	out.size = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
	out.modified_seconds = st.st_mtime;
#if defined(__APPLE__)
	out.modified = timestamp(st.st_mtimespec);
	out.changed = timestamp(st.st_ctimespec);
#else
	out.modified = timestamp(st.st_mtim);
	out.changed = timestamp(st.st_ctim);
#endif
	out.regular = S_ISREG(st.st_mode);
	out.directory = S_ISDIR(st.st_mode);
	out.symlink = S_ISLNK(st.st_mode);
	return {};
}

FileResult describe(int fd, bool require_private, FileInfo &out) {
	struct stat st {};
	if (::fstat(fd, &st) != 0) {
		return failure("fstat");
	}
	return describe(st, require_private, out);
}

} // namespace

struct Directory {
	int fd = -1;
	bool require_private = false;
	~Directory() {
		if (fd >= 0) {
			::close(fd);
		}
	}
};

FileResult open_directory(const Path &absolute, bool create, bool require_private,
						  std::shared_ptr<const Directory> &out) {
	auto dir = std::make_shared<Directory>();
	constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
	const auto relative = absolute.relative_path();
	const char *root = "/";
#if defined(__APPLE__)
	// Darwin's /tmp and /var are OS aliases into /private, including the iOS sandbox.
	if (!relative.empty() && (*relative.begin() == "tmp" || *relative.begin() == "var")) {
		root = "/private";
	}
#endif
#if defined(O_PATH)
	constexpr int ancestor_flags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#else
	constexpr int ancestor_flags = flags;
#endif
	dir->fd = ::open(root, relative.empty() ? flags : ancestor_flags);
	if (dir->fd < 0) {
		return failure("open root");
	}
	for (auto it = relative.begin(); it != relative.end(); ++it) {
		const auto &component = *it;
		if (component.empty()) {
			continue;
		}
		const auto next = std::next(it);
		const int mode = next == relative.end() || next->empty() ? flags : ancestor_flags;
		int child = ::openat(dir->fd, component.c_str(), mode);
		if (child < 0 && create && errno == ENOENT) {
			if (::mkdirat(dir->fd, component.c_str(), 0700) != 0 && errno != EEXIST) {
				return failure("mkdirat");
			}
			child = ::openat(dir->fd, component.c_str(), mode);
		}
		if (child < 0) {
			return failure("open directory");
		}
		::close(std::exchange(dir->fd, child));
	}
	if (require_private) {
		struct stat st {};
		if (::fstat(dir->fd, &st) != 0) {
			return failure("fstat directory");
		}
		if (!private_mode(st)) {
			return rejected();
		}
	}
	dir->require_private = require_private;
	out = std::move(dir);
	return {};
}

FileResult sync_directory(const Directory &dir) {
	return durable(dir.fd) ? FileResult{} : failure("sync directory");
}

FileResult list_names(const Directory &dir, std::size_t limit, std::vector<Path> &names) {
	// A dup shares the directory offset. Each scan needs an independent file description.
	Descriptor scan(::openat(dir.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
	if (scan.value < 0) {
		return failure("open scan");
	}
	auto *stream = ::fdopendir(scan.value);
	if (!stream) {
		return failure("fdopendir");
	}
	scan.value = -1;
	FileResult result;
	for (;;) {
		errno = 0;
		const dirent *entry = ::readdir(stream);
		if (!entry) {
			if (errno) {
				result = failure("readdir");
			}
			break;
		}
		std::string_view name(entry->d_name);
		if (name != "." && name != "..") {
			if (names.size() == limit) {
				result = too_large();
				break;
			}
			names.emplace_back(name);
		}
	}
	if (::closedir(stream) != 0) {
		return failure("closedir");
	}
	return result;
}

FileResult metadata(const Directory &dir, const Path &name, FileInfo &out) {
	struct stat st {};
	if (::fstatat(dir.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
		return failure("fstatat");
	}
	return describe(st, dir.require_private, out);
}

FileResult read_file(const Directory &dir, const Path &name, const FileInfo *expected, bool tail,
					 std::size_t limit, std::vector<uint8_t> &out, FileInfo &actual) {
	FileInfo before;
	auto result = metadata(dir, name, before);
	if (!result.ok() || !before.regular) {
		return result.ok() ? rejected() : result;
	}
	const Descriptor file(
		::openat(dir.fd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
	if (file.value < 0) {
		return failure("open file");
	}
	result = describe(file.value, dir.require_private, actual);
	if (!result.ok() || actual != before) {
		return result.ok() ? changed() : result;
	}
	result = prepare_read(actual, expected, tail, limit, out);
	if (!result.ok()) {
		return result;
	}
	std::size_t offset = 0;
	while (offset < out.size()) {
		const auto count = ::pread(file.value, out.data() + offset, out.size() - offset,
								   static_cast<off_t>(actual.size - out.size() + offset));
		if (count == 0) {
			return changed();
		}
		if (count < 0) {
			if (errno == EINTR) {
				continue;
			}
			return failure("pread");
		}
		offset += static_cast<std::size_t>(count);
	}
	FileInfo after;
	result = describe(file.value, dir.require_private, after);
	return result.ok() && after != actual ? changed() : result;
}

FileResult create_temp(const Directory &dir, const Path &name, std::span<const uint8_t> bytes,
					   FileInfo &created) {
	const int fd =
		::openat(dir.fd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		return failure("create temporary file");
	}
	FileResult result;
	while (!bytes.empty()) {
		const ssize_t count = ::write(fd, bytes.data(), bytes.size());
		if (count < 0 && errno == EINTR) {
			continue;
		}
		if (count <= 0) {
			result = failure("write", count == 0 ? EIO : errno);
			break;
		}
		bytes = bytes.subspan(static_cast<std::size_t>(count));
	}
	if (result.ok() && !durable(fd)) {
		result = failure("sync file");
	}
	const auto snapshot = describe(fd, true, created);
	if (result.ok()) {
		result = snapshot;
	}
	if (::close(fd) != 0 && result.ok()) {
		result = failure("close file");
	}
	if (!result.ok() && snapshot.ok() && !remove_file(dir, name, created).ok()) {
		result.status.message += " (temporary cleanup failed)";
	}
	return result;
}

FileResult remove_file(const Directory &dir, const Path &name, const FileInfo &expected) {
	FileInfo current;
	const auto result = metadata(dir, name, current);
	if (!result.ok() || current != expected) {
		return result.ok() ? changed() : result;
	}
	return ::unlinkat(dir.fd, name.c_str(), 0) == 0 ? FileResult{} : failure("unlinkat");
}

FileResult move_file(const Directory &dir, const Path &name, const FileInfo &expected,
					 const Directory &destination, const Path &new_name, const FileInfo *original) {
	if (original) {
		const auto check = verify_target(destination, new_name, *original);
		if (!check.ok()) {
			return check;
		}
	}
	FileInfo current;
	auto result = metadata(dir, name, current);
	if (!result.ok() || current != expected) {
		return result.ok() ? changed() : result;
	}
	if (original) {
		return ::renameat(dir.fd, name.c_str(), destination.fd, new_name.c_str()) == 0
				   ? FileResult{}
				   : failure("renameat");
	}
#if defined(__APPLE__)
	return ::renameatx_np(dir.fd, name.c_str(), destination.fd, new_name.c_str(), RENAME_EXCL) == 0
			   ? FileResult{}
			   : failure("exclusive rename");
#elif defined(SYS_renameat2)
	// Android API 24 does not expose the libc wrapper.
	return ::syscall(SYS_renameat2, dir.fd, name.c_str(), destination.fd, new_name.c_str(),
					 1U /* RENAME_NOREPLACE */) == 0
			   ? FileResult{}
			   : failure("exclusive rename");
#else
	return {Status::failure(ErrorCode::Unavailable, "Exclusive rename unavailable")};
#endif
}

} // namespace observe::platform::fs_detail

#endif
