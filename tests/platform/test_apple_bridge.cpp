// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "platform/observe_apple_bridge.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr const char *kSampleKSCrashMachJson = R"json({
  "report": {
    "id": "ks-mach-001",
    "timestamp": "2026-12-11T10:00:00.250Z",
    "type": "standard"
  },
  "system": {
    "CFBundleIdentifier": "games.cafecito.oakhaven",
    "CFBundleShortVersionString": "1.2.0",
    "CFBundleVersion": "24",
    "cpu_arch": "arm64",
    "machine": "Mac15,6",
    "process_id": 9001,
    "system_name": "macOS",
    "system_version": "15.2"
  },
  "user": {
    "observe_session_id": "11111111-2222-4333-8444-555555555555",
    "observe_session_started_seconds": 1765447100.5,
    "observe_service": "oakhaven-client",
    "observe_server_id": "apple-dev-01",
    "observe_environment": "production",
    "observe_release": "1.2.3",
    "observe_distribution": "25"
  },
  "binary_images": [
    {
      "cpu_type": 16777228,
      "cpu_subtype": 0,
      "image_addr": 4362076160,
      "image_vmaddr": 4294967296,
      "image_size": 4194304,
      "name": "/Applications/Oakhaven.app/Contents/MacOS/Oakhaven",
      "uuid": "A1B2C3D4-E5F6-4789-ABCD-0123456789EF"
    },
    {
      "cpu_type": 16777228,
      "cpu_subtype": 0,
      "image_addr": 6442450944,
      "image_size": 1048576,
      "name": "/usr/lib/libSystem.B.dylib",
      "uuid": "00112233445566778899AABBCCDDEEFF"
    }
  ],
  "crash": {
    "error": {
      "type": "mach",
      "reason": "KERN_INVALID_ADDRESS at 0x0",
      "is_fatal": true,
      "mach": {
        "exception": 1,
        "exception_name": "EXC_BAD_ACCESS",
        "code": 1,
        "code_name": "KERN_INVALID_ADDRESS"
      }
    },
    "threads": [
      {
        "index": 0,
        "name": "main",
        "crashed": true,
        "current_thread": true,
        "backtrace": {
          "contents": [
            {
              "instruction_addr": 4362084356,
              "object_addr": 4362076160,
              "object_name": "Oakhaven",
              "symbol_addr": 4362084096,
              "symbol_name": "game_tick"
            },
            {
              "instruction_addr": 4362088452,
              "object_addr": 4362076160,
              "object_name": "Oakhaven"
            }
          ],
          "skipped": 0
        }
      },
      {
        "index": 1,
        "dispatch_queue": "com.apple.root.default-qos",
        "crashed": false,
        "current_thread": false,
        "backtrace": {
          "contents": [
            {
              "instruction_addr": 6442455040,
              "object_name": "libSystem.B.dylib"
            }
          ],
          "skipped": 0
        }
      }
    ]
  }
})json";

constexpr const char *kSampleMetricKitJson = R"json({
  "timeStampBegin": "2026-12-10 10:00:00 +0000",
  "timeStampEnd": "2026-12-11 10:00:00 +0000",
  "crashDiagnostics": [
    {
      "applicationVersion": "2.1.0",
      "diagnosticMetaData": {
        "appBuildVersion": "777",
        "deviceType": "iPhone16,2",
        "osVersion": "iPhone OS 17.6 (21G80)",
        "platformArchitecture": "arm64",
        "pid": 5432,
        "bundleIdentifier": "games.cafecito.oakhaven"
      },
      "signal": 11,
      "exceptionType": 1,
      "terminationReason": "Namespace SIGNAL, Code 11 Segmentation fault: 11",
      "callStackTree": {
        "callStacks": [
          {
            "threadAttributed": true,
            "callStackRootFrames": [
              {
                "address": 4362080400,
                "binaryUUID": "F0E1D2C3-B4A5-4678-9ABC-DEF012345678",
                "binaryName": "Oakhaven",
                "offsetIntoBinaryTextSegment": 4240,
                "subFrames": [
                  {
                    "address": 4362084500,
                    "binaryUUID": "F0E1D2C3-B4A5-4678-9ABC-DEF012345678",
                    "binaryName": "Oakhaven",
                    "offsetIntoBinaryTextSegment": 8340
                  }
                ]
              }
            ]
          }
        ]
      }
    }
  ],
  "hangDiagnostics": [
    {
      "applicationVersion": "2.1.0",
      "hangDuration": "6.5 sec",
      "diagnosticMetaData": {
        "appBuildVersion": "777",
        "deviceType": "iPhone16,2",
        "osVersion": "iPhone OS 17.6 (21G80)",
        "platformArchitecture": "arm64",
        "pid": 5432
      },
      "callStackTree": {
        "callStacks": [
          {
            "threadAttributed": true,
            "callStackRootFrames": [
              {
                "address": 4362090000,
                "binaryUUID": "F0E1D2C3-B4A5-4678-9ABC-DEF012345678",
                "binaryName": "Oakhaven",
                "offsetIntoBinaryTextSegment": 13840
              }
            ]
          }
        ]
      }
    }
  ],
  "cpuExceptionDiagnostics": [
    {
      "applicationVersion": "2.1.0",
      "totalCPUTime": "91 sec",
      "diagnosticMetaData": {
        "appBuildVersion": "777",
        "deviceType": "iPhone16,2",
        "osVersion": "iPhone OS 17.6 (21G80)",
        "platformArchitecture": "arm64",
        "pid": 5432
      }
    }
  ],
  "diskWriteExceptionDiagnostics": [
    {
      "applicationVersion": "2.1.0",
      "totalWritesCaused": "1100 MB",
      "diagnosticMetaData": {
        "appBuildVersion": "777",
        "deviceType": "iPhone16,2",
        "osVersion": "iPhone OS 17.6 (21G80)",
        "platformArchitecture": "arm64",
        "pid": 5432
      }
    }
  ]
})json";

} // namespace

