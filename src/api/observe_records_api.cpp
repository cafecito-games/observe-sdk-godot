// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "api/observe_records_api.h"

#include "api/observe_variant_convert.h"

#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace observe::api {

namespace {

bool is_valid_level(int32_t level) noexcept {
	return level >= static_cast<int32_t>(core::SeverityLevel::Trace) &&
		   level <= static_cast<int32_t>(core::SeverityLevel::Fatal);
}

bool contains_control_chars(std::string_view value) noexcept {
	for (const char ch : value) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte < 0x20U || byte == 0x7FU) {
			return true;
		}
	}
	return false;
}

bool has_parent_traversal_segment(const std::filesystem::path &path) {
	for (const std::filesystem::path &part : path) {
		if (part == "..") {
			return true;
		}
	}
	return false;
}

bool is_path_within_root(const std::filesystem::path &candidate,
						 const std::filesystem::path &root) {
	auto root_it = root.begin();
	auto cand_it = candidate.begin();
	for (; root_it != root.end(); ++root_it, ++cand_it) {
		if (cand_it == candidate.end() || *cand_it != *root_it) {
			return false;
		}
	}
	return true;
}

std::string resolve_godot_path_string(const std::string &raw_path) {
	if (raw_path.starts_with("res://") || raw_path.starts_with("user://")) {
		godot::ProjectSettings *ps = godot::ProjectSettings::get_singleton();
		if (ps != nullptr) {
			return to_std_string(ps->globalize_path(to_godot_string(raw_path)));
		}
	}
	return raw_path;
}

core::Status read_bounded_attachment_file(const std::string &raw_path,
										  const core::ObserveConfig *config,
										  std::vector<uint8_t> &out_bytes) {
	if (raw_path.empty() || contains_control_chars(raw_path)) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Attachment path is empty or contains control characters.");
	}
	const std::filesystem::path raw_fs_path(raw_path);
	if (has_parent_traversal_segment(raw_fs_path)) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Attachment path must not contain parent traversal segments.");
	}

	const std::string resolved_path_str = resolve_godot_path_string(raw_path);
	std::error_code ec;
	const std::filesystem::path canonical_path = std::filesystem::canonical(resolved_path_str, ec);
	if (ec) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Attachment file path could not be resolved.");
	}
	if (!std::filesystem::is_regular_file(canonical_path, ec) || ec) {
		return core::Status::failure(core::ErrorCode::PathRejected,
									 "Attachment path must refer to a regular file.");
	}

	const std::size_t max_bytes =
		(config != nullptr) ? config->max_attachment_bytes : core::kDefaultMaxAttachmentBytes;

	if (config != nullptr && !config->allowed_attachment_roots.empty()) {
		bool allowed = false;
		for (const std::string &root_entry : config->allowed_attachment_roots) {
			const std::string resolved_root = resolve_godot_path_string(root_entry);
			std::error_code root_ec;
			const std::filesystem::path canonical_root =
				std::filesystem::canonical(resolved_root, root_ec);
			if (!root_ec && is_path_within_root(canonical_path, canonical_root)) {
				allowed = true;
				break;
			}
		}
		if (!allowed) {
			return core::Status::failure(core::ErrorCode::PathRejected,
										 "Attachment file path is outside allowed roots.");
		}
	}

	const uintmax_t file_size = std::filesystem::file_size(canonical_path, ec);
	if (ec) {
		return core::Status::failure(core::ErrorCode::IoError,
									 "Failed to inspect attachment file size.");
	}
	if (file_size > static_cast<uintmax_t>(max_bytes)) {
		return core::Status::failure(core::ErrorCode::SizeLimitExceeded,
									 "Attachment file size exceeds maximum allowed bytes.");
	}

	std::ifstream stream(canonical_path, std::ios::binary);
	if (!stream.is_open()) {
		return core::Status::failure(core::ErrorCode::IoError, "Failed to open attachment file.");
	}

	std::vector<uint8_t> buffer(static_cast<std::size_t>(file_size));
	if (!buffer.empty()) {
		stream.read(reinterpret_cast<char *>(buffer.data()),
					static_cast<std::streamsize>(buffer.size()));
		if (!stream) {
			return core::Status::failure(core::ErrorCode::IoError,
										 "Failed to read attachment file contents.");
		}
	}

	out_bytes = std::move(buffer);
	return core::Status::success();
}

} // namespace

// --- ObserveBreadcrumb ---

