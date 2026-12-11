// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_lifecycle_tracer.h"

#include "api/observe_runtime_hub.h"
#include "core/observe_config.h"
#include "core/observe_ids.h"
#include "core/observe_records.h"
#include "core/observe_sampler.h"
#include "core/observe_session_manager.h"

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

#include <algorithm>
#include <atomic>
#include <mutex>
#include <optional>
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

struct ActiveLifecycleSpan {
	std::string name;
	std::string operation;
	std::string trace_id;
	std::string span_id;
	double start_timestamp_seconds = 0.0;
	bool sampled = false;
};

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
		controller_ = controller;
	}

private:
	LifecycleTracerController *controller_ = nullptr;
};

namespace {

class LifecycleTracerController {
public:
	static LifecycleTracerController &instance() {
		static LifecycleTracerController controller;
		return controller;
	}

	void register_hooks() noexcept {
		try {
			tearing_down_.store(false, std::memory_order_release);
			bool expected = false;
			if (class_registered_.compare_exchange_strong(expected, true,
														  std::memory_order_acq_rel)) {
				GDREGISTER_INTERNAL_CLASS(ObserveLifecycleTracerNode);
			}
			bool observer_expected = false;
			if (observer_registered_.compare_exchange_strong(observer_expected, true,
															 std::memory_order_acq_rel)) {
				api::ObserveRuntimeHub::instance().add_lifecycle_observer(
					[this](bool initialized, const core::ObserveConfig &config) {
						if (initialized) {
							on_sdk_initialized(config);
						} else {
							on_sdk_shutdown();
						}
					});
			}
		} catch (...) {
		}
	}

	void unregister_hooks() noexcept {
		try {
			tearing_down_.store(true, std::memory_order_release);
			detach_node();
			std::lock_guard<std::mutex> lock(mutex_);
			active_ = false;
			launch_span_.reset();
			last_scene_id_ = godot::ObjectID();
			last_scene_name_.clear();
			scene_transition_start_timestamp_.reset();
			session_manager_.reset(false);
		} catch (...) {
		}
	}

	void on_sdk_initialized(const core::ObserveConfig &config) noexcept {
		try {
			if (tearing_down_.load(std::memory_order_acquire)) {
				return;
			}

			detach_node();

			const double now = api::ObserveRuntimeHub::current_unix_timestamp_seconds();
			core::SessionManagerConfig session_config;
			session_config.auto_session_tracking = config.auto_session_tracking;
			session_config.background_timeout_ms = config.session_background_timeout_ms;
			session_config.common = config.common;
			(void)session_manager_.configure(std::move(session_config), now);

			std::optional<ActiveLifecycleSpan> launch_span;
			if (config.trace_lifecycle_spans) {
				auto [trace_status, trace_id] = core::generate_trace_id();
				auto [span_status, span_id] = core::generate_span_id();
				if (trace_status.ok() && span_status.ok()) {
					ActiveLifecycleSpan span;
					span.name = "app.launch";
					span.operation = "app.launch";
					span.trace_id = std::move(trace_id);
					span.span_id = std::move(span_id);
					span.start_timestamp_seconds = now;
					span.sampled =
						core::should_sample_trace(config.trace_sample_rate, span.trace_id);
					launch_span = std::move(span);
				}
			}

			godot::ObjectID initial_scene_id;
			std::string initial_scene_name;
			if (is_on_main_thread()) {
				if (godot::SceneTree *tree = get_active_scene_tree(); tree != nullptr) {
					if (godot::Node *current_scene = tree->get_current_scene();
						current_scene != nullptr) {
						initial_scene_id = godot::ObjectID(current_scene->get_instance_id());
						initial_scene_name = describe_scene_node(current_scene);
					}
				}
			}

			{
				std::lock_guard<std::mutex> lock(mutex_);
				config_ = config;
				active_ = true;
				launch_span_ = std::move(launch_span);
				last_scene_id_ = initial_scene_id;
				last_scene_name_ = std::move(initial_scene_name);
				last_scene_check_timestamp_ = now;
				scene_transition_start_timestamp_.reset();
			}

			attach_node(config.trace_lifecycle_spans);
		} catch (...) {
		}
	}

	void on_sdk_shutdown() noexcept {
		try {
			std::optional<core::TransactionRecord> pending_launch_tx;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (launch_span_.has_value()) {
					if (launch_span_->sampled) {
						const double now = api::ObserveRuntimeHub::current_unix_timestamp_seconds();
						pending_launch_tx =
							build_launch_transaction(*launch_span_, now, last_scene_name_);
					}
					launch_span_.reset();
				}
				active_ = false;
				last_scene_id_ = godot::ObjectID();
				last_scene_name_.clear();
				scene_transition_start_timestamp_.reset();
				session_manager_.reset(false);
			}

			if (pending_launch_tx.has_value() && !tearing_down_.load(std::memory_order_acquire)) {
				(void)api::ObserveRuntimeHub::instance().capture_transaction(
					std::move(*pending_launch_tx));
			}

			detach_node();
		} catch (...) {
		}
	}

