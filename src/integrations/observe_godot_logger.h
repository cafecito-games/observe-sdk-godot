// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_logger_throttle.h"

#include <godot_cpp/classes/logger.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/script_backtrace.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include <atomic>
#include <cstdint>

namespace observe::integrations {

// Internal Godot Logger subclass wired to ObserveRuntimeHub via OS::add_logger / OS::remove_logger.
// Registered with GDREGISTER_INTERNAL_CLASS so it does not pollute public Godot documentation.
class ObserveGodotLogger final : public godot::Logger {
	GDCLASS(ObserveGodotLogger, godot::Logger)

public:
	ObserveGodotLogger() = default;
	~ObserveGodotLogger() override = default;

	void configure(const core::ObserveConfig &config) noexcept;
	void set_active(bool active) noexcept;
	[[nodiscard]] bool is_active() const noexcept;

	void _log_error(
		const godot::String &p_function, const godot::String &p_file, int32_t p_line,
		const godot::String &p_code, const godot::String &p_rationale, bool p_editor_notify,
		int32_t p_error_type,
		const godot::TypedArray<godot::Ref<godot::ScriptBacktrace>> &p_script_backtraces) override;

	void _log_message(const godot::String &p_message, bool p_error) override;

protected:
	static void _bind_methods();

private:
	std::atomic<bool> active_{false};
	core::LoggerThrottle throttle_;
};

// Registers ObserveGodotLogger as an internal Godot class and hooks ObserveRuntimeHub lifecycle
// transitions so the logger is attached when initialized with logger_enabled and detached cleanly
// on shutdown or module uninitialization.
void register_godot_logger_integration() noexcept;
void unregister_godot_logger_integration() noexcept;

} // namespace observe::integrations
