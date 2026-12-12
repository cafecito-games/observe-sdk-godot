// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_lifecycle_tracer.h"

#include "api/observe_runtime_hub.h"
#include "core/observe_config.h"
#include "core/observe_lifecycle_tracer_core.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/main_loop.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/core/object_id.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>

namespace observe::integrations {

namespace {

[[nodiscard]] bool is_on_main_thread() noexcept {
	godot::OS *os = godot::OS::get_singleton();
	if (os == nullptr) {
		return true;
	}
	return os->get_thread_caller_id() == os->get_main_thread_id();
}

[[nodiscard]] godot::SceneTree *get_active_scene_tree() noexcept {
	godot::Engine *engine = godot::Engine::get_singleton();
	if (engine == nullptr) {
		return nullptr;
	}
	godot::MainLoop *main_loop = engine->get_main_loop();
	if (main_loop == nullptr) {
		return nullptr;
	}
	return godot::Object::cast_to<godot::SceneTree>(main_loop);
}

[[nodiscard]] std::string to_std_string(const godot::String &value) {
	const godot::CharString utf8 = value.utf8();
	if (utf8.get_data() == nullptr) {
		return {};
	}
	return std::string(utf8.get_data(), static_cast<std::size_t>(utf8.length()));
}

[[nodiscard]] std::string describe_scene_node(godot::Node *scene_node) {
	if (scene_node == nullptr) {
		return {};
	}
	const std::string file_path = to_std_string(scene_node->get_scene_file_path());
	if (!file_path.empty()) {
		return file_path;
	}
	return to_std_string(scene_node->get_name());
}

class LifecycleTracerController;

} // namespace

/// Internal SceneTree observer node receiving application pause/resume notifications
/// and optional per-frame scene transition checks. Registered as an internal class so
/// it is excluded from public Godot class documentation and scripting exposure.
class ObserveLifecycleTracerNode : public godot::Node {
	GDCLASS(ObserveLifecycleTracerNode, godot::Node)

protected:
	static void _bind_methods() {}
	void _notification(int p_what);

public:
	ObserveLifecycleTracerNode() = default;
	~ObserveLifecycleTracerNode() override = default;

	void set_controller(LifecycleTracerController *controller) noexcept {
		controller_.store(controller, std::memory_order_release);
	}

private:
	std::atomic<LifecycleTracerController *> controller_{nullptr};
};

namespace {

class LifecycleTracerController {
public:
	static LifecycleTracerController &instance() {
		static LifecycleTracerController controller;
		return controller;
	}

	void register_hooks() noexcept {
		core_.register_hooks();
	}

	void unregister_hooks() noexcept {
		core_.unregister_hooks();
	}

	void on_sdk_initialized(const core::ObserveConfig &config) noexcept {
		core_.on_sdk_initialized(config);
	}

	void on_sdk_shutdown() noexcept {
		core_.on_sdk_shutdown();
	}

	void on_application_paused() noexcept {
		core_.on_application_paused();
	}

	void on_application_resumed() noexcept {
		core_.on_application_resumed();
	}

	void on_process_frame() noexcept {
		core_.on_process_frame();
	}

	void on_node_exiting(uint64_t exiting_node_id) noexcept {
		core_.on_node_exiting(exiting_node_id);
	}

	void report_node_notification_exception() noexcept {
		core_.report_node_notification_failure(core::LifecycleFailureReason::Exception);
	}

private:
	LifecycleTracerController() : core_(build_callbacks()) {}

