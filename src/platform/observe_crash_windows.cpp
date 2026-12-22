// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#if defined(_WIN32)
#include "platform/observe_crash_windows.h"
#include "core/observe_ids.h"
#include "platform/observe_fs.h"
#include "platform/observe_pe_images.h"
#include "platform/observe_windows_filter.h"
#include "platform/observe_windows_sources.h"
#include <algorithm>
#include <mutex>

namespace observe::platform {
PeSnapshot windows_filter::resident;
using namespace windows_filter;
using core::ErrorCode;
using core::Status;
namespace {
std::mutex lifecycle;
std::string recovery, event, project;
bool replaced = false;

Status publish(const core::FrozenSessionMetadata &metadata) {
	auto bytes = freeze_windows_crash(metadata, recovery, event);
	if (bytes.empty() || metadata.project_identity != project)
		return Status::failure(ErrorCode::InvalidArgument, "Invalid Windows crash metadata");
	auto *published = storage.published.load();
	auto *reading = storage.reading.load();
	for (auto &slot : storage.slots) {
		if (&slot == published || &slot == reading)
			continue;
		std::copy(bytes.begin(), bytes.end(), slot.bytes);
		slot.length = bytes.size();
		storage.published.store(&slot);
		return {};
	}
	return Status::failure(ErrorCode::Unavailable, "No free Windows crash metadata slot");
}
} // namespace

std::string active_windows_crash_id() {
	std::lock_guard guard(lifecycle);
	return storage.state.load() == State::Idle ? std::string{} : recovery;
}

Status update_windows_crash(const core::FrozenSessionMetadata &metadata) {
	std::lock_guard guard(lifecycle);
	auto current = storage.state.load();
	if (current != State::Armed && current != State::Writing)
		return Status::failure(ErrorCode::NotInitialized, "Windows crash capture inactive");
	return publish(metadata);
}

Status install_windows_crash(const std::filesystem::path &directory,
							 const core::FrozenSessionMetadata &metadata, bool editor,
							 bool opt_in) {
	std::lock_guard guard(lifecycle);
	if (!windows_capture_allowed(editor, opt_in, IsDebuggerPresent()))
		return Status::failure(ErrorCode::Disabled, "Windows crash capture suppressed");
	if (storage.state.load() != State::Idle)
		return Status::failure(ErrorCode::AlreadyInitialized, "Windows crash capture still active");
	if (replaced)
		return Status::failure(ErrorCode::Unavailable, "Windows crash handler ownership changed");
	auto [rc, id] = core::generate_uuid_v4();
	if (!rc.ok())
		return rc;
	auto [ec, eid] = core::generate_event_id();
	if (!ec.ok())
		return ec;
	recovery = std::move(id);
	event = std::move(eid);
	project = metadata.project_identity;
	auto name = windows_source_name(project, recovery);
	auto frozen = publish(metadata);
	if (!frozen.ok())
		return frozen;
	FileDirectory raw;
	auto opened = raw.open_private(directory, true);
	if (!opened.ok())
		return opened.status;
	// A later filter can retain our address indefinitely. Even after logical uninstall,
	// its forwarding target must remain mapped for the life of the process.
	HMODULE module = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
							reinterpret_cast<LPCWSTR>(&storage), &module))
		return Status::failure(ErrorCode::Unavailable, "Could not retain Windows filter");
	if (!start_pe_image_monitor())
		return Status::failure(ErrorCode::Unavailable, "Could not snapshot Windows images");
	try {
		auto snapshot = acquire_pe_images();
		if (!snapshot) {
			stop_pe_image_monitor();
			return Status::failure(ErrorCode::Unavailable, "Windows images changed during setup");
		}
		resident = snapshot->resident_subset(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)),
											 reinterpret_cast<uintptr_t>(module));
		auto created = raw.preopen_crash(name, storage.file);
		if (!created.ok()) {
			stop_pe_image_monitor();
			return created.status;
		}
	} catch (...) {
		stop_pe_image_monitor();
		throw;
	}
	ULONG reserve = 65536;
	(void)SetThreadStackGuarantee(&reserve);
	auto previous = SetUnhandledExceptionFilter(filter);
	if (previous != filter)
		storage.previous.store(previous);
	storage.state.store(State::Armed);
	return {};
}
Status uninstall_windows_crash() {
	std::lock_guard guard(lifecycle);
	auto current = storage.state.load();
	if (current == State::Idle || current == State::Draining)
		return {};
	auto previous = storage.previous.load();
	auto owner = SetUnhandledExceptionFilter(previous);
	if (owner != filter) {
		// Windows offers exchange, not compare-and-swap. Restore a later registration
		// and never wrap it again, since it may itself forward into this filter.
		SetUnhandledExceptionFilter(owner);
		replaced = true;
	}
	bool ok = true;
	for (;;) {
		if (current == State::Armed) {
			if (!storage.state.compare_exchange_strong(current, State::Idle))
				continue;
			FILE_DISPOSITION_INFO erase{TRUE};
			ok =
				SetFileInformationByHandle(storage.file, FileDispositionInfo, &erase, sizeof erase);
			ok = CloseHandle(storage.file) && ok;
		} else if (current == State::Spent) {
			storage.state.store(State::Idle);
		} else if (current == State::Writing) {
			if (!storage.state.compare_exchange_strong(current, State::Draining))
				continue;
		}
		break;
	}
	stop_pe_image_monitor();
	return ok ? Status::success()
			  : Status::failure(ErrorCode::IoError, "Windows crash file cleanup failed");
}
} // namespace observe::platform
#endif
