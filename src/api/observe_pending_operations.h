// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace observe::api {

/// Classifies pending asynchronous operations so flush floods cannot starve shutdown handles.
enum class PendingOperationKind : uint8_t {
	Flush = 0U,
	Shutdown = 1U,
};

/// Thread-safe, bounded registry of in-flight asynchronous operation handles.
/// Never silently evicts active handles; prunes finalized handles before rejecting new work
/// and tracks flush and shutdown capacities independently.
template <typename Handle, typename IsFinalized> class PendingOperationTable {
public:
	static constexpr std::size_t kDefaultMaxPendingFlushOperations = 4096U;
	static constexpr std::size_t kDefaultMaxPendingShutdownOperations = 4096U;

	/// RAII slot reservation preventing concurrent callers from exceeding table capacity
	/// without holding the internal mutex across runtime hub calls.
	class SlotReservation {
	public:
		SlotReservation() = default;
		SlotReservation(PendingOperationTable *table, PendingOperationKind kind) noexcept
			: table_(table), kind_(kind) {}

		~SlotReservation() {
			release();
		}

		SlotReservation(const SlotReservation &) = delete;
		SlotReservation &operator=(const SlotReservation &) = delete;

		SlotReservation(SlotReservation &&other) noexcept
			: table_(std::exchange(other.table_, nullptr)), kind_(other.kind_) {}

		SlotReservation &operator=(SlotReservation &&other) noexcept {
			if (this != &other) {
				release();
				table_ = std::exchange(other.table_, nullptr);
				kind_ = other.kind_;
			}
			return *this;
		}

		/// Returns true if a capacity slot was acquired for the requested operation kind.
		[[nodiscard]] bool acquired() const noexcept {
			return table_ != nullptr;
		}

		/// Releases an unconsumed reservation back to the owning table.
		void release() noexcept {
			if (table_ != nullptr) {
				table_->release_reservation(kind_);
				table_ = nullptr;
			}
		}

	private:
		friend class PendingOperationTable;
		PendingOperationTable *table_ = nullptr;
		PendingOperationKind kind_ = PendingOperationKind::Flush;
	};

	explicit PendingOperationTable(
		std::size_t max_flush_operations = kDefaultMaxPendingFlushOperations,
		std::size_t max_shutdown_operations = kDefaultMaxPendingShutdownOperations,
		IsFinalized is_finalized = IsFinalized{})
		: max_flush_operations_(max_flush_operations),
		  max_shutdown_operations_(max_shutdown_operations),
		  is_finalized_(std::move(is_finalized)) {}

	/// Prunes already-finalized entries and reserves a slot for `kind` if capacity remains.
	[[nodiscard]] SlotReservation try_reserve(PendingOperationKind kind) {
		std::vector<Handle> pruned;
		SlotReservation reservation;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			prune_finalized_locked(pruned);
			if (kind == PendingOperationKind::Flush) {
				if (active_flush_count_ + reserved_flush_count_ < max_flush_operations_) {
					++reserved_flush_count_;
					reservation = SlotReservation(this, kind);
				}
			} else {
				if (active_shutdown_count_ + reserved_shutdown_count_ < max_shutdown_operations_) {
					++reserved_shutdown_count_;
					reservation = SlotReservation(this, kind);
				}
			}
		}
		return reservation;
	}

	/// Consumes `reservation` and inserts `handle` keyed by `operation_id` and
	/// `runtime_generation`.
	bool register_operation(uint64_t operation_id, uint64_t runtime_generation,
							PendingOperationKind kind, Handle handle,
							SlotReservation &reservation) {
		if (operation_id == 0U || !reservation.acquired() || reservation.table_ != this ||
			reservation.kind_ != kind) {
			return false;
		}
		std::optional<Handle> replaced;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			decrement_reserved_locked(kind);
			reservation.table_ = nullptr;

			auto existing = entries_.find(operation_id);
			if (existing != entries_.end()) {
				decrement_active_locked(existing->second.kind);
				replaced = std::move(existing->second.handle);
				existing->second.runtime_generation = runtime_generation;
				existing->second.kind = kind;
				existing->second.handle = std::move(handle);
				increment_active_locked(kind);
			} else {
				entries_.emplace(operation_id, Entry{
												   .runtime_generation = runtime_generation,
												   .kind = kind,
												   .handle = std::move(handle),
											   });
				increment_active_locked(kind);
			}
		}
		return true;
	}

	/// Removes and returns the handle for `operation_id` only if its stored generation matches
	/// `expected_generation`.
	[[nodiscard]] std::optional<Handle> take(uint64_t operation_id, uint64_t expected_generation) {
		std::optional<Handle> found;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			auto it = entries_.find(operation_id);
			if (it != entries_.end() && it->second.runtime_generation == expected_generation) {
				decrement_active_locked(it->second.kind);
				found = std::move(it->second.handle);
				entries_.erase(it);
			}
		}
		return found;
	}

	/// Removes `operation_id` if present and destroys the handle outside the internal mutex.
	void unregister(uint64_t operation_id) {
		std::optional<Handle> removed;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			auto it = entries_.find(operation_id);
			if (it != entries_.end()) {
				decrement_active_locked(it->second.kind);
				removed = std::move(it->second.handle);
				entries_.erase(it);
			}
		}
	}

	/// Clears all stored handles (used only during singleton teardown) outside the internal mutex.
	void clear() {
		std::unordered_map<uint64_t, Entry> discarded;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			discarded.swap(entries_);
			active_flush_count_ = 0U;
			active_shutdown_count_ = 0U;
		}
	}

	/// Returns total number of stored pending entries across flush and shutdown operations.
	[[nodiscard]] std::size_t size() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return entries_.size();
	}

	/// Returns number of active pending flush entries.
	[[nodiscard]] std::size_t active_flush_count() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return active_flush_count_;
	}

	/// Returns number of active pending shutdown entries.
	[[nodiscard]] std::size_t active_shutdown_count() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return active_shutdown_count_;
	}

