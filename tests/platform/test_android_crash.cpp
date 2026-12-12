// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "platform/observe_android_jni.h"
#include "platform/observe_crash_android.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using observe::core::CrashArtifactKind;
using observe::core::CrashArtifactRecord;
using observe::core::ErrorCode;
using observe::core::Status;
using observe::platform::AndroidBridgeCallbacks;
using observe::platform::AndroidLifecycleState;
using observe::platform::AndroidNativeHttpResult;
using observe::platform::AndroidProcessStateSummary;
using observe::platform::create_android_http_adapter;
using observe::platform::decode_android_lifecycle_state;
using observe::platform::encode_android_process_state_summary;
using observe::platform::format_elf_build_id_as_debug_id;
using observe::platform::format_hex_bytes_lower;
using observe::platform::format_instruction_address;
using observe::platform::get_android_bridge_snapshot;
using observe::platform::kMaxAndroidProcessStateSummaryBytes;
using observe::platform::kMaxAndroidRecoveryArtifactJsonBytes;
using observe::platform::marshal_android_http_response;
using observe::platform::notify_android_lifecycle_state;
using observe::platform::notify_android_metadata_json;
using observe::platform::notify_android_recovery_artifact;
using observe::platform::notify_android_recovery_directory;
using observe::platform::parse_android_process_state_summary;
using observe::platform::parse_android_recovery_artifact_json;
using observe::platform::redact_android_http_diagnostic;
using observe::platform::reset_android_bridge_state_for_tests;
using observe::platform::set_android_bridge_callbacks;
using observe::transport::HttpRequest;
using observe::transport::HttpResponse;

} // namespace

TEST_CASE("ELF GNU build-ID formats into canonical Observe 36-char lowercase UUID") {
	// 20-byte SHA-1 GNU build-ID; first 16 bytes follow ELF LE/BE UUID byte-swap rules.
	const std::array<uint8_t, 20> build_id = {
		0x01, 0x23, 0x45, 0x67,				// [0:4] LE -> 67452301
		0x89, 0xab,							// [4:6] LE -> ab89
		0xcd, 0xef,							// [6:8] LE -> efcd
		0x10, 0x32,							// [8:10] BE -> 1032
		0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe, // [10:16] BE -> 547698badcfe
		0xaa, 0xbb, 0xcc, 0xdd,				// trailing SHA-1 bytes kept in code_id only
	};

	const std::string debug_id = format_elf_build_id_as_debug_id(build_id);
	CHECK(debug_id == "67452301-ab89-efcd-1032-547698badcfe");
	CHECK(debug_id.size() == 36U);

	const std::string code_id = format_hex_bytes_lower(build_id);
	CHECK(code_id == "0123456789abcdef1032547698badcfeaabbccdd");

	// Short build-IDs (< 16 bytes) fail closed to an empty debug_id.
	const std::array<uint8_t, 15> short_id = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
	CHECK(format_elf_build_id_as_debug_id(short_id).empty());

	// Raw instruction addresses preserve exact value (Observe performs non-leaf -1 adjustment).
	CHECK(format_instruction_address(0U) == "0x0");
	CHECK(format_instruction_address(0x0000007f8a12345cULL) == "0x7f8a12345c");
}

