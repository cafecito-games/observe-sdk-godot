// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include <string_view>

namespace observe::core {

inline constexpr std::string_view kSdkName = "observe-godot";
inline constexpr std::string_view kSdkVersion = "0.1.0-dev";

[[nodiscard]] std::string_view get_sdk_name() noexcept;
[[nodiscard]] std::string_view get_sdk_version() noexcept;

class CoreRuntime {
public:
	CoreRuntime() noexcept = default;
	~CoreRuntime() noexcept;

	CoreRuntime(const CoreRuntime &) = delete;
	CoreRuntime &operator=(const CoreRuntime &) = delete;
	CoreRuntime(CoreRuntime &&) = delete;
	CoreRuntime &operator=(CoreRuntime &&) = delete;

	[[nodiscard]] bool initialize() noexcept;
	void shutdown() noexcept;
	[[nodiscard]] bool is_initialized() const noexcept;

private:
	bool initialized_ = false;
};

} // namespace observe::core
