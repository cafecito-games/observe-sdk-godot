// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "integrations/observe_auto_metrics.h"

#include "api/observe_runtime_hub.h"
#include "core/observe_config.h"
#include "core/observe_metrics_scheduler.h"
#include "core/observe_records.h"

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/e_net_connection.hpp>
#include <godot_cpp/classes/e_net_multiplayer_peer.hpp>
#include <godot_cpp/classes/e_net_packet_peer.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/main_loop.hpp>
#include <godot_cpp/classes/multiplayer_api.hpp>
#include <godot_cpp/classes/multiplayer_peer.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/offline_multiplayer_peer.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/performance.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/transform2d.hpp>
#include <godot_cpp/variant/variant.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace observe::integrations {

namespace {

class AutoMetricsController;

[[nodiscard]] std::string to_std_string(const godot::String &value) {
	if (value.is_empty()) {
		return {};
	}
	const godot::CharString utf8 = value.utf8();
	if (utf8.get_data() == nullptr || utf8.length() <= 0) {
		return {};
	}
	return std::string(utf8.get_data(), static_cast<std::size_t>(utf8.length()));
}

[[nodiscard]] bool is_running_headless() noexcept {
	try {
		godot::DisplayServer *display = godot::DisplayServer::get_singleton();
		if (display == nullptr) {
			return true;
		}
		return display->get_name() == godot::String("headless");
	} catch (...) {
		return true;
	}
}

[[nodiscard]] bool is_on_main_thread() noexcept {
	try {
		godot::OS *os = godot::OS::get_singleton();
		if (os == nullptr) {
			return true;
		}
		return os->get_thread_caller_id() == os->get_main_thread_id();
	} catch (...) {
		return false;
	}
}

[[nodiscard]] godot::SceneTree *current_scene_tree() noexcept {
	try {
		godot::Engine *engine = godot::Engine::get_singleton();
		if (engine == nullptr) {
			return nullptr;
		}
		godot::MainLoop *main_loop = engine->get_main_loop();
		if (main_loop == nullptr) {
			return nullptr;
		}
		return godot::Object::cast_to<godot::SceneTree>(main_loop);
	} catch (...) {
		return nullptr;
	}
}

void push_metric_if_finite(std::vector<core::MetricRecord> &out, core::MetricKind kind,
						   const char *name, double value, const char *unit,
						   const core::AttributeMap &attributes) {
	if (!std::isfinite(value)) {
		return;
	}
	core::MetricRecord record;
	record.kind = kind;
	record.name = name;
	record.value = value;
	if (unit != nullptr && unit[0] != '\0') {
		record.unit = unit;
	}
	record.attributes = attributes;
	out.push_back(std::move(record));
}

} // namespace

// Internal SceneTree node driving per-frame sampling and application lifecycle suspension.
// Registered via GDREGISTER_INTERNAL_CLASS so it never pollutes public API or editor docs.
class ObserveAutoMetricsNode : public godot::Node {
	GDCLASS(ObserveAutoMetricsNode, godot::Node)

public:
	ObserveAutoMetricsNode() = default;
	~ObserveAutoMetricsNode() override = default;

	void bind_controller(AutoMetricsController *controller) noexcept {
		controller_ = controller;
	}

	void _attach_to_scene_tree();

protected:
	static void _bind_methods();
	void _notification(int p_what);

private:
	AutoMetricsController *controller_ = nullptr;
};

namespace {

class AutoMetricsController {
public:
	static AutoMetricsController &instance() noexcept {
		static AutoMetricsController controller;
		return controller;
	}

	void on_sdk_lifecycle(bool initialized, const core::ObserveConfig &config) noexcept {
		try {
			if (!initialized) {
				stop_and_detach();
				return;
			}

			const core::AutoMetricsScheduleConfig schedule_config =
				core::AutoMetricsScheduleConfig::from_observe_config(config);
			if (!schedule_config.any_enabled()) {
				stop_and_detach();
				return;
			}

			const bool headless = is_running_headless();
			std::string gpu_name;
			int64_t cpu_cores = 0;
			std::optional<double> ram_gb;
			query_static_hardware_context(headless, gpu_name, cpu_cores, ram_gb);

			{
				std::lock_guard<std::mutex> lock(mutex_);
				headless_ = headless;
				cached_gpu_name_ = std::move(gpu_name);
				cached_cpu_cores_ = cpu_cores;
				cached_ram_gb_ = ram_gb;
				app_paused_ = false;
				focus_lost_ = false;
				has_last_frame_tick_ = false;
				last_frame_tick_usec_ = 0U;
				frame_reservoir_.reset();
				network_rate_estimator_.reset();
				scheduler_.configure(schedule_config);
				scheduler_.set_paused(false);
				scheduler_.set_running(true);
				active_ = true;
			}

			ensure_node_attached();
		} catch (...) {
		}
	}

