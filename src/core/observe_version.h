// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <string_view>

namespace observe::core {

/// Canonical Observe SDK identifier string.
inline constexpr std::string_view kSdkName = "observe-godot";
/// Current Observe SDK semantic version string.
#ifdef OBSERVE_RELEASE_VERSION
inline constexpr std::string_view kSdkVersion = OBSERVE_RELEASE_VERSION;
#else
inline constexpr std::string_view kSdkVersion = "0.1.0-dev";
#endif

/// Returns the canonical Observe SDK name (`kSdkName`).
[[nodiscard]] std::string_view get_sdk_name() noexcept;
/// Returns the Observe SDK semantic version string (`kSdkVersion`).
[[nodiscard]] std::string_view get_sdk_version() noexcept;

/// Minimal RAII runtime guard tracking core module initialization state.
class CoreRuntime {
public:
	CoreRuntime() noexcept = default;
	~CoreRuntime() noexcept;

	CoreRuntime(const CoreRuntime &) = delete;
	CoreRuntime &operator=(const CoreRuntime &) = delete;
	CoreRuntime(CoreRuntime &&) = delete;
	CoreRuntime &operator=(CoreRuntime &&) = delete;

	/// Marks the core runtime initialized; returns false if already initialized.
	[[nodiscard]] bool initialize() noexcept;
	/// Marks the core runtime shut down (idempotent).
	void shutdown() noexcept;
	/// Returns true while the core runtime is initialized.
	[[nodiscard]] bool is_initialized() const noexcept;

private:
	bool initialized_ = false;
};

} // namespace observe::core