TEST_CASE("Android ProcessStateSummary codec stays within 128 bytes and matches Java format") {
	AndroidProcessStateSummary input;
	input.version = 1;
	input.session_id = "12345678-1234-4123-8123-123456789abc";
	input.process_id = 4242;
	input.release = "2.4.1+build.99";
	input.environment = "production";

	const std::vector<uint8_t> encoded = encode_android_process_state_summary(input);
	REQUIRE(encoded.size() <= kMaxAndroidProcessStateSummaryBytes);
	const std::string as_text(encoded.begin(), encoded.end());
	CHECK(as_text == "v1|12345678-1234-4123-8123-123456789abc|4242|2.4.1+build.99|production");

	const auto decoded = parse_android_process_state_summary(encoded);
	REQUIRE(decoded.has_value());
	CHECK(*decoded == input);

	// Oversized fields truncate cleanly at <= 128 bytes while preserving session_id and PID.
	AndroidProcessStateSummary huge;
	huge.session_id = "12345678-1234-4123-8123-123456789abc";
	huge.process_id = 98765;
	huge.release = "rel-" + std::string(180U, 'r');
	huge.environment = "env-" + std::string(180U, 'e');

	const std::vector<uint8_t> huge_encoded = encode_android_process_state_summary(huge);
	REQUIRE(huge_encoded.size() <= kMaxAndroidProcessStateSummaryBytes);
	const auto huge_decoded = parse_android_process_state_summary(huge_encoded);
	REQUIRE(huge_decoded.has_value());
	CHECK(huge_decoded->session_id == huge.session_id);
	CHECK(huge_decoded->process_id == huge.process_id);

	// Reject malformed and > 128 byte payloads fail-closed.
	const std::vector<uint8_t> oversized(kMaxAndroidProcessStateSummaryBytes + 1U, 'a');
	CHECK_FALSE(parse_android_process_state_summary(oversized).has_value());
	const std::string bad_version = "v2|sess|123|1.0|prod";
	CHECK_FALSE(parse_android_process_state_summary(
					std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(bad_version.data()),
											 bad_version.size()))
					.has_value());
	const std::string bad_pid = "v1|sess|notanumber|1.0|prod";
	CHECK_FALSE(parse_android_process_state_summary(
					std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(bad_pid.data()),
											 bad_pid.size()))
					.has_value());
}