	void stop_and_detach() noexcept {
		ObserveAutoMetricsNode *node_to_delete = nullptr;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			active_ = false;
			app_paused_ = false;
			focus_lost_ = false;
			has_last_frame_tick_ = false;
			last_frame_tick_usec_ = 0U;
			scheduler_.set_running(false);
			frame_reservoir_.reset();
			network_rate_estimator_.reset();
			if (node_ != nullptr && is_on_main_thread()) {
				node_to_delete = node_;
				node_ = nullptr;
			}
		}

		if (node_to_delete != nullptr) {
			detach_and_free_node(node_to_delete);
		}
	}

	void attach_node_deferred(ObserveAutoMetricsNode *node) noexcept {
		try {
			if (node == nullptr) {
				return;
			}
			bool should_attach = false;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				should_attach = active_ && (node_ == node);
			}
			if (!should_attach) {
				if (node->is_inside_tree()) {
					if (godot::Node *parent = node->get_parent(); parent != nullptr) {
						parent->remove_child(node);
					}
				}
				return;
			}

			if (node->is_inside_tree()) {
				node->set_process_mode(godot::Node::PROCESS_MODE_ALWAYS);
				node->set_process(true);
				return;
			}

			godot::SceneTree *tree = current_scene_tree();
			if (tree == nullptr) {
				return;
			}
			godot::Window *root = tree->get_root();
			if (root == nullptr) {
				return;
			}

			node->set_name(godot::String("ObserveAutoMetricsInternal"));
			node->set_process_mode(godot::Node::PROCESS_MODE_ALWAYS);
			root->add_child(node, false, godot::Node::INTERNAL_MODE_BACK);
			node->set_process(true);
		} catch (...) {
		}
	}

	void on_node_predelete(ObserveAutoMetricsNode *node) noexcept {
		std::lock_guard<std::mutex> lock(mutex_);
		if (node_ == node) {
			node_ = nullptr;
			active_ = false;
			scheduler_.set_running(false);
			frame_reservoir_.reset();
			network_rate_estimator_.reset();
			has_last_frame_tick_ = false;
		}
	}

	void set_application_paused(bool paused) noexcept {
		std::lock_guard<std::mutex> lock(mutex_);
		app_paused_ = paused;
		update_pause_state_locked();
	}

	void set_focus_lost(bool focus_lost) noexcept {
		std::lock_guard<std::mutex> lock(mutex_);
		if (headless_) {
			return;
		}
		focus_lost_ = focus_lost;
		update_pause_state_locked();
	}

	void on_process_frame(ObserveAutoMetricsNode *node) noexcept {
		try {
			godot::Time *time_singleton = godot::Time::get_singleton();
			if (time_singleton == nullptr) {
				return;
			}
			const uint64_t now_usec = time_singleton->get_ticks_usec();
			const double monotonic_seconds = static_cast<double>(now_usec) / 1000000.0;

			core::DueAutoMetricCollectors due;
			std::optional<double> frame_time_sample_ms;
			bool headless = true;
			core::CommonMetricContext base_context;
			bool should_detach_stale_node = false;

			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (!active_ || node_ != node) {
					should_detach_stale_node = (node != nullptr && node_ == node);
					if (should_detach_stale_node) {
						node_ = nullptr;
					}
				} else if (!scheduler_.is_paused()) {
					if (scheduler_.is_collector_enabled(core::AutoMetricCollector::Frame)) {
						if (has_last_frame_tick_ && now_usec >= last_frame_tick_usec_) {
							const double delta_ms =
								static_cast<double>(now_usec - last_frame_tick_usec_) / 1000.0;
							(void)frame_reservoir_.record_frame_time_ms(delta_ms);
						}
						last_frame_tick_usec_ = now_usec;
						has_last_frame_tick_ = true;
					}

					due = scheduler_.poll_due(monotonic_seconds);
					if (due.frame) {
						frame_time_sample_ms = frame_reservoir_.consume_sample();
					}
					if (due.any()) {
						headless = headless_;
						base_context.gpu_name = cached_gpu_name_;
						base_context.cpu_cores = cached_cpu_cores_;
						base_context.ram_gb = cached_ram_gb_;
					}
				}
			}

			if (should_detach_stale_node) {
				node->bind_controller(nullptr);
				node->set_process(false);
				if (node->is_inside_tree()) {
					node->queue_free();
				}
				return;
			}

			if (!due.any()) {
				return;
			}

			api::ObserveRuntimeHub &hub = api::ObserveRuntimeHub::instance();
			if (!hub.is_initialized()) {
				return;
			}

			godot::SceneTree *tree = current_scene_tree();
			populate_dynamic_context(tree, headless, base_context);
			const core::AttributeMap common_attributes =
				core::build_common_metric_attributes(base_context);

			std::vector<core::MetricRecord> batch;
			batch.reserve(12U);

			if (due.frame) {
				collect_frame_metrics(frame_time_sample_ms, common_attributes, batch);
			}
			if (due.rendering && !headless) {
				collect_rendering_metrics(common_attributes, batch);
			}
			if (due.memory) {
				collect_memory_metrics(tree, common_attributes, batch);
			}
			if (due.network) {
				collect_network_metrics(tree, monotonic_seconds, common_attributes, batch);
			}

			// Emit outside controller mutex so reentrant hooks cannot deadlock.
			for (core::MetricRecord &record : batch) {
				if (!hub.is_initialized()) {
					break;
				}
				(void)hub.capture_metric(std::move(record));
			}
		} catch (...) {
		}
	}