private:
	struct Entry {
		uint64_t runtime_generation = 0U;
		PendingOperationKind kind = PendingOperationKind::Flush;
		Handle handle;
	};

	void increment_active_locked(PendingOperationKind kind) noexcept {
		if (kind == PendingOperationKind::Flush) {
			++active_flush_count_;
		} else {
			++active_shutdown_count_;
		}
	}

	void decrement_active_locked(PendingOperationKind kind) noexcept {
		if (kind == PendingOperationKind::Flush) {
			if (active_flush_count_ > 0U) {
				--active_flush_count_;
			}
		} else {
			if (active_shutdown_count_ > 0U) {
				--active_shutdown_count_;
			}
		}
	}

	void decrement_reserved_locked(PendingOperationKind kind) noexcept {
		if (kind == PendingOperationKind::Flush) {
			if (reserved_flush_count_ > 0U) {
				--reserved_flush_count_;
			}
		} else {
			if (reserved_shutdown_count_ > 0U) {
				--reserved_shutdown_count_;
			}
		}
	}

	void release_reservation(PendingOperationKind kind) noexcept {
		std::lock_guard<std::mutex> lock(mutex_);
		decrement_reserved_locked(kind);
	}

	void prune_finalized_locked(std::vector<Handle> &pruned) {
		for (auto it = entries_.begin(); it != entries_.end();) {
			if (is_finalized_(it->second.handle)) {
				decrement_active_locked(it->second.kind);
				pruned.push_back(std::move(it->second.handle));
				it = entries_.erase(it);
			} else {
				++it;
			}
		}
	}

	std::size_t max_flush_operations_ = kDefaultMaxPendingFlushOperations;
	std::size_t max_shutdown_operations_ = kDefaultMaxPendingShutdownOperations;
	IsFinalized is_finalized_;

	mutable std::mutex mutex_;
	std::unordered_map<uint64_t, Entry> entries_;
	std::size_t active_flush_count_ = 0U;
	std::size_t active_shutdown_count_ = 0U;
	std::size_t reserved_flush_count_ = 0U;
	std::size_t reserved_shutdown_count_ = 0U;
};

} // namespace observe::api
