// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "api/observe_crash_recovery_coordinator.h"
#include "api/observe_delivery_backend_sink.h"
#include "api/observe_runtime_hub.h"
#include "core/observe_ids.h"
#include "core/observe_recovery_ledger.h"
#include "platform/observe_fs.h"
#include "transport/observe_http.h"
#include "transport/observe_spool.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#else
#include "../windows/filesystem_fixture.h"
#include "platform/observe_windows_sources.h"
#endif

namespace {

using namespace observe::api;
using namespace observe::core;
using namespace observe::transport;

struct TempDirGuard {
	std::filesystem::path path;

	explicit TempDirGuard(std::string_view suffix) {
		const auto [status, id] = generate_event_id();
		REQUIRE(status.ok());
		path = std::filesystem::temp_directory_path() /
			   ("observe-crash-recovery-test-" + std::string(suffix) + "-" + id);
		std::filesystem::create_directories(path);
	}

	~TempDirGuard() {
		std::error_code ec;
		std::filesystem::remove_all(path, ec);
	}
};

struct RecordedHttpRequest {
	std::string url;
	std::string body_text;
};

class ScriptedHttpAdapter final : public HttpTransportAdapter {
public:
	std::mutex mutex;
	std::vector<RecordedHttpRequest> requests;
	std::atomic<int> mode{200}; // 200 = ok, 429 = rate-limited, 0 = offline, -1 = lost ack
	std::vector<int> scripted_modes;
	size_t scripted_cursor = 0U;

	[[nodiscard]] HttpResponse send(const HttpRequest &request,
									const std::atomic<bool> &cancel_flag) override {
		if (cancel_flag.load(std::memory_order_acquire)) {
			HttpResponse resp{};
			resp.cancelled = true;
			return resp;
		}
		int current_mode = mode.load(std::memory_order_acquire);
		{
			std::lock_guard<std::mutex> lock(mutex);
			requests.push_back(RecordedHttpRequest{
				.url = request.url,
				.body_text = std::string(reinterpret_cast<const char *>(request.body.data()),
										 request.body.size()),
			});
			if (scripted_cursor < scripted_modes.size()) {
				current_mode = scripted_modes[scripted_cursor++];
			}
		}
		HttpResponse resp{};
		if (current_mode == 200) {
			resp.status_code = 200;
			resp.request_transmitted = true;
		} else if (current_mode == 429) {
			resp.status_code = 429;
			resp.request_transmitted = true;
			resp.diagnostic = "rate limited";
		} else if (current_mode == 4291) {
			resp.status_code = 429;
			resp.timed_out = true;
			resp.request_transmitted = true;
			resp.response_truncated = true;
			resp.diagnostic = "rate limited response body timed out";
		} else if (current_mode == -1) {
			resp.network_error = true;
			resp.request_transmitted = true;
			resp.diagnostic = "simulated lost acknowledgement";
		} else {
			resp.network_error = true;
			resp.request_transmitted = false;
			resp.diagnostic = "simulated offline network";
		}
		return resp;
	}

	std::vector<RecordedHttpRequest> snapshot_requests() {
		std::lock_guard<std::mutex> lock(mutex);
		return requests;
	}
};

ObserveConfig make_config(const std::filesystem::path &spool_dir,
						  std::string project_id = "proj_runtime_26") {
	ObserveConfig cfg{};
	cfg.enabled = true;
	cfg.endpoint = "https://ingest.observe.example.com";
	cfg.project_id = std::move(project_id);
	cfg.project_key = "obs_test_secret_key_0123456789";
	REQUIRE(observe::platform::path_to_utf8(spool_dir, cfg.spool_directory).ok());
	cfg.auto_session_tracking = false;
	cfg.native_crash_capture_enabled = true;
	cfg.flush_interval_ms = 50U;
	cfg.common.service = "crash-runtime-test";
	cfg.common.environment = "test";
	cfg.common.release = "1.2.3";
	return cfg;
}

CrashArtifactRecord make_crash_artifact(std::string_view recovery_id,
										std::string_view project_identity,
										std::string_view session_id) {
	CrashArtifactRecord artifact{};
	artifact.recovery_id = std::string(recovery_id);
	artifact.frozen_event_id = "11223344556677889900aabbccddeeff";
	artifact.kind = CrashArtifactKind::NativeCrash;
	artifact.timestamp_seconds = 1765460000.0;
	artifact.signal_or_exception_type = "SIGSEGV";
	artifact.message = "Fatal signal SIGSEGV";
	artifact.mechanism_type = "signalhandler";
	artifact.fatal = true;
	artifact.frozen_metadata.project_identity = std::string(project_identity);
	artifact.frozen_metadata.session_id = std::string(session_id);
	artifact.frozen_metadata.session_started_seconds = session_id.empty() ? 0.0 : 1765459900.0;
	artifact.frozen_metadata.common.service = "crash-runtime-test";
	artifact.frozen_metadata.common.environment = "test";
	artifact.frozen_metadata.common.release = "1.2.3";
	artifact.frozen_metadata.os_name = "Linux";
	artifact.frozen_metadata.architecture = "x86_64";

	ExceptionRecord exc{};
	exc.type = "SIGSEGV";
	exc.value = "Fatal signal SIGSEGV";
	exc.mechanism_type = "signalhandler";
	exc.handled = false;
	StackFrameRecord frame{};
	frame.instruction_address = "0x555555555123";
	frame.address_mode = "abs";
	frame.package = "/opt/game/fixture.so";
	exc.frames.push_back(frame);
	artifact.exceptions.push_back(std::move(exc));

	artifact.raw_attachment_filename = "crash-sample.obsraw";
	artifact.raw_attachment_content_type = "application/octet-stream";
	artifact.raw_attachment_type = "event.attachment";
	artifact.raw_attachment_bytes = {0x4FU, 0x42U, 0x53U, 0x43U, 0x01U, 0x02U};
	return artifact;
}

std::size_t count_env_files(const std::filesystem::path &spool_dir) {
	std::size_t count = 0U;
	std::error_code ec;
	if (!std::filesystem::exists(spool_dir, ec)) {
		return 0U;
	}
	for (const auto &entry : std::filesystem::directory_iterator(spool_dir, ec)) {
		if (entry.is_regular_file() && entry.path().extension() == ".env") {
			++count;
		}
	}
	return count;
}

} // namespace

TEST_CASE("Crash recovery uses the UTF-8 spool root and refuses invalid paths before install") {
	TempDirGuard tmp("utf8");
	const auto spool = tmp.path / u8"保存-🌲";
	auto config = make_config(spool);
	std::filesystem::path installed;
	std::string diagnostic;
	CrashRecoveryCoordinator coordinator(
		[&](SeverityLevel, std::string message) { diagnostic = std::move(message); });
	CrashPlatformHooks hooks{};
	hooks.install_handler = [&](const CrashPlatformInstallRequest &req) {
		installed = req.raw_crash_directory;
		return Status::success();
	};
	coordinator.set_platform_hooks(hooks);
	SUBCASE("Unicode path") {
		coordinator.prepare_runtime_context(config, 1);
		coordinator.start_capture_and_recovery(config, nullptr, std::nullopt, false, 1);
		CHECK(installed == spool / "recovery" / "raw");
	}
	SUBCASE("Malformed path is not treated as an empty in-memory path") {
		config.spool_directory += "/\xff";
		coordinator.prepare_runtime_context(config, 1);
		coordinator.start_capture_and_recovery(config, nullptr, std::nullopt, false, 1);
		CHECK(installed.empty());
		CHECK_FALSE(diagnostic.empty());
	}
}

