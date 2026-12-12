# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT

# Relative so the icon still resolves when gpm installs the addon under a
# different directory name via `install_as`; Godot resolves a relative
# @icon path against this script's directory.
@icon("../icons/observe.svg")
class_name ObserveFeedbackForm
extends PanelContainer

## Reusable, theme-customizable feedback form for desktop and mobile viewports.
##
## Inherits all colors, fonts, and StyleBoxes from Godot's Theme system without
## applying un-overridable local overrides. When screenshot capture is enabled on
## a graphical viewport, the form hides itself for one frame before capturing so
## the feedback UI does not obscure the game scene.
## [codeblock]
## var form := preload("res://addons/observe/resources/observe_feedback_form.tscn").instantiate()
## form.associated_event_id = last_event_id
## form.feedback_submitted.connect(func(res: ObserveCaptureResult) -> void:
##     print("Submitted: ", res.is_accepted())
## )
## add_child(form)
## [/codeblock]

## Emitted on the main thread after [method submit_feedback] invokes
## [method ObserveSDK.capture_feedback], carrying the synchronous capture result.
signal feedback_submitted(result: ObserveCaptureResult)
## Emitted when the player cancels the form via the Cancel button or [method cancel].
signal feedback_cancelled()
signal _frame_post_draw_received()

## Default maximum character count allowed in the feedback message field.
const DEFAULT_MAX_MESSAGE_LENGTH := 4096
## Default JPEG compression quality used when capturing an optional screenshot.
const DEFAULT_SCREENSHOT_QUALITY := 0.75
## Width threshold in pixels below which the form switches to a stacked mobile button layout.
const MOBILE_VIEWPORT_WIDTH_THRESHOLD := 600.0
## Minimum button height in pixels when using the desktop layout.
const DESKTOP_BUTTON_MIN_HEIGHT := 36.0
## Minimum touch-friendly button height in pixels when using the mobile layout.
const MOBILE_BUTTON_MIN_HEIGHT := 44.0

## Heading displayed at the top of the feedback form. Hidden when empty.
@export var title_text: String = "Send Feedback":
	set(value):
		title_text = value
		_sync_ui_from_exports()

## Short prompt displayed below [member title_text]. Hidden when empty.
@export var description_text: String = "Describe what happened so we can investigate.":
	set(value):
		description_text = value
		_sync_ui_from_exports()

## Label text displayed on the primary submission button.
@export var submit_button_text: String = "Submit":
	set(value):
		submit_button_text = value
		_sync_ui_from_exports()

## Label text displayed on the cancel button.
@export var cancel_button_text: String = "Cancel":
	set(value):
		cancel_button_text = value
		_sync_ui_from_exports()

## Optional 32-character lowercase hex event ID to link submitted feedback to a prior event.
@export var associated_event_id: String = ""

## Minimum number of whitespace-separated words required in the feedback message.
@export_range(1, 100, 1) var minimum_words: int = 2:
	set(value):
		minimum_words = maxi(1, value)

## Maximum character length accepted in the feedback message field.
@export_range(1, 16384, 1) var max_message_length: int = DEFAULT_MAX_MESSAGE_LENGTH:
	set(value):
		max_message_length = maxi(1, value)
		_clamp_message_text()
		_update_character_count()

## Whether to display the "Include screenshot" option and permit viewport screenshot attachment.
@export var allow_screenshot: bool = true:
	set(value):
		allow_screenshot = value
		_sync_ui_from_exports()

## Initial checked state of the "Include screenshot" checkbox when the form opens or resets.
@export var include_screenshot_by_default: bool = true:
	set(value):
		include_screenshot_by_default = value
		if _screenshot_checkbox != null:
			_screenshot_checkbox.button_pressed = value

## Whether to display the optional reporter name input field.
@export var show_name_field: bool = true:
	set(value):
		show_name_field = value
		_sync_ui_from_exports()

## Whether to display the optional contact email input field.
@export var show_email_field: bool = true:
	set(value):
		show_email_field = value
		_sync_ui_from_exports()

## Automatically hides the form after a feedback submission is accepted.
@export var hide_after_submit: bool = true
## Automatically clears all form fields after a feedback submission is accepted.
@export var clear_after_submit: bool = true

