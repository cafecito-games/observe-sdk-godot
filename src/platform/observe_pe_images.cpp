// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_pe_images.h"

#include <algorithm>
#include <cstring>
#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <psapi.h>
#include <thread>
#endif

namespace observe::platform {
namespace {
using Bytes = std::span<const uint8_t>;

uint32_t le16(Bytes bytes, size_t i) {
	return bytes[i] | (uint32_t{bytes[i + 1]} << 8);
}
uint32_t le32(Bytes bytes, size_t i) {
	return le16(bytes, i) | (le16(bytes, i + 2) << 16);
}

struct Section {
	uint32_t rva;
	uint32_t mapped;
	uint32_t raw;
	uint32_t stored;
};

// Never construct a span covering all mapped pages. A DLL may have discarded sections,
// guard pages and unmapped gaps. The native reader copies just the records we inspect.
struct Reader {
	uint64_t limit;
	PeLayout layout;
	const void *source;

	bool copy(uint64_t offset, std::span<uint8_t> dest) const {
		if (offset > limit || dest.size() > limit - offset) {
			return false;
		}
#if defined(_WIN32)
		if (layout == PeLayout::Loaded && native) {
			SIZE_T copied = 0;
			return ReadProcessMemory(
					   GetCurrentProcess(),
					   reinterpret_cast<LPCVOID>(reinterpret_cast<uintptr_t>(source) + offset),
					   dest.data(), dest.size(), &copied) &&
				   copied == dest.size();
		}
#endif
		std::memcpy(dest.data(), static_cast<const uint8_t *>(source) + offset, dest.size());
		return true;
	}
#if defined(_WIN32)
	bool native = false;
#endif

	std::optional<uint64_t> locate(std::span<const Section> sections, uint32_t rva,
								   uint32_t length) const {
		for (auto s : sections) {
			if (rva < s.rva) {
				continue;
			}
			const uint32_t delta = rva - s.rva;
			if (delta >= s.mapped || length > s.mapped - delta) {
				continue;
			}
			if (layout == PeLayout::Loaded) {
				return rva;
			}
			if (!s.raw || delta >= s.stored || length > s.stored - delta) {
				return {};
			}
			return uint64_t{s.raw} + delta;
		}
		return {};
	}

	bool identify(PeImage &image, std::span<const Section> sections, uint32_t rva,
				  uint32_t size) const {
		constexpr uint32_t entry_size = 28;
		if (!size && !rva) {
			return true;
		}
		if (!size || size % entry_size || size / entry_size > 128) {
			return false;
		}
		const auto table = locate(sections, rva, size);
		if (!table) {
			return false;
		}
		for (uint32_t i = 0; i < size; i += entry_size) {
			std::array<uint8_t, entry_size> entry;
			if (!copy(*table + i, entry)) {
				return false;
			}
			if (le32(entry, 12) != 2) {
				continue;
			}
			const uint32_t length = le32(entry, 16);
			const auto offset = locate(sections, le32(entry, 20), length);
			// RSDS, GUID and age are followed by a NUL-terminated path, often empty.
			std::array<uint8_t, 24> cv;
			std::array<uint8_t, 1> end;
			if (length <= cv.size() || !offset ||
				(layout == PeLayout::File && le32(entry, 24) != *offset) || !copy(*offset, cv)) {
				return false;
			}
			if (le32(cv, 0) != 0x53445352 || !copy(*offset + length - 1, end) || end[0] != 0) {
				return false;
			}
			const auto guid = Bytes(cv).subspan<4, 16>();
			if (std::all_of(guid.begin(), guid.end(), [](uint8_t b) { return b == 0; })) {
				return false;
			}
			const auto id = format_windows_guid(guid);
			if (!image.debug_id.empty() && image.debug_id != id) {
				return false;
			}
			image.debug_id = id;
			image.age = le32(cv, 20);
		}
		return true;
	}