private:
	void update_pause_state_locked() noexcept {
		const bool paused = app_paused_ || focus_lost_;
		if (paused != scheduler_.is_paused()) {
			scheduler_.set_paused(paused);
			// Discard any in-flight frame delta or ENet counter spanning suspension.
			has_last_frame_tick_ = false;
			last_frame_tick_usec_ = 0U;
			frame_reservoir_.reset();
			network_rate_estimator_.reset();
		}
	}

	void ensure_node_attached() noexcept {
		try {
			if (!is_on_main_thread()) {
				return;
			}
			ObserveAutoMetricsNode *node_to_schedule = nullptr;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (!active_) {
					return;
				}
				if (node_ == nullptr) {
					node_ = memnew(ObserveAutoMetricsNode);
					node_->bind_controller(this);
				}
				node_to_schedule = node_;
			}
			if (node_to_schedule != nullptr) {
				if (node_to_schedule->is_inside_tree()) {
					node_to_schedule->set_process_mode(godot::Node::PROCESS_MODE_ALWAYS);
					node_to_schedule->set_process(true);
				} else {
					node_to_schedule->call_deferred(godot::StringName("_attach_to_scene_tree"));
				}
			}
		} catch (...) {
		}
	}

	static void detach_and_free_node(ObserveAutoMetricsNode *node) noexcept {
		try {
			if (node == nullptr) {
				return;
			}
			node->bind_controller(nullptr);
			node->set_process(false);
			if (godot::Node *parent = node->get_parent(); parent != nullptr) {
				parent->remove_child(node);
			}
			memdelete(node);
		} catch (...) {
		}
	}

	static void query_static_hardware_context(bool headless, std::string &out_gpu_name,
											  int64_t &out_cpu_cores,
											  std::optional<double> &out_ram_gb) noexcept {
		try {
			if (!headless) {
				if (godot::RenderingServer *rs = godot::RenderingServer::get_singleton();
					rs != nullptr) {
					out_gpu_name = to_std_string(rs->get_video_adapter_name());
				}
			}

			if (godot::OS *os = godot::OS::get_singleton(); os != nullptr) {
				out_cpu_cores = static_cast<int64_t>(os->get_processor_count());
				const godot::Dictionary mem_info = os->get_memory_info();
				const godot::String physical_key("physical");
				if (mem_info.has(physical_key)) {
					const godot::Variant phys_value = mem_info[physical_key];
					if (phys_value.get_type() == godot::Variant::INT ||
						phys_value.get_type() == godot::Variant::FLOAT) {
						out_ram_gb =
							core::physical_memory_bytes_to_gib(static_cast<double>(phys_value));
					}
				}
			}
		} catch (...) {
		}
	}

	static void populate_dynamic_context(godot::SceneTree *tree, bool headless,
										 core::CommonMetricContext &context) noexcept {
		try {
			if (tree == nullptr) {
				return;
			}
			if (!headless) {
				if (godot::Window *root = tree->get_root(); root != nullptr) {
					const godot::Rect2 visible_rect = root->get_visible_rect();
					const godot::Transform2D stretch = root->get_stretch_transform();
					const godot::Vector2 scale = stretch.get_scale();
					const double width =
						static_cast<double>(visible_rect.size.x) * static_cast<double>(scale.x);
					const double height =
						static_cast<double>(visible_rect.size.y) * static_cast<double>(scale.y);
					if (std::isfinite(width) && width > 0.0 && std::isfinite(height) &&
						height > 0.0) {
						context.resolution_x = static_cast<int64_t>(std::llround(width));
						context.resolution_y = static_cast<int64_t>(std::llround(height));
					}
				}
			}

			if (godot::Node *scene = tree->get_current_scene(); scene != nullptr) {
				godot::String scene_label = scene->get_scene_file_path();
				if (scene_label.is_empty()) {
					scene_label = godot::String(scene->get_name());
				}
				context.scene = to_std_string(scene_label);
			}
		} catch (...) {
		}
	}

	static void collect_frame_metrics(const std::optional<double> &frame_time_sample_ms,
									  const core::AttributeMap &attributes,
									  std::vector<core::MetricRecord> &out) {
		if (frame_time_sample_ms.has_value()) {
			push_metric_if_finite(out, core::MetricKind::Distribution, "game.perf.frame_time",
								  *frame_time_sample_ms, "millisecond", attributes);
		}
		if (godot::Performance *perf = godot::Performance::get_singleton(); perf != nullptr) {
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.fps",
								  perf->get_monitor(godot::Performance::TIME_FPS), "", attributes);
		}
	}

	static void collect_rendering_metrics(const core::AttributeMap &attributes,
										  std::vector<core::MetricRecord> &out) {
		godot::Performance *perf = godot::Performance::get_singleton();
		if (perf == nullptr) {
			return;
		}
		push_metric_if_finite(
			out, core::MetricKind::Gauge, "game.perf.render.draw_calls",
			perf->get_monitor(godot::Performance::RENDER_TOTAL_DRAW_CALLS_IN_FRAME), "",
			attributes);
		push_metric_if_finite(
			out, core::MetricKind::Gauge, "game.perf.render.primitives",
			perf->get_monitor(godot::Performance::RENDER_TOTAL_PRIMITIVES_IN_FRAME), "",
			attributes);
		push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.render.video_mem_used",
							  perf->get_monitor(godot::Performance::RENDER_VIDEO_MEM_USED), "byte",
							  attributes);
		push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.render.texture_mem_used",
							  perf->get_monitor(godot::Performance::RENDER_TEXTURE_MEM_USED),
							  "byte", attributes);
		push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.render.buffer_mem_used",
							  perf->get_monitor(godot::Performance::RENDER_BUFFER_MEM_USED), "byte",
							  attributes);
	}

	static void collect_memory_metrics(godot::SceneTree *tree, const core::AttributeMap &attributes,
									   std::vector<core::MetricRecord> &out) {
		if (const std::optional<uint64_t> rss_bytes = core::query_process_resident_memory_bytes();
			rss_bytes.has_value()) {
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.used_memory",
								  static_cast<double>(*rss_bytes), "byte", attributes);
		}
		if (godot::Performance *perf = godot::Performance::get_singleton(); perf != nullptr) {
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.object_count",
								  perf->get_monitor(godot::Performance::OBJECT_COUNT), "",
								  attributes);
			if (tree != nullptr) {
				push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.node_count",
									  perf->get_monitor(godot::Performance::OBJECT_NODE_COUNT), "",
									  attributes);
			}
		}
	}

	void collect_network_metrics(godot::SceneTree *tree, double monotonic_seconds,
								 const core::AttributeMap &attributes,
								 std::vector<core::MetricRecord> &out) {
		const auto reset_estimator = [&]() {
			std::lock_guard<std::mutex> lock(mutex_);
			network_rate_estimator_.reset();
		};

		if (tree == nullptr) {
			reset_estimator();
			return;
		}
		const godot::Ref<godot::MultiplayerAPI> multiplayer = tree->get_multiplayer();
		if (!multiplayer.is_valid() || !multiplayer->has_multiplayer_peer()) {
			reset_estimator();
			return;
		}
		const godot::Ref<godot::MultiplayerPeer> peer = multiplayer->get_multiplayer_peer();
		if (!peer.is_valid() ||
			godot::Object::cast_to<godot::OfflineMultiplayerPeer>(peer.ptr()) != nullptr) {
			reset_estimator();
			return;
		}
		if (peer->get_connection_status() != godot::MultiplayerPeer::CONNECTION_CONNECTED) {
			reset_estimator();
			return;
		}

		godot::ENetMultiplayerPeer *enet_peer =
			godot::Object::cast_to<godot::ENetMultiplayerPeer>(peer.ptr());
		const bool is_server = multiplayer->is_server();
		godot::Ref<godot::ENetConnection> enet_host;
		bool is_mesh = false;
		if (enet_peer != nullptr) {
			enet_host = enet_peer->get_host();
			is_mesh = !enet_host.is_valid();
		}

		const godot::PackedInt32Array peers = multiplayer->get_peers();
		if (is_server || is_mesh) {
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.num_peers",
								  static_cast<double>(peers.size()), "", attributes);
		}

		if (enet_peer == nullptr) {
			reset_estimator();
			return;
		}

		if (!is_server && !is_mesh) {
			const godot::Ref<godot::ENetPacketPeer> server_peer =
				enet_peer->get_peer(godot::MultiplayerPeer::TARGET_PEER_SERVER);
			if (server_peer.is_valid() &&
				server_peer->get_state() == godot::ENetPacketPeer::STATE_CONNECTED) {
				const double rtt =
					server_peer->get_statistic(godot::ENetPacketPeer::PEER_ROUND_TRIP_TIME);
				if (std::isfinite(rtt) && rtt >= 0.0) {
					push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.ping", rtt,
										  "millisecond", attributes);
				}
				const double raw_loss =
					server_peer->get_statistic(godot::ENetPacketPeer::PEER_PACKET_LOSS);
				if (std::isfinite(raw_loss) && raw_loss >= 0.0) {
					const double loss_ratio =
						raw_loss / static_cast<double>(godot::ENetPacketPeer::PACKET_LOSS_SCALE);
					push_metric_if_finite(out, core::MetricKind::Gauge,
										  "game.perf.net.packet_loss_ratio", loss_ratio, "ratio",
										  attributes);
				}
			}
		} else {
			double rtt_sum = 0.0;
			double rtt_max = 0.0;
			uint64_t connected_count = 0U;
			for (int64_t idx = 0; idx < peers.size(); ++idx) {
				const godot::Ref<godot::ENetPacketPeer> remote_peer =
					enet_peer->get_peer(peers[idx]);
				if (!remote_peer.is_valid() ||
					remote_peer->get_state() != godot::ENetPacketPeer::STATE_CONNECTED) {
					continue;
				}
				const double rtt =
					remote_peer->get_statistic(godot::ENetPacketPeer::PEER_ROUND_TRIP_TIME);
				if (!std::isfinite(rtt) || rtt < 0.0) {
					continue;
				}
				rtt_sum += rtt;
				if (connected_count == 0U || rtt > rtt_max) {
					rtt_max = rtt;
				}
				++connected_count;
			}
			if (connected_count > 0U) {
				push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.ping_peer_avg",
									  rtt_sum / static_cast<double>(connected_count), "millisecond",
									  attributes);
				push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.ping_peer_max",
									  rtt_max, "millisecond", attributes);
			}
		}

		if (!enet_host.is_valid()) {
			reset_estimator();
			return;
		}

		core::NetworkTrafficSample sample;
		sample.received_bytes =
			enet_host->pop_statistic(godot::ENetConnection::HOST_TOTAL_RECEIVED_DATA);
		sample.sent_bytes = enet_host->pop_statistic(godot::ENetConnection::HOST_TOTAL_SENT_DATA);
		sample.received_packets =
			enet_host->pop_statistic(godot::ENetConnection::HOST_TOTAL_RECEIVED_PACKETS);
		sample.sent_packets =
			enet_host->pop_statistic(godot::ENetConnection::HOST_TOTAL_SENT_PACKETS);

		std::optional<core::NetworkTrafficRates> rates;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			rates = network_rate_estimator_.update(enet_host->get_instance_id(), monotonic_seconds,
												   sample);
		}
		if (rates.has_value()) {
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.in_rate",
								  rates->in_rate_bytes_per_sec, "byte", attributes);
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.out_rate",
								  rates->out_rate_bytes_per_sec, "byte", attributes);
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.in_packets",
								  rates->in_packets_per_sec, "", attributes);
			push_metric_if_finite(out, core::MetricKind::Gauge, "game.perf.net.out_packets",
								  rates->out_packets_per_sec, "", attributes);
		}
	}

	mutable std::mutex mutex_;
	core::AutoMetricsScheduler scheduler_;
	core::FrameTimeReservoir frame_reservoir_;
	core::NetworkRateEstimator network_rate_estimator_;
	ObserveAutoMetricsNode *node_ = nullptr;
	bool active_ = false;
	bool headless_ = true;
	bool app_paused_ = false;
	bool focus_lost_ = false;
	bool has_last_frame_tick_ = false;
	uint64_t last_frame_tick_usec_ = 0U;
	std::string cached_gpu_name_;
	int64_t cached_cpu_cores_ = 0;
	std::optional<double> cached_ram_gb_;
};

} // namespace