## JPEG quality in [code][0.1, 1.0][/code] used when encoding an attached screenshot.
@export_range(0.1, 1.0, 0.05) var screenshot_quality: float = DEFAULT_SCREENSHOT_QUALITY:
	set(value):
		screenshot_quality = clampf(value, 0.1, 1.0)

var _title_label: Label = null
var _description_label: Label = null
var _name_section: VBoxContainer = null
var _name_input: LineEdit = null
var _email_section: VBoxContainer = null
var _email_input: LineEdit = null
var _character_count_label: Label = null
var _message_input: TextEdit = null
var _screenshot_checkbox: CheckBox = null
var _status_label: Label = null
var _button_row: BoxContainer = null
var _cancel_button: Button = null
var _submit_button: Button = null

var _submitting: bool = false
var _clamping_message: bool = false
var _mobile_layout: bool = false
var _ui_bound: bool = false


func _notification(what: int) -> void:
	if what == NOTIFICATION_RESIZED:
		_update_responsive_layout()


func _ready() -> void:
	_ensure_ui_bound()
	_sync_ui_from_exports()
	if _screenshot_checkbox != null:
		_screenshot_checkbox.button_pressed = include_screenshot_by_default
	_update_character_count()
	_set_status_message("")
	_update_responsive_layout()
	if not resized.is_connected(_update_responsive_layout):
		resized.connect(_update_responsive_layout)


func _ensure_ui_bound() -> void:
	if _ui_bound and _message_input != null:
		return
	_bind_or_build_ui()
	_ui_bound = true


func _bind_or_build_ui() -> void:
	_title_label = get_node_or_null(
		"MarginContainer/ScrollContainer/ContentVBox/TitleLabel"
	) as Label
	if _title_label == null:
		_build_default_hierarchy()

	_title_label = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/TitleLabel"
	) as Label
	_description_label = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/DescriptionLabel"
	) as Label
	_name_section = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/NameSection"
	) as VBoxContainer
	_name_input = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/NameSection/NameInput"
	) as LineEdit
	_email_section = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/EmailSection"
	) as VBoxContainer
	_email_input = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/EmailSection/EmailInput"
	) as LineEdit
	_character_count_label = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/MessageSection/MessageHeader/CharacterCountLabel"
	) as Label
	_message_input = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/MessageSection/MessageInput"
	) as TextEdit
	_screenshot_checkbox = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/ScreenshotCheckBox"
	) as CheckBox
	_status_label = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/StatusLabel"
	) as Label
	_button_row = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/ButtonRow"
	) as BoxContainer
	_cancel_button = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/ButtonRow/CancelButton"
	) as Button
	_submit_button = get_node(
		"MarginContainer/ScrollContainer/ContentVBox/ButtonRow/SubmitButton"
	) as Button

	if not _message_input.text_changed.is_connected(_on_message_text_changed):
		_message_input.text_changed.connect(_on_message_text_changed)
	if not _cancel_button.pressed.is_connected(cancel):
		_cancel_button.pressed.connect(cancel)
	if not _submit_button.pressed.is_connected(_on_submit_pressed):
		_submit_button.pressed.connect(_on_submit_pressed)
	if not resized.is_connected(_update_responsive_layout):
		resized.connect(_update_responsive_layout)