	std::optional<PeImage> parse() const {
		std::array<uint8_t, 64> dos;
		if (!copy(0, dos) || le16(dos, 0) != 0x5a4d) {
			return {};
		}
		const uint64_t nt = le32(dos, 60);
		std::array<uint8_t, 24> header;
		if (nt < dos.size() || !copy(nt, header) || le32(header, 0) != 0x4550 ||
			le16(header, 4) != 0x8664) {
			return {};
		}
		const auto count = le16(header, 6);
		const auto size = le16(header, 20);
		std::array<uint8_t, 240> optional;
		if (!count || count > 96 || size < 112 || size > optional.size() ||
			!copy(nt + header.size(), std::span(optional).first(size)) ||
			le16(optional, 0) != 0x20b) {
			return {};
		}
		const auto directories = le32(optional, 108);
		const auto headers = le32(optional, 60);
		const uint64_t table = nt + header.size() + size;
		PeImage image;
		image.size = le32(optional, 56);
		if (directories > (size - 112) / 8 || table + 40 * count > headers || headers > limit ||
			headers >= image.size || image.size > 0x80000000U) {
			return {};
		}
		if (layout == PeLayout::Loaded) {
			if (image.size != limit) {
				return {};
			}
		} else {
			image.preferred_base = le32(optional, 24) | (uint64_t{le32(optional, 28)} << 32);
			if (image.preferred_base > UINT64_MAX - image.size) {
				return {};
			}
		}
		std::vector<Section> sections;
		sections.reserve(count);
		for (uint32_t i = 0; i < count; ++i) {
			std::array<uint8_t, 40> section;
			if (!copy(table + i * 40, section)) {
				return {};
			}
			Section s{le32(section, 12), le32(section, 8), le32(section, 20), le32(section, 16)};
			if (!s.mapped) {
				s.mapped = s.stored;
			}
			if (!s.mapped) {
				continue;
			}
			if (s.rva < headers || s.rva >= image.size || s.mapped > image.size - s.rva) {
				return {};
			}
			const bool file = layout == PeLayout::File;
			// objcopy --only-keep-debug retains virtual ranges with no backing bytes.
			if (file && s.raw && (s.raw < headers || uint64_t{s.raw} + s.stored > limit)) {
				return {};
			}
			for (const auto &prev : sections) {
				if (s.rva < prev.rva + prev.mapped && prev.rva < s.rva + s.mapped) {
					return {};
				}
				if (file && s.raw && prev.raw && s.stored && prev.stored &&
					s.raw < uint64_t{prev.raw} + prev.stored &&
					prev.raw < uint64_t{s.raw} + s.stored) {
					return {};
				}
			}
			sections.push_back(s);
			if (le32(section, 36) & 0x20000000U) {
				image.executable_rvas.push_back({s.rva, s.rva + s.mapped});
			}
		}
		if (directories > 6 &&
			!identify(image, sections, le32(optional, 160), le32(optional, 164))) {
			return {};
		}
		return image;
	}
};
} // namespace

std::optional<PeImage> read_pe_image(std::span<const uint8_t> bytes, PeLayout layout) {
	return Reader{bytes.size(), layout, bytes.data()}.parse();
}

bool PeSnapshot::add(PeImage image, uint64_t base, std::string_view path) {
	if (!base || !image.size || base > UINT64_MAX - image.size) {
		return false;
	}
	path.remove_prefix(path.find_last_of("/\\") + 1);
	if (path.empty() || path.find('\0') != path.npos || path.find(':') != path.npos) {
		return false;
	}
	for (const auto &mapped : modules_) {
		if (base == mapped.base) {
			return path == mapped.name && image == mapped.image;
		}
		if (base < mapped.base + mapped.image.size && mapped.base < base + image.size) {
			return false;
		}
	}
	if (modules_.size() >= kDefaultMaxDebugImages) {
		return false;
	}
	if (!image.debug_id.empty()) {
		core::DebugImageRecord record{};
		record.type = "pe";
		record.code_file = path;
		record.debug_id = image.debug_id;
		record.image_address = base;
		record.image_size = image.size;
		images.push_back(std::move(record));
	}
	modules_.push_back({base, std::string(path), std::move(image)});
	return true;
}

PeSnapshot PeSnapshot::resident_subset(uint64_t main_base, uint64_t pinned_base) const {
	PeSnapshot subset;
	subset.generation = generation;
	for (const auto &module : modules_) {
		if (module.base == main_base || module.base == pinned_base) {
			(void)subset.add(module.image, module.base, module.name);
		}
	}
	return subset;
}

bool PeSnapshot::executable(uint64_t pc) const noexcept {
	for (const auto &module : modules_) {
		if (pc < module.base || pc - module.base >= module.image.size) {
			continue;
		}
		for (const auto &range : module.image.executable_rvas) {
			if (pc - module.base >= range.begin && pc - module.base < range.end) {
				return true;
			}
		}
		return false;
	}
	return false;
}

static_assert(std::atomic<uint32_t>::is_always_lock_free &&
			  std::atomic<uint64_t>::is_always_lock_free &&
			  std::atomic<void *>::is_always_lock_free);

PeSnapshotStore::Lease::Lease(Lease &&other) noexcept
	: store_(other.store_), slot_(std::exchange(other.slot_, nullptr)) {}
PeSnapshotStore::Lease &PeSnapshotStore::Lease::operator=(Lease &&other) noexcept {
	if (this != &other) {
		if (slot_) {
			slot_->readers.fetch_sub(1);
		}
		store_ = other.store_;
		slot_ = std::exchange(other.slot_, nullptr);
	}
	return *this;
}

PeSnapshotStore::Lease::~Lease() {
	if (slot_) {
		slot_->readers.fetch_sub(1);
	}
}

bool PeSnapshotStore::Lease::current() const noexcept {
	return slot_ && slot_->value.generation == store_->revision();
}

PeSnapshotStore::Lease PeSnapshotStore::acquire() noexcept {
	auto *slot = active_.load();
	if (!slot) {
		return {};
	}
	auto count = slot->readers.load();
	if (count >= UINT32_MAX - 1 || !slot->readers.compare_exchange_strong(count, count + 1)) {
		return {};
	}
	Lease lease(this, slot);
	if (slot != active_.load() || !lease.current()) {
		return {};
	}
	return lease;
}

bool PeSnapshotStore::publish(PeSnapshot next, uint64_t expected) {
	std::lock_guard lock(writer_);
	if (expected != revision()) {
		return false;
	}
	next.generation = expected;
	for (auto &slot : slots_) {
		// A reader may have sampled active_ and been preempted before claiming its lease.
		// Reserve exclusively before writing and require that reader to recheck publication.
		uint32_t empty = 0;
		if (active_.load() == &slot || !slot.readers.compare_exchange_strong(empty, UINT32_MAX)) {
			continue;
		}
		slot.value = std::move(next);
		slot.readers.store(0);
		active_.store(&slot);
		return revision() == expected;
	}
	return false;
}

#if defined(_WIN32)
namespace {
// The callback only invalidates a generation. No calls into other DLLs are allowed.
// https://learn.microsoft.com/windows/win32/devnotes/ldrdllnotification
using Notification = void(CALLBACK *)(ULONG, const void *, void *);
using Register = LONG(NTAPI *)(ULONG, Notification, void *, void **);
using Unregister = LONG(NTAPI *)(void *);
PeSnapshotStore store;
std::atomic<bool> running{false};
std::atomic<uint64_t> failures{0};
std::thread worker;
void *cookie = nullptr;
Unregister unregister_callback = nullptr;
std::mutex scan_mutex;

void CALLBACK mapping_changed(ULONG, const void *, void *) noexcept {
	store.invalidate();
}

template <class T> T resolve(const char *name) {
	auto proc = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name);
	static_assert(sizeof(proc) == sizeof(T));
	T result;
	std::memcpy(&result, &proc, sizeof(result));
	return result;
}

bool scan_modules() {
	std::lock_guard guard(scan_mutex);
	if (!running.load()) {
		return false;
	}
	auto current = store.acquire();
	if (current) {
		return true;
	}
	const auto revision = store.revision();
	const auto process = GetCurrentProcess();
	std::array<HMODULE, kDefaultMaxDebugImages> handles;
	DWORD bytes = 0;
	if (!K32EnumProcessModules(process, handles.data(), sizeof(handles), &bytes) || !bytes ||
		bytes > sizeof(handles) || bytes % sizeof(HMODULE)) {
		return false;
	}
	std::vector<wchar_t> path(32768);
	PeSnapshot next;
	for (size_t i = 0; i < bytes / sizeof(HMODULE); ++i) {
		const auto module = handles[i];
		MODULEINFO info{};
		if (!K32GetModuleInformation(process, module, &info, sizeof(info)) ||
			info.lpBaseOfDll != module) {
			return false;
		}
		const DWORD count =
			GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
		if (!count || count >= path.size()) {
			return false;
		}
		std::wstring_view name(path.data(), count);
		name.remove_prefix(name.find_last_of(L"/\\") + 1);
		char utf8[1024];
		const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(),
											   static_cast<int>(name.size()), utf8, sizeof(utf8),
											   nullptr, nullptr);
		if (!length) {
			continue;
		}
		auto image = Reader{info.SizeOfImage, PeLayout::Loaded, module, true}.parse();
		if (!image) {
			continue;
		}
		if (!next.add(std::move(*image), reinterpret_cast<uintptr_t>(module),
					  std::string_view(utf8, length))) {
			return false;
		}
	}
	return running.load() && store.publish(std::move(next), revision);
}
} // namespace