TEST_CASE("Android recovery artifact JSON parser handles JVM, ANR, ExitInfo, and native crashes") {
	SUBCASE("JVM uncaught exception artifact") {
		const std::string json = R"json({
			"schema_version": 1,
			"recovery_id": "11111111-2222-4333-8444-555555555555",
			"frozen_event_id": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
			"dedupe_key": "jvm:sess-1:4321",
			"kind": "android_jvm_exception",
			"timestamp_seconds": 1700000123.456,
			"signal_or_exception_type": "java.lang.RuntimeException",
			"message": "top crash",
			"mechanism_type": "UncaughtExceptionHandler",
			"fatal": true,
			"frozen_metadata": {
				"session_id": "sess-1",
				"session_started_seconds": 1700000000.0,
				"service": "game-client",
				"environment": "production",
				"release": "1.2.3",
				"os_name": "Android",
				"os_version": "15",
				"architecture": "arm64-v8a",
				"device_model": "Pixel 9",
				"process_id": "4321"
			},
			"exceptions": [
				{
					"type": "java.lang.RuntimeException",
					"value": "top crash",
					"module": "java.lang",
					"mechanism_type": "UncaughtExceptionHandler",
					"handled": false,
					"frames": [
						{
							"module": "games.cafecito.demo.Gameplay",
							"filename": "Gameplay.java",
							"function": "tick",
							"line_number": 99,
							"native_method": false,
							"in_app": true
						}
					]
				}
			],
			"threads": [
				{
					"id": 7,
					"name": "GameWorker",
					"crashed": true,
					"current": true,
					"frames": []
				}
			],
			"raw_attachment_filename": "trace.txt",
			"raw_attachment_content_type": "text/plain",
			"raw_attachment_base64": "aGVsbG8="
		})json";

		CrashArtifactRecord record;
		const Status status = parse_android_recovery_artifact_json(json, record);
		REQUIRE(status.ok());
		CHECK(record.recovery_id == "11111111-2222-4333-8444-555555555555");
		CHECK(record.frozen_event_id == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
		CHECK(record.kind == CrashArtifactKind::AndroidJvmException);
		CHECK(record.fatal);
		CHECK(record.frozen_metadata.session_id == "sess-1");
		CHECK(record.frozen_metadata.common.release == "1.2.3");
		CHECK(record.frozen_metadata.architecture == "arm64-v8a");
		REQUIRE(record.exceptions.size() == 1U);
		CHECK(record.exceptions[0].type == "java.lang.RuntimeException");
		REQUIRE(record.exceptions[0].frames.size() == 1U);
		CHECK(record.exceptions[0].frames[0].line_number == 99);
		CHECK(record.exceptions[0].frames[0].in_app);
		REQUIRE(record.threads.size() == 1U);
		CHECK(record.threads[0].id == "7");
		CHECK(record.threads[0].crashed);
		CHECK(record.raw_attachment_filename == "trace.txt");
		CHECK(std::string(record.raw_attachment_bytes.begin(), record.raw_attachment_bytes.end()) ==
			  "hello");
	}

	SUBCASE("Native Android POSIX crash artifact with raw addresses and ELF debug_images") {
		const std::string json = R"json({
			"schema_version": 1,
			"recovery_id": "22222222-3333-4444-8555-666666666666",
			"frozen_event_id": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
			"kind": "native_crash",
			"signal_or_exception_type": "SIGSEGV",
			"message": "Fatal native signal SIGSEGV at 0x0",
			"mechanism_type": "signalhandler",
			"fatal": true,
			"exceptions": [
				{
					"type": "SIGSEGV",
					"value": "Fatal native signal",
					"mechanism_type": "signalhandler",
					"handled": false,
					"frames": [
						{"instruction_addr": "0x7f12345678"},
						{"instruction_addr": "0x7f12345900"}
					]
				}
			],
			"debug_images": [
				{
					"type": "elf",
					"debug_id": "67452301-ab89-efcd-1032-547698badcfe",
					"code_id": "0123456789abcdef1032547698badcfe",
					"code_file": "/data/app/libobserve.so",
					"image_addr": "0x7f12300000",
					"image_size": 1048576,
					"image_vmaddr": "0x0"
				}
			]
		})json";

		CrashArtifactRecord record;
		const Status status = parse_android_recovery_artifact_json(json, record);
		REQUIRE(status.ok());
		CHECK(record.kind == CrashArtifactKind::NativeCrash);
		REQUIRE(record.exceptions.size() == 1U);
		REQUIRE(record.exceptions[0].frames.size() == 2U);
		CHECK(record.exceptions[0].frames[0].instruction_address == "0x7f12345678");
		CHECK(record.exceptions[0].frames[1].instruction_address == "0x7f12345900");
		REQUIRE(record.debug_images.size() == 1U);
		CHECK(record.debug_images[0].type == "elf");
		CHECK(record.debug_images[0].debug_id == "67452301-ab89-efcd-1032-547698badcfe");
		CHECK(record.debug_images[0].image_address == 0x7f12300000ULL);
		CHECK(record.debug_images[0].image_size == 1048576ULL);
	}

	SUBCASE("Rejects malformed, oversized, invalid debug_id, and deeply nested payloads") {
		CrashArtifactRecord record;
		CHECK_FALSE(parse_android_recovery_artifact_json("", record).ok());
		CHECK_FALSE(parse_android_recovery_artifact_json("{invalid", record).ok());
		CHECK_FALSE(parse_android_recovery_artifact_json("[]", record).ok());

		const std::string oversized(kMaxAndroidRecoveryArtifactJsonBytes + 16U, ' ');
		CHECK(parse_android_recovery_artifact_json(oversized, record).code ==
			  ErrorCode::SizeLimitExceeded);

		std::string too_deep;
		for (int i = 0; i < 40; ++i) {
			too_deep += "{\"a\":";
		}
		too_deep += "1";
		for (int i = 0; i < 40; ++i) {
			too_deep += "}";
		}
		CHECK(parse_android_recovery_artifact_json(too_deep, record).code ==
			  ErrorCode::DepthLimitExceeded);

		const std::string bad_debug_id = R"json({
			"schema_version": 1,
			"recovery_id": "rec-1",
			"kind": "native_crash",
			"debug_images": [{"type": "elf", "debug_id": "NOT-A-VALID-UUID"}]
		})json";
		CHECK_FALSE(parse_android_recovery_artifact_json(bad_debug_id, record).ok());
	}
}