void ObserveBreadcrumb::_bind_methods() {
	godot::ClassDB::bind_static_method("ObserveBreadcrumb",
									   godot::D_METHOD("create", "message", "category", "level"),
									   &ObserveBreadcrumb::create, DEFVAL(godot::String()),
									   DEFVAL(static_cast<int32_t>(core::SeverityLevel::Info)));

	godot::ClassDB::bind_method(godot::D_METHOD("set_timestamp", "value"),
								&ObserveBreadcrumb::set_timestamp);
	godot::ClassDB::bind_method(godot::D_METHOD("get_timestamp"),
								&ObserveBreadcrumb::get_timestamp);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::FLOAT, "timestamp"), "set_timestamp",
				 "get_timestamp");

	godot::ClassDB::bind_method(godot::D_METHOD("set_level", "value"),
								&ObserveBreadcrumb::set_level);
	godot::ClassDB::bind_method(godot::D_METHOD("get_level"), &ObserveBreadcrumb::get_level);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::INT, "level"), "set_level", "get_level");

	godot::ClassDB::bind_method(godot::D_METHOD("set_category", "value"),
								&ObserveBreadcrumb::set_category);
	godot::ClassDB::bind_method(godot::D_METHOD("get_category"), &ObserveBreadcrumb::get_category);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "category"), "set_category",
				 "get_category");

	godot::ClassDB::bind_method(godot::D_METHOD("set_type", "value"), &ObserveBreadcrumb::set_type);
	godot::ClassDB::bind_method(godot::D_METHOD("get_type"), &ObserveBreadcrumb::get_type);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "type"), "set_type", "get_type");

	godot::ClassDB::bind_method(godot::D_METHOD("set_message", "value"),
								&ObserveBreadcrumb::set_message);
	godot::ClassDB::bind_method(godot::D_METHOD("get_message"), &ObserveBreadcrumb::get_message);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "message"), "set_message",
				 "get_message");

	godot::ClassDB::bind_method(godot::D_METHOD("set_data", "value"), &ObserveBreadcrumb::set_data);
	godot::ClassDB::bind_method(godot::D_METHOD("get_data"), &ObserveBreadcrumb::get_data);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "data"), "set_data", "get_data");
}

godot::Ref<ObserveBreadcrumb> ObserveBreadcrumb::create(const godot::String &message,
														const godot::String &category,
														int32_t level) {
	godot::Ref<ObserveBreadcrumb> breadcrumb;
	breadcrumb.instantiate();
	breadcrumb->set_message(message);
	breadcrumb->set_category(category);
	breadcrumb->set_level(level);
	return breadcrumb;
}

godot::Ref<ObserveBreadcrumb> ObserveBreadcrumb::from_core(const core::BreadcrumbRecord &record) {
	godot::Ref<ObserveBreadcrumb> breadcrumb;
	breadcrumb.instantiate();
	breadcrumb->record_ = record;
	return breadcrumb;
}

void ObserveBreadcrumb::set_timestamp(double value) {
	record_.timestamp_seconds = value;
}

double ObserveBreadcrumb::get_timestamp() const {
	return record_.timestamp_seconds;
}

void ObserveBreadcrumb::set_level(int32_t value) {
	if (is_valid_level(value)) {
		record_.level = static_cast<core::SeverityLevel>(value);
	}
}

int32_t ObserveBreadcrumb::get_level() const {
	return static_cast<int32_t>(record_.level);
}

void ObserveBreadcrumb::set_category(const godot::String &value) {
	try {
		record_.category = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveBreadcrumb::get_category() const {
	return to_godot_string(record_.category);
}

void ObserveBreadcrumb::set_type(const godot::String &value) {
	try {
		record_.type = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveBreadcrumb::get_type() const {
	return to_godot_string(record_.type);
}

void ObserveBreadcrumb::set_message(const godot::String &value) {
	try {
		record_.message = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveBreadcrumb::get_message() const {
	return to_godot_string(record_.message);
}

void ObserveBreadcrumb::set_data(const godot::Dictionary &value) {
	try {
		core::JsonValue::Object parsed;
		validation_status_ = dictionary_to_json_object(value, parsed);
		if (validation_status_.ok()) {
			record_.data = std::move(parsed);
		}
	} catch (...) {
		validation_status_ = core::Status::failure(core::ErrorCode::InternalError,
												   "Failed to copy breadcrumb data.");
	}
}

godot::Dictionary ObserveBreadcrumb::get_data() const {
	try {
		return json_object_to_dictionary(record_.data);
	} catch (...) {
		return godot::Dictionary();
	}
}

core::Status ObserveBreadcrumb::to_core(core::BreadcrumbRecord &out_record) const {
	if (!validation_status_.ok()) {
		return validation_status_;
	}
	out_record = record_;
	return core::Status::success();
}

// --- ObserveAttachment ---

ObserveAttachment::ObserveAttachment() {
	record_.content_type = "application/octet-stream";
	record_.attachment_type = "event.attachment";
}

void ObserveAttachment::_bind_methods() {
	godot::ClassDB::bind_static_method(
		"ObserveAttachment",
		godot::D_METHOD("from_bytes", "bytes", "filename", "content_type", "attachment_type"),
		&ObserveAttachment::from_bytes, DEFVAL(godot::String("application/octet-stream")),
		DEFVAL(godot::String("event.attachment")));

	godot::ClassDB::bind_static_method(
		"ObserveAttachment",
		godot::D_METHOD("from_file", "path", "filename", "content_type", "attachment_type"),
		&ObserveAttachment::from_file, DEFVAL(godot::String()),
		DEFVAL(godot::String("application/octet-stream")),
		DEFVAL(godot::String("event.attachment")));

	godot::ClassDB::bind_method(godot::D_METHOD("set_filename", "value"),
								&ObserveAttachment::set_filename);
	godot::ClassDB::bind_method(godot::D_METHOD("get_filename"), &ObserveAttachment::get_filename);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "filename"), "set_filename",
				 "get_filename");

	godot::ClassDB::bind_method(godot::D_METHOD("set_content_type", "value"),
								&ObserveAttachment::set_content_type);
	godot::ClassDB::bind_method(godot::D_METHOD("get_content_type"),
								&ObserveAttachment::get_content_type);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "content_type"), "set_content_type",
				 "get_content_type");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attachment_type", "value"),
								&ObserveAttachment::set_attachment_type);
	godot::ClassDB::bind_method(godot::D_METHOD("get_attachment_type"),
								&ObserveAttachment::get_attachment_type);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "attachment_type"),
				 "set_attachment_type", "get_attachment_type");

	godot::ClassDB::bind_method(godot::D_METHOD("set_file_path", "value"),
								&ObserveAttachment::set_file_path);
	godot::ClassDB::bind_method(godot::D_METHOD("get_file_path"),
								&ObserveAttachment::get_file_path);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "file_path"), "set_file_path",
				 "get_file_path");

	godot::ClassDB::bind_method(godot::D_METHOD("get_bytes"), &ObserveAttachment::get_bytes);
	godot::ClassDB::bind_method(godot::D_METHOD("get_size"), &ObserveAttachment::get_size);
}