PeSnapshotStore::Lease acquire_pe_images() noexcept {
	if (!running.load()) {
		return {};
	}
	return store.acquire();
}

uint64_t pe_image_refresh_failures() noexcept {
	return failures.load();
}

bool refresh_pe_images() noexcept {
	try {
		if (scan_modules()) {
			return true;
		}
	} catch (...) {
	}
	failures.fetch_add(1);
	return false;
}

void stop_pe_image_monitor() noexcept {
	running.store(false);
	store.invalidate();
	if (worker.joinable()) {
		worker.join();
	}
	std::lock_guard guard(scan_mutex);
	if (cookie) {
		if (unregister_callback(cookie) < 0) {
			// Keep the callback's code mapped if Windows could not unregister it.
			HMODULE self = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
								   GET_MODULE_HANDLE_EX_FLAG_PIN,
							   reinterpret_cast<LPCWSTR>(&store), &self);
			failures.fetch_add(1);
			return;
		}
		cookie = nullptr;
	}
}

bool start_pe_image_monitor() noexcept {
	if (running.load()) {
		return refresh_pe_images();
	}
	if (cookie) {
		return false;
	}
	auto subscribe = resolve<Register>("LdrRegisterDllNotification");
	unregister_callback = resolve<Unregister>("LdrUnregisterDllNotification");
	if (!subscribe || !unregister_callback || subscribe(0, mapping_changed, nullptr, &cookie) < 0) {
		return false;
	}
	store.invalidate();
	running.store(true);
	try {
		// A loader notification during a scan invalidates it. Bound retries at startup.
		for (int attempt = 0; attempt < 3; ++attempt) {
			if (!refresh_pe_images()) {
				continue;
			}
			worker = std::thread([] {
				while (running.load()) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
					if (running.load() && !store.acquire()) {
						(void)refresh_pe_images();
					}
				}
			});
			return true;
		}
	} catch (...) {
	}
	stop_pe_image_monitor();
	return false;
}
#endif
} // namespace observe::platform