	void on_application_paused() noexcept {
		try {
			if (tearing_down_.load(std::memory_order_acquire)) {
				return;
			}
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (!active_) {
					return;
				}
			}
			const double now = api::ObserveRuntimeHub::current_unix_timestamp_seconds();
			session_manager_.on_background(now);
			api::ObserveRuntimeHub::instance().notify_background();
		} catch (...) {
		}
	}

	void on_application_resumed() noexcept {
		try {
			if (tearing_down_.load(std::memory_order_acquire)) {
				return;
			}
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (!active_) {
					return;
				}
			}
			const double now = api::ObserveRuntimeHub::current_unix_timestamp_seconds();
			const core::SessionTransitionResult transition = session_manager_.on_foreground(now);
			if (transition.started_new_session) {
				(void)api::ObserveRuntimeHub::instance().start_session();
			}
		} catch (...) {
		}
	}

	void on_process_frame() noexcept {
		try {
			if (tearing_down_.load(std::memory_order_acquire) || !is_on_main_thread()) {
				return;
			}

			godot::SceneTree *tree = get_active_scene_tree();
			if (tree == nullptr) {
				return;
			}

			godot::Node *current_scene = tree->get_current_scene();
			const godot::ObjectID current_scene_id =
				(current_scene != nullptr) ? godot::ObjectID(current_scene->get_instance_id())
										   : godot::ObjectID();
			const std::string current_scene_name = describe_scene_node(current_scene);
			const double now = api::ObserveRuntimeHub::current_unix_timestamp_seconds();

			std::optional<core::TransactionRecord> launch_tx;
			std::optional<core::TransactionRecord> scene_tx;

			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (!active_ || !config_.trace_lifecycle_spans) {
					return;
				}

				if (launch_span_.has_value()) {
					if (launch_span_->sampled) {
						launch_tx =
							build_launch_transaction(*launch_span_, now, current_scene_name);
					}
					launch_span_.reset();
				}

				if (current_scene == nullptr) {
					if (last_scene_id_.is_valid()) {
						last_scene_id_ = godot::ObjectID();
						scene_transition_start_timestamp_ = now;
					}
				} else if (current_scene_id != last_scene_id_) {
					double start_ts =
						scene_transition_start_timestamp_.value_or(last_scene_check_timestamp_);
					if (start_ts <= 0.0 || start_ts > now) {
						start_ts = now;
					}
					const std::string previous_scene_name = last_scene_name_;
					last_scene_id_ = current_scene_id;
					last_scene_name_ = current_scene_name;
					scene_transition_start_timestamp_.reset();

					auto [trace_status, trace_id] = core::generate_trace_id();
					auto [span_status, span_id] = core::generate_span_id();
					if (trace_status.ok() && span_status.ok() &&
						core::should_sample_trace(config_.trace_sample_rate, trace_id)) {
						core::TransactionRecord tx;
						tx.name = current_scene_name.empty() ? "scene.load"
															 : ("scene.load " + current_scene_name);
						tx.operation = "scene.load";
						tx.trace_id = std::move(trace_id);
						tx.span_id = std::move(span_id);
						tx.start_timestamp_seconds = start_ts;
						tx.end_timestamp_seconds = std::max(now, start_ts);
						tx.status = core::SpanStatus::Ok;
						tx.data.insert_or_assign("lifecycle.phase",
												 core::AttributeValue(std::string("scene_load")));
						if (!current_scene_name.empty()) {
							tx.data.insert_or_assign("scene",
													 core::AttributeValue(current_scene_name));
						}
						if (!previous_scene_name.empty()) {
							tx.data.insert_or_assign("previous_scene",
													 core::AttributeValue(previous_scene_name));
						}
						scene_tx = std::move(tx);
					}
				}

				last_scene_check_timestamp_ = now;
			}

			if (launch_tx.has_value()) {
				(void)api::ObserveRuntimeHub::instance().capture_transaction(std::move(*launch_tx));
			}
			if (scene_tx.has_value()) {
				(void)api::ObserveRuntimeHub::instance().capture_transaction(std::move(*scene_tx));
			}
		} catch (...) {
		}
	}

	void on_node_exiting(godot::ObjectID exiting_id) noexcept {
		try {
			std::lock_guard<std::mutex> lock(mutex_);
			if (!detaching_node_ && node_id_ == exiting_id) {
				node_id_ = godot::ObjectID();
			}
		} catch (...) {
		}
	}

