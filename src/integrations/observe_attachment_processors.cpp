// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_attachment_processors.h"

#include "api/observe_runtime_hub.h"
#include "core/observe_attachment_policy.h"

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/main_loop.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/char_string.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace observe::integrations {

namespace {

constexpr float kDefaultScreenshotJpegQuality = 0.75f;

struct ProcessorState {
	std::atomic<bool> registered{false};
	std::atomic<bool> active{false};
	std::mutex mutex;
	std::optional<uint64_t> last_captured_frame;
	BeforeCaptureScreenshotHook before_capture_screenshot;
};

ProcessorState &processor_state() noexcept {
	static ProcessorState state;
	return state;
}

[[nodiscard]] std::string godot_to_std_string(const godot::String &value) {
	const godot::CharString utf8 = value.utf8();
	const char *data = utf8.get_data();
	const int64_t length = utf8.length();
	if (data == nullptr || length <= 0) {
		return {};
	}
	return std::string(data, static_cast<std::size_t>(length));
}

[[nodiscard]] godot::String std_to_godot_string(std::string_view value) {
	if (value.empty()) {
		return godot::String();
	}
	return godot::String::utf8(value.data(), static_cast<int64_t>(value.size()));
}

[[nodiscard]] bool has_raw_parent_traversal(std::string_view raw_path) noexcept {
	std::size_t segment_start = 0U;
	while (segment_start <= raw_path.size()) {
		std::size_t sep = raw_path.find_first_of("/\\", segment_start);
		const std::string_view segment = (sep == std::string_view::npos)
											 ? raw_path.substr(segment_start)
											 : raw_path.substr(segment_start, sep - segment_start);
		if (segment == "..") {
			return true;
		}
		if (sep == std::string_view::npos) {
			break;
		}
		segment_start = sep + 1U;
	}
	return false;
}

[[nodiscard]] bool is_running_on_main_thread() noexcept {
	try {
		godot::OS *os = godot::OS::get_singleton();
		if (os == nullptr) {
			return false;
		}
		return os->get_thread_caller_id() == os->get_main_thread_id();
	} catch (...) {
		return false;
	}
}

[[nodiscard]] bool is_headless_runtime() noexcept {
	try {
		godot::DisplayServer *display = godot::DisplayServer::get_singleton();
		if (display == nullptr || display->get_name() == godot::String("headless")) {
			return true;
		}
		godot::OS *os = godot::OS::get_singleton();
		if (os != nullptr && os->has_feature(godot::String("headless"))) {
			return true;
		}
		return false;
	} catch (...) {
		return true;
	}
}

[[nodiscard]] godot::Window *get_root_window_on_main_thread() noexcept {
	try {
		godot::Engine *engine = godot::Engine::get_singleton();
		if (engine == nullptr) {
			return nullptr;
		}
		godot::MainLoop *main_loop = engine->get_main_loop();
		if (main_loop == nullptr) {
			return nullptr;
		}
		godot::SceneTree *tree = godot::Object::cast_to<godot::SceneTree>(main_loop);
		if (tree == nullptr) {
			return nullptr;
		}
		return tree->get_root();
	} catch (...) {
		return nullptr;
	}
}

void attach_recent_log(core::EventRecord &event, const core::ObserveConfig &config) {
	if (!config.attach_log || event.is_crash || core::has_attachment_named(event, "godot.log")) {
		return;
	}

	godot::ProjectSettings *project_settings = godot::ProjectSettings::get_singleton();
	if (project_settings == nullptr) {
		return;
	}

	const godot::Variant raw_setting = project_settings->get_setting(
		godot::String("debug/file_logging/log_path"), godot::String("user://logs/godot.log"));
	if (raw_setting.get_type() != godot::Variant::STRING) {
		return;
	}

	const godot::String raw_log_path_gd = raw_setting;
	const std::string raw_log_path = godot_to_std_string(raw_log_path_gd);
	if (raw_log_path.empty()) {
		return;
	}

	if (has_raw_parent_traversal(raw_log_path)) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Rejected recent log attachment: configured log path contains parent traversal.");
		api::ObserveRuntimeHub::instance().record_drop(core::DiscardReason::InvalidRecord,
													   core::TelemetryCategory::Attachment, 1U);
		return;
	}

	const std::string resolved_log_path =
		godot_to_std_string(project_settings->globalize_path(raw_log_path_gd));
	if (resolved_log_path.empty()) {
		return;
	}

	const std::filesystem::path candidate_path(resolved_log_path);
	std::error_code status_ec;
	const std::filesystem::file_status entry_status =
		std::filesystem::symlink_status(candidate_path, status_ec);
	if (status_ec == std::errc::no_such_file_or_directory ||
		(!status_ec && entry_status.type() == std::filesystem::file_type::not_found)) {
		if (config.debug) {
			api::ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Debug,
				"Skipped recent log attachment because log file does not exist.");
		}
		return;
	}

	std::vector<std::filesystem::path> approved_roots;
	if (godot::OS *os = godot::OS::get_singleton(); os != nullptr) {
		const std::string user_data_dir = godot_to_std_string(os->get_user_data_dir());
		if (!user_data_dir.empty()) {
			approved_roots.emplace_back(user_data_dir);
		}
	}
	for (const std::string &configured_root : config.allowed_attachment_roots) {
		if (configured_root.empty()) {
			continue;
		}
		if (configured_root.starts_with("res://") || configured_root.starts_with("user://")) {
			const std::string globalized = godot_to_std_string(
				project_settings->globalize_path(std_to_godot_string(configured_root)));
			if (!globalized.empty()) {
				approved_roots.emplace_back(globalized);
			}
		} else {
			approved_roots.emplace_back(configured_root);
		}
	}

	const std::size_t max_log_bytes =
		std::min<std::size_t>(config.max_attachment_bytes, core::kDefaultRecentLogMaxBytes);
	core::RecentLogReadResult read_result = core::read_bounded_recent_log(
		candidate_path, approved_roots, max_log_bytes, config.send_default_pii);
	if (!read_result.ok()) {
		api::ObserveRuntimeHub::instance().record_diagnostic(core::SeverityLevel::Warning,
															 "Skipped recent log attachment: " +
																 read_result.status.message);
		const core::DiscardReason reason =
			(read_result.status.code == core::ErrorCode::SizeLimitExceeded)
				? core::DiscardReason::SizeLimit
				: core::DiscardReason::InvalidRecord;
		api::ObserveRuntimeHub::instance().record_drop(reason, core::TelemetryCategory::Attachment,
													   1U);
		return;
	}

	event.attachments.push_back(std::move(read_result.attachment));
}