func _build_default_hierarchy() -> void:
	var margin := MarginContainer.new()
	margin.name = "MarginContainer"
	margin.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	margin.size_flags_vertical = Control.SIZE_EXPAND_FILL
	add_child(margin)

	var scroll := ScrollContainer.new()
	scroll.name = "ScrollContainer"
	scroll.horizontal_scroll_mode = ScrollContainer.SCROLL_MODE_DISABLED
	scroll.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	scroll.size_flags_vertical = Control.SIZE_EXPAND_FILL
	margin.add_child(scroll)

	var content := VBoxContainer.new()
	content.name = "ContentVBox"
	content.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	content.size_flags_vertical = Control.SIZE_EXPAND_FILL
	scroll.add_child(content)

	var title := Label.new()
	title.name = "TitleLabel"
	title.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	content.add_child(title)

	var desc := Label.new()
	desc.name = "DescriptionLabel"
	desc.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	content.add_child(desc)

	var name_sec := VBoxContainer.new()
	name_sec.name = "NameSection"
	content.add_child(name_sec)
	var name_lbl := Label.new()
	name_lbl.name = "NameLabel"
	name_lbl.text = "Name (optional)"
	name_sec.add_child(name_lbl)
	var name_in := LineEdit.new()
	name_in.name = "NameInput"
	name_in.placeholder_text = "Your name"
	name_in.max_length = 256
	name_sec.add_child(name_in)

	var email_sec := VBoxContainer.new()
	email_sec.name = "EmailSection"
	content.add_child(email_sec)
	var email_lbl := Label.new()
	email_lbl.name = "EmailLabel"
	email_lbl.text = "Email (optional)"
	email_sec.add_child(email_lbl)
	var email_in := LineEdit.new()
	email_in.name = "EmailInput"
	email_in.placeholder_text = "you@example.com"
	email_in.max_length = 256
	email_sec.add_child(email_in)

	var msg_sec := VBoxContainer.new()
	msg_sec.name = "MessageSection"
	msg_sec.size_flags_vertical = Control.SIZE_EXPAND_FILL
	content.add_child(msg_sec)

	var msg_hdr := HBoxContainer.new()
	msg_hdr.name = "MessageHeader"
	msg_sec.add_child(msg_hdr)

	var msg_lbl := Label.new()
	msg_lbl.name = "MessageLabel"
	msg_lbl.text = "Message"
	msg_lbl.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	msg_hdr.add_child(msg_lbl)

	var count_lbl := Label.new()
	count_lbl.name = "CharacterCountLabel"
	count_lbl.text = "0 / %d" % max_message_length
	msg_hdr.add_child(count_lbl)

	var msg_in := TextEdit.new()
	msg_in.name = "MessageInput"
	msg_in.placeholder_text = "Describe what happened..."
	msg_in.wrap_mode = TextEdit.LINE_WRAPPING_BOUNDARY
	msg_in.custom_minimum_size = Vector2(0.0, 120.0)
	msg_in.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	msg_in.size_flags_vertical = Control.SIZE_EXPAND_FILL
	msg_sec.add_child(msg_in)

	var shot_cb := CheckBox.new()
	shot_cb.name = "ScreenshotCheckBox"
	shot_cb.text = "Include screenshot"
	shot_cb.button_pressed = include_screenshot_by_default
	content.add_child(shot_cb)

	var status_lbl := Label.new()
	status_lbl.name = "StatusLabel"
	status_lbl.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	status_lbl.visible = false
	content.add_child(status_lbl)

	var btn_row := BoxContainer.new()
	btn_row.name = "ButtonRow"
	btn_row.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	content.add_child(btn_row)

	var cancel_btn := Button.new()
	cancel_btn.name = "CancelButton"
	cancel_btn.text = cancel_button_text
	cancel_btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	btn_row.add_child(cancel_btn)

	var submit_btn := Button.new()
	submit_btn.name = "SubmitButton"
	submit_btn.text = submit_button_text
	submit_btn.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	btn_row.add_child(submit_btn)


func _sync_ui_from_exports() -> void:
	if _title_label != null:
		_title_label.text = title_text
		_title_label.visible = not title_text.is_empty()
	if _description_label != null:
		_description_label.text = description_text
		_description_label.visible = not description_text.is_empty()
	if _name_section != null:
		_name_section.visible = show_name_field
	if _email_section != null:
		_email_section.visible = show_email_field
	if _screenshot_checkbox != null:
		_screenshot_checkbox.visible = allow_screenshot
	if _submit_button != null:
		_submit_button.text = submit_button_text
	if _cancel_button != null:
		_cancel_button.text = cancel_button_text


func _update_responsive_layout() -> void:
	_ensure_ui_bound()
	if _button_row == null:
		return
	var width: float = size.x
	if width <= 0.0:
		var viewport: Viewport = get_viewport()
		if viewport != null:
			width = viewport.get_visible_rect().size.x
	update_layout_for_width(width)


## Switches button layout and minimum heights between desktop and mobile modes for [param width].
func update_layout_for_width(width: float) -> void:
	_ensure_ui_bound()
	if _button_row == null:
		return
	_mobile_layout = width > 0.0 and width < MOBILE_VIEWPORT_WIDTH_THRESHOLD
	_button_row.vertical = _mobile_layout
	var min_btn_height: float = MOBILE_BUTTON_MIN_HEIGHT if _mobile_layout else DESKTOP_BUTTON_MIN_HEIGHT
	if _cancel_button != null:
		_cancel_button.custom_minimum_size.y = min_btn_height
	if _submit_button != null:
		_submit_button.custom_minimum_size.y = min_btn_height


