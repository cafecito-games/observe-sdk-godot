// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "platform/observe_debug_images.h"

#include <array>
#include <atomic>
#include <mutex>

namespace observe::platform {

enum class PeLayout { File, Loaded };
struct PeRange {
	uint64_t begin;
	uint64_t end;
	bool operator==(const PeRange &) const = default;
};
struct PeImage {
	uint32_t size = 0;
	uint64_t preferred_base = 0; // Only meaningful on disk.
	std::string debug_id;
	uint32_t age = 0;
	std::vector<PeRange> executable_rvas;
	bool operator==(const PeImage &) const = default;
};

// Healthy threads only. Copies checked PE32+ metadata without retaining the bytes.
// An image without a usable RSDS may still supply executable ranges.
[[nodiscard]] std::optional<PeImage> read_pe_image(std::span<const uint8_t> bytes, PeLayout layout);

struct PeSnapshot {
	uint64_t generation = 0;
	std::vector<core::DebugImageRecord> images;

	// Only the healthy producer may add modules. Reject overlapping or conflicting mappings.
	[[nodiscard]] bool add(PeImage image, uint64_t base, std::string_view path);
	// Healthy publisher only. Retain just process-lifetime mappings for intervals where
	// loader notifications have invalidated the full generation.
	[[nodiscard]] PeSnapshot resident_subset(uint64_t main_base, uint64_t pinned_base) const;
	[[nodiscard]] bool executable(uint64_t pc) const noexcept;

private:
	struct Mapping {
		uint64_t base;
		std::string name;
		PeImage image;
	};
	std::vector<Mapping> modules_;
};

// One active generation plus two for readers spanning an unload or refresh.
// The store must outlive every lease. Only publishers allocate and reclaim storage.
class PeSnapshotStore {
	struct Slot {
		std::atomic<uint32_t> readers{0};
		PeSnapshot value;
	};

public:
	class Lease {
	public:
		Lease() noexcept = default;
		Lease(const Lease &) = delete;
		Lease &operator=(const Lease &) = delete;
		Lease(Lease &&other) noexcept;
		Lease &operator=(Lease &&other) noexcept;
		~Lease();
		explicit operator bool() const noexcept {
			return slot_ != nullptr;
		}
		const PeSnapshot *operator->() const noexcept {
			return &slot_->value;
		}
		// Recheck after walking. Old data stays readable but cannot identify a new mapping.
		[[nodiscard]] bool current() const noexcept;

	private:
		friend class PeSnapshotStore;
		Lease(const PeSnapshotStore *store, Slot *slot) noexcept : store_(store), slot_(slot) {}
		const PeSnapshotStore *store_ = nullptr;
		Slot *slot_ = nullptr;
	};

	// Fatal thread safe. One bounded attempt, no mutex, allocation or reclamation.
	[[nodiscard]] Lease acquire() noexcept;

	// Healthy startup only. A successful refresh can be invalidated before we acquire it.
	// Include acquisition in the same three-attempt budget and hand the lease to the owner.
	template <typename Refresh> [[nodiscard]] Lease acquire_initial(Refresh refresh) {
		for (int attempt = 0; attempt < 3; ++attempt) {
			if (refresh()) {
				if (auto lease = acquire()) {
					return lease;
				}
			}
		}
		return {};
	}

	// Called from the loader notification. Never enumerate or enter the SDK there.
	void invalidate() noexcept {
		revision_.fetch_add(1);
	}
	[[nodiscard]] uint64_t revision() const noexcept {
		return revision_.load();
	}
	// Healthy thread only. Failure means a stale scan or all spare slots still leased.
	[[nodiscard]] bool publish(PeSnapshot next, uint64_t revision);

private:
	std::atomic<uint64_t> revision_{1};
	std::atomic<Slot *> active_{nullptr};
	std::array<Slot, 3> slots_;
	std::mutex writer_;
};

#if defined(_WIN32)
// Install and remove on the healthy extension lifecycle thread, outside DllMain.
// A failed start leaves capture unavailable. Stop after disarming the fatal handler.
// The initial lease keeps data alive across worker startup. Only the process-lifetime
// subset may be retained if the full generation changes before the caller resumes.
[[nodiscard]] PeSnapshotStore::Lease start_pe_image_monitor() noexcept;
void stop_pe_image_monitor() noexcept;
[[nodiscard]] PeSnapshotStore::Lease acquire_pe_images() noexcept;
[[nodiscard]] bool refresh_pe_images() noexcept;
[[nodiscard]] uint64_t pe_image_refresh_failures() noexcept;
#endif
} // namespace observe::platform
