// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "core/observe_records.h"
#include "platform/observe_fs.h"
#include "platform/observe_random.h"
#include "transport/observe_spool.h"
#include "wire/observe_envelope.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace observe::core;
using namespace observe::platform;
using namespace observe::transport;
using namespace observe::wire;

std::string to_hex_lower(std::span<const uint8_t> data) {
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.resize(data.size() * 2U);
	for (std::size_t index = 0U; index < data.size(); ++index) {
		out[index * 2U] = kHex[(data[index] >> 4U) & 0x0FU];
		out[index * 2U + 1U] = kHex[data[index] & 0x0FU];
	}
	return out;
}

struct ScopedTempDirectory {
	std::filesystem::path path;

	explicit ScopedTempDirectory(std::string_view prefix) {
		std::array<uint8_t, 8> random_bytes{};
		REQUIRE(fill_secure_random_bytes(random_bytes).ok());
		path = std::filesystem::temp_directory_path() /
			   (std::string(prefix) + "_" + to_hex_lower(random_bytes));
		std::error_code error;
		std::filesystem::create_directories(path, error);
		REQUIRE(!error);
	}

	~ScopedTempDirectory() {
		std::error_code error;
		::chmod(path.c_str(), 0700);
		std::filesystem::remove_all(path, error);
	}
};

std::vector<uint8_t> encode_test_batch(const TelemetryBatch &batch) {
	EncodeOptions options;
	options.sdk_name = "observe-godot";
	options.sdk_version = "0.1.0-dev";
	auto [status, encoded] = encode_batch(batch, options);
	REQUIRE(status.ok());
	return encoded.bytes;
}

} // namespace

TEST_CASE("derive_default_spool_directory normalizes endpoints, isolates destinations, and fails "
		  "closed") {
	const std::filesystem::path base_root = "/tmp/observe-user-data";

	// Reference SHA-256 vectors verified against FIPS 180-4.
	const SpoolDirectoryResult canonical =
		derive_default_spool_directory(base_root, "https://observe.cafecito.games", "test-proj-01");
	REQUIRE(canonical.ok());
	CHECK(canonical.path == base_root / "observe" / "spool" / "a036cb704bf152276539c896570903a4");

	// Uppercase scheme/host, explicit default :443 port, and trailing slashes normalize
	// identically.
	const SpoolDirectoryResult normalized_https = derive_default_spool_directory(
		base_root, "HTTPS://Observe.Cafecito.Games:443///", "test-proj-01");
	REQUIRE(normalized_https.ok());
	CHECK(normalized_https.path == canonical.path);

	// Default :80 stripped for http.
	const SpoolDirectoryResult http_default =
		derive_default_spool_directory(base_root, "HTTP://Example.COM:80//", "proj-a");
	REQUIRE(http_default.ok());
	CHECK(http_default.path ==
		  base_root / "observe" / "spool" / "bcaca336a3d28330dfc5dbc36856f6a3");
	const SpoolDirectoryResult http_plain =
		derive_default_spool_directory(base_root, "http://example.com", "proj-a");
	REQUIRE(http_plain.ok());
	CHECK(http_plain.path == http_default.path);

	// Non-default port and path case are preserved.
	const SpoolDirectoryResult custom_port_case = derive_default_spool_directory(
		base_root, "HTTPS://Observe.Cafecito.Games:8443/SubPath/V1///", "proj-a");
	REQUIRE(custom_port_case.ok());
	CHECK(custom_port_case.path ==
		  base_root / "observe" / "spool" / "3a81db5163cfdeec0d93aaca6ddb6fde");

	const SpoolDirectoryResult lower_path = derive_default_spool_directory(
		base_root, "https://observe.cafecito.games:8443/subpath/v1", "proj-a");
	REQUIRE(lower_path.ok());
	CHECK(lower_path.path != custom_port_case.path);

	// Swapped scheme default ports remain distinct (http:443 != http:80, https:80 != https:443).
	const SpoolDirectoryResult http_port_443 =
		derive_default_spool_directory(base_root, "http://example.com:443", "proj-a");
	REQUIRE(http_port_443.ok());
	CHECK(http_port_443.path != http_plain.path);

	const SpoolDirectoryResult https_port_80 = derive_default_spool_directory(
		base_root, "https://observe.cafecito.games:80", "test-proj-01");
	REQUIRE(https_port_80.ok());
	CHECK(https_port_80.path != canonical.path);

	// IPv6 host normalization preserves path case and strips default port.
	const SpoolDirectoryResult ipv6_result = derive_default_spool_directory(
		base_root, "HTTPS://[2001:DB8::1]:443/CasePath/", "proj-ipv6");
	REQUIRE(ipv6_result.ok());
	CHECK(ipv6_result.path == base_root / "observe" / "spool" / "74bacc4ea6ae6720e2b8f1c8516080cf");

	// Distinct project IDs isolate spool roots cleanly.
	const SpoolDirectoryResult other_project =
		derive_default_spool_directory(base_root, "https://observe.cafecito.games", "test-proj-02");
	REQUIRE(other_project.ok());
	CHECK(other_project.path != canonical.path);

	// Fail-closed invalid inputs.
	CHECK(
		derive_default_spool_directory({}, "https://observe.cafecito.games", "proj").status.code ==
		ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "", "proj").status.code ==
		  ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "https://observe.cafecito.games", "")
			  .status.code == ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "ftp://observe.cafecito.games", "proj")
			  .status.code == ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "https://user:pass@observe.cafecito.games",
										 "proj")
			  .status.code == ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "https://observe.cafecito.games?q=1", "proj")
			  .status.code == ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "https://observe.cafecito.games:0", "proj")
			  .status.code == ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "https://observe.cafecito.games:70000", "proj")
			  .status.code == ErrorCode::InvalidConfiguration);
	CHECK(derive_default_spool_directory(base_root, "https://observe.cafecito.games", "bad\nid")
			  .status.code == ErrorCode::InvalidConfiguration);
}