TEST_CASE("Android JNI HTTP response marshalling, redaction, and cancellation") {
	SUBCASE("Marshals headers, enforces response size cap, and redacts credentials") {
		AndroidNativeHttpResult native;
		native.status_code = 200;
		native.header_keys = {"content-type", "retry-after", ""};
		native.header_values = {"application/json", "30"};
		native.body.assign(1024U, static_cast<uint8_t>('Z'));
		native.diagnostic = "request failed auth_key=supersecret123, token=tok999";

		const HttpResponse response = marshal_android_http_response(native, 256U);
		CHECK(response.status_code == 200);
		CHECK(response.headers.size() == 2U);
		CHECK(response.headers[0].first == "content-type");
		CHECK(response.headers[1].second == "30");
		CHECK(response.body.size() == 256U);
		CHECK(response.response_truncated);
		CHECK(response.request_transmitted);
		CHECK(response.diagnostic.find("supersecret123") == std::string::npos);
		CHECK(response.diagnostic.find("tok999") == std::string::npos);
		CHECK(response.diagnostic.find("[REDACTED]") != std::string::npos);
		CHECK(redact_android_http_diagnostic("project_key=abc123") == "project_key=[REDACTED]");

		// Lost acknowledgement: status_code == 0 with network_error == true preserves
		// request_transmitted == true from Java HttpURLConnection output transmission.
		AndroidNativeHttpResult lost_ack;
		lost_ack.status_code = 0;
		lost_ack.network_error = true;
		lost_ack.request_transmitted = true;
		lost_ack.diagnostic = "EOF reading response after body sent";
		const HttpResponse lost_ack_resp = marshal_android_http_response(lost_ack, 256U);
		CHECK(lost_ack_resp.status_code == 0);
		CHECK(lost_ack_resp.network_error);
		CHECK(lost_ack_resp.request_transmitted);

		// True offline: status_code == 0 with request_transmitted == false remains false.
		AndroidNativeHttpResult offline;
		offline.status_code = 0;
		offline.network_error = true;
		offline.request_transmitted = false;
		offline.diagnostic = "ConnectException";
		const HttpResponse offline_resp = marshal_android_http_response(offline, 256U);
		CHECK(offline_resp.status_code == 0);
		CHECK(offline_resp.network_error);
		CHECK_FALSE(offline_resp.request_transmitted);
	}

	SUBCASE("Delegating adapter forwards cross-thread cancellation promptly") {
		std::mutex mu;
		std::condition_variable cv;
		bool started = false;
		bool cancelled_on_java = false;
		int64_t cancelled_id = 0;

		auto adapter = create_android_http_adapter(
			[&](int64_t request_id, const HttpRequest & /*req*/) -> AndroidNativeHttpResult {
				std::unique_lock<std::mutex> lock(mu);
				started = true;
				cv.notify_all();
				cv.wait_for(lock, std::chrono::seconds(2), [&]() { return cancelled_on_java; });
				AndroidNativeHttpResult res;
				res.cancelled = cancelled_on_java && (cancelled_id == request_id);
				return res;
			},
			[&](int64_t request_id) {
				std::lock_guard<std::mutex> lock(mu);
				cancelled_on_java = true;
				cancelled_id = request_id;
				cv.notify_all();
			});

		std::atomic<bool> cancel_flag{false};
		HttpRequest req;
		req.url = "https://observe.example.test/api/proj/envelope/";
		req.max_response_bytes = 65536U;

		HttpResponse outcome;
		std::thread worker([&]() { outcome = adapter->send(req, cancel_flag); });

		{
			std::unique_lock<std::mutex> lock(mu);
			REQUIRE(cv.wait_for(lock, std::chrono::seconds(2), [&]() { return started; }));
		}
		cancel_flag.store(true, std::memory_order_release);
		worker.join();

		CHECK(outcome.cancelled);
		CHECK(cancelled_on_java);
		CHECK(cancelled_id > 0);
	}
}