TEST_CASE("Apple UUID normalization enforces 36-char lowercase hyphenated format") {
	const auto from_upper =
		observe::platform::normalize_apple_debug_uuid("A1B2C3D4-E5F6-4789-ABCD-0123456789EF");
	REQUIRE(from_upper.has_value());
	CHECK(*from_upper == "a1b2c3d4-e5f6-4789-abcd-0123456789ef");
	CHECK(observe::platform::is_canonical_apple_debug_uuid(*from_upper));
	CHECK_FALSE(
		observe::platform::is_canonical_apple_debug_uuid("A1B2C3D4-E5F6-4789-ABCD-0123456789EF"));

	const auto from_compact =
		observe::platform::normalize_apple_debug_uuid("00112233445566778899AABBCCDDEEFF");
	REQUIRE(from_compact.has_value());
	CHECK(*from_compact == "00112233-4455-6677-8899-aabbccddeeff");

	CHECK_FALSE(observe::platform::normalize_apple_debug_uuid("").has_value());
	CHECK_FALSE(observe::platform::normalize_apple_debug_uuid("short").has_value());
	CHECK_FALSE(
		observe::platform::normalize_apple_debug_uuid("a1b2c3d4-e5f6-4789-abcd-0123456789eg")
			.has_value());
	CHECK_FALSE(
		observe::platform::normalize_apple_debug_uuid("a1b2c3d4e-5f6-4789-abcd-0123456789ef")
			.has_value());
}

TEST_CASE(
	"Apple instruction address formatting preserves exact raw address without subtracting 1") {
	CHECK(observe::platform::format_apple_instruction_address(0x104002004ULL) == "0x104002004");
	CHECK(observe::platform::format_apple_instruction_address(0ULL) == "0x0");
}