void ObserveAutoMetricsNode::_bind_methods() {
	godot::ClassDB::bind_method(godot::D_METHOD("_attach_to_scene_tree"),
								&ObserveAutoMetricsNode::_attach_to_scene_tree);
}

void ObserveAutoMetricsNode::_attach_to_scene_tree() {
	try {
		if (controller_ != nullptr) {
			controller_->attach_node_deferred(this);
		}
	} catch (...) {
	}
}

void ObserveAutoMetricsNode::_notification(int p_what) {
	try {
		switch (p_what) {
		case NOTIFICATION_PROCESS:
			if (controller_ != nullptr) {
				controller_->on_process_frame(this);
			}
			break;
		case NOTIFICATION_APPLICATION_PAUSED:
			if (controller_ != nullptr) {
				controller_->set_application_paused(true);
			}
			break;
		case NOTIFICATION_APPLICATION_RESUMED:
			if (controller_ != nullptr) {
				controller_->set_application_paused(false);
			}
			break;
		case NOTIFICATION_APPLICATION_FOCUS_OUT:
			if (controller_ != nullptr) {
				controller_->set_focus_lost(true);
			}
			break;
		case NOTIFICATION_APPLICATION_FOCUS_IN:
			if (controller_ != nullptr) {
				controller_->set_focus_lost(false);
			}
			break;
		case NOTIFICATION_EXIT_TREE:
			set_process(false);
			break;
		case NOTIFICATION_PREDELETE:
			if (controller_ != nullptr) {
				AutoMetricsController *controller = controller_;
				controller_ = nullptr;
				controller->on_node_predelete(this);
			}
			break;
		default:
			break;
		}
	} catch (...) {
	}
}

void register_auto_metrics_integration() noexcept {
	try {
		static bool class_registered = false;
		if (!class_registered) {
			GDREGISTER_INTERNAL_CLASS(ObserveAutoMetricsNode);
			class_registered = true;
		}

		api::ObserveRuntimeHub &hub = api::ObserveRuntimeHub::instance();
		hub.add_lifecycle_observer([](bool initialized, const core::ObserveConfig &config) {
			AutoMetricsController::instance().on_sdk_lifecycle(initialized, config);
		});

		if (hub.is_initialized()) {
			if (const std::optional<core::ObserveConfig> active = hub.active_config();
				active.has_value()) {
				AutoMetricsController::instance().on_sdk_lifecycle(true, *active);
			}
		}
	} catch (...) {
	}
}

void unregister_auto_metrics_integration() noexcept {
	try {
		AutoMetricsController::instance().stop_and_detach();
	} catch (...) {
	}
}

std::optional<uint64_t> query_process_resident_memory_bytes() noexcept {
	return core::query_process_resident_memory_bytes();
}

} // namespace observe::integrations