TEST_CASE("Android JNI bridge notifications update snapshot and invoke callbacks safely") {
	reset_android_bridge_state_for_tests();

	AndroidLifecycleState last_state = AndroidLifecycleState::Created;
	std::string last_meta;
	std::string last_dir;
	std::vector<std::string> seen_artifacts;

	AndroidBridgeCallbacks callbacks;
	callbacks.on_lifecycle_changed = [&](AndroidLifecycleState state) { last_state = state; };
	callbacks.on_metadata_updated = [&](const std::string &meta) { last_meta = meta; };
	callbacks.on_recovery_directory_ready = [&](const std::string &dir) { last_dir = dir; };
	callbacks.on_recovery_artifact_discovered = [&](const std::string &path) {
		seen_artifacts.push_back(path);
	};
	set_android_bridge_callbacks(std::move(callbacks));

	CHECK(decode_android_lifecycle_state(2) == AndroidLifecycleState::Resumed);
	CHECK(decode_android_lifecycle_state(999) == AndroidLifecycleState::Created);

	notify_android_lifecycle_state(3);
	notify_android_metadata_json("{\"os_name\":\"Android\",\"api_level\":35}");
	notify_android_recovery_directory("/data/user/0/games.cafecito.demo/files/observe_recovery");
	notify_android_recovery_artifact(
		"/data/user/0/games.cafecito.demo/files/observe_recovery/a.observe-recovery.json");

	const auto snapshot = get_android_bridge_snapshot();
	CHECK(snapshot.lifecycle_state == AndroidLifecycleState::Paused);
	CHECK(last_state == AndroidLifecycleState::Paused);
	CHECK(last_meta == "{\"os_name\":\"Android\",\"api_level\":35}");
	CHECK(snapshot.recovery_directory == last_dir);
	REQUIRE(snapshot.discovered_artifacts.size() == 1U);
	REQUIRE(seen_artifacts.size() == 1U);

	int observer_calls = 0;
	bool last_registered = false;
	bool last_anr_active = false;
	observe::platform::set_android_bridge_state_observer(
		[&](const observe::platform::AndroidBridgeSnapshot &snap) {
			++observer_calls;
			last_registered = snap.bridge_registered;
			last_anr_active = snap.anr_watchdog_active;
		});
	// ANR watchdog state remains fail-closed while bridge is not registered.
	observe::platform::notify_android_anr_watchdog_state(true);
	CHECK(observer_calls == 1);
	CHECK_FALSE(last_anr_active);
	CHECK_FALSE(get_android_bridge_snapshot().anr_watchdog_active);

	observe::platform::notify_android_bridge_registration_for_tests(true);
	CHECK(observer_calls == 2);
	CHECK(last_registered);
	CHECK(get_android_bridge_snapshot().bridge_registered);
	CHECK_FALSE(get_android_bridge_snapshot().anr_watchdog_active);

	observe::platform::notify_android_anr_watchdog_state(true);
	CHECK(observer_calls == 3);
	CHECK(last_anr_active);
	CHECK(get_android_bridge_snapshot().anr_watchdog_active);

	// Suspending the watchdog clears ANR availability while keeping bridge registered.
	observe::platform::notify_android_anr_watchdog_state(false);
	CHECK(observer_calls == 4);
	CHECK_FALSE(last_anr_active);
	CHECK(get_android_bridge_snapshot().bridge_registered);
	CHECK_FALSE(get_android_bridge_snapshot().anr_watchdog_active);

	// Re-arming ANR and unregistering bridge clears both bridge and ANR state.
	observe::platform::notify_android_anr_watchdog_state(true);
	CHECK(get_android_bridge_snapshot().anr_watchdog_active);

	// Updating AndroidBridgeCallbacks must not clobber the bridge state observer.
	set_android_bridge_callbacks(AndroidBridgeCallbacks{});
	observe::platform::notify_android_bridge_registration_for_tests(false);
	CHECK(observer_calls == 6);
	CHECK_FALSE(last_registered);
	CHECK_FALSE(last_anr_active);
	CHECK_FALSE(get_android_bridge_snapshot().bridge_registered);
	CHECK_FALSE(get_android_bridge_snapshot().anr_watchdog_active);

	reset_android_bridge_state_for_tests();
}