TEST_CASE("KSCrash JSON parser translates Mach crash, frames, images, and frozen metadata") {
	observe::core::CrashArtifactRecord record;
	const observe::core::Status status =
		observe::platform::parse_apple_kscrash_report_json(kSampleKSCrashMachJson, record);
	REQUIRE(status.ok());

	CHECK(record.recovery_id == "ks-mach-001");
	CHECK(record.kind == observe::core::CrashArtifactKind::NativeCrash);
	CHECK(record.fatal);
	CHECK(record.signal_or_exception_type == "EXC_BAD_ACCESS");
	CHECK(record.mechanism_type == "mach");
	CHECK(record.message == "KERN_INVALID_ADDRESS at 0x0");
	CHECK(record.timestamp_seconds > 1700000000.0);

	// Frozen userInfo metadata takes precedence over system fallback.
	CHECK(record.frozen_metadata.session_id == "11111111-2222-4333-8444-555555555555");
	CHECK(record.frozen_metadata.session_started_seconds == doctest::Approx(1765447100.5));
	CHECK(record.frozen_metadata.common.service == "oakhaven-client");
	CHECK(record.frozen_metadata.common.server_id == "apple-dev-01");
	CHECK(record.frozen_metadata.common.environment == "production");
	CHECK(record.frozen_metadata.common.release == "1.2.3");
	CHECK(record.frozen_metadata.common.distribution == "25");
	CHECK(record.frozen_metadata.os_name == "macOS");
	CHECK(record.frozen_metadata.os_version == "15.2");
	CHECK(record.frozen_metadata.architecture == "arm64");
	CHECK(record.frozen_metadata.device_model == "Mac15,6");
	CHECK(record.frozen_metadata.process_id == "9001");

	// Debug images normalized to canonical 36-char lowercase UUIDs.
	REQUIRE(record.debug_images.size() == 2U);
	CHECK(record.debug_images[0U].type == "macho");
	CHECK(record.debug_images[0U].debug_id == "a1b2c3d4-e5f6-4789-abcd-0123456789ef");
	CHECK(record.debug_images[0U].code_id == "a1b2c3d4e5f64789abcd0123456789ef");
	CHECK(record.debug_images[0U].image_address == 4362076160ULL);
	CHECK(record.debug_images[0U].image_vm_address == 4294967296ULL);
	CHECK(record.debug_images[0U].image_size == 4194304ULL);
	CHECK(record.debug_images[1U].debug_id == "00112233-4455-6677-8899-aabbccddeeff");

	// Threads and raw instruction addresses preserved without pre-subtracting 1.
	REQUIRE(record.threads.size() == 2U);
	CHECK(record.threads[0U].crashed);
	CHECK(record.threads[0U].current);
	REQUIRE(record.threads[0U].frames.size() == 2U);
	CHECK(record.threads[0U].frames[0U].instruction_address == "0x104002004");
	CHECK(record.threads[0U].frames[0U].symbol_address == "0x104001f00");
	CHECK(record.threads[0U].frames[0U].function == "game_tick");
	CHECK(record.threads[0U].frames[1U].instruction_address == "0x104003004");

	REQUIRE(record.exceptions.size() == 1U);
	CHECK(record.exceptions[0U].frames.size() == 2U);
	CHECK_FALSE(record.exceptions[0U].handled);

	CHECK(record.raw_attachment_filename == "kscrash-report.json");
	CHECK(record.raw_attachment_content_type == "application/json");
	CHECK(record.raw_attachment_bytes.size() == std::string_view(kSampleKSCrashMachJson).size());
}

TEST_CASE("KSCrash hang parser enforces timeout threshold and handles fatal watchdog hangs") {
	constexpr const char *kRecoveredShortHang = R"json({
      "report": { "id": "hang-short-1", "timestamp": 1765447200000000 },
      "crash": {
        "error": {
          "type": "hang",
          "is_fatal": false,
          "hang": {
            "hang_start_nanos": 1000000000,
            "hang_end_nanos": 2500000000,
            "hang_recovered": true
          }
        },
        "threads": []
      }
    })json";

	observe::core::CrashArtifactRecord record;
	observe::platform::AppleKSCrashParseOptions options;
	options.hang_timeout_milliseconds = 5000U;
	const observe::core::Status filtered =
		observe::platform::parse_apple_kscrash_report_json(kRecoveredShortHang, record, options);
	CHECK(filtered.code == observe::core::ErrorCode::FilteredOut);

	options.hang_timeout_milliseconds = 1000U;
	const observe::core::Status accepted =
		observe::platform::parse_apple_kscrash_report_json(kRecoveredShortHang, record, options);
	REQUIRE(accepted.ok());
	CHECK(record.kind == observe::core::CrashArtifactKind::AppleHang);
	CHECK_FALSE(record.fatal);
	CHECK(record.mechanism_type == "apple_watchdog");
}

TEST_CASE("KSCrash parser rejects malformed JSON, invalid UUIDs, oversize, and deep nesting") {
	observe::core::CrashArtifactRecord record;

	CHECK(observe::platform::parse_apple_kscrash_report_json("", record).code ==
		  observe::core::ErrorCode::InvalidArgument);
	CHECK(observe::platform::parse_apple_kscrash_report_json("{not valid", record).code ==
		  observe::core::ErrorCode::InvalidArgument);
	CHECK(observe::platform::parse_apple_kscrash_report_json("{} trailing", record).code ==
		  observe::core::ErrorCode::InvalidArgument);

	observe::platform::AppleKSCrashParseOptions small_limit;
	small_limit.max_report_bytes = 32U;
	CHECK(observe::platform::parse_apple_kscrash_report_json(kSampleKSCrashMachJson, record,
															 small_limit)
			  .code == observe::core::ErrorCode::SizeLimitExceeded);

	std::string deep_json(100U, '[');
	deep_json.append(100U, ']');
	CHECK(observe::platform::parse_apple_kscrash_report_json(deep_json, record).code ==
		  observe::core::ErrorCode::DepthLimitExceeded);

	constexpr const char *kBadUuidReport = R"json({
      "report": { "id": "bad-uuid-1" },
      "binary_images": [
        { "image_addr": 4096, "image_size": 4096, "name": "App", "uuid": "not-a-valid-uuid" }
      ],
      "crash": { "error": { "type": "signal" }, "threads": [] }
    })json";
	CHECK(observe::platform::parse_apple_kscrash_report_json(kBadUuidReport, record).code ==
		  observe::core::ErrorCode::InvalidArgument);
}