godot::Ref<ObserveAttachment> ObserveAttachment::from_bytes(const godot::PackedByteArray &bytes,
															const godot::String &filename,
															const godot::String &content_type,
															const godot::String &attachment_type) {
	godot::Ref<ObserveAttachment> attachment;
	attachment.instantiate();
	try {
		attachment->record_.bytes = to_byte_vector(bytes);
		attachment->record_.filename = to_std_string(filename);
		attachment->record_.content_type = to_std_string(content_type);
		attachment->record_.attachment_type = to_std_string(attachment_type);
		attachment->has_bytes_ = true;
	} catch (...) {
	}
	return attachment;
}

godot::Ref<ObserveAttachment> ObserveAttachment::from_file(const godot::String &path,
														   const godot::String &filename,
														   const godot::String &content_type,
														   const godot::String &attachment_type) {
	godot::Ref<ObserveAttachment> attachment;
	attachment.instantiate();
	try {
		attachment->file_path_ = to_std_string(path);
		if (filename.is_empty()) {
			attachment->record_.filename = to_std_string(path.get_file());
		} else {
			attachment->record_.filename = to_std_string(filename);
		}
		attachment->record_.content_type = to_std_string(content_type);
		attachment->record_.attachment_type = to_std_string(attachment_type);
		attachment->has_bytes_ = false;
	} catch (...) {
	}
	return attachment;
}

godot::Ref<ObserveAttachment> ObserveAttachment::from_core(const core::AttachmentRecord &record) {
	godot::Ref<ObserveAttachment> attachment;
	attachment.instantiate();
	attachment->record_ = record;
	attachment->has_bytes_ = true;
	return attachment;
}