## Returns [code]true[/code] when the form is currently using the narrow mobile layout.
func is_mobile_layout() -> bool:
	_update_responsive_layout()
	return _mobile_layout


## Counts whitespace-separated words in [param text] for message validation.
static func count_words(text: String) -> int:
	var trimmed: String = text.strip_edges()
	if trimmed.is_empty():
		return 0
	var count: int = 0
	var in_word: bool = false
	for i in range(trimmed.length()):
		var ch: String = trimmed.substr(i, 1)
		var is_space: bool = ch == " " or ch == "\t" or ch == "\n" or ch == "\r"
		if is_space:
			in_word = false
		elif not in_word:
			in_word = true
			count += 1
	return count


## Sets the reporter name input field to [param value].
func set_name_text(value: String) -> void:
	_ensure_ui_bound()
	if _name_input != null:
		_name_input.text = value


## Returns the trimmed reporter name text entered by the user.
func get_name_text() -> String:
	_ensure_ui_bound()
	return _name_input.text.strip_edges() if _name_input != null else ""


## Sets the contact email input field to [param value].
func set_email_text(value: String) -> void:
	_ensure_ui_bound()
	if _email_input != null:
		_email_input.text = value


## Returns the trimmed contact email text entered by the user.
func get_email_text() -> String:
	_ensure_ui_bound()
	return _email_input.text.strip_edges() if _email_input != null else ""


## Sets the feedback message text, clamping it to [member max_message_length].
func set_message_text(value: String) -> void:
	_ensure_ui_bound()
	if _message_input == null:
		return
	var clamped: String = value
	if clamped.length() > max_message_length:
		clamped = clamped.substr(0, max_message_length)
	_clamping_message = true
	_message_input.text = clamped
	_clamping_message = false
	_update_character_count()


## Returns the current feedback message text.
func get_message_text() -> String:
	_ensure_ui_bound()
	return _message_input.text if _message_input != null else ""


## Sets whether the "Include screenshot" checkbox is checked.
func set_include_screenshot(enabled: bool) -> void:
	_ensure_ui_bound()
	if _screenshot_checkbox != null:
		_screenshot_checkbox.button_pressed = enabled


## Returns [code]true[/code] when screenshots are enabled and the checkbox is checked.
func is_screenshot_included() -> bool:
	_ensure_ui_bound()
	return allow_screenshot and _screenshot_checkbox != null and _screenshot_checkbox.button_pressed


## Returns the current inline validation or submission error message, or empty if none.
func get_status_message() -> String:
	_ensure_ui_bound()
	return _status_label.text if _status_label != null else ""


## Clears all input fields, resets the screenshot checkbox to its default, and clears status text.
func clear_form() -> void:
	_ensure_ui_bound()
	if _name_input != null:
		_name_input.text = ""
	if _email_input != null:
		_email_input.text = ""
	if _message_input != null:
		_clamping_message = true
		_message_input.text = ""
		_clamping_message = false
	if _screenshot_checkbox != null:
		_screenshot_checkbox.button_pressed = include_screenshot_by_default
	_update_character_count()
	_set_status_message("")


## Validates the current form inputs and returns an error message, or an empty string if valid.
func validate_form() -> String:
	_ensure_ui_bound()
	var message: String = get_message_text().strip_edges()
	if message.is_empty():
		return "Please enter a feedback message."
	if message.length() > max_message_length:
		return "Feedback message exceeds %d characters." % max_message_length
	if count_words(message) < minimum_words:
		return "Please enter at least %d words." % minimum_words
	if show_email_field:
		var email: String = get_email_text()
		if not email.is_empty() and (not email.contains("@") or email.contains(" ")):
			return "Please enter a valid contact email or leave it blank."
	return ""


## Cancels feedback entry if no submission is in flight and emits [signal feedback_cancelled].
func cancel() -> void:
	_ensure_ui_bound()
	if _submitting:
		return
	_set_status_message("")
	feedback_cancelled.emit()