TEST_CASE(
	"SpoolStore reconcile rejects symlinked, non-directory, and unwritable roots fail-closed") {
	ScopedTempDirectory sandbox("observe_spool_root_checks");

	// 1. Symlink to an existing directory must fail closed with PathRejected and write nothing to
	// target.
	const std::filesystem::path real_target = sandbox.path / "real_target";
	std::filesystem::create_directories(real_target);
	const std::filesystem::path dir_symlink = sandbox.path / "symlink_root";
	std::filesystem::create_directory_symlink(real_target, dir_symlink);

	SpoolStore symlink_spool(SpoolConfig{.directory = dir_symlink});
	const SpoolReconcileResult symlink_result = symlink_spool.reconcile();
	CHECK(!symlink_result.status.ok());
	CHECK(symlink_result.status.code == ErrorCode::PathRejected);
	CHECK(std::filesystem::is_empty(real_target));

	// Symlink path with trailing slash or dot component must also be rejected without touching
	// unrelated files inside the target directory.
	const std::filesystem::path target_save = real_target / "save.dat";
	{
		std::ofstream save_stream(target_save, std::ios::binary);
		save_stream << "player_save_data";
	}
	SpoolStore trailing_slash_symlink(SpoolConfig{.directory = dir_symlink.string() + "/"});
	const SpoolReconcileResult trailing_result = trailing_slash_symlink.reconcile();
	CHECK(!trailing_result.status.ok());
	CHECK(trailing_result.status.code == ErrorCode::PathRejected);
	CHECK(std::filesystem::exists(target_save));

	SpoolStore trailing_dot_symlink(SpoolConfig{.directory = dir_symlink.string() + "/."});
	const SpoolReconcileResult dot_result = trailing_dot_symlink.reconcile();
	CHECK(!dot_result.status.ok());
	CHECK(dot_result.status.code == ErrorCode::PathRejected);
	CHECK(std::filesystem::exists(target_save));
	CHECK(!std::filesystem::exists(real_target / "quarantine"));

	SpoolStore trailing_dot_slash_symlink(SpoolConfig{.directory = dir_symlink.string() + "/./"});
	const SpoolReconcileResult dot_slash_result = trailing_dot_slash_symlink.reconcile();
	CHECK(!dot_slash_result.status.ok());
	CHECK(dot_slash_result.status.code == ErrorCode::PathRejected);
	CHECK(std::filesystem::exists(target_save));

	SpoolStore traversal_root(SpoolConfig{.directory = dir_symlink.string() + "/child/.."});
	const SpoolReconcileResult traversal_result = traversal_root.reconcile();
	CHECK(!traversal_result.status.ok());
	CHECK(traversal_result.status.code == ErrorCode::PathRejected);
	CHECK(std::filesystem::exists(target_save));

	// 2. Dangling symlink must fail closed with PathRejected.
	const std::filesystem::path dangling_symlink = sandbox.path / "dangling_root";
	std::filesystem::create_symlink(sandbox.path / "missing_target", dangling_symlink);
	SpoolStore dangling_spool(SpoolConfig{.directory = dangling_symlink});
	const SpoolReconcileResult dangling_result = dangling_spool.reconcile();
	CHECK(!dangling_result.status.ok());
	CHECK(dangling_result.status.code == ErrorCode::PathRejected);

	// 3. Regular file as spool root must fail closed with PathRejected.
	const std::filesystem::path regular_file = sandbox.path / "regular_file";
	{
		std::ofstream out(regular_file, std::ios::binary);
		out << "not a directory";
	}
	SpoolStore file_root_spool(SpoolConfig{.directory = regular_file});
	const SpoolReconcileResult file_root_result = file_root_spool.reconcile();
	CHECK(!file_root_result.status.ok());
	CHECK(file_root_result.status.code == ErrorCode::PathRejected);

	// 4. Child under a regular file cannot be created even as root.
	SpoolStore impossible_child_spool(SpoolConfig{.directory = regular_file / "child"});
	const SpoolReconcileResult impossible_result = impossible_child_spool.reconcile();
	CHECK(!impossible_result.status.ok());
	CHECK((impossible_result.status.code == ErrorCode::PathRejected ||
		   impossible_result.status.code == ErrorCode::IoError));

	// 5. Unwritable directory fails closed with IoError (when running non-root).
	if (::geteuid() != 0) {
		const std::filesystem::path readonly_dir = sandbox.path / "readonly_spool";
		std::filesystem::create_directories(readonly_dir);
		REQUIRE(::chmod(readonly_dir.c_str(), 0500) == 0);

		SpoolStore readonly_spool(SpoolConfig{.directory = readonly_dir});
		const SpoolReconcileResult readonly_result = readonly_spool.reconcile();
		CHECK(!readonly_result.status.ok());
		CHECK(readonly_result.status.code == ErrorCode::IoError);

		// Verify reconcile did not silently chmod the directory back to 0700.
		struct stat dir_stat = {};
		REQUIRE(::lstat(readonly_dir.c_str(), &dir_stat) == 0);
		CHECK((dir_stat.st_mode & 0777) == 0500);
		(void)::chmod(readonly_dir.c_str(), 0700);
	}

	// 6. Quarantining malformed files inside spool A never touches sibling directory B.
	const std::filesystem::path sibling_a = sandbox.path / "spool_a";
	const std::filesystem::path sibling_b = sandbox.path / "spool_b";
	std::filesystem::create_directories(sibling_a);
	std::filesystem::create_directories(sibling_b);
	{
		std::ofstream bad_file(sibling_a / "bad.env", std::ios::binary);
		bad_file << "corrupt";
		std::ofstream sibling_file(sibling_b / "keep.txt", std::ios::binary);
		sibling_file << "untouched";
	}
	SpoolStore spool_a(SpoolConfig{.directory = sibling_a});
	const SpoolReconcileResult sibling_result = spool_a.reconcile();
	REQUIRE(sibling_result.status.ok());
	CHECK(sibling_result.quarantined_count == 1U);
	CHECK(std::filesystem::exists(sibling_b / "keep.txt"));

	// 7. Default spool derivation rejects symlinked intermediate parent directories under user
	// data.
	const std::filesystem::path fake_user_data = sandbox.path / "user_data";
	const std::filesystem::path external_shared = sandbox.path / "external_shared";
	std::filesystem::create_directories(fake_user_data / "observe");
	std::filesystem::create_directories(external_shared);
	std::filesystem::create_symlink(external_shared, fake_user_data / "observe" / "spool");
	const SpoolDirectoryResult symlink_parent_result =
		derive_default_spool_directory(fake_user_data, "https://observe.example.com", "project-1");
	CHECK(!symlink_parent_result.ok());
	CHECK(symlink_parent_result.status.code == ErrorCode::PathRejected);
	CHECK(std::filesystem::is_empty(external_shared));

	// 8. Quarantine directory symlink inside destination A is rejected on reconcile AND cannot
	//    delete destination B's committed telemetry if swapped in before quarantine_entry().
	const std::filesystem::path dest_a = sandbox.path / "dest_a";
	const std::filesystem::path dest_b = sandbox.path / "dest_b";
	std::filesystem::create_directories(dest_a);
	std::filesystem::create_directories(dest_b);
	const std::filesystem::path dest_b_envelope =
		dest_b / format_spool_filename(PriorityClass::Error, 1U, "keep_dest_b");
	{
		std::ofstream b_file(dest_b_envelope, std::ios::binary);
		b_file << std::string(1024U, 'B');
	}
	std::filesystem::create_symlink(dest_b, dest_a / "quarantine");
	SpoolStore dest_a_reconcile_spool(SpoolConfig{
		.directory = dest_a,
		.max_spool_bytes = 4096U,
		.max_quarantine_bytes = 1024U,
	});
	const SpoolReconcileResult dest_a_reconcile = dest_a_reconcile_spool.reconcile();
	CHECK(!dest_a_reconcile.status.ok());
	CHECK(dest_a_reconcile.status.code == ErrorCode::PathRejected);
	CHECK(std::filesystem::exists(dest_b_envelope));

	// Even if a symlink appears after reconciliation before quarantine_entry() runs, it must
	// never follow the symlink or unlink files in destination B.
	std::filesystem::remove(dest_a / "quarantine");
	REQUIRE(dest_a_reconcile_spool.reconcile().status.ok());
	const std::string corrupt_a_name =
		format_spool_filename(PriorityClass::Error, 2U, "corrupt_dest_a");
	{
		std::ofstream a_file(dest_a / corrupt_a_name, std::ios::binary);
		a_file << "corrupt-after-reconcile";
	}
	std::filesystem::create_symlink(dest_b, dest_a / "quarantine");
	REQUIRE(dest_a_reconcile_spool.quarantine_entry(corrupt_a_name).ok());
	CHECK(!std::filesystem::exists(dest_a / corrupt_a_name));
	CHECK(std::filesystem::exists(dest_b_envelope));
}