TEST_CASE("MetricKit parser translates all diagnostic categories and deduplicates hangs") {
	std::vector<observe::core::CrashArtifactRecord> records;
	observe::platform::AppleMetricKitParseOptions all_options;
	all_options.watchdog_hang_tracking_enabled = false;
	const observe::core::Status all_status =
		observe::platform::parse_apple_metrickit_diagnostic_json(kSampleMetricKitJson, records,
																 all_options);
	REQUIRE(all_status.ok());
	REQUIRE(records.size() == 4U);

	const observe::core::CrashArtifactRecord &crash = records[0U];
	CHECK(crash.kind == observe::core::CrashArtifactKind::AppleMetricKit);
	CHECK(crash.fatal);
	CHECK(crash.signal_or_exception_type == "MetricKitCrash(SIG11)");
	CHECK(crash.mechanism_type == "apple_metrickit_crash");
	CHECK(crash.frozen_metadata.os_name == "iOS");
	CHECK(crash.frozen_metadata.os_version == "17.6");
	CHECK(crash.frozen_metadata.architecture == "arm64");
	CHECK(crash.frozen_metadata.device_model == "iPhone16,2");
	CHECK(crash.frozen_metadata.common.release == "2.1.0");
	CHECK(crash.frozen_metadata.common.distribution == "777");
	CHECK(crash.frozen_metadata.process_id == "5432");

	REQUIRE(crash.threads.size() == 1U);
	REQUIRE(crash.threads[0U].frames.size() == 2U);
	CHECK(crash.threads[0U].frames[0U].instruction_address == "0x104001090");
	CHECK(crash.threads[0U].frames[1U].instruction_address == "0x104002094");

	REQUIRE(crash.debug_images.size() == 1U);
	CHECK(crash.debug_images[0U].debug_id == "f0e1d2c3-b4a5-4678-9abc-def012345678");
	CHECK(crash.debug_images[0U].image_address == 4362076160ULL);
	CHECK(crash.debug_images[0U].code_file == "Oakhaven");

	// With watchdog hang tracking enabled, MetricKit hangs are suppressed to prevent duplicates.
	observe::platform::AppleMetricKitParseOptions dedup_options;
	dedup_options.watchdog_hang_tracking_enabled = true;
	dedup_options.deduplicate_hangs_with_watchdog = true;
	const observe::core::Status dedup_status =
		observe::platform::parse_apple_metrickit_diagnostic_json(kSampleMetricKitJson, records,
																 dedup_options);
	REQUIRE(dedup_status.ok());
	REQUIRE(records.size() == 3U);
	for (const auto &entry : records) {
		CHECK(entry.mechanism_type != "apple_metrickit_hang");
	}
}

TEST_CASE("MetricKit parser rejects malformed JSON, invalid UUIDs, and oversize payloads") {
	std::vector<observe::core::CrashArtifactRecord> records;
	CHECK(observe::platform::parse_apple_metrickit_diagnostic_json("", records).code ==
		  observe::core::ErrorCode::InvalidArgument);
	CHECK(observe::platform::parse_apple_metrickit_diagnostic_json("{bad", records).code ==
		  observe::core::ErrorCode::InvalidArgument);

	observe::platform::AppleMetricKitParseOptions tiny_limit;
	tiny_limit.max_payload_bytes = 16U;
	CHECK(observe::platform::parse_apple_metrickit_diagnostic_json(kSampleMetricKitJson, records,
																   tiny_limit)
			  .code == observe::core::ErrorCode::SizeLimitExceeded);

	constexpr const char *kBadMetricKitUuid = R"json({
      "crashDiagnostics": [
        {
          "callStackTree": {
            "callStacks": [
              {
                "threadAttributed": true,
                "callStackRootFrames": [
                  { "address": 4096, "binaryUUID": "zzzz-bad", "binaryName": "App" }
                ]
              }
            ]
          }
        }
      ]
    })json";
	CHECK(
		observe::platform::parse_apple_metrickit_diagnostic_json(kBadMetricKitUuid, records).code ==
		observe::core::ErrorCode::InvalidArgument);
}