TEST_CASE("CrashRecoveryCoordinator respects disabled/editor/debugger policies, rolls back failed "
		  "installs, and prevents duplicate callbacks across reinitialization") {
	TempDirGuard tmp("policy-reinit");
	auto http = std::make_shared<ScriptedHttpAdapter>();

	ObserveRuntimeHub hub;
	hub.set_backend_sink(create_delivery_engine_backend_sink(http));

	std::atomic<int> install_calls{0};
	std::atomic<int> uninstall_calls{0};
	std::atomic<int> attach_calls{0};
	std::atomic<int> detach_calls{0};
	Status next_install_status = Status::success();

	CrashPlatformHooks hooks{};
	hooks.install_handler = [&](const CrashPlatformInstallRequest &req) -> Status {
		install_calls.fetch_add(1, std::memory_order_relaxed);
		if (req.running_in_editor && !req.crash_capture_in_editor) {
			return Status::failure(ErrorCode::Disabled, "suppressed in editor");
		}
		return next_install_status;
	};
	hooks.uninstall_handler = [&]() -> Status {
		uninstall_calls.fetch_add(1, std::memory_order_relaxed);
		return Status::success();
	};
	hooks.attach_live_callbacks = [&](std::function<void(const std::string &)>) {
		attach_calls.fetch_add(1, std::memory_order_relaxed);
	};
	hooks.detach_live_callbacks = [&]() { detach_calls.fetch_add(1, std::memory_order_relaxed); };
	hub.set_crash_platform_hooks(hooks);

	// 1. Disabled capture never arms handler.
	{
		ObserveConfig cfg = make_config(tmp.path / "disabled");
		cfg.native_crash_capture_enabled = false;
		REQUIRE(hub.initialize(cfg).ok());
		CHECK(install_calls.load() == 0);
		CHECK_FALSE(hub.is_crash_handler_installed());
		CHECK_FALSE(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == "none");
		REQUIRE(hub.shutdown(2000U).ok());
	}

	// 2. Editor policy suppresses handler installation by default.
	{
		hub.set_running_in_editor(true);
		ObserveConfig cfg = make_config(tmp.path / "editor");
		cfg.crash_capture_in_editor = false;
		REQUIRE(hub.initialize(cfg).ok());
		CHECK(install_calls.load() == 1);
		CHECK_FALSE(hub.is_crash_handler_installed());
		CHECK_FALSE(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == "none");
		REQUIRE(hub.shutdown(2000U).ok());
		hub.set_running_in_editor(false);
	}

	// 3. Failed install rolls back partial state, emits bounded diagnostic, and leaves ordinary
	// telemetry delivery usable.
	{
		next_install_status = Status::failure(ErrorCode::InternalError, "sigaction failed");
		ObserveConfig cfg = make_config(tmp.path / "failed-install");
		REQUIRE(hub.initialize(cfg).ok());
		CHECK_FALSE(hub.is_crash_handler_installed());
		CHECK_FALSE(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == "none");
		CHECK(uninstall_calls.load() == 1);

		EventRecord event{};
		event.message = "ordinary telemetry still works";
		REQUIRE(hub.capture_event(event).accepted());
		REQUIRE(hub.flush(3000U).ok());

		const auto requests = http->snapshot_requests();
		CHECK_FALSE(requests.empty());

		bool saw_warning = false;
		for (const MainThreadEvent &ev : hub.drain_main_thread_events()) {
			if (ev.kind == MainThreadEvent::Kind::SdkDiagnostic &&
				ev.message.find("Native crash handler installation failed") != std::string::npos) {
				saw_warning = true;
			}
		}
		CHECK(saw_warning);
		REQUIRE(hub.shutdown(2000U).ok());
	}

	// 4. Clean initialize -> shutdown -> reinitialize -> shutdown pairs attach/detach and
	// install/uninstall strictly 1:1 without duplicating callbacks.
	{
		next_install_status = Status::success();
		install_calls.store(0);
		uninstall_calls.store(0);
		attach_calls.store(0);
		detach_calls.store(0);

		ObserveConfig cfg = make_config(tmp.path / "reinit");
		REQUIRE(hub.initialize(cfg).ok());
		CHECK(hub.is_crash_handler_installed());
		CHECK(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == default_platform_crash_backend_id());
		CHECK(install_calls.load() == 1);
		CHECK(attach_calls.load() == 1);
		REQUIRE(hub.shutdown(2000U).ok());
		CHECK_FALSE(hub.is_crash_handler_installed());
		CHECK_FALSE(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == "none");
		CHECK(uninstall_calls.load() == 1);
		CHECK(detach_calls.load() == 1);

		REQUIRE(hub.initialize(cfg).ok());
		CHECK(hub.is_crash_handler_installed());
		CHECK(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == default_platform_crash_backend_id());
		CHECK(install_calls.load() == 2);
		CHECK(attach_calls.load() == 2);
		REQUIRE(hub.shutdown(2000U).ok());
		CHECK_FALSE(hub.platform_capabilities().native_crash_capture);
		CHECK(hub.version_info().crash_backend == "none");
		CHECK(uninstall_calls.load() == 2);
		CHECK(detach_calls.load() == 2);
	}
}

TEST_CASE("CrashRecoveryCoordinator freezes session updates on start, rotation, and end") {
	TempDirGuard tmp("session-freeze");
	auto http = std::make_shared<ScriptedHttpAdapter>();

	ObserveRuntimeHub hub;
	hub.set_backend_sink(create_delivery_engine_backend_sink(http));

	std::mutex meta_mutex;
	std::vector<FrozenSessionMetadata> observed_metadata;

	CrashPlatformHooks hooks{};
	hooks.install_handler = [&](const CrashPlatformInstallRequest &req) -> Status {
		std::lock_guard<std::mutex> lock(meta_mutex);
		observed_metadata.push_back(req.frozen_metadata);
		return Status::success();
	};
	hooks.update_frozen_metadata = [&](const FrozenSessionMetadata &meta) -> Status {
		std::lock_guard<std::mutex> lock(meta_mutex);
		observed_metadata.push_back(meta);
		return Status::success();
	};
	hooks.uninstall_handler = []() { return Status::success(); };
	hub.set_crash_platform_hooks(hooks);

	ObserveConfig cfg = make_config(tmp.path / "spool");
	cfg.auto_session_tracking = true;
	REQUIRE(hub.initialize(cfg).ok());

	std::string first_session_id;
	{
		std::lock_guard<std::mutex> lock(meta_mutex);
		REQUIRE(observed_metadata.size() == 1U);
		CHECK(is_valid_uuid(observed_metadata[0].session_id));
		CHECK(observed_metadata[0].project_identity ==
			  compute_project_identity(cfg.endpoint, cfg.project_id));
		first_session_id = observed_metadata[0].session_id;
	}

	// Rotating session clears old session then installs new session ID.
	REQUIRE(hub.start_session().ok());
	std::string second_session_id;
	{
		std::lock_guard<std::mutex> lock(meta_mutex);
		REQUIRE(observed_metadata.size() >= 3U);
		CHECK(observed_metadata[1].session_id.empty());
		CHECK(is_valid_uuid(observed_metadata[2].session_id));
		CHECK(observed_metadata[2].session_id != first_session_id);
		second_session_id = observed_metadata[2].session_id;
	}

	// Ending session clears frozen session ID so subsequent crashes invent no session.
	REQUIRE(hub.end_session().ok());
	{
		std::lock_guard<std::mutex> lock(meta_mutex);
		CHECK(observed_metadata.back().session_id.empty());
		CHECK(observed_metadata.back().session_started_seconds == 0.0);
	}

	REQUIRE(hub.shutdown(2000U).ok());
}