[[nodiscard]] core::SceneTreeNodeDescriptor
collect_godot_scene_tree(godot::Node *root, uint32_t max_nodes, uint32_t max_depth) {
	struct FlatNode {
		core::SceneTreeNodeDescriptor descriptor;
		std::vector<std::size_t> child_indices;
	};
	struct WalkFrame {
		godot::Node *node = nullptr;
		std::size_t parent_index = 0U;
		bool has_parent = false;
		uint32_t depth = 1U;
	};

	// Walk one node and one depth level beyond configured caps so SceneTreeSnapshotBuilder
	// can detect truncation accurately without traversing unbounded trees.
	const std::size_t walk_node_cap = (max_nodes < std::numeric_limits<uint32_t>::max())
										  ? static_cast<std::size_t>(max_nodes) + 1U
										  : static_cast<std::size_t>(max_nodes);
	const uint32_t walk_depth_cap =
		(max_depth < std::numeric_limits<uint32_t>::max()) ? (max_depth + 1U) : max_depth;

	std::vector<FlatNode> arena;
	arena.reserve(std::min<std::size_t>(walk_node_cap, 256U));

	std::vector<WalkFrame> stack;
	stack.push_back(WalkFrame{root, 0U, false, 1U});

	while (!stack.empty() && arena.size() < walk_node_cap) {
		const WalkFrame frame = stack.back();
		stack.pop_back();
		if (frame.node == nullptr) {
			continue;
		}

		FlatNode flat;
		flat.descriptor.name = godot_to_std_string(godot::String(frame.node->get_name()));
		flat.descriptor.class_name = godot_to_std_string(frame.node->get_class());
		flat.descriptor.scene_file_path = godot_to_std_string(frame.node->get_scene_file_path());

		const godot::Variant script_variant = frame.node->get_script();
		if (script_variant.get_type() == godot::Variant::OBJECT) {
			godot::Object *script_object = script_variant;
			if (auto *script = godot::Object::cast_to<godot::Script>(script_object);
				script != nullptr) {
				flat.descriptor.script_path = godot_to_std_string(script->get_path());
			}
		}

		const std::size_t current_index = arena.size();
		arena.push_back(std::move(flat));
		if (frame.has_parent) {
			arena[frame.parent_index].child_indices.push_back(current_index);
		}

		if (frame.depth < walk_depth_cap) {
			const int32_t child_count = frame.node->get_child_count(false);
			for (int32_t idx = child_count - 1; idx >= 0; --idx) {
				godot::Node *child = frame.node->get_child(idx, false);
				if (child != nullptr) {
					stack.push_back(WalkFrame{child, current_index, true, frame.depth + 1U});
				}
			}
		}
	}

	if (arena.empty()) {
		return core::SceneTreeNodeDescriptor{};
	}

	// Pre-order DFS guarantees every child index is strictly greater than its parent index,
	// so assembling in reverse order moves completed subtrees in O(N) without recursion.
	for (std::size_t idx = arena.size(); idx-- > 0U;) {
		FlatNode &parent = arena[idx];
		parent.descriptor.children.reserve(parent.child_indices.size());
		for (const std::size_t child_idx : parent.child_indices) {
			parent.descriptor.children.push_back(std::move(arena[child_idx].descriptor));
		}
		parent.child_indices.clear();
	}

	return std::move(arena[0].descriptor);
}