void ObserveAttachment::set_filename(const godot::String &value) {
	try {
		record_.filename = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveAttachment::get_filename() const {
	return to_godot_string(record_.filename);
}

void ObserveAttachment::set_content_type(const godot::String &value) {
	try {
		record_.content_type = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveAttachment::get_content_type() const {
	return to_godot_string(record_.content_type);
}

void ObserveAttachment::set_attachment_type(const godot::String &value) {
	try {
		record_.attachment_type = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveAttachment::get_attachment_type() const {
	return to_godot_string(record_.attachment_type);
}

void ObserveAttachment::set_file_path(const godot::String &value) {
	try {
		file_path_ = to_std_string(value);
		if (record_.filename.empty() && !value.is_empty()) {
			record_.filename = to_std_string(value.get_file());
		}
		if (!file_path_.empty()) {
			has_bytes_ = false;
			record_.bytes.clear();
		}
	} catch (...) {
	}
}

godot::String ObserveAttachment::get_file_path() const {
	return to_godot_string(file_path_);
}

godot::PackedByteArray ObserveAttachment::get_bytes() const {
	try {
		return to_godot_packed_byte_array(record_.bytes);
	} catch (...) {
		return godot::PackedByteArray();
	}
}

int64_t ObserveAttachment::get_size() const {
	return static_cast<int64_t>(record_.bytes.size());
}

core::Status ObserveAttachment::to_core(core::AttachmentRecord &out_record,
										const core::ObserveConfig *config) const {
	try {
		core::AttachmentRecord result = record_;
		if (!has_bytes_ && !file_path_.empty()) {
			if (const core::Status read_status =
					read_bounded_attachment_file(file_path_, config, result.bytes);
				!read_status.ok()) {
				return read_status;
			}
		}
		core::ValidationLimits limits;
		if (config != nullptr) {
			limits.max_attachment_bytes = config->max_attachment_bytes;
		}
		if (const core::Status valid = core::validate_attachment_record(result, limits);
			!valid.ok()) {
			return valid;
		}
		out_record = std::move(result);
		return core::Status::success();
	} catch (...) {
		return core::Status::failure(core::ErrorCode::InternalError,
									 "Unexpected internal error preparing attachment.");
	}
}

// --- ObserveEvent ---

void ObserveEvent::_bind_methods() {
	godot::ClassDB::bind_static_method(
		"ObserveEvent", godot::D_METHOD("create_message", "message", "level"),
		&ObserveEvent::create_message, DEFVAL(static_cast<int32_t>(core::SeverityLevel::Error)));

	godot::ClassDB::bind_method(godot::D_METHOD("set_event_id", "value"),
								&ObserveEvent::set_event_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_event_id"), &ObserveEvent::get_event_id);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "event_id"), "set_event_id",
				 "get_event_id");

	godot::ClassDB::bind_method(godot::D_METHOD("set_timestamp", "value"),
								&ObserveEvent::set_timestamp);
	godot::ClassDB::bind_method(godot::D_METHOD("get_timestamp"), &ObserveEvent::get_timestamp);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::FLOAT, "timestamp"), "set_timestamp",
				 "get_timestamp");

	godot::ClassDB::bind_method(godot::D_METHOD("set_level", "value"), &ObserveEvent::set_level);
	godot::ClassDB::bind_method(godot::D_METHOD("get_level"), &ObserveEvent::get_level);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::INT, "level"), "set_level", "get_level");

	godot::ClassDB::bind_method(godot::D_METHOD("set_message", "value"),
								&ObserveEvent::set_message);
	godot::ClassDB::bind_method(godot::D_METHOD("get_message"), &ObserveEvent::get_message);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "message"), "set_message",
				 "get_message");

	godot::ClassDB::bind_method(godot::D_METHOD("set_logger", "value"), &ObserveEvent::set_logger);
	godot::ClassDB::bind_method(godot::D_METHOD("get_logger"), &ObserveEvent::get_logger);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "logger"), "set_logger", "get_logger");

	godot::ClassDB::bind_method(godot::D_METHOD("set_transaction", "value"),
								&ObserveEvent::set_transaction);
	godot::ClassDB::bind_method(godot::D_METHOD("get_transaction"), &ObserveEvent::get_transaction);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "transaction"), "set_transaction",
				 "get_transaction");

	godot::ClassDB::bind_method(godot::D_METHOD("set_culprit", "value"),
								&ObserveEvent::set_culprit);
	godot::ClassDB::bind_method(godot::D_METHOD("get_culprit"), &ObserveEvent::get_culprit);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "culprit"), "set_culprit",
				 "get_culprit");

	godot::ClassDB::bind_method(godot::D_METHOD("set_fingerprint", "value"),
								&ObserveEvent::set_fingerprint);
	godot::ClassDB::bind_method(godot::D_METHOD("get_fingerprint"), &ObserveEvent::get_fingerprint);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::PACKED_STRING_ARRAY, "fingerprint"),
				 "set_fingerprint", "get_fingerprint");

	godot::ClassDB::bind_method(godot::D_METHOD("set_tags", "value"), &ObserveEvent::set_tags);
	godot::ClassDB::bind_method(godot::D_METHOD("get_tags"), &ObserveEvent::get_tags);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "tags"), "set_tags", "get_tags");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attributes", "value"),
								&ObserveEvent::set_attributes);
	godot::ClassDB::bind_method(godot::D_METHOD("get_attributes"), &ObserveEvent::get_attributes);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "attributes"), "set_attributes",
				 "get_attributes");

	godot::ClassDB::bind_method(godot::D_METHOD("set_extras", "value"), &ObserveEvent::set_extras);
	godot::ClassDB::bind_method(godot::D_METHOD("get_extras"), &ObserveEvent::get_extras);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "extras"), "set_extras",
				 "get_extras");

	godot::ClassDB::bind_method(godot::D_METHOD("set_contexts", "value"),
								&ObserveEvent::set_contexts);
	godot::ClassDB::bind_method(godot::D_METHOD("get_contexts"), &ObserveEvent::get_contexts);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "contexts"), "set_contexts",
				 "get_contexts");

	godot::ClassDB::bind_method(godot::D_METHOD("set_user", "value"), &ObserveEvent::set_user);
	godot::ClassDB::bind_method(godot::D_METHOD("get_user"), &ObserveEvent::get_user);
	godot::ClassDB::bind_method(godot::D_METHOD("clear_user"), &ObserveEvent::clear_user);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::DICTIONARY, "user"), "set_user", "get_user");

	godot::ClassDB::bind_method(godot::D_METHOD("set_breadcrumbs", "value"),
								&ObserveEvent::set_breadcrumbs);
	godot::ClassDB::bind_method(godot::D_METHOD("get_breadcrumbs"), &ObserveEvent::get_breadcrumbs);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::ARRAY, "breadcrumbs"), "set_breadcrumbs",
				 "get_breadcrumbs");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attachments", "value"),
								&ObserveEvent::set_attachments);
	godot::ClassDB::bind_method(godot::D_METHOD("get_attachments"), &ObserveEvent::get_attachments);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::ARRAY, "attachments"), "set_attachments",
				 "get_attachments");

	godot::ClassDB::bind_method(godot::D_METHOD("set_tag", "key", "value"), &ObserveEvent::set_tag);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_tag", "key"), &ObserveEvent::remove_tag);
	godot::ClassDB::bind_method(godot::D_METHOD("set_attribute", "key", "value"),
								&ObserveEvent::set_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_attribute", "key"),
								&ObserveEvent::remove_attribute);
	godot::ClassDB::bind_method(godot::D_METHOD("set_extra", "key", "value"),
								&ObserveEvent::set_extra);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_extra", "key"),
								&ObserveEvent::remove_extra);
	godot::ClassDB::bind_method(godot::D_METHOD("set_context", "key", "value"),
								&ObserveEvent::set_context);
	godot::ClassDB::bind_method(godot::D_METHOD("remove_context", "key"),
								&ObserveEvent::remove_context);
	godot::ClassDB::bind_method(godot::D_METHOD("add_breadcrumb", "breadcrumb"),
								&ObserveEvent::add_breadcrumb);
	godot::ClassDB::bind_method(godot::D_METHOD("add_attachment", "attachment"),
								&ObserveEvent::add_attachment);
}