TEST_CASE("CrashRecoveryCoordinator handles offline relaunch, spool reconciliation without "
		  "duplication, bounded Godot signal overflow, and post-ack suppression") {
	TempDirGuard tmp("e2e-recovery");
	const std::filesystem::path spool_dir = tmp.path / "spool";
	ObserveConfig cfg = make_config(spool_dir);
	const std::string project_id_hash = compute_project_identity(cfg.endpoint, cfg.project_id);
	const std::string tracked_session_id = "aaaaaaaa-1111-4222-8333-bbbbbbbbbbbb";

	std::atomic<bool> raw_artifact_present{true};
	std::atomic<int> cleanup_calls{0};

	auto make_hooks = [&]() {
		CrashPlatformHooks hooks{};
		hooks.install_handler = [](const CrashPlatformInstallRequest &) {
			return Status::success();
		};
		hooks.uninstall_handler = []() { return Status::success(); };
		hooks.discover_artifacts = [&](const std::filesystem::path &,
									   const std::filesystem::path &) {
			PlatformArtifactDiscoveryResult res{};
			if (raw_artifact_present.load(std::memory_order_acquire)) {
				res.artifacts.push_back(DiscoveredPlatformArtifact{
					.artifact =
						make_crash_artifact("rec-e2e-1", project_id_hash, tracked_session_id),
					.source_token = "crash-e2e-1.obsraw",
				});
			}
			return res;
		};
		hooks.cleanup_source_artifact = [&](const std::filesystem::path &,
											std::string_view token) -> Status {
			if (token == "crash-e2e-1.obsraw") {
				cleanup_calls.fetch_add(1, std::memory_order_relaxed);
				raw_artifact_present.store(false, std::memory_order_release);
			}
			return Status::success();
		};
		return hooks;
	};

	// Launch 1 (offline): artifact is staged and durably spooled, NOT acknowledged or deleted.
	{
		auto http = std::make_shared<ScriptedHttpAdapter>();
		http->mode.store(0, std::memory_order_release);

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg).ok());
		// Offline delivery always fails, so the flush result cannot stand in for startup recovery
		// completion. Await it explicitly before shutdown, which cancels discovery still in flight.
		REQUIRE(hub.wait_for_startup_recovery_for_testing(10000U));
		(void)hub.flush(400U);
		REQUIRE(hub.shutdown(2000U).ok());

		CHECK(raw_artifact_present.load(std::memory_order_acquire));
		CHECK(cleanup_calls.load() == 0);
		CHECK(count_env_files(spool_dir) == 1U);

		RecoveryLedger verify_ledger(spool_dir / "recovery");
		REQUIRE(verify_ledger.initialize().status.ok());
		const auto entry = verify_ledger.find_entry("rec-e2e-1");
		REQUIRE(entry.has_value());
		CHECK(entry->state == RecoveryLedgerState::Accepted);
		CHECK(entry->crashed_session_emitted);
		REQUIRE(entry->active_intent.has_value());
		CHECK(entry->active_intent->spool_committed);
	}

	// Launch 2 (online, with intentionally tiny bounded Godot signal & DeliveryEngine outcome
	// buffers!): reconciles existing spool entry without scheduling a second copy, delivers it
	// once, persists acknowledgement independently of signal overflow, and cleans up source file.
	{
		auto http = std::make_shared<ScriptedHttpAdapter>();
		http->mode.store(200, std::memory_order_release);

		DeliveryEngineHooks engine_hooks{};
		engine_hooks.max_outcomes_override = 2U;

		ObserveRuntimeHub hub;
		hub.set_max_pending_main_thread_events_for_testing(1U);
		hub.set_backend_sink(create_delivery_engine_backend_sink(http, &engine_hooks));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg).ok());

		// Flood ordinary events to overflow bounded signal buffers while recovery is completing.
		for (int idx = 0; idx < 12; ++idx) {
			EventRecord flood{};
			flood.message = "flood-event-" + std::to_string(idx);
			(void)hub.capture_event(flood);
		}
		REQUIRE(hub.flush(5000U).ok());
		REQUIRE(hub.shutdown(2000U).ok());

		// Verify the recovered crash event was sent strictly ONCE (existing spool reconciled, no
		// duplicate copy scheduled) with its crashed session.
		int recovery_post_count = 0;
		for (const RecordedHttpRequest &req : http->snapshot_requests()) {
			if (req.body_text.find("11223344556677889900aabbccddeeff") != std::string::npos) {
				++recovery_post_count;
				CHECK(req.body_text.find(tracked_session_id) != std::string::npos);
				CHECK(req.body_text.find("\"status\":\"crashed\"") != std::string::npos);
			}
		}
		CHECK(recovery_post_count == 1);
		CHECK_FALSE(raw_artifact_present.load(std::memory_order_acquire));
		CHECK(cleanup_calls.load() == 1);
		CHECK(count_env_files(spool_dir) == 0U);

		RecoveryLedger verify_ledger(spool_dir / "recovery");
		REQUIRE(verify_ledger.initialize().status.ok());
		const auto entry = verify_ledger.find_entry("rec-e2e-1");
		REQUIRE(entry.has_value());
		CHECK(entry->state == RecoveryLedgerState::Acknowledged);
		CHECK(verify_ledger.list_pending().empty());
	}

	// Launch 3 (post-ack): zero recovery HTTP traffic emitted.
	{
		auto http = std::make_shared<ScriptedHttpAdapter>();
		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg).ok());
		REQUIRE(hub.flush(2000U).ok());
		REQUIRE(hub.shutdown(2000U).ok());

		CHECK(http->snapshot_requests().empty());
	}
}

