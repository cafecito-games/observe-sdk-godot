// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#pragma once

#include "core/observe_config.h"
#include "core/observe_error.h"
#include "core/observe_records.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace observe::api {

/// Typed timestamped diagnostic trail item attached to scopes and events.
/// Caller-owned Dictionary data is validated and deep-copied synchronously on assignment.
class ObserveBreadcrumb : public godot::RefCounted {
	GDCLASS(ObserveBreadcrumb, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveBreadcrumb() = default;
	~ObserveBreadcrumb() override = default;

	/// Creates a breadcrumb with `message`, optional `category`, and severity `level`.
	static godot::Ref<ObserveBreadcrumb>
	create(const godot::String &message, const godot::String &category = godot::String(),
		   int32_t level = static_cast<int32_t>(core::SeverityLevel::Info));

	/// Wraps an immutable core breadcrumb record for Godot hook or property access.
	[[nodiscard]] static godot::Ref<ObserveBreadcrumb>
	from_core(const core::BreadcrumbRecord &record);

	void set_timestamp(double value);
	[[nodiscard]] double get_timestamp() const;

	void set_level(int32_t value);
	[[nodiscard]] int32_t get_level() const;

	void set_category(const godot::String &value);
	[[nodiscard]] godot::String get_category() const;

	void set_type(const godot::String &value);
	[[nodiscard]] godot::String get_type() const;

	void set_message(const godot::String &value);
	[[nodiscard]] godot::String get_message() const;

	void set_data(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_data() const;

	/// Validates and exports this breadcrumb to an immutable core record.
	[[nodiscard]] core::Status to_core(core::BreadcrumbRecord &out_record) const;

private:
	core::BreadcrumbRecord record_;
	core::Status validation_status_ = core::Status::success();
};

/// Bounded binary or file attachment associated with a scope, event, or feedback item.
/// `from_bytes` synchronously copies the caller's PackedByteArray before returning.
class ObserveAttachment : public godot::RefCounted {
	GDCLASS(ObserveAttachment, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveAttachment();
	~ObserveAttachment() override = default;

	/// Creates a byte-backed attachment by synchronously deep-copying `bytes`.
	static godot::Ref<ObserveAttachment>
	from_bytes(const godot::PackedByteArray &bytes, const godot::String &filename,
			   const godot::String &content_type = godot::String("application/octet-stream"),
			   const godot::String &attachment_type = godot::String("event.attachment"));

	/// Creates a file-backed attachment whose path is canonicalized and bounded at capture time.
	static godot::Ref<ObserveAttachment>
	from_file(const godot::String &path, const godot::String &filename = godot::String(),
			  const godot::String &content_type = godot::String("application/octet-stream"),
			  const godot::String &attachment_type = godot::String("event.attachment"));

	/// Wraps a core attachment record for Godot inspection.
	[[nodiscard]] static godot::Ref<ObserveAttachment>
	from_core(const core::AttachmentRecord &record);

	void set_filename(const godot::String &value);
	[[nodiscard]] godot::String get_filename() const;

	void set_content_type(const godot::String &value);
	[[nodiscard]] godot::String get_content_type() const;

	void set_attachment_type(const godot::String &value);
	[[nodiscard]] godot::String get_attachment_type() const;

	void set_file_path(const godot::String &value);
	[[nodiscard]] godot::String get_file_path() const;

	/// Returns a fresh copy of in-memory attachment bytes (empty for unread file attachments).
	[[nodiscard]] godot::PackedByteArray get_bytes() const;
	/// Returns the size in bytes of the loaded in-memory payload.
	[[nodiscard]] int64_t get_size() const;

	/// Validates bounds/path containment and materializes an immutable core AttachmentRecord.
	[[nodiscard]] core::Status to_core(core::AttachmentRecord &out_record,
									   const core::ObserveConfig *config = nullptr) const;

private:
	core::AttachmentRecord record_;
	std::string file_path_;
	bool has_bytes_ = false;
};

/// Mutable pre-capture error/message event.
/// All Dictionaries, Arrays, and attachments are deep-copied synchronously on mutation or capture.
class ObserveEvent : public godot::RefCounted {
	GDCLASS(ObserveEvent, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveEvent() = default;
	~ObserveEvent() override = default;

	/// Creates an event initialized with `message` and severity `level`.
	static godot::Ref<ObserveEvent>
	create_message(const godot::String &message,
				   int32_t level = static_cast<int32_t>(core::SeverityLevel::Error));

	/// Wraps a core event record for pre-admission hook inspection or mutation.
	[[nodiscard]] static godot::Ref<ObserveEvent> from_core(const core::EventRecord &record);

	void set_event_id(const godot::String &value);
	[[nodiscard]] godot::String get_event_id() const;

	void set_timestamp(double value);
	[[nodiscard]] double get_timestamp() const;

	void set_level(int32_t value);
	[[nodiscard]] int32_t get_level() const;

	void set_message(const godot::String &value);
	[[nodiscard]] godot::String get_message() const;

	void set_logger(const godot::String &value);
	[[nodiscard]] godot::String get_logger() const;

	void set_transaction(const godot::String &value);
	[[nodiscard]] godot::String get_transaction() const;

	void set_culprit(const godot::String &value);
	[[nodiscard]] godot::String get_culprit() const;

	void set_fingerprint(const godot::PackedStringArray &value);
	[[nodiscard]] godot::PackedStringArray get_fingerprint() const;

	void set_tags(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_tags() const;

	void set_attributes(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_attributes() const;

	void set_extras(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_extras() const;

	void set_contexts(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_contexts() const;

	void set_user(const godot::Dictionary &value);
	[[nodiscard]] godot::Dictionary get_user() const;
	void clear_user();

	void set_breadcrumbs(const godot::Array &value);
	[[nodiscard]] godot::Array get_breadcrumbs() const;

	void set_attachments(const godot::Array &value);
	[[nodiscard]] godot::Array get_attachments() const;

	void set_tag(const godot::String &key, const godot::String &value);
	void remove_tag(const godot::String &key);

	void set_attribute(const godot::String &key, const godot::Variant &value);
	void remove_attribute(const godot::String &key);

	void set_extra(const godot::String &key, const godot::Variant &value);
	void remove_extra(const godot::String &key);

	void set_context(const godot::String &key, const godot::Dictionary &value);
	void remove_context(const godot::String &key);

	void add_breadcrumb(const godot::Ref<ObserveBreadcrumb> &breadcrumb);
	void add_attachment(const godot::Ref<ObserveAttachment> &attachment);

	/// Validates all fields and attachments and materializes an immutable core EventRecord.
	[[nodiscard]] core::Status to_core(core::EventRecord &out_record,
									   const core::ObserveConfig *config = nullptr) const;

private:
	core::EventRecord record_;
	std::vector<godot::Ref<ObserveAttachment>> pending_attachments_;
	core::Status tags_status_ = core::Status::success();
	core::Status attributes_status_ = core::Status::success();
	core::Status extras_status_ = core::Status::success();
	core::Status contexts_status_ = core::Status::success();
	core::Status user_status_ = core::Status::success();
	core::Status breadcrumbs_status_ = core::Status::success();
	core::Status attachments_status_ = core::Status::success();
};

/// Player or developer feedback record optionally linked to an accepted event ID.
class ObserveFeedback : public godot::RefCounted {
	GDCLASS(ObserveFeedback, godot::RefCounted)

protected:
	static void _bind_methods();

public:
	ObserveFeedback() = default;
	~ObserveFeedback() override = default;

	/// Creates a feedback item with required `message` and optional event ID and contact details.
	static godot::Ref<ObserveFeedback>
	create(const godot::String &message, const godot::String &associated_event_id = godot::String(),
		   const godot::String &name = godot::String(),
		   const godot::String &contact_email = godot::String());

	/// Wraps a core feedback record for pre-admission hook inspection or mutation.
	[[nodiscard]] static godot::Ref<ObserveFeedback> from_core(const core::FeedbackRecord &record);

	void set_associated_event_id(const godot::String &value);
	[[nodiscard]] godot::String get_associated_event_id() const;

	void set_message(const godot::String &value);
	[[nodiscard]] godot::String get_message() const;

	void set_name(const godot::String &value);
	[[nodiscard]] godot::String get_name() const;

	void set_contact_email(const godot::String &value);
	[[nodiscard]] godot::String get_contact_email() const;

	void set_attachments(const godot::Array &value);
	[[nodiscard]] godot::Array get_attachments() const;

	void add_attachment(const godot::Ref<ObserveAttachment> &attachment);

	/// Validates all fields and attachments and materializes an immutable core FeedbackRecord.
	[[nodiscard]] core::Status to_core(core::FeedbackRecord &out_record,
									   const core::ObserveConfig *config = nullptr) const;

private:
	core::FeedbackRecord record_;
	std::vector<godot::Ref<ObserveAttachment>> pending_attachments_;
	core::Status attachments_status_ = core::Status::success();
};

} // namespace observe::api