godot::Ref<ObserveEvent> ObserveEvent::create_message(const godot::String &message, int32_t level) {
	godot::Ref<ObserveEvent> event;
	event.instantiate();
	event->set_message(message);
	event->set_level(level);
	return event;
}

godot::Ref<ObserveEvent> ObserveEvent::from_core(const core::EventRecord &record) {
	godot::Ref<ObserveEvent> event;
	event.instantiate();
	event->record_ = record;
	return event;
}

void ObserveEvent::set_event_id(const godot::String &value) {
	try {
		record_.event_id = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveEvent::get_event_id() const {
	return to_godot_string(record_.event_id);
}

void ObserveEvent::set_timestamp(double value) {
	record_.timestamp_seconds = value;
}

double ObserveEvent::get_timestamp() const {
	return record_.timestamp_seconds;
}

void ObserveEvent::set_level(int32_t value) {
	if (is_valid_level(value)) {
		record_.level = static_cast<core::SeverityLevel>(value);
	}
}

int32_t ObserveEvent::get_level() const {
	return static_cast<int32_t>(record_.level);
}

void ObserveEvent::set_message(const godot::String &value) {
	try {
		record_.message = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveEvent::get_message() const {
	return to_godot_string(record_.message);
}

void ObserveEvent::set_logger(const godot::String &value) {
	try {
		record_.logger = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveEvent::get_logger() const {
	return to_godot_string(record_.logger);
}

void ObserveEvent::set_transaction(const godot::String &value) {
	try {
		record_.transaction_name = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveEvent::get_transaction() const {
	return to_godot_string(record_.transaction_name);
}

void ObserveEvent::set_culprit(const godot::String &value) {
	try {
		record_.culprit = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveEvent::get_culprit() const {
	return to_godot_string(record_.culprit);
}

void ObserveEvent::set_fingerprint(const godot::PackedStringArray &value) {
	try {
		record_.fingerprint = to_std_string_vector(value);
	} catch (...) {
	}
}

godot::PackedStringArray ObserveEvent::get_fingerprint() const {
	return to_godot_packed_string_array(record_.fingerprint);
}

void ObserveEvent::set_tags(const godot::Dictionary &value) {
	try {
		std::map<std::string, std::string> parsed;
		tags_status_ = dictionary_to_string_map(value, parsed);
		if (tags_status_.ok()) {
			record_.tags = std::move(parsed);
		}
	} catch (...) {
		tags_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to copy event tags.");
	}
}

godot::Dictionary ObserveEvent::get_tags() const {
	try {
		return string_map_to_dictionary(record_.tags);
	} catch (...) {
		return godot::Dictionary();
	}
}

void ObserveEvent::set_attributes(const godot::Dictionary &value) {
	try {
		core::AttributeMap parsed;
		attributes_status_ = dictionary_to_attribute_map(value, parsed);
		if (attributes_status_.ok()) {
			record_.attributes = std::move(parsed);
		}
	} catch (...) {
		attributes_status_ = core::Status::failure(core::ErrorCode::InternalError,
												   "Failed to copy event attributes.");
	}
}

godot::Dictionary ObserveEvent::get_attributes() const {
	try {
		return attribute_map_to_dictionary(record_.attributes);
	} catch (...) {
		return godot::Dictionary();
	}
}

void ObserveEvent::set_extras(const godot::Dictionary &value) {
	try {
		core::JsonValue::Object parsed;
		extras_status_ = dictionary_to_json_object(value, parsed);
		if (extras_status_.ok()) {
			record_.extras = std::move(parsed);
		}
	} catch (...) {
		extras_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to copy event extras.");
	}
}

godot::Dictionary ObserveEvent::get_extras() const {
	try {
		return json_object_to_dictionary(record_.extras);
	} catch (...) {
		return godot::Dictionary();
	}
}

void ObserveEvent::set_contexts(const godot::Dictionary &value) {
	try {
		std::map<std::string, core::JsonValue::Object> parsed;
		contexts_status_ = dictionary_to_contexts_map(value, parsed);
		if (contexts_status_.ok()) {
			record_.contexts = std::move(parsed);
		}
	} catch (...) {
		contexts_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to copy event contexts.");
	}
}

godot::Dictionary ObserveEvent::get_contexts() const {
	try {
		return contexts_map_to_dictionary(record_.contexts);
	} catch (...) {
		return godot::Dictionary();
	}
}

void ObserveEvent::set_user(const godot::Dictionary &value) {
	try {
		if (value.is_empty()) {
			record_.user.reset();
			user_status_ = core::Status::success();
			return;
		}
		core::UserRecord parsed;
		user_status_ = dictionary_to_user_record(value, parsed);
		if (user_status_.ok()) {
			record_.user = std::move(parsed);
		}
	} catch (...) {
		user_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to copy event user.");
	}
}

godot::Dictionary ObserveEvent::get_user() const {
	try {
		if (!record_.user.has_value()) {
			return godot::Dictionary();
		}
		return user_record_to_dictionary(*record_.user);
	} catch (...) {
		return godot::Dictionary();
	}
}

void ObserveEvent::clear_user() {
	record_.user.reset();
	user_status_ = core::Status::success();
}

void ObserveEvent::set_breadcrumbs(const godot::Array &value) {
	try {
		std::vector<core::BreadcrumbRecord> converted;
		converted.reserve(static_cast<std::size_t>(value.size()));
		for (int64_t i = 0; i < value.size(); ++i) {
			const godot::Variant entry = value[i];
			const godot::Ref<ObserveBreadcrumb> crumb = entry;
			if (!crumb.is_valid()) {
				breadcrumbs_status_ = core::Status::failure(
					core::ErrorCode::InvalidValueType,
					"Event breadcrumbs array must contain ObserveBreadcrumb instances.");
				return;
			}
			core::BreadcrumbRecord rec;
			if (const core::Status st = crumb->to_core(rec); !st.ok()) {
				breadcrumbs_status_ = st;
				return;
			}
			converted.push_back(std::move(rec));
		}
		record_.breadcrumbs = std::move(converted);
		breadcrumbs_status_ = core::Status::success();
	} catch (...) {
		breadcrumbs_status_ = core::Status::failure(core::ErrorCode::InternalError,
													"Failed to copy event breadcrumbs.");
	}
}

godot::Array ObserveEvent::get_breadcrumbs() const {
	godot::Array result;
	try {
		for (const core::BreadcrumbRecord &crumb : record_.breadcrumbs) {
			result.push_back(ObserveBreadcrumb::from_core(crumb));
		}
	} catch (...) {
	}
	return result;
}

void ObserveEvent::set_attachments(const godot::Array &value) {
	try {
		std::vector<godot::Ref<ObserveAttachment>> list;
		list.reserve(static_cast<std::size_t>(value.size()));
		for (int64_t i = 0; i < value.size(); ++i) {
			const godot::Ref<ObserveAttachment> att = value[i];
			if (!att.is_valid()) {
				attachments_status_ = core::Status::failure(
					core::ErrorCode::InvalidValueType,
					"Event attachments array must contain ObserveAttachment instances.");
				return;
			}
			list.push_back(att);
		}
		record_.attachments.clear();
		pending_attachments_ = std::move(list);
		attachments_status_ = core::Status::success();
	} catch (...) {
		attachments_status_ = core::Status::failure(core::ErrorCode::InternalError,
													"Failed to copy event attachments.");
	}
}

godot::Array ObserveEvent::get_attachments() const {
	godot::Array result;
	try {
		for (const core::AttachmentRecord &att : record_.attachments) {
			result.push_back(ObserveAttachment::from_core(att));
		}
		for (const godot::Ref<ObserveAttachment> &att : pending_attachments_) {
			if (att.is_valid()) {
				result.push_back(att);
			}
		}
	} catch (...) {
	}
	return result;
}

void ObserveEvent::set_tag(const godot::String &key, const godot::String &value) {
	try {
		const std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			tags_status_ = core::Status::failure(core::ErrorCode::InvalidArgument,
												 "Tag key must not be empty.");
			return;
		}
		record_.tags.insert_or_assign(key_str, to_std_string(value));
	} catch (...) {
	}
}

void ObserveEvent::remove_tag(const godot::String &key) {
	try {
		record_.tags.erase(to_std_string(key));
	} catch (...) {
	}
}

void ObserveEvent::set_attribute(const godot::String &key, const godot::Variant &value) {
	try {
		const std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			attributes_status_ = core::Status::failure(core::ErrorCode::InvalidArgument,
													   "Attribute key must not be empty.");
			return;
		}
		core::AttributeValue parsed;
		const core::Status st = variant_to_attribute_value(value, parsed);
		if (!st.ok()) {
			attributes_status_ = st;
			return;
		}
		record_.attributes.insert_or_assign(key_str, std::move(parsed));
	} catch (...) {
		attributes_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to set event attribute.");
	}
}

void ObserveEvent::remove_attribute(const godot::String &key) {
	try {
		record_.attributes.erase(to_std_string(key));
	} catch (...) {
	}
}

void ObserveEvent::set_extra(const godot::String &key, const godot::Variant &value) {
	try {
		const std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			extras_status_ = core::Status::failure(core::ErrorCode::InvalidArgument,
												   "Extra key must not be empty.");
			return;
		}
		core::JsonValue parsed;
		const core::Status st = variant_to_json_value(value, parsed);
		if (!st.ok()) {
			extras_status_ = st;
			return;
		}
		record_.extras.insert_or_assign(key_str, std::move(parsed));
	} catch (...) {
		extras_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to set event extra.");
	}
}

void ObserveEvent::remove_extra(const godot::String &key) {
	try {
		record_.extras.erase(to_std_string(key));
	} catch (...) {
	}
}

void ObserveEvent::set_context(const godot::String &key, const godot::Dictionary &value) {
	try {
		const std::string key_str = to_std_string(key);
		if (key_str.empty()) {
			contexts_status_ = core::Status::failure(core::ErrorCode::InvalidArgument,
													 "Context key must not be empty.");
			return;
		}
		core::JsonValue::Object parsed;
		const core::Status st = dictionary_to_json_object(value, parsed);
		if (!st.ok()) {
			contexts_status_ = st;
			return;
		}
		record_.contexts.insert_or_assign(key_str, std::move(parsed));
	} catch (...) {
		contexts_status_ =
			core::Status::failure(core::ErrorCode::InternalError, "Failed to set event context.");
	}
}

void ObserveEvent::remove_context(const godot::String &key) {
	try {
		record_.contexts.erase(to_std_string(key));
	} catch (...) {
	}
}

void ObserveEvent::add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb) {
	if (!breadcrumb.is_valid()) {
		breadcrumbs_status_ =
			core::Status::failure(core::ErrorCode::InvalidArgument, "Breadcrumb must not be null.");
		return;
	}
	try {
		core::BreadcrumbRecord rec;
		if (const core::Status st = breadcrumb->to_core(rec); !st.ok()) {
			breadcrumbs_status_ = st;
			return;
		}
		record_.breadcrumbs.push_back(std::move(rec));
	} catch (...) {
		breadcrumbs_status_ = core::Status::failure(core::ErrorCode::InternalError,
													"Failed to add event breadcrumb.");
	}
}

void ObserveEvent::add_attachment(const godot::Ref<ObserveAttachment> &attachment) {
	if (!attachment.is_valid()) {
		attachments_status_ =
			core::Status::failure(core::ErrorCode::InvalidArgument, "Attachment must not be null.");
		return;
	}
	pending_attachments_.push_back(attachment);
}

core::Status ObserveEvent::to_core(core::EventRecord &out_record,
								   const core::ObserveConfig *config) const {
	if (!tags_status_.ok()) {
		return tags_status_;
	}
	if (!attributes_status_.ok()) {
		return attributes_status_;
	}
	if (!extras_status_.ok()) {
		return extras_status_;
	}
	if (!contexts_status_.ok()) {
		return contexts_status_;
	}
	if (!user_status_.ok()) {
		return user_status_;
	}
	if (!breadcrumbs_status_.ok()) {
		return breadcrumbs_status_;
	}
	if (!attachments_status_.ok()) {
		return attachments_status_;
	}

	core::EventRecord copy = record_;
	for (const godot::Ref<ObserveAttachment> &att : pending_attachments_) {
		if (!att.is_valid()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "Attachment must not be null.");
		}
		core::AttachmentRecord att_record;
		if (const core::Status st = att->to_core(att_record, config); !st.ok()) {
			return st;
		}
		copy.attachments.push_back(std::move(att_record));
	}

	out_record = std::move(copy);
	return core::Status::success();
}

// --- ObserveFeedback ---

void ObserveFeedback::_bind_methods() {
	godot::ClassDB::bind_static_method(
		"ObserveFeedback",
		godot::D_METHOD("create", "message", "associated_event_id", "name", "contact_email"),
		&ObserveFeedback::create, DEFVAL(godot::String()), DEFVAL(godot::String()),
		DEFVAL(godot::String()));

	godot::ClassDB::bind_method(godot::D_METHOD("set_associated_event_id", "value"),
								&ObserveFeedback::set_associated_event_id);
	godot::ClassDB::bind_method(godot::D_METHOD("get_associated_event_id"),
								&ObserveFeedback::get_associated_event_id);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "associated_event_id"),
				 "set_associated_event_id", "get_associated_event_id");

	godot::ClassDB::bind_method(godot::D_METHOD("set_message", "value"),
								&ObserveFeedback::set_message);
	godot::ClassDB::bind_method(godot::D_METHOD("get_message"), &ObserveFeedback::get_message);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "message"), "set_message",
				 "get_message");

	godot::ClassDB::bind_method(godot::D_METHOD("set_name", "value"), &ObserveFeedback::set_name);
	godot::ClassDB::bind_method(godot::D_METHOD("get_name"), &ObserveFeedback::get_name);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "name"), "set_name", "get_name");

	godot::ClassDB::bind_method(godot::D_METHOD("set_contact_email", "value"),
								&ObserveFeedback::set_contact_email);
	godot::ClassDB::bind_method(godot::D_METHOD("get_contact_email"),
								&ObserveFeedback::get_contact_email);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::STRING, "contact_email"), "set_contact_email",
				 "get_contact_email");

	godot::ClassDB::bind_method(godot::D_METHOD("set_attachments", "value"),
								&ObserveFeedback::set_attachments);
	godot::ClassDB::bind_method(godot::D_METHOD("get_attachments"),
								&ObserveFeedback::get_attachments);
	ADD_PROPERTY(godot::PropertyInfo(godot::Variant::ARRAY, "attachments"), "set_attachments",
				 "get_attachments");

	godot::ClassDB::bind_method(godot::D_METHOD("add_attachment", "attachment"),
								&ObserveFeedback::add_attachment);
}