TEST_CASE("Startup recovery staging completes under slow discovery when awaited rather than "
		  "raced against a fixed flush budget") {
	TempDirGuard tmp("slow-discovery");
	const std::filesystem::path spool_dir = tmp.path / "spool";
	ObserveConfig cfg = make_config(spool_dir);
	const std::string project_id_hash = compute_project_identity(cfg.endpoint, cfg.project_id);
	const std::string tracked_session_id = "aaaaaaaa-1111-4222-8333-cccccccccccc";

	// Discovery slower than any short flush budget, reproducing a loaded or sanitizer-instrumented
	// CI runner where the startup recovery worker has not finished when shutdown is requested.
	constexpr auto kDiscoveryDelay = std::chrono::milliseconds(300);
	constexpr uint32_t kTooShortFlushMs = 50U;
	constexpr uint32_t kRecoveryWaitMs = 10000U;

	CrashPlatformHooks hooks{};
	hooks.install_handler = [](const CrashPlatformInstallRequest &) { return Status::success(); };
	hooks.uninstall_handler = []() { return Status::success(); };
	hooks.discover_artifacts = [&](const std::filesystem::path &, const std::filesystem::path &) {
		std::this_thread::sleep_for(kDiscoveryDelay);
		PlatformArtifactDiscoveryResult res{};
		res.artifacts.push_back(DiscoveredPlatformArtifact{
			.artifact = make_crash_artifact("slow-disc-1", project_id_hash, tracked_session_id),
			.source_token = "slow-disc-1.obsraw",
		});
		return res;
	};

	auto http = std::make_shared<ScriptedHttpAdapter>();
	http->mode.store(0, std::memory_order_release);

	ObserveRuntimeHub hub;
	hub.set_backend_sink(create_delivery_engine_backend_sink(http));
	hub.set_crash_platform_hooks(hooks);
	REQUIRE(hub.initialize(cfg).ok());

	// A flush shorter than discovery cannot report completion, and its failure is the only signal
	// that staging is still in flight. Offline delivery makes the result unusable for that purpose.
	const Status early_flush = hub.flush(kTooShortFlushMs);
	CHECK_FALSE(early_flush.ok());

	// Awaiting the startup recovery signal itself is what makes staging deterministic.
	REQUIRE(hub.wait_for_startup_recovery_for_testing(kRecoveryWaitMs));
	REQUIRE(hub.shutdown(2000U).ok());

	CHECK(count_env_files(spool_dir) == 1U);

	RecoveryLedger verify_ledger(spool_dir / "recovery");
	REQUIRE(verify_ledger.initialize().status.ok());
	const auto entry = verify_ledger.find_entry("slow-disc-1");
	REQUIRE(entry.has_value());
	CHECK(entry->state == RecoveryLedgerState::Accepted);
	CHECK(entry->crashed_session_emitted);
	REQUIRE(entry->active_intent.has_value());
	CHECK(entry->active_intent->spool_committed);
}

TEST_CASE("Shutdown during startup discovery preserves crash evidence however the race resolves") {
	TempDirGuard tmp("slow-discovery-cancel");
	const std::filesystem::path spool_dir = tmp.path / "spool";
	ObserveConfig cfg = make_config(spool_dir);
	const std::string project_id_hash = compute_project_identity(cfg.endpoint, cfg.project_id);

	// A handshake puts shutdown and the discovery worker in contention deterministically: the hook
	// reports that it is inside discovery and the test starts shutdown only after seeing that.
	//
	// Which side wins from there is legitimately scheduler-dependent, and both resolutions are
	// correct: either discovery is cancelled and nothing is staged, or it completes and the
	// artifact is staged for the offline spool. What must hold either way is at-least-once -
	// nothing is acknowledged and the raw artifact is never deleted - so that is what is asserted.
	// Pinning one resolution here would reintroduce exactly the flake this suite is fixing.
	std::mutex handshake_mutex;
	std::condition_variable handshake_cv;
	bool entered_discovery = false;
	bool shutdown_started = false;
	std::atomic<int> cleanup_calls{0};
	std::atomic<int> discovery_calls{0};

	CrashPlatformHooks hooks{};
	hooks.install_handler = [](const CrashPlatformInstallRequest &) { return Status::success(); };
	hooks.uninstall_handler = []() { return Status::success(); };
	hooks.discover_artifacts = [&](const std::filesystem::path &, const std::filesystem::path &) {
		discovery_calls.fetch_add(1, std::memory_order_relaxed);
		{
			std::unique_lock<std::mutex> lock(handshake_mutex);
			entered_discovery = true;
			handshake_cv.notify_all();
			// Bounded so a failed expectation in the test can never hang the suite.
			(void)handshake_cv.wait_for(lock, std::chrono::seconds(10),
										[&]() { return shutdown_started; });
		}
		PlatformArtifactDiscoveryResult res{};
		res.artifacts.push_back(DiscoveredPlatformArtifact{
			.artifact = make_crash_artifact("slow-disc-cancel-1", project_id_hash, std::string()),
			.source_token = "slow-disc-cancel-1.obsraw",
		});
		return res;
	};
	hooks.cleanup_source_artifact = [&](const std::filesystem::path &, std::string_view) -> Status {
		cleanup_calls.fetch_add(1, std::memory_order_relaxed);
		return Status::success();
	};

	auto http = std::make_shared<ScriptedHttpAdapter>();
	http->mode.store(0, std::memory_order_release);

	ObserveRuntimeHub hub;
	hub.set_backend_sink(create_delivery_engine_backend_sink(http));
	hub.set_crash_platform_hooks(hooks);
	REQUIRE(hub.initialize(cfg).ok());

	{
		std::unique_lock<std::mutex> lock(handshake_mutex);
		REQUIRE(handshake_cv.wait_for(lock, std::chrono::seconds(10),
									  [&]() { return entered_discovery; }));
		// Released before shutdown blocks on joining the worker, so the two cannot deadlock.
		shutdown_started = true;
		handshake_cv.notify_all();
	}

	// Shutting down without awaiting requests cancellation of discovery that is still in flight.
	// The offline transport cannot acknowledge anything either way, so the artifact survives for a
	// later healthy launch whichever side wins.
	REQUIRE(hub.shutdown(2000U).ok());
	CHECK(discovery_calls.load() == 1);
	CHECK(cleanup_calls.load() == 0);

	RecoveryLedger verify_ledger(spool_dir / "recovery");
	REQUIRE(verify_ledger.initialize().status.ok());
	const auto entry = verify_ledger.find_entry("slow-disc-cancel-1");
	if (entry.has_value()) {
		// Discovery won the race: staged for a later launch, never acknowledged.
		CHECK(entry->state != RecoveryLedgerState::Acknowledged);
	}
}