void attach_scene_tree_snapshot(core::EventRecord &event, const core::ObserveConfig &config,
								bool is_main_thread) {
	if (!config.attach_scene_tree || event.is_crash ||
		core::has_attachment_named(event, "view-hierarchy.json")) {
		return;
	}

	if (!is_main_thread) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Skipped scene-tree snapshot attachment: capture requires the main thread.");
		return;
	}

	godot::Window *root = get_root_window_on_main_thread();
	if (root == nullptr) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Skipped scene-tree snapshot attachment: SceneTree root viewport is unavailable.");
		return;
	}

	const core::SceneTreeNodeDescriptor root_descriptor =
		collect_godot_scene_tree(root, config.max_scene_tree_nodes, config.max_scene_tree_depth);

	core::SceneTreeSnapshotOptions options;
	options.max_nodes = config.max_scene_tree_nodes;
	options.max_depth = config.max_scene_tree_depth;
	options.max_bytes = config.max_attachment_bytes;
	options.send_default_pii = config.send_default_pii;

	core::SceneTreeSnapshotResult snapshot =
		core::SceneTreeSnapshotBuilder(options).build(root_descriptor);
	if (!snapshot.ok()) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Skipped scene-tree snapshot attachment: " + snapshot.status.message);
		const core::DiscardReason reason =
			(snapshot.status.code == core::ErrorCode::SizeLimitExceeded)
				? core::DiscardReason::SizeLimit
				: core::DiscardReason::InvalidRecord;
		api::ObserveRuntimeHub::instance().record_drop(reason, core::TelemetryCategory::Attachment,
													   1U);
		return;
	}

	event.attachments.push_back(std::move(snapshot.attachment));
}