godot::Ref<ObserveFeedback> ObserveFeedback::create(const godot::String &message,
													const godot::String &associated_event_id,
													const godot::String &name,
													const godot::String &contact_email) {
	godot::Ref<ObserveFeedback> feedback;
	feedback.instantiate();
	feedback->set_message(message);
	feedback->set_associated_event_id(associated_event_id);
	feedback->set_name(name);
	feedback->set_contact_email(contact_email);
	return feedback;
}

godot::Ref<ObserveFeedback> ObserveFeedback::from_core(const core::FeedbackRecord &record) {
	godot::Ref<ObserveFeedback> feedback;
	feedback.instantiate();
	feedback->record_ = record;
	return feedback;
}

void ObserveFeedback::set_associated_event_id(const godot::String &value) {
	try {
		record_.associated_event_id = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveFeedback::get_associated_event_id() const {
	return to_godot_string(record_.associated_event_id);
}

void ObserveFeedback::set_message(const godot::String &value) {
	try {
		record_.message = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveFeedback::get_message() const {
	return to_godot_string(record_.message);
}

void ObserveFeedback::set_name(const godot::String &value) {
	try {
		record_.name = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveFeedback::get_name() const {
	return to_godot_string(record_.name);
}

void ObserveFeedback::set_contact_email(const godot::String &value) {
	try {
		record_.contact_email = to_std_string(value);
	} catch (...) {
	}
}

godot::String ObserveFeedback::get_contact_email() const {
	return to_godot_string(record_.contact_email);
}

void ObserveFeedback::set_attachments(const godot::Array &value) {
	try {
		std::vector<godot::Ref<ObserveAttachment>> list;
		list.reserve(static_cast<std::size_t>(value.size()));
		for (int64_t i = 0; i < value.size(); ++i) {
			const godot::Ref<ObserveAttachment> att = value[i];
			if (!att.is_valid()) {
				attachments_status_ = core::Status::failure(
					core::ErrorCode::InvalidValueType,
					"Feedback attachments array must contain ObserveAttachment instances.");
				return;
			}
			list.push_back(att);
		}
		record_.attachments.clear();
		pending_attachments_ = std::move(list);
		attachments_status_ = core::Status::success();
	} catch (...) {
		attachments_status_ = core::Status::failure(core::ErrorCode::InternalError,
													"Failed to copy feedback attachments.");
	}
}

godot::Array ObserveFeedback::get_attachments() const {
	godot::Array result;
	try {
		for (const core::AttachmentRecord &att : record_.attachments) {
			result.push_back(ObserveAttachment::from_core(att));
		}
		for (const godot::Ref<ObserveAttachment> &att : pending_attachments_) {
			if (att.is_valid()) {
				result.push_back(att);
			}
		}
	} catch (...) {
	}
	return result;
}

void ObserveFeedback::add_attachment(const godot::Ref<ObserveAttachment> &attachment) {
	if (!attachment.is_valid()) {
		attachments_status_ =
			core::Status::failure(core::ErrorCode::InvalidArgument, "Attachment must not be null.");
		return;
	}
	pending_attachments_.push_back(attachment);
}

core::Status ObserveFeedback::to_core(core::FeedbackRecord &out_record,
									  const core::ObserveConfig *config) const {
	if (!attachments_status_.ok()) {
		return attachments_status_;
	}
	core::FeedbackRecord copy = record_;
	for (const godot::Ref<ObserveAttachment> &att : pending_attachments_) {
		if (!att.is_valid()) {
			return core::Status::failure(core::ErrorCode::InvalidArgument,
										 "Attachment must not be null.");
		}
		core::AttachmentRecord att_record;
		if (const core::Status st = att->to_core(att_record, config); !st.ok()) {
			return st;
		}
		copy.attachments.push_back(std::move(att_record));
	}
	out_record = std::move(copy);
	return core::Status::success();
}

} // namespace observe::api