TEST_CASE("CrashRecoveryCoordinator preserves spool and source when ack persistence fails and "
		  "fails closed on foreign project artifacts") {
	TempDirGuard tmp("fault-ack-foreign");
	const std::filesystem::path spool_dir = tmp.path / "spool";
	ObserveConfig cfg_a = make_config(spool_dir, "proj_alpha");
	ObserveConfig cfg_b = make_config(spool_dir, "proj_beta");
	const std::string id_a = compute_project_identity(cfg_a.endpoint, cfg_a.project_id);

	std::atomic<bool> raw_present{true};
	std::atomic<bool> fail_ledger_ack_write{false};

	auto make_hooks = [&]() {
		CrashPlatformHooks hooks{};
		hooks.install_handler = [](const CrashPlatformInstallRequest &) {
			return Status::success();
		};
		hooks.uninstall_handler = []() { return Status::success(); };
		hooks.discover_artifacts = [&](const std::filesystem::path &,
									   const std::filesystem::path &) {
			PlatformArtifactDiscoveryResult res{};
			if (raw_present.load(std::memory_order_acquire)) {
				res.artifacts.push_back(DiscoveredPlatformArtifact{
					.artifact = make_crash_artifact("rec-proj-a", id_a,
													"cccccccc-1111-4222-8333-dddddddddddd"),
					.source_token = "crash-proj-a.obsraw",
				});
			}
			return res;
		};
		hooks.cleanup_source_artifact = [&](const std::filesystem::path &,
											std::string_view) -> Status {
			raw_present.store(false, std::memory_order_release);
			return Status::success();
		};
		hooks.ledger_hooks.atomic_write_override = [&](const std::filesystem::path &path,
													   std::span<const uint8_t> bytes) -> Status {
			const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
			if (fail_ledger_ack_write.load(std::memory_order_acquire) &&
				path.filename() == "ledger.json" &&
				text.find("\"state\":\"acknowledged\"") != std::string_view::npos) {
				return Status::failure(ErrorCode::IoError, "injected ack persistence failure");
			}
			return observe::platform::atomic_write_file(path, bytes);
		};
		return hooks;
	};

	// Launch 1 (Project A): HTTP 200 arrives, but persisting acknowledgement to ledger.json fails!
	// Both spool file and raw artifact MUST remain preserved on disk, AND the preserved spool file
	// MUST have its already-accepted crashed session stripped so Launch 3 cannot emit a duplicate.
	{
		fail_ledger_ack_write.store(true, std::memory_order_release);
		auto http = std::make_shared<ScriptedHttpAdapter>();
		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg_a).ok());
		REQUIRE(hub.flush(5000U).ok());
		REQUIRE(hub.shutdown(2000U).ok());

		const auto reqs = http->snapshot_requests();
		REQUIRE(reqs.size() == 1U);
		CHECK(reqs[0].body_text.find("\"type\":\"session\"") != std::string::npos);
		CHECK(raw_present.load(std::memory_order_acquire));
		CHECK(count_env_files(spool_dir) == 1U);
	}

	// Launch 2 (Project B pointing at the SAME custom spool directory!):
	// Must fail closed: zero HTTP sends for Project A, and preserve both spool & raw artifact.
	{
		fail_ledger_ack_write.store(false, std::memory_order_release);
		auto http = std::make_shared<ScriptedHttpAdapter>();
		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg_b).ok());
		REQUIRE(hub.flush(2000U).ok());
		REQUIRE(hub.shutdown(2000U).ok());

		CHECK(http->snapshot_requests().empty());
		CHECK(raw_present.load(std::memory_order_acquire));
		CHECK(count_env_files(spool_dir) == 1U);
	}

	// Launch 3 (Project A recovers cleanly once ack write succeeds, WITHOUT a second crashed
	// session item).
	{
		auto http = std::make_shared<ScriptedHttpAdapter>();
		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg_a).ok());
		REQUIRE(hub.flush(5000U).ok());
		REQUIRE(hub.shutdown(2000U).ok());

		const auto reqs = http->snapshot_requests();
		REQUIRE(reqs.size() == 1U);
		CHECK(reqs[0].body_text.find("\"type\":\"event\"") != std::string::npos);
		CHECK(reqs[0].body_text.find("\"type\":\"session\"") == std::string::npos);
		CHECK_FALSE(raw_present.load(std::memory_order_acquire));
		CHECK(count_env_files(spool_dir) == 0U);
	}
}

TEST_CASE("Ambiguous lost-ack strips crashed session from retried and spooled recovery envelopes") {
	// 1. Direct unit verification of strip_session_items_from_envelope.
	{
		const std::string raw = "{\"event_id\":\"11223344556677889900aabbccddeeff\"}\n"
								"{\"type\":\"event\",\"length\":15}\n"
								"{\"ok\":\"event1\"}\n"
								"{\"type\":\"session\",\"length\":20}\n"
								"{\"status\":\"crashed\"}\n"
								"{\"type\":\"attachment\",\"length\":4}\n"
								"ABCD\n";
		const std::vector<uint8_t> bytes(raw.begin(), raw.end());
		const auto stripped = strip_session_items_from_envelope(bytes);
		REQUIRE(stripped.has_value());
		const std::string stripped_text(stripped->begin(), stripped->end());
		CHECK(stripped_text.find("\"type\":\"event\"") != std::string::npos);
		CHECK(stripped_text.find("{\"ok\":\"event1\"}") != std::string::npos);
		CHECK(stripped_text.find("\"type\":\"attachment\"") != std::string::npos);
		CHECK(stripped_text.find("ABCD") != std::string::npos);
		CHECK(stripped_text.find("\"type\":\"session\"") == std::string::npos);
		CHECK(stripped_text.find("\"status\":\"crashed\"") == std::string::npos);
	}

	// 2. End-to-end runtime test: offline preserves session, lost-ack strips session on retry and
	// across relaunch so server sees at most one crashed session item.
	TempDirGuard temp("lost-ack-session-strip");
	const auto spool_dir = temp.path / "spool";
	const ObserveConfig cfg = make_config(spool_dir, "proj_lost_ack");
	const std::string project_identity = compute_project_identity(cfg.endpoint, cfg.project_id);

	std::atomic<bool> raw_present{true};
	auto make_hooks = [&]() {
		CrashPlatformHooks hooks{};
		hooks.install_handler = [](const CrashPlatformInstallRequest &) {
			return Status::success();
		};
		hooks.uninstall_handler = []() { return Status::success(); };
		hooks.discover_artifacts = [&](const std::filesystem::path &,
									   const std::filesystem::path &) {
			PlatformArtifactDiscoveryResult res{};
			if (raw_present.load(std::memory_order_acquire)) {
				res.artifacts.push_back(DiscoveredPlatformArtifact{
					.artifact = make_crash_artifact("rec-lost-ack-1", project_identity,
													"eeeeeeee-1111-4222-8333-ffffffffffff"),
					.source_token = "crash-lost-ack.obsraw",
				});
			}
			return res;
		};
		hooks.cleanup_source_artifact = [&](const std::filesystem::path &,
											std::string_view) -> Status {
			raw_present.store(false, std::memory_order_release);
			return Status::success();
		};
		return hooks;
	};

	auto count_session_items = [](const std::vector<RecordedHttpRequest> &reqs) {
		size_t count = 0U;
		for (const auto &req : reqs) {
			if (req.body_text.find("\"type\":\"session\"") != std::string::npos) {
				++count;
			}
		}
		return count;
	};

	// Launch 1: true offline (request_transmitted == false). Session item MUST be preserved in
	// spool.
	{
		auto http = std::make_shared<ScriptedHttpAdapter>();
		http->mode.store(0, std::memory_order_release);
		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg).ok());
		// Delivery is intentionally failing here, so the flush result cannot stand in for
		// startup recovery completion. Await it before shutdown cancels discovery.
		REQUIRE(hub.wait_for_startup_recovery_for_testing(10000U));
		(void)hub.flush(5000U);
		REQUIRE(hub.shutdown(2000U).ok());

		CHECK(count_env_files(spool_dir) == 1U);
		CHECK(raw_present.load(std::memory_order_acquire));
	}

	// Launch 2: lost acknowledgement (request_transmitted == true).
	// Attempt 1 carries the crashed session; subsequent retries strip it and update the spool file.
	{
		auto http = std::make_shared<ScriptedHttpAdapter>();
		http->mode.store(-1, std::memory_order_release);
		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg).ok());
		// Delivery is intentionally failing here, so the flush result cannot stand in for
		// startup recovery completion. Await it before shutdown cancels discovery.
		REQUIRE(hub.wait_for_startup_recovery_for_testing(10000U));
		(void)hub.flush(5000U);
		REQUIRE(hub.shutdown(2000U).ok());

		const auto reqs = http->snapshot_requests();
		REQUIRE(reqs.size() >= 1U);
		CHECK(count_session_items(reqs) == 1U);
		CHECK(count_env_files(spool_dir) == 1U);
		CHECK(raw_present.load(std::memory_order_acquire));
	}

	// Launch 3: online (HTTP 200). Replayed spool file MUST contain the crash event but NO second
	// crashed session item, and must acknowledge and clean up.
	{
		auto http = std::make_shared<ScriptedHttpAdapter>();
		http->mode.store(200, std::memory_order_release);
		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http));
		hub.set_crash_platform_hooks(make_hooks());
		REQUIRE(hub.initialize(cfg).ok());
		REQUIRE(hub.flush(5000U).ok());
		REQUIRE(hub.shutdown(2000U).ok());

		const auto reqs = http->snapshot_requests();
		REQUIRE(reqs.size() == 1U);
		CHECK(reqs[0].body_text.find("\"type\":\"event\"") != std::string::npos);
		CHECK(reqs[0].body_text.find("\"type\":\"session\"") == std::string::npos);
		CHECK_FALSE(raw_present.load(std::memory_order_acquire));
		CHECK(count_env_files(spool_dir) == 0U);
	}
}