	[[nodiscard]] core::LifecycleTracerCallbacks build_callbacks() {
		core::LifecycleTracerCallbacks callbacks;

		callbacks.unix_clock = []() {
			return api::ObserveRuntimeHub::current_unix_timestamp_seconds();
		};

		callbacks.capture_transaction = [](core::TransactionRecord record) {
			return api::ObserveRuntimeHub::instance().capture_transaction(std::move(record));
		};

		callbacks.start_session = []() {
			return api::ObserveRuntimeHub::instance().start_session();
		};

		callbacks.notify_background = []() {
			api::ObserveRuntimeHub::instance().notify_background();
		};

		callbacks.report_diagnostic = [](core::SeverityLevel level, std::string message) {
			api::ObserveRuntimeHub::instance().record_diagnostic(level, std::move(message));
		};

		callbacks.register_platform_hooks = [this]() {
			bool expected = false;
			if (class_registered_.compare_exchange_strong(expected, true,
														  std::memory_order_acq_rel)) {
				core::ScopeGuard rollback([this]() noexcept {
					class_registered_.store(false, std::memory_order_release);
				});
				GDREGISTER_INTERNAL_CLASS(ObserveLifecycleTracerNode);
				rollback.dismiss();
			}
			bool observer_expected = false;
			if (observer_registered_.compare_exchange_strong(observer_expected, true,
															 std::memory_order_acq_rel)) {
				core::ScopeGuard rollback([this]() noexcept {
					observer_registered_.store(false, std::memory_order_release);
				});
				api::ObserveRuntimeHub::instance().add_lifecycle_observer(
					[this](bool initialized, const core::ObserveConfig &config) {
						if (initialized) {
							on_sdk_initialized(config);
						} else {
							on_sdk_shutdown();
						}
					});
				rollback.dismiss();
			}
		};

		callbacks.is_on_main_thread = []() { return is_on_main_thread(); };

		callbacks.has_scene_tree_root = []() {
			godot::SceneTree *tree = get_active_scene_tree();
			return tree != nullptr && tree->get_root() != nullptr;
		};

		callbacks.query_current_scene = []() {
			core::LifecycleSceneSnapshot snapshot;
			godot::SceneTree *tree = get_active_scene_tree();
			if (tree == nullptr) {
				return snapshot;
			}
			snapshot.has_scene_tree = true;
			if (godot::Node *current_scene = tree->get_current_scene(); current_scene != nullptr) {
				snapshot.scene_id = static_cast<uint64_t>(current_scene->get_instance_id());
				snapshot.scene_name = describe_scene_node(current_scene);
			}
			return snapshot;
		};

		callbacks.create_node = []() -> core::LifecycleNodeHandle {
			return memnew(ObserveLifecycleTracerNode);
		};

		callbacks.configure_node = [this](core::LifecycleNodeHandle handle,
										  bool enable_process) -> uint64_t {
			auto *node = static_cast<ObserveLifecycleTracerNode *>(handle);
			if (node == nullptr) {
				return 0U;
			}
			node->set_name("_ObserveLifecycleTracer");
			node->set_process_mode(godot::Node::PROCESS_MODE_ALWAYS);
			node->set_process(enable_process);
			node->set_controller(this);
			return static_cast<uint64_t>(node->get_instance_id());
		};

		callbacks.add_node_to_root = [](core::LifecycleNodeHandle handle) -> bool {
			auto *node = static_cast<ObserveLifecycleTracerNode *>(handle);
			godot::SceneTree *tree = get_active_scene_tree();
			godot::Window *root = (tree != nullptr) ? tree->get_root() : nullptr;
			if (node == nullptr || root == nullptr) {
				return false;
			}
			root->add_child(node);
			return node->get_parent() == root;
		};

		callbacks.clear_node_controller = [](core::LifecycleNodeHandle handle) {
			auto *node = static_cast<ObserveLifecycleTracerNode *>(handle);
			if (node != nullptr) {
				node->set_controller(nullptr);
			}
		};

		callbacks.destroy_node = [](core::LifecycleNodeHandle handle) {
			auto *node = static_cast<ObserveLifecycleTracerNode *>(handle);
			if (node == nullptr) {
				return;
			}
			if (godot::Node *parent = node->get_parent(); parent != nullptr) {
				parent->remove_child(node);
			}
			memdelete(node);
		};

		callbacks.detach_and_destroy_node_by_id = [](uint64_t node_id) {
			godot::Object *object = godot::ObjectDB::get_instance(godot::ObjectID(node_id));
			if (ObserveLifecycleTracerNode *node =
					godot::Object::cast_to<ObserveLifecycleTracerNode>(object);
				node != nullptr) {
				node->set_controller(nullptr);
				if (godot::Node *parent = node->get_parent(); parent != nullptr) {
					parent->remove_child(node);
				}
				memdelete(node);
			}
		};

		return callbacks;
	}

	std::atomic<bool> class_registered_{false};
	std::atomic<bool> observer_registered_{false};
	core::LifecycleTracerCore core_;
};

} // namespace

void ObserveLifecycleTracerNode::_notification(int p_what) {
	LifecycleTracerController *controller = controller_.load(std::memory_order_acquire);
	try {
		if (controller == nullptr) {
			return;
		}
		switch (p_what) {
		case NOTIFICATION_APPLICATION_PAUSED:
			controller->on_application_paused();
			break;
		case NOTIFICATION_APPLICATION_RESUMED:
			controller->on_application_resumed();
			break;
		case NOTIFICATION_PROCESS:
			controller->on_process_frame();
			break;
		case NOTIFICATION_EXIT_TREE:
		case NOTIFICATION_PREDELETE:
			controller->on_node_exiting(static_cast<uint64_t>(get_instance_id()));
			break;
		default:
			break;
		}
	} catch (...) {
		if (controller != nullptr) {
			controller->report_node_notification_exception();
		}
	}
}

void register_lifecycle_tracer_integration() noexcept {
	LifecycleTracerController::instance().register_hooks();
}

void unregister_lifecycle_tracer_integration() noexcept {
	LifecycleTracerController::instance().unregister_hooks();
}

} // namespace observe::integrations