TEST_CASE("SwiftGodot single-embedding validation enforces SwiftGodotEmbed sole ownership") {
	const auto valid = observe::platform::validate_swiftgodot_single_embedding({
		"/Applications/Game.app/Contents/Frameworks/SwiftGodot.framework/SwiftGodot",
		"/Applications/Game.app/Contents/PlugIns/libobserve.macos.template_release.arm64.dylib",
	});
	CHECK(valid.valid);
	CHECK(valid.expected_owner == "SwiftGodotEmbed");
	CHECK(valid.detected_paths.size() == 1U);

	const auto bundled_in_observe = observe::platform::validate_swiftgodot_single_embedding({
		"/Game/addons/observe/bin/macos/SwiftGodot.framework/SwiftGodot",
	});
	CHECK_FALSE(bundled_in_observe.valid);

	const auto duplicate = observe::platform::validate_swiftgodot_single_embedding({
		"/Game.app/Contents/Frameworks/SwiftGodot.framework/SwiftGodot",
		"/Game.app/Contents/PlugIns/Alt/SwiftGodot.framework/SwiftGodot",
	});
	CHECK_FALSE(duplicate.valid);
}

TEST_CASE("Apple bridge parser is thread-safe under concurrent calls") {
	std::atomic<int> failures{0};
	std::vector<std::thread> workers;
	workers.reserve(4U);

	for (int idx = 0; idx < 4; ++idx) {
		workers.emplace_back([&failures]() {
			for (int iter = 0; iter < 25; ++iter) {
				observe::core::CrashArtifactRecord ks_record;
				if (!observe::platform::parse_apple_kscrash_report_json(kSampleKSCrashMachJson,
																		ks_record)
						 .ok()) {
					failures.fetch_add(1, std::memory_order_relaxed);
				}
				std::vector<observe::core::CrashArtifactRecord> mk_records;
				if (!observe::platform::parse_apple_metrickit_diagnostic_json(kSampleMetricKitJson,
																			  mk_records)
						 .ok()) {
					failures.fetch_add(1, std::memory_order_relaxed);
				}
			}
		});
	}

	for (std::thread &worker : workers) {
		worker.join();
	}
	CHECK(failures.load(std::memory_order_relaxed) == 0);
}

#ifdef __APPLE__
TEST_CASE("Apple host metadata and Mach-O binary image enumeration succeed on Darwin") {
	const observe::platform::AppleBridgeCapabilities caps =
		observe::platform::query_apple_bridge_capabilities();
	CHECK(caps.kscrash_supported);
	CHECK(caps.metrickit_supported);
	CHECK(caps.macho_enumeration_supported);
	CHECK(caps.swiftgodot_embedding_owner == "SwiftGodotEmbed");
	CHECK_FALSE(caps.bundles_swiftgodot_framework);

	const observe::platform::AppleHostMetadata meta =
		observe::platform::query_apple_host_metadata();
	CHECK(meta.available);
	CHECK((meta.os_name == "macOS" || meta.os_name == "iOS"));
	CHECK_FALSE(meta.os_version.empty());
	CHECK((meta.architecture == "arm64" || meta.architecture == "x86_64"));
	CHECK_FALSE(meta.device_model.empty());
	CHECK(meta.physical_memory_bytes > 0U);
	CHECK(meta.processor_count > 0U);
	CHECK(meta.process_id > 0);

	const std::vector<observe::core::DebugImageRecord> images =
		observe::platform::enumerate_apple_macho_images();
	REQUIRE_FALSE(images.empty());
	bool found_sized_image = false;
	std::vector<std::string> image_paths;
	image_paths.reserve(images.size());
	for (const observe::core::DebugImageRecord &image : images) {
		CHECK(image.type == "macho");
		CHECK(observe::platform::is_canonical_apple_debug_uuid(image.debug_id));
		CHECK(image.code_id.size() == 32U);
		CHECK(image.image_address != 0U);
		CHECK_FALSE(image.code_file.empty());
		if (image.image_size > 0U) {
			found_sized_image = true;
		}
		image_paths.push_back(image.code_file);
	}
	CHECK(found_sized_image);
	CHECK(observe::platform::validate_swiftgodot_single_embedding(image_paths).valid);
}
#else
TEST_CASE("Apple runtime bridge probe reports unloaded on non-Apple targets") {
	const observe::platform::AppleBridgeRuntimeStatus runtime =
		observe::platform::query_apple_bridge_runtime_status();
	CHECK_FALSE(runtime.loaded);
	CHECK_FALSE(runtime.valid);
	CHECK(runtime.bridge_version.empty());
	CHECK(runtime.diagnostic.empty());
}
#endif