TEST_CASE("HTTP 429 retains crashed session across retry while failed spool strip falls back "
		  "without duplicating crashed sessions") {
	// 1. Explicit HTTP 429 followed by HTTP 200 MUST retain the crashed session on retry.
	{
		TempDirGuard temp("rate-limit-429-session");
		const auto spool_dir = temp.path / "spool";
		ObserveConfig cfg = make_config(spool_dir, "proj_429");
		cfg.max_attempts = 3U;
		const std::string project_identity = compute_project_identity(cfg.endpoint, cfg.project_id);

		std::atomic<bool> raw_present{true};
		CrashPlatformHooks hooks{};
		hooks.install_handler = [](const CrashPlatformInstallRequest &) {
			return Status::success();
		};
		hooks.uninstall_handler = []() { return Status::success(); };
		hooks.discover_artifacts = [&](const std::filesystem::path &,
									   const std::filesystem::path &) {
			PlatformArtifactDiscoveryResult res{};
			if (raw_present.load(std::memory_order_acquire)) {
				res.artifacts.push_back(DiscoveredPlatformArtifact{
					.artifact = make_crash_artifact("rec-429-1", project_identity,
													"12345678-1111-4222-8333-999999999999"),
					.source_token = "crash-429.obsraw",
				});
			}
			return res;
		};
		hooks.cleanup_source_artifact = [&](const std::filesystem::path &,
											std::string_view) -> Status {
			raw_present.store(false, std::memory_order_release);
			return Status::success();
		};

		auto http = std::make_shared<ScriptedHttpAdapter>();
		http->scripted_modes = {429, 4291, 200};
		DeliveryEngineHooks engine_hooks{};
		engine_hooks.base_backoff_ms = 1.0;
		engine_hooks.max_backoff_ms = 5.0;

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http, &engine_hooks));
		hub.set_crash_platform_hooks(hooks);
		REQUIRE(hub.initialize(cfg).ok());
		REQUIRE(hub.flush(5000U).ok());
		REQUIRE(hub.shutdown(2000U).ok());

		const auto reqs = http->snapshot_requests();
		REQUIRE(reqs.size() == 3U);
		CHECK(reqs[0].body_text.find("\"type\":\"session\"") != std::string::npos);
		CHECK(reqs[1].body_text.find("\"type\":\"session\"") != std::string::npos);
		CHECK(reqs[2].body_text.find("\"type\":\"session\"") != std::string::npos);
		CHECK_FALSE(raw_present.load(std::memory_order_acquire));
		CHECK(count_env_files(spool_dir) == 0U);
	}

	// 2. Lost ack when durable spool replacement fails (e.g., disk full):
	//    2a. Ledger writable -> records session_transmitted -> next launch strips via
	//        ProceedStripSession (strictly 1 crashed session).
	//    2b. Both spool replacement AND ledger write fail -> removes session-bearing spool ->
	//        next launch rebuilds event-only from staged artifact (strictly 1 crashed session).
	for (const bool fail_ledger_too : {false, true}) {
		TempDirGuard temp(fail_ledger_too ? "disk-full-both" : "disk-full-spool-only");
		const auto spool_dir = temp.path / "spool";
		ObserveConfig cfg = make_config(spool_dir, "proj_disk_full");
		cfg.max_attempts = 1U;
		const std::string project_identity = compute_project_identity(cfg.endpoint, cfg.project_id);

		std::atomic<bool> raw_present{true};
		std::atomic<bool> fail_spool_replace{false};
		std::atomic<bool> fail_ledger_session_tx{false};

		auto make_hooks = [&]() {
			CrashPlatformHooks hooks{};
			hooks.install_handler = [](const CrashPlatformInstallRequest &) {
				return Status::success();
			};
			hooks.uninstall_handler = []() { return Status::success(); };
			hooks.discover_artifacts = [&](const std::filesystem::path &,
										   const std::filesystem::path &) {
				PlatformArtifactDiscoveryResult res{};
				if (raw_present.load(std::memory_order_acquire)) {
					res.artifacts.push_back(DiscoveredPlatformArtifact{
						.artifact = make_crash_artifact("rec-disk-full", project_identity,
														"abcdef01-1111-4222-8333-fedcba987654"),
						.source_token = "crash-disk-full.obsraw",
					});
				}
				return res;
			};
			hooks.cleanup_source_artifact = [&](const std::filesystem::path &,
												std::string_view) -> Status {
				raw_present.store(false, std::memory_order_release);
				return Status::success();
			};
			hooks.ledger_hooks.atomic_write_override =
				[&](const std::filesystem::path &path, std::span<const uint8_t> bytes) -> Status {
				const std::string_view text(reinterpret_cast<const char *>(bytes.data()),
											bytes.size());
				if (fail_ledger_session_tx.load(std::memory_order_acquire) &&
					path.filename() == "ledger.json" &&
					text.find("\"session_transmitted\":true") != std::string_view::npos) {
					return Status::failure(ErrorCode::IoError, "injected full disk on ledger");
				}
				return observe::platform::atomic_write_file(path, bytes);
			};
			return hooks;
		};

		// Launch 1: lost ack after body transmitted; spool replacement fails with IoError.
		{
			fail_spool_replace.store(true, std::memory_order_release);
			fail_ledger_session_tx.store(fail_ledger_too, std::memory_order_release);

			auto http = std::make_shared<ScriptedHttpAdapter>();
			http->mode.store(-1, std::memory_order_release);
			DeliveryEngineHooks engine_hooks{};
			engine_hooks.spool_write_override = [&](const std::filesystem::path &path,
													std::span<const uint8_t> bytes) -> Status {
				if (fail_spool_replace.load(std::memory_order_acquire) &&
					std::filesystem::exists(path)) {
					return Status::failure(ErrorCode::IoError, "injected ENOSPC on spool replace");
				}
				return observe::platform::atomic_write_file(path, bytes);
			};

			ObserveRuntimeHub hub;
			hub.set_backend_sink(create_delivery_engine_backend_sink(http, &engine_hooks));
			hub.set_crash_platform_hooks(make_hooks());
			REQUIRE(hub.initialize(cfg).ok());
			// Delivery is intentionally failing here, so the flush result cannot stand in for
			// startup recovery completion. Await it before shutdown cancels discovery.
			REQUIRE(hub.wait_for_startup_recovery_for_testing(10000U));
			(void)hub.flush(5000U);
			REQUIRE(hub.shutdown(2000U).ok());

			const auto reqs = http->snapshot_requests();
			REQUIRE(reqs.size() == 1U);
			CHECK(reqs[0].body_text.find("\"type\":\"session\"") != std::string::npos);
			CHECK(raw_present.load(std::memory_order_acquire));
			if (fail_ledger_too) {
				CHECK(count_env_files(spool_dir) == 0U);
			} else {
				CHECK(count_env_files(spool_dir) == 1U);
			}
		}

		// Launch 2: disk healthy & online (HTTP 200). Must deliver crash event WITHOUT a second
		// crashed session item and cleanly acknowledge + delete source.
		{
			fail_spool_replace.store(false, std::memory_order_release);
			fail_ledger_session_tx.store(false, std::memory_order_release);

			auto http = std::make_shared<ScriptedHttpAdapter>();
			http->mode.store(200, std::memory_order_release);
			ObserveRuntimeHub hub;
			hub.set_backend_sink(create_delivery_engine_backend_sink(http));
			hub.set_crash_platform_hooks(make_hooks());
			REQUIRE(hub.initialize(cfg).ok());
			REQUIRE(hub.flush(5000U).ok());
			REQUIRE(hub.shutdown(2000U).ok());

			const auto reqs = http->snapshot_requests();
			REQUIRE(reqs.size() == 1U);
			CHECK(reqs[0].body_text.find("\"type\":\"event\"") != std::string::npos);
			CHECK(reqs[0].body_text.find("\"type\":\"session\"") == std::string::npos);
			CHECK_FALSE(raw_present.load(std::memory_order_acquire));
			CHECK(count_env_files(spool_dir) == 0U);
		}
	}

	// 3. When spool replacement, ledger persistence, AND spool removal all fail (e.g., read-only
	//    filesystem), DeliveryEngine MUST NOT silently report removal success: it emits an explicit
	//    error diagnostic and leaves the spool entry tracked for future removal attempts.