TEST_CASE(
	"validate_envelope_structure and SpoolStore classify client-report envelopes accurately") {
	// 1. Telemetry-only envelope.
	TelemetryBatch event_only_batch;
	event_only_batch.sent_at_seconds = 1767225600.0;
	EventRecord event;
	event.event_id = "11111111111111111111111111111111";
	event.timestamp_seconds = 1767225600.0;
	event.level = SeverityLevel::Error;
	event.message = "event only";
	event_only_batch.events.push_back(event);
	const std::vector<uint8_t> event_only_bytes = encode_test_batch(event_only_batch);

	std::vector<CategoryCount> categories;
	bool has_client_report = false;
	bool is_client_report_only = false;
	REQUIRE(validate_envelope_structure(event_only_bytes, 1024U * 1024U, &categories,
										&has_client_report, &is_client_report_only));
	CHECK(!has_client_report);
	CHECK(!is_client_report_only);
	REQUIRE(categories.size() == 1U);
	CHECK(categories[0].category == TelemetryCategory::Error);
	CHECK(categories[0].quantity == 1U);

	// 2. Telemetry + attached client report envelope.
	TelemetryBatch mixed_batch = event_only_batch;
	ClientReportRecord report;
	report.timestamp_seconds = 1767225600.0;
	report.discarded_events.push_back(DiscardedEventCount{
		.reason = DiscardReason::QueueOverflow,
		.category = TelemetryCategory::Error,
		.quantity = 2U,
	});
	mixed_batch.client_reports.push_back(report);
	const std::vector<uint8_t> mixed_bytes = encode_test_batch(mixed_batch);

	REQUIRE(validate_envelope_structure(mixed_bytes, 1024U * 1024U, &categories, &has_client_report,
										&is_client_report_only));
	CHECK(has_client_report);
	CHECK(!is_client_report_only);
	REQUIRE(categories.size() == 1U);

	// 3. Standalone client-report-only envelope.
	TelemetryBatch report_only_batch;
	report_only_batch.sent_at_seconds = 1767225600.0;
	report_only_batch.client_reports.push_back(report);
	const std::vector<uint8_t> report_only_bytes = encode_test_batch(report_only_batch);

	REQUIRE(validate_envelope_structure(report_only_bytes, 1024U * 1024U, &categories,
										&has_client_report, &is_client_report_only));
	CHECK(has_client_report);
	CHECK(is_client_report_only);
	CHECK(categories.empty());

	// 4. SpoolStore persist and reconcile preserve both flags.
	ScopedTempDirectory spool_dir("observe_spool_report_flags");
	SpoolStore spool(SpoolConfig{.directory = spool_dir.path});
	REQUIRE(spool.reconcile().status.ok());

	const SpoolPersistResult p_mixed =
		spool.persist(1U, PriorityClass::Error, event.event_id, mixed_bytes,
					  {CategoryCount{.category = TelemetryCategory::Error, .quantity = 1U}});
	REQUIRE(p_mixed.status.ok());
	CHECK(p_mixed.entry.has_client_report);
	CHECK(!p_mixed.entry.is_client_report_only);

	const SpoolPersistResult p_report =
		spool.persist(2U, PriorityClass::Standard, "client_report", report_only_bytes, {});
	REQUIRE(p_report.status.ok());
	CHECK(p_report.entry.has_client_report);
	CHECK(p_report.entry.is_client_report_only);

	SpoolStore recovered_spool(SpoolConfig{.directory = spool_dir.path});
	const SpoolReconcileResult rec = recovered_spool.reconcile();
	REQUIRE(rec.status.ok());
	REQUIRE(rec.recovered.size() == 2U);
	CHECK(rec.recovered[0].has_client_report);
	CHECK(!rec.recovered[0].is_client_report_only);
	CHECK(rec.recovered[1].has_client_report);
	CHECK(rec.recovered[1].is_client_report_only);
}