void attach_viewport_screenshot(core::EventRecord &event, const core::ObserveConfig &config,
								bool is_main_thread) {
	if (core::has_attachment_named(event, "screenshot.jpg")) {
		return;
	}

	const bool is_headless = is_headless_runtime();
	uint64_t current_frame = 0U;
	if (godot::Engine *engine = godot::Engine::get_singleton(); engine != nullptr) {
		current_frame = engine->get_process_frames();
	}

	std::optional<uint64_t> last_frame;
	BeforeCaptureScreenshotHook predicate;
	{
		std::lock_guard<std::mutex> lock(processor_state().mutex);
		last_frame = processor_state().last_captured_frame;
		predicate = processor_state().before_capture_screenshot;
	}

	if (!core::should_capture_screenshot(config, event.level, event.is_crash, is_headless,
										 is_main_thread, current_frame, last_frame)) {
		return;
	}

	if (predicate) {
		bool allowed = false;
		try {
			allowed = predicate(event);
		} catch (...) {
			api::ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning,
				"Suppressed screenshot attachment because before_capture_screenshot callback "
				"failed.");
			return;
		}
		if (!allowed) {
			return;
		}
	}

	godot::Window *root = get_root_window_on_main_thread();
	if (root == nullptr) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Skipped screenshot attachment: root viewport is unavailable.");
		return;
	}

	const godot::Ref<godot::ViewportTexture> viewport_texture = root->get_texture();
	if (!viewport_texture.is_valid()) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Skipped screenshot attachment: viewport texture is unavailable.");
		return;
	}

	const godot::Ref<godot::Image> image = viewport_texture->get_image();
	if (!image.is_valid() || image->is_empty()) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Skipped screenshot attachment: viewport image is empty.");
		return;
	}

	const godot::PackedByteArray encoded_jpg =
		image->save_jpg_to_buffer(kDefaultScreenshotJpegQuality);
	if (encoded_jpg.is_empty()) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Skipped screenshot attachment: failed to encode viewport image as JPEG.");
		api::ObserveRuntimeHub::instance().record_drop(core::DiscardReason::InvalidRecord,
													   core::TelemetryCategory::Attachment, 1U);
		return;
	}

	const auto encoded_size = static_cast<std::size_t>(encoded_jpg.size());
	if (encoded_size > config.max_attachment_bytes) {
		api::ObserveRuntimeHub::instance().record_diagnostic(
			core::SeverityLevel::Warning,
			"Dropped screenshot attachment: encoded image exceeds max_attachment_bytes.");
		api::ObserveRuntimeHub::instance().record_drop(core::DiscardReason::SizeLimit,
													   core::TelemetryCategory::Attachment, 1U);
		return;
	}

	core::AttachmentRecord attachment;
	attachment.filename = "screenshot.jpg";
	attachment.content_type = "image/jpeg";
	attachment.attachment_type = "event.attachment";
	attachment.bytes.assign(encoded_jpg.ptr(), encoded_jpg.ptr() + encoded_size);
	event.attachments.push_back(std::move(attachment));

	{
		std::lock_guard<std::mutex> lock(processor_state().mutex);
		processor_state().last_captured_frame = current_frame;
	}
}

void enrich_event_with_attachments(core::EventRecord &event, const core::ObserveConfig &config) {
	if (!processor_state().active.load(std::memory_order_acquire)) {
		return;
	}
	try {
		const bool is_main_thread = is_running_on_main_thread();
		attach_recent_log(event, config);
		attach_scene_tree_snapshot(event, config, is_main_thread);
		attach_viewport_screenshot(event, config, is_main_thread);
	} catch (...) {
		try {
			api::ObserveRuntimeHub::instance().record_diagnostic(
				core::SeverityLevel::Warning,
				"Unexpected error while collecting automatic event attachments.");
		} catch (...) {
		}
	}
}

void on_lifecycle_change(bool /*initialized*/, const core::ObserveConfig & /*config*/) {
	try {
		std::lock_guard<std::mutex> lock(processor_state().mutex);
		processor_state().last_captured_frame.reset();
	} catch (...) {
	}
}

} // namespace

void register_attachment_processors_integration() noexcept {
	try {
		ProcessorState &state = processor_state();
		{
			std::lock_guard<std::mutex> lock(state.mutex);
			state.last_captured_frame.reset();
		}
		state.active.store(true, std::memory_order_release);

		bool expected = false;
		if (state.registered.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
			api::ObserveRuntimeHub &hub = api::ObserveRuntimeHub::instance();
			hub.add_lifecycle_observer(on_lifecycle_change);
			hub.add_event_enricher(enrich_event_with_attachments);
		}
	} catch (...) {
	}
}

void unregister_attachment_processors_integration() noexcept {
	try {
		ProcessorState &state = processor_state();
		state.active.store(false, std::memory_order_release);
		std::lock_guard<std::mutex> lock(state.mutex);
		state.last_captured_frame.reset();
		state.before_capture_screenshot = nullptr;
	} catch (...) {
	}
}

void set_before_capture_screenshot_hook(BeforeCaptureScreenshotHook hook) noexcept {
	try {
		std::lock_guard<std::mutex> lock(processor_state().mutex);
		processor_state().before_capture_screenshot = std::move(hook);
	} catch (...) {
	}
}

void clear_before_capture_screenshot_hook() noexcept {
	try {
		std::lock_guard<std::mutex> lock(processor_state().mutex);
		processor_state().before_capture_screenshot = nullptr;
	} catch (...) {
	}
}

} // namespace observe::integrations