#if !defined(_WIN32)
	if (::geteuid() != 0U) {
		TempDirGuard temp("readonly-spool-remove-fail");
		const auto spool_dir = temp.path / "spool";
		ObserveConfig cfg = make_config(spool_dir, "proj_readonly");
		cfg.max_attempts = 1U;
		const std::string project_identity = compute_project_identity(cfg.endpoint, cfg.project_id);

		struct PermRestoreGuard {
			std::filesystem::path dir;
			~PermRestoreGuard() {
				std::error_code ec;
				std::filesystem::permissions(dir, std::filesystem::perms::owner_all,
											 std::filesystem::perm_options::replace, ec);
			}
		} restore_guard{spool_dir};

		std::atomic<bool> raw_present{true};
		std::atomic<bool> saw_remove_error_diagnostic{false};

		CrashPlatformHooks hooks{};
		hooks.install_handler = [](const CrashPlatformInstallRequest &) {
			return Status::success();
		};
		hooks.uninstall_handler = []() { return Status::success(); };
		hooks.discover_artifacts = [&](const std::filesystem::path &,
									   const std::filesystem::path &) {
			PlatformArtifactDiscoveryResult res{};
			if (raw_present.load(std::memory_order_acquire)) {
				res.artifacts.push_back(DiscoveredPlatformArtifact{
					.artifact = make_crash_artifact("rec-readonly-1", project_identity,
													"11112222-3333-4444-8555-666677778888"),
					.source_token = "crash-readonly.obsraw",
				});
			}
			return res;
		};
		hooks.cleanup_source_artifact = [&](const std::filesystem::path &,
											std::string_view) -> Status {
			raw_present.store(false, std::memory_order_release);
			return Status::success();
		};
		hooks.ledger_hooks.atomic_write_override = [&](const std::filesystem::path &path,
													   std::span<const uint8_t> bytes) -> Status {
			const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
			if (path.filename() == "ledger.json" &&
				text.find("\"session_transmitted\":true") != std::string_view::npos) {
				return Status::failure(ErrorCode::IoError, "read-only ledger");
			}
			return observe::platform::atomic_write_file(path, bytes);
		};

		auto http = std::make_shared<ScriptedHttpAdapter>();
		http->mode.store(-1, std::memory_order_release);
		DeliveryEngineHooks engine_hooks{};
		engine_hooks.after_spool_persist_hook = [&](const SpoolEntry &) {
			// Freeze spool directory read-only after initial commit so both atomic replacement and
			// unlink fail with EACCES.
			std::error_code ec;
			std::filesystem::permissions(
				spool_dir, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec,
				std::filesystem::perm_options::replace, ec);
		};

		ObserveRuntimeHub hub;
		hub.set_backend_sink(create_delivery_engine_backend_sink(http, &engine_hooks));
		hub.set_crash_platform_hooks(hooks);
		REQUIRE(hub.initialize(cfg).ok());
		// Delivery is intentionally failing here, so the flush result cannot stand in for
		// startup recovery completion. Await it before shutdown cancels discovery.
		REQUIRE(hub.wait_for_startup_recovery_for_testing(10000U));
		(void)hub.flush(5000U);
		for (const MainThreadEvent &event : hub.drain_main_thread_events()) {
			if (event.kind == MainThreadEvent::Kind::SdkDiagnostic &&
				event.diagnostic_level == SeverityLevel::Error &&
				event.message.find("failed to remove") != std::string::npos) {
				saw_remove_error_diagnostic.store(true, std::memory_order_release);
			}
		}
		REQUIRE(hub.shutdown(2000U).ok());
		for (const MainThreadEvent &event : hub.drain_main_thread_events()) {
			if (event.kind == MainThreadEvent::Kind::SdkDiagnostic &&
				event.diagnostic_level == SeverityLevel::Error &&
				event.message.find("failed to remove") != std::string::npos) {
				saw_remove_error_diagnostic.store(true, std::memory_order_release);
			}
		}

		std::error_code ec;
		std::filesystem::permissions(spool_dir, std::filesystem::perms::owner_all,
									 std::filesystem::perm_options::replace, ec);
		CHECK(saw_remove_error_diagnostic.load(std::memory_order_acquire));
		CHECK(count_env_files(spool_dir) == 1U);
	}
#endif
}