TEST_CASE("SpoolStore reconciles in ascending sequence order while retaining priority dedup and "
		  "eviction") {
	auto make_event_bytes = [](std::string event_id, std::string message, PriorityClass priority) {
		TelemetryBatch batch;
		batch.sent_at_seconds = 1767225600.0;
		batch.priority = priority;
		EventRecord event;
		event.event_id = std::move(event_id);
		event.timestamp_seconds = 1767225600.0;
		event.level =
			priority == PriorityClass::Crash ? SeverityLevel::Fatal : SeverityLevel::Error;
		event.is_crash = (priority == PriorityClass::Crash);
		event.message = std::move(message);
		batch.events.push_back(std::move(event));
		return encode_test_batch(batch);
	};

	const std::vector<uint8_t> std_bytes =
		make_event_bytes("10000000000000000000000000000001", "standard-1", PriorityClass::Standard);
	const std::vector<uint8_t> crash_bytes =
		make_event_bytes("20000000000000000000000000000002", "crash-2", PriorityClass::Crash);
	const std::vector<uint8_t> err_bytes =
		make_event_bytes("30000000000000000000000000000003", "error-3", PriorityClass::Error);

	// 1. Without pressure: Standard 1, Crash 2, Error 3 recover in sequence order 1, 2, 3.
	//    Repeated reconciliation is idempotent and never rewrites files.
	{
		ScopedTempDirectory spool_dir("observe_spool_fifo_replay");
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 1U,
															"10000000000000000000000000000001"),
								  std_bytes)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Crash, 2U,
															"20000000000000000000000000000002"),
								  crash_bytes)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Error, 3U,
															"30000000000000000000000000000003"),
								  err_bytes)
					.ok());

		SpoolStore spool(SpoolConfig{.directory = spool_dir.path});
		const SpoolReconcileResult first = spool.reconcile();
		REQUIRE(first.status.ok());
		CHECK(first.evicted.empty());
		CHECK(first.quarantined_count == 0U);
		REQUIRE(first.recovered.size() == 3U);
		CHECK(first.recovered[0].sequence == 1U);
		CHECK(first.recovered[0].priority == PriorityClass::Standard);
		CHECK(first.recovered[1].sequence == 2U);
		CHECK(first.recovered[1].priority == PriorityClass::Crash);
		CHECK(first.recovered[2].sequence == 3U);
		CHECK(first.recovered[2].priority == PriorityClass::Error);
		CHECK(spool.list_entries() == first.recovered);

		const SpoolReconcileResult second = spool.reconcile();
		REQUIRE(second.status.ok());
		CHECK(second.evicted.empty());
		CHECK(second.quarantined_count == 0U);
		CHECK(second.orphan_temp_removed == 0U);
		CHECK(second.recovered == first.recovered);

		std::vector<uint8_t> persisted_bytes;
		REQUIRE(spool.read_entry(first.recovered[0].filename, persisted_bytes).ok());
		CHECK(persisted_bytes == std_bytes);
		REQUIRE(spool.read_entry(first.recovered[1].filename, persisted_bytes).ok());
		CHECK(persisted_bytes == crash_bytes);
		REQUIRE(spool.read_entry(first.recovered[2].filename, persisted_bytes).ok());
		CHECK(persisted_bytes == err_bytes);
	}

	// 2. Duplicate sequence and duplicate 32-hex event_id quarantine before final replay sorting,
	//    keeping higher-priority winners and then sorting survivors by ascending sequence.
	{
		ScopedTempDirectory spool_dir("observe_spool_dedup_then_fifo");
		// Sequence 2 collision: Crash winner vs Standard loser.
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 2U,
															"40000000000000000000000000000004"),
								  std_bytes)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Crash, 2U,
															"20000000000000000000000000000002"),
								  crash_bytes)
					.ok());
		// Event ID collision: Error seq 5 wins over Standard seq 1 with the same 32-hex event ID.
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 1U,
															"30000000000000000000000000000003"),
								  std_bytes)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Error, 5U,
															"30000000000000000000000000000003"),
								  err_bytes)
					.ok());
		// Non-colliding Standard seq 3 survives and must replay between seq 2 and seq 5.
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 3U,
															"10000000000000000000000000000001"),
								  std_bytes)
					.ok());

		SpoolStore spool(SpoolConfig{.directory = spool_dir.path});
		const SpoolReconcileResult rec = spool.reconcile();
		REQUIRE(rec.status.ok());
		CHECK(rec.quarantined_count == 2U);
		REQUIRE(rec.recovered.size() == 3U);
		CHECK(rec.recovered[0].sequence == 2U);
		CHECK(rec.recovered[0].priority == PriorityClass::Crash);
		CHECK(rec.recovered[1].sequence == 3U);
		CHECK(rec.recovered[1].priority == PriorityClass::Standard);
		CHECK(rec.recovered[2].sequence == 5U);
		CHECK(rec.recovered[2].priority == PriorityClass::Error);
	}

	// 3. Under cap pressure during reconcile: evict lower priority first (oldest among equals),
	//    then return survivors sorted by ascending sequence despite sequence gaps.
	{
		ScopedTempDirectory spool_dir("observe_spool_evict_then_fifo");
		const std::vector<uint8_t> std1 = make_event_bytes(
			"50000000000000000000000000000001", std::string(120, 'a'), PriorityClass::Standard);
		const std::vector<uint8_t> std2 = make_event_bytes(
			"50000000000000000000000000000002", std::string(120, 'b'), PriorityClass::Standard);
		const std::vector<uint8_t> err3 = make_event_bytes(
			"50000000000000000000000000000003", std::string(120, 'c'), PriorityClass::Error);
		const std::vector<uint8_t> crash4 = make_event_bytes(
			"50000000000000000000000000000004", std::string(120, 'd'), PriorityClass::Crash);
		const std::vector<uint8_t> std5 = make_event_bytes(
			"50000000000000000000000000000005", std::string(120, 'e'), PriorityClass::Standard);

		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 1U,
															"50000000000000000000000000000001"),
								  std1)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 2U,
															"50000000000000000000000000000002"),
								  std2)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Error, 3U,
															"50000000000000000000000000000003"),
								  err3)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Crash, 4U,
															"50000000000000000000000000000004"),
								  crash4)
					.ok());
		REQUIRE(atomic_write_file(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 5U,
															"50000000000000000000000000000005"),
								  std5)
					.ok());

		const std::size_t three_slot_cap = err3.size() + crash4.size() + std5.size() + 8U;
		SpoolStore spool(SpoolConfig{
			.directory = spool_dir.path,
			.max_spool_bytes = three_slot_cap,
			.max_envelope_bytes = 1024U * 1024U,
		});
		const SpoolReconcileResult rec = spool.reconcile();
		REQUIRE(rec.status.ok());
		REQUIRE(rec.evicted.size() == 2U);
		CHECK(rec.evicted[0].sequence == 1U);
		CHECK(rec.evicted[0].priority == PriorityClass::Standard);
		CHECK(rec.evicted[1].sequence == 2U);
		CHECK(rec.evicted[1].priority == PriorityClass::Standard);

		REQUIRE(rec.recovered.size() == 3U);
		CHECK(rec.recovered[0].sequence == 3U);
		CHECK(rec.recovered[0].priority == PriorityClass::Error);
		CHECK(rec.recovered[1].sequence == 4U);
		CHECK(rec.recovered[1].priority == PriorityClass::Crash);
		CHECK(rec.recovered[2].sequence == 5U);
		CHECK(rec.recovered[2].priority == PriorityClass::Standard);
	}
}