private:
	LifecycleTracerController() = default;

	[[nodiscard]] static core::TransactionRecord
	build_launch_transaction(const ActiveLifecycleSpan &span, double end_timestamp_seconds,
							 const std::string &scene_name) {
		core::TransactionRecord tx;
		tx.name = span.name;
		tx.operation = span.operation;
		tx.trace_id = span.trace_id;
		tx.span_id = span.span_id;
		tx.start_timestamp_seconds = span.start_timestamp_seconds;
		tx.end_timestamp_seconds = std::max(end_timestamp_seconds, span.start_timestamp_seconds);
		tx.status = core::SpanStatus::Ok;
		tx.data.insert_or_assign("lifecycle.phase", core::AttributeValue(std::string("launch")));
		if (!scene_name.empty()) {
			tx.data.insert_or_assign("scene", core::AttributeValue(scene_name));
		}
		return tx;
	}

	void attach_node(bool enable_process) noexcept {
		try {
			if (!is_on_main_thread()) {
				return;
			}
			godot::SceneTree *tree = get_active_scene_tree();
			if (tree == nullptr) {
				return;
			}
			godot::Window *root = tree->get_root();
			if (root == nullptr) {
				return;
			}

			ObserveLifecycleTracerNode *node = memnew(ObserveLifecycleTracerNode);
			node->set_name("_ObserveLifecycleTracer");
			node->set_process_mode(godot::Node::PROCESS_MODE_ALWAYS);
			node->set_process(enable_process);
			node->set_controller(this);

			const godot::ObjectID created_id(node->get_instance_id());
			{
				std::lock_guard<std::mutex> lock(mutex_);
				node_id_ = created_id;
			}

			root->add_child(node);
			if (node->get_parent() != root) {
				{
					std::lock_guard<std::mutex> lock(mutex_);
					if (node_id_ == created_id) {
						node_id_ = godot::ObjectID();
					}
				}
				node->set_controller(nullptr);
				memdelete(node);
			}
		} catch (...) {
		}
	}

	void detach_node() noexcept {
		try {
			if (!is_on_main_thread()) {
				return;
			}
			godot::ObjectID id_to_detach;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				id_to_detach = node_id_;
				node_id_ = godot::ObjectID();
				detaching_node_ = true;
			}

			if (id_to_detach.is_valid()) {
				godot::Object *obj = godot::ObjectDB::get_instance(id_to_detach);
				if (ObserveLifecycleTracerNode *node =
						godot::Object::cast_to<ObserveLifecycleTracerNode>(obj);
					node != nullptr) {
					node->set_controller(nullptr);
					if (godot::Node *parent = node->get_parent(); parent != nullptr) {
						parent->remove_child(node);
					}
					memdelete(node);
				}
			}

			{
				std::lock_guard<std::mutex> lock(mutex_);
				detaching_node_ = false;
			}
		} catch (...) {
			std::lock_guard<std::mutex> lock(mutex_);
			detaching_node_ = false;
		}
	}

	mutable std::mutex mutex_;
	core::SessionManager session_manager_;
	core::ObserveConfig config_;
	bool active_ = false;
	bool detaching_node_ = false;
	godot::ObjectID node_id_;
	std::optional<ActiveLifecycleSpan> launch_span_;
	godot::ObjectID last_scene_id_;
	std::string last_scene_name_;
	double last_scene_check_timestamp_ = 0.0;
	std::optional<double> scene_transition_start_timestamp_;
	std::atomic<bool> class_registered_{false};
	std::atomic<bool> observer_registered_{false};
	std::atomic<bool> tearing_down_{false};
};

} // namespace

void ObserveLifecycleTracerNode::_notification(int p_what) {
	try {
		if (controller_ == nullptr) {
			return;
		}
		switch (p_what) {
		case NOTIFICATION_APPLICATION_PAUSED:
			controller_->on_application_paused();
			break;
		case NOTIFICATION_APPLICATION_RESUMED:
			controller_->on_application_resumed();
			break;
		case NOTIFICATION_PROCESS:
			controller_->on_process_frame();
			break;
		case NOTIFICATION_EXIT_TREE:
		case NOTIFICATION_PREDELETE:
			controller_->on_node_exiting(godot::ObjectID(get_instance_id()));
			break;
		default:
			break;
		}
	} catch (...) {
	}
}

void register_lifecycle_tracer_integration() noexcept {
	LifecycleTracerController::instance().register_hooks();
}

void unregister_lifecycle_tracer_integration() noexcept {
	LifecycleTracerController::instance().unregister_hooks();
}

} // namespace observe::integrations