TEST_CASE("Default crash setup prepares private recovery storage before discovery") {
	TempDirGuard tmp("private-storage");
	const auto root = tmp.path / "recovery";
	const auto config = make_config(tmp.path);
	bool failed = false;
	CrashRecoveryCoordinator coordinator([&](SeverityLevel level, const std::string &message) {
		if (level == SeverityLevel::Error &&
			message.find("recovery storage") != std::string::npos) {
			failed = true;
		}
	});
	coordinator.prepare_runtime_context(config, 1);
	SUBCASE("first launch") {
		coordinator.start_capture_and_recovery(config, {}, {}, true, 1);
		CHECK_FALSE(failed);
		observe::platform::FileDirectory directory;
		CHECK(directory.open_private(root).ok());
		CHECK(directory.open_private(root / "quarantine").ok());
	}
	SUBCASE("unsafe parent") {
		TempDirGuard other("target");
#if defined(_WIN32)
		observe::test::make_junction(root, other.path);
#else
		std::filesystem::create_directory_symlink(other.path, root);
#endif
		coordinator.start_capture_and_recovery(config, {}, {}, true, 1);
		CHECK(failed);
		CHECK_FALSE(coordinator.is_handler_installed());
		CHECK(std::filesystem::is_empty(other.path));
	}
}

#if defined(_WIN32)
namespace {
// Run in a fresh copy of the test binary for each restart. Use the real platform
// hooks, spool, ledger and coordinator. Only HTTP is replaced.
void windows_recovery_phase(std::string_view phase, bool tracked) {
	using namespace observe::platform;
	const std::filesystem::path spool = tracked ? "tracked" : "minimal";
	auto config = make_config(spool);
	config.max_attempts = 1;
	auto project = compute_project_identity(config.endpoint, config.project_id);
	constexpr char recovery[] = "11111111-2222-4333-8444-555555555555";
	constexpr char event[] = "0123456789abcdef0123456789abcdef";
	constexpr char session[] = "aaaaaaaa-1111-4222-8333-bbbbbbbbbbbb";
	auto raw = spool / "recovery" / "raw";
	auto name = windows_source_name(project, recovery);
	FrozenSessionMetadata metadata;
	metadata.project_identity = project;
	metadata.common.release = "fixture@crash";
	metadata.common.environment = "before-restart";
	metadata.common.service = "original-service";
	if (tracked) {
		metadata.session_id = session;
		metadata.session_started_seconds = 1710000000;
	}
	auto frozen = freeze_windows_crash(metadata, recovery, event);
	std::vector<uint8_t> bytes(kWindowsArtifactLimit);
	WindowsFault fault{0xc0000005, 17, 0x180000f00ULL, 1710000002000000ULL, 7};
	auto size = encode_windows_minimum(bytes, frozen, fault);
	REQUIRE(size > 0);
	if (tracked) {
		const uint64_t pcs[] = {fault.pc, 0x180000e01ULL, 0x180000b02ULL};
		auto stack = encode_windows_stack(std::span(bytes).subspan(size),
										  std::span(bytes).first(size), pcs, {});
		REQUIRE(stack > 0);
		size += stack;
	}
	bytes.resize(size);
	if (phase == "offline") {
		FileDirectory directory;
		REQUIRE(directory.open_private(raw, true).ok());
		REQUIRE(directory.write(name, bytes).ok());
		REQUIRE(
			directory.write(windows_source_name(project, session), std::span(bytes).first(5)).ok());
		REQUIRE(directory.write(windows_source_name("unrelated", recovery), bytes).ok());
	}
	auto http = std::make_shared<ScriptedHttpAdapter>();
	http->mode = phase == "offline" ? 0 : phase == "lost" ? -1 : 200;
	ObserveRuntimeHub hub;
	hub.set_backend_sink(create_delivery_engine_backend_sink(http));
	REQUIRE(hub.initialize(config).ok());
	REQUIRE(hub.wait_for_startup_recovery_for_testing(10000U));
	(void)hub.flush(3000U);
	REQUIRE(hub.shutdown(3000U).ok());
	int deliveries = 0, session_posts = 0;
	for (const auto &req : http->snapshot_requests()) {
		const auto &body = req.body_text;
		if (body.find(event) == std::string::npos)
			continue;
		++deliveries;
		CHECK(body.find("fixture@crash") != std::string::npos);
		CHECK(body.find("before-restart") != std::string::npos);
		CHECK(body.find(std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size())) !=
			  std::string::npos);
		const auto pc = body.find("0x180000f00");
		const auto oldest = body.find("0x180000b02");
		CHECK(pc != std::string::npos);
		if (tracked) {
			const auto middle = body.find("0x180000e01");
			CHECK(oldest < middle);
			CHECK(middle < pc);
		} else
			CHECK(oldest == std::string::npos);
		if (body.find("\"status\":\"crashed\"") != std::string::npos) {
			CHECK(body.find(session) != std::string::npos);
			++session_posts;
		}
	}
	const bool acknowledged = phase == "online" || phase == "clean";
	if (phase == "clean")
		CHECK(deliveries == 0);
	else
		CHECK(deliveries >= 1);
	if (tracked && !acknowledged)
		CHECK(session_posts == 1);
	else
		CHECK(session_posts == 0);
	RecoveryLedger ledger(spool / "recovery");
	REQUIRE(ledger.initialize().status.ok());
	auto entry = ledger.find_entry(recovery);
	REQUIRE(entry);
	CHECK(entry->frozen_event_id == event);
	CHECK((entry->state == RecoveryLedgerState::Acknowledged) == acknowledged);
	CHECK(std::filesystem::exists(raw / name) == !acknowledged);
	CHECK(std::filesystem::exists(raw / windows_source_name("unrelated", recovery)));
	CHECK(std::filesystem::exists(spool / "recovery" / "quarantine" /
								  windows_source_name(project, session)));
	CHECK(count_env_files(spool) == (acknowledged ? 0 : 1));
}
} // namespace
TEST_CASE("Windows_recovery_process") {
	constexpr const char *phases[] = {"offline", "lost", "online", "clean"};
	// The parent's private scratch directory is the working directory in every child.
	if (const char *stage = std::getenv("OBSERVE_TEST_RECOVERY_PHASE")) {
		REQUIRE(std::find(std::begin(phases), std::end(phases), std::string_view(stage)) !=
				std::end(phases));
		windows_recovery_phase(stage, true);
		windows_recovery_phase(stage, false);
		return;
	}
	TempDirGuard tmp("restart");
	std::wstring executable(32768, 0);
	auto length = GetModuleFileNameW(nullptr, executable.data(), executable.size());
	REQUIRE(length > 0);
	REQUIRE(length < executable.size());
	executable.resize(length);
	for (auto phase : phases) {
		CAPTURE(phase);
		STARTUPINFOW startup{};
		startup.cb = sizeof startup;
		PROCESS_INFORMATION child{};
		auto line = L"\"" + executable + L"\" --test-case=Windows_recovery_process";
		REQUIRE(SetEnvironmentVariableA("OBSERVE_TEST_RECOVERY_PHASE", phase));
		BOOL created = CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, FALSE, 0,
									  nullptr, tmp.path.c_str(), &startup, &child);
		REQUIRE(SetEnvironmentVariableA("OBSERVE_TEST_RECOVERY_PHASE", nullptr));
		REQUIRE(created);
		CloseHandle(child.hThread);
		auto wait = WaitForSingleObject(child.hProcess, 45000);
		if (wait != WAIT_OBJECT_0)
			TerminateProcess(child.hProcess, 100);
		DWORD code = 0;
		auto read = GetExitCodeProcess(child.hProcess, &code);
		CloseHandle(child.hProcess);
		REQUIRE(wait == WAIT_OBJECT_0);
		REQUIRE(read);
		REQUIRE(code == 0);
	}
}
#endif