## Validates inputs, optionally hides the form for one frame to capture a viewport screenshot,
## submits an [ObserveFeedback] via [method ObserveSDK.capture_feedback], and emits
## [signal feedback_submitted]. Returns [code]null[/code] if validation fails or submission is
## already in progress.
func submit_feedback() -> ObserveCaptureResult:
	_ensure_ui_bound()
	if _submitting:
		return null

	_clamp_message_text()
	var validation_error: String = validate_form()
	if not validation_error.is_empty():
		_set_status_message(validation_error)
		return null

	_submitting = true
	_set_controls_enabled(false)
	_set_status_message("")

	var was_visible: bool = visible
	var screenshot_bytes := PackedByteArray()
	if is_screenshot_included() and not _is_headless():
		screenshot_bytes = await _capture_screenshot_after_hiding()

	var feedback: ObserveFeedback = ObserveFeedback.create(
		get_message_text().strip_edges(),
		associated_event_id.strip_edges(),
		get_name_text() if show_name_field else "",
		get_email_text() if show_email_field else ""
	)
	if not screenshot_bytes.is_empty():
		var attachment: ObserveAttachment = ObserveAttachment.from_bytes(
			screenshot_bytes,
			"screenshot.jpg",
			"image/jpeg"
		)
		feedback.add_attachment(attachment)

	var result: ObserveCaptureResult = ObserveSDK.capture_feedback(feedback)

	_submitting = false
	_set_controls_enabled(true)

	if result != null and result.is_accepted():
		if clear_after_submit:
			clear_form()
		if hide_after_submit:
			visible = false
		else:
			visible = was_visible
		feedback_submitted.emit(result)
	else:
		visible = was_visible
		var failure_msg: String = "Unable to submit feedback."
		if result != null and not result.get_message().is_empty():
			failure_msg = result.get_message()
		_set_status_message(failure_msg)
		feedback_submitted.emit(result)

	return result


func _on_submit_pressed() -> void:
	submit_feedback()


func _on_message_text_changed() -> void:
	if _clamping_message:
		return
	_clamp_message_text()
	_update_character_count()


func _clamp_message_text() -> void:
	if _message_input == null:
		return
	var current_text: String = _message_input.text
	if current_text.length() <= max_message_length:
		return
	_clamping_message = true
	_message_input.text = current_text.substr(0, max_message_length)
	var last_line: int = maxi(0, _message_input.get_line_count() - 1)
	_message_input.set_caret_line(last_line)
	_message_input.set_caret_column(_message_input.get_line(last_line).length())
	_clamping_message = false


func _update_character_count() -> void:
	if _character_count_label == null:
		return
	var current_length: int = _message_input.text.length() if _message_input != null else 0
	_character_count_label.text = "%d / %d" % [current_length, max_message_length]


func _set_status_message(message: String) -> void:
	if _status_label == null:
		return
	_status_label.text = message
	_status_label.visible = not message.is_empty()


func _set_controls_enabled(enabled: bool) -> void:
	if _submit_button != null:
		_submit_button.disabled = not enabled
	if _cancel_button != null:
		_cancel_button.disabled = not enabled
	if _name_input != null:
		_name_input.editable = enabled
	if _email_input != null:
		_email_input.editable = enabled
	if _message_input != null:
		_message_input.editable = enabled
	if _screenshot_checkbox != null:
		_screenshot_checkbox.disabled = not enabled


func _is_headless() -> bool:
	return DisplayServer.get_name() == "headless" or OS.has_feature("headless")


func _capture_screenshot_after_hiding() -> PackedByteArray:
	var viewport: Viewport = get_viewport()
	if viewport == null:
		return PackedByteArray()

	visible = false
	await _await_next_frame_post_draw()

	var texture: ViewportTexture = viewport.get_texture()
	if texture == null:
		return PackedByteArray()
	var image: Image = texture.get_image()
	if image == null or image.is_empty():
		return PackedByteArray()
	return image.save_jpg_to_buffer(screenshot_quality)


func _await_next_frame_post_draw() -> void:
	var callback := Callable(self, "_on_rendering_frame_post_draw")
	if not RenderingServer.frame_post_draw.is_connected(callback):
		RenderingServer.frame_post_draw.connect(callback, Object.CONNECT_ONE_SHOT)
	await _frame_post_draw_received


func _on_rendering_frame_post_draw() -> void:
	_frame_post_draw_received.emit()