TEST_CASE("SpoolStore preserves recovery identity, session flags, replacement bytes, and "
		  "committed-on-disk rollback boundaries") {
	auto make_recovery_bytes = [](std::string_view event_id, std::string_view recovery_id,
								  bool include_session) {
		TelemetryBatch batch;
		batch.sent_at_seconds = 1767225600.0;
		batch.priority = PriorityClass::Crash;
		batch.envelope_event_id = std::string(event_id);

		EventRecord event;
		event.event_id = std::string(event_id);
		event.timestamp_seconds = 1767225600.0;
		event.level = SeverityLevel::Fatal;
		event.is_crash = true;
		event.message = "native crash recovery";
		event.contexts["recovery"]["recovery_id"] = JsonValue(std::string(recovery_id));
		batch.events.push_back(std::move(event));

		if (include_session) {
			SessionRecord session;
			session.session_id = "sess-crashed-001";
			session.status = SessionStatus::Crashed;
			session.started_timestamp_seconds = 1767225500.0;
			session.timestamp_seconds = 1767225600.0;
			batch.sessions.push_back(std::move(session));
		}
		return encode_test_batch(batch);
	};

	// 1. Persist -> reconcile preserves recovery_id and has_session; replace_envelope_bytes updates
	//    on-disk bytes, size accounting, and has_session cleanly while quarantining corrupt peers.
	{
		ScopedTempDirectory spool_dir("observe_spool_recovery_identity");
		const std::vector<uint8_t> crash_with_session =
			make_recovery_bytes("61000000000000000000000000000001", "rec-id-alpha", true);

		SpoolStore writer(SpoolConfig{.directory = spool_dir.path});
		REQUIRE(writer.reconcile().status.ok());

		const SpoolPersistResult persisted = writer.persist(
			7U, PriorityClass::Crash, "61000000000000000000000000000001", crash_with_session,
			{CategoryCount{.category = TelemetryCategory::Error, .quantity = 1U},
			 CategoryCount{.category = TelemetryCategory::Session, .quantity = 1U}},
			/*allow_eviction=*/true, "rec-id-alpha", /*has_session=*/true);
		REQUIRE(persisted.status.ok());
		CHECK(persisted.committed_on_disk);
		CHECK(persisted.entry.recovery_id == "rec-id-alpha");
		CHECK(persisted.entry.has_session);
		CHECK(writer.current_bytes() == crash_with_session.size());

		// Corrupt sibling file in the same spool must be quarantined without disturbing recovery.
		{
			std::ofstream corrupt(spool_dir.path /
									  format_spool_filename(PriorityClass::Standard, 8U,
															"61000000000000000000000000000002"),
								  std::ios::binary);
			corrupt << "truncated-corrupt-envelope";
		}

		SpoolStore reader(SpoolConfig{.directory = spool_dir.path});
		const SpoolReconcileResult rec = reader.reconcile();
		REQUIRE(rec.status.ok());
		CHECK(rec.quarantined_count == 1U);
		REQUIRE(rec.recovered.size() == 1U);
		CHECK(rec.recovered[0].sequence == 7U);
		CHECK(rec.recovered[0].recovery_id == "rec-id-alpha");
		CHECK(rec.recovered[0].has_session);

		const std::optional<std::vector<uint8_t>> stripped =
			strip_session_items_from_envelope(crash_with_session);
		REQUIRE(stripped.has_value());
		CHECK(stripped->size() < crash_with_session.size());

		REQUIRE(reader
					.replace_envelope_bytes(rec.recovered[0].filename, *stripped,
											/*has_session=*/false)
					.ok());
		CHECK(reader.current_bytes() == stripped->size());

		SpoolStore after_replace(SpoolConfig{.directory = spool_dir.path});
		const SpoolReconcileResult rec2 = after_replace.reconcile();
		REQUIRE(rec2.status.ok());
		REQUIRE(rec2.recovered.size() == 1U);
		CHECK(rec2.recovered[0].recovery_id == "rec-id-alpha");
		CHECK_FALSE(rec2.recovered[0].has_session);
		std::vector<uint8_t> on_disk;
		REQUIRE(after_replace.read_entry(rec2.recovered[0].filename, on_disk).ok());
		CHECK(on_disk == *stripped);
	}

	// 2. Uncommitted write failure vs committed-on-disk sync failure (when rollback unlink fails).
	{
		ScopedTempDirectory spool_dir("observe_spool_commit_boundary");
		const std::vector<uint8_t> payload =
			make_recovery_bytes("62000000000000000000000000000001", "rec-id-beta", false);

		// Uncommitted write failure: file never lands on disk, committed_on_disk == false.
		{
			SpoolStore failing_write(SpoolConfig{
				.directory = spool_dir.path,
				.atomic_write_override =
					[](const std::filesystem::path &, std::span<const uint8_t>) {
						return Status::failure(ErrorCode::IoError, "simulated write failure");
					},
			});
			REQUIRE(failing_write.reconcile().status.ok());
			const SpoolPersistResult res = failing_write.persist(
				1U, PriorityClass::Crash, "62000000000000000000000000000001", payload,
				{CategoryCount{.category = TelemetryCategory::Error, .quantity = 1U}}, true,
				"rec-id-beta", false);
			CHECK_FALSE(res.status.ok());
			CHECK_FALSE(res.committed_on_disk);
			CHECK(failing_write.entry_count() == 0U);
		}

		// File lands on disk, atomic_write_override reports post-rename sync failure, and rollback
		// unlink fails: SpoolStore must report committed_on_disk == true and keep the file tracked.
		{
			SpoolStore post_commit_fail(SpoolConfig{
				.directory = spool_dir.path,
				.atomic_write_override =
					[](const std::filesystem::path &target, std::span<const uint8_t> bytes) {
						REQUIRE(atomic_write_file(target, bytes).ok());
						return Status::failure(ErrorCode::IoError, "simulated post-rename fsync");
					},
				.rollback_unlink_override = [](const std::filesystem::path &) { return false; },
			});
			REQUIRE(post_commit_fail.reconcile().status.ok());
			const SpoolPersistResult res = post_commit_fail.persist(
				2U, PriorityClass::Crash, "62000000000000000000000000000001", payload,
				{CategoryCount{.category = TelemetryCategory::Error, .quantity = 1U}}, true,
				"rec-id-beta", false);
			CHECK_FALSE(res.status.ok());
			CHECK(res.committed_on_disk);
			CHECK(res.entry.recovery_id == "rec-id-beta");
			CHECK(post_commit_fail.entry_count() == 1U);
			CHECK(std::filesystem::exists(spool_dir.path / res.entry.filename));
		}
	}
}
