#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Validate scripts/options-schema.json and synchronize derived option surfaces.

Derived outputs written by --write (never modified by --check):
  - src/core/observe_config_schema.gen.h
  - generated registration block in addons/observe/scripts/observe_editor_plugin.gd

Read-only verified surface (never rewritten by this script):
  - addons/observe/doc_classes/ObserveOptions.xml
"""

from __future__ import annotations

import argparse
import difflib
import json
import math
import os
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any

ALL_SURFACES = ("config", "options", "project_settings", "editor_plugin")
ALL_SURFACES_SET = frozenset(ALL_SURFACES)

VALID_VALUE_KINDS = frozenset(
    {
        "bool",
        "string",
        "size",
        "u32",
        "mask",
        "severity_level",
        "double",
        "string_list",
    }
)

VALID_HINTS = frozenset({"NONE", "RANGE", "FLAGS", "ENUM"})

REQUIRED_OPTION_KEYS = frozenset(
    {
        "id",
        "section",
        "option_name",
        "config_member",
        "override_member",
        "setting_key",
        "value_kind",
        "default",
        "godot_hint",
        "godot_hint_string",
        "surfaces",
        "env_var",
        "sensitive",
    }
)

OPTIONAL_OPTION_KEYS = frozenset({"surface_exception_reason", "runtime_default_note"})
ALLOWED_OPTION_KEYS = REQUIRED_OPTION_KEYS | OPTIONAL_OPTION_KEYS

SEVERITY_LEVEL_ENUM_NAMES = {
    0: "Trace",
    1: "Debug",
    2: "Info",
    3: "Warning",
    4: "Error",
    5: "Fatal",
}

CPP_VALUE_KIND_ENUM = {
    "bool": "Bool",
    "string": "String",
    "size": "Size",
    "u32": "U32",
    "mask": "Mask",
    "severity_level": "SeverityLevel",
    "double": "Double",
    "string_list": "StringList",
}

CPP_HINT_ENUM = {
    "NONE": "None",
    "RANGE": "Range",
    "FLAGS": "Flags",
    "ENUM": "Enum",
}

GDSCRIPT_TYPE_FOR_KIND = {
    "bool": "TYPE_BOOL",
    "string": "TYPE_STRING",
    "size": "TYPE_INT",
    "u32": "TYPE_INT",
    "mask": "TYPE_INT",
    "severity_level": "TYPE_INT",
    "double": "TYPE_FLOAT",
    "string_list": "TYPE_PACKED_STRING_ARRAY",
}

GDSCRIPT_HINT_FOR_SCHEMA = {
    "NONE": "PROPERTY_HINT_NONE",
    "RANGE": "PROPERTY_HINT_RANGE",
    "FLAGS": "PROPERTY_HINT_FLAGS",
    "ENUM": "PROPERTY_HINT_ENUM",
}

XML_TYPE_FOR_KIND = {
    "bool": "bool",
    "string": "String",
    "size": "int",
    "u32": "int",
    "mask": "int",
    "severity_level": "int",
    "double": "float",
    "string_list": "PackedStringArray",
}

IDENT_RE = re.compile(r"^[a-z][a-z0-9]*(?:_[a-z0-9]+)*$")
MEMBER_PATH_RE = re.compile(r"^[a-z][a-z0-9]*(?:_[a-z0-9]+)*(?:\.[a-z][a-z0-9]*(?:_[a-z0-9]+)*)*$")
SETTING_KEY_RE = re.compile(r"^observe(?:/[a-z][a-z0-9]*(?:_[a-z0-9]+)*){2,}$")
ENV_VAR_RE = re.compile(r"^OBSERVE_[A-Z][A-Z0-9_]*$")
FORBIDDEN_BRAND_RE = re.compile(r"sen" + r"try", re.IGNORECASE)

GEN_HEADER_REL = Path("src/core/observe_config_schema.gen.h")
EDITOR_PLUGIN_REL = Path("addons/observe/scripts/observe_editor_plugin.gd")
OPTIONS_XML_REL = Path("addons/observe/doc_classes/ObserveOptions.xml")

EDITOR_BEGIN_MARKER = "\t# BEGIN GENERATED: options-schema"
EDITOR_END_MARKER = "\t# END GENERATED: options-schema"


def is_strict_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def has_control_char(text: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in text)


def snake_to_pascal(identifier: str) -> str:
    return "".join(part.capitalize() for part in identifier.split("_") if part)


def cpp_quote(text: str) -> str:
    escaped = (
        text.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\n", "\\n")
        .replace("\r", "\\r")
        .replace("\t", "\\t")
    )
    return f'"{escaped}"'


def gd_quote(text: str) -> str:
    return cpp_quote(text)


def parse_range_hint(hint_string: str, is_float: bool) -> tuple[float, float] | None:
    parts = [part.strip() for part in hint_string.split(",")]
    if len(parts) not in (2, 3):
        return None
    parsed: list[float] = []
    for part in parts:
        if not part:
            return None
        try:
            num = float(part) if is_float else float(int(part))
        except ValueError:
            return None
        if not math.isfinite(num):
            return None
        parsed.append(num)
    if parsed[0] > parsed[1]:
        return None
    if len(parsed) == 3 and parsed[2] <= 0:
        return None
    return parsed[0], parsed[1]


def parse_key_int_pairs(hint_string: str) -> list[tuple[str, int]] | None:
    if not hint_string.strip():
        return None
    pairs: list[tuple[str, int]] = []
    seen_labels: set[str] = set()
    seen_values: set[int] = set()
    for raw_item in hint_string.split(","):
        if ":" not in raw_item:
            return None
        label, raw_val = raw_item.split(":", 1)
        label = label.strip()
        raw_val = raw_val.strip()
        if not label or not raw_val or has_control_char(label):
            return None
        try:
            val = int(raw_val, 10)
        except ValueError:
            return None
        if label in seen_labels or val in seen_values:
            return None
        seen_labels.add(label)
        seen_values.add(val)
        pairs.append((label, val))
    return pairs


def validate_schema(data: Any) -> list[str]:
    errors: list[str] = []

    if not isinstance(data, dict):
        return ["schema root must be a JSON object"]

    expected_top_keys = {"schema_version", "sections", "env_allowlist", "options"}
    unknown_top = sorted(set(data.keys()) - expected_top_keys)
    missing_top = sorted(expected_top_keys - set(data.keys()))
    if missing_top:
        errors.append(f"schema root missing required keys: {', '.join(missing_top)}")
    if unknown_top:
        errors.append(f"schema root contains unknown keys: {', '.join(unknown_top)}")

    schema_version = data.get("schema_version")
    if not is_strict_int(schema_version) or schema_version != 1:
        errors.append(f"schema_version must be integer 1 (got {schema_version!r})")

    sections = data.get("sections")
    section_ids: set[str] = set()
    if not isinstance(sections, list) or not sections:
        errors.append("sections must be a non-empty array")
    else:
        for idx, section in enumerate(sections):
            if not isinstance(section, dict):
                errors.append(f"sections[{idx}] must be an object")
                continue
            sec_id = section.get("id")
            sec_title = section.get("title")
            if not isinstance(sec_id, str) or not IDENT_RE.match(sec_id):
                errors.append(f"sections[{idx}].id must be a valid snake_case identifier")
            elif sec_id in section_ids:
                errors.append(f"sections[{idx}].id duplicates section '{sec_id}'")
            else:
                section_ids.add(sec_id)
            if not isinstance(sec_title, str) or not sec_title.strip() or has_control_char(sec_title):
                errors.append(f"sections[{idx}].title must be a non-empty printable string")
            elif FORBIDDEN_BRAND_RE.search(sec_title):
                errors.append(f"sections[{idx}].title contains forbidden branding")

    env_allowlist_raw = data.get("env_allowlist")
    env_allowlist: list[str] = []
    env_allowlist_set: set[str] = set()
    if not isinstance(env_allowlist_raw, list):
        errors.append("env_allowlist must be an array")
    else:
        for idx, env_name in enumerate(env_allowlist_raw):
            if not isinstance(env_name, str) or not ENV_VAR_RE.match(env_name):
                errors.append(
                    f"env_allowlist[{idx}] must match OBSERVE_* uppercase identifier (got {env_name!r})"
                )
                continue
            if FORBIDDEN_BRAND_RE.search(env_name):
                errors.append(f"env_allowlist[{idx}] '{env_name}' contains forbidden branding")
            if env_name in env_allowlist_set:
                errors.append(f"env_allowlist[{idx}] duplicates '{env_name}'")
                continue
            env_allowlist.append(env_name)
            env_allowlist_set.add(env_name)

    options = data.get("options")
    if not isinstance(options, list) or not options:
        errors.append("options must be a non-empty array")
        return errors

    seen_ids: set[str] = set()
    seen_default_symbols: dict[str, str] = {}
    seen_option_names: set[str] = set()
    seen_config_members: set[str] = set()
    seen_override_members: set[str] = set()
    seen_setting_keys: set[str] = set()
    seen_env_vars: set[str] = set()

    for idx, entry in enumerate(options):
        if not isinstance(entry, dict):
            errors.append(f"options[{idx}] must be an object")
            continue

        entry_id = entry.get("id")
        label = entry_id if isinstance(entry_id, str) and entry_id else f"options[{idx}]"

        missing_keys = sorted(REQUIRED_OPTION_KEYS - set(entry.keys()))
        unknown_keys = sorted(set(entry.keys()) - ALLOWED_OPTION_KEYS)
        if missing_keys:
            errors.append(f"{label}: missing required keys: {', '.join(missing_keys)}")
        if unknown_keys:
            errors.append(f"{label}: unknown keys: {', '.join(unknown_keys)}")

        if not isinstance(entry_id, str) or not IDENT_RE.match(entry_id):
            errors.append(f"{label}.id must be a valid snake_case identifier (got {entry_id!r})")
        else:
            if entry_id in seen_ids:
                errors.append(f"{label}.id duplicates option id '{entry_id}'")
            seen_ids.add(entry_id)
            default_symbol = cpp_default_constant_name(entry_id)
            if default_symbol in seen_default_symbols:
                errors.append(
                    f"{label}.id '{entry_id}' generates duplicate C++ default constant "
                    f"'{default_symbol}' (already generated by '{seen_default_symbols[default_symbol]}')"
                )
            else:
                seen_default_symbols[default_symbol] = entry_id
            if FORBIDDEN_BRAND_RE.search(entry_id):
                errors.append(f"{label}.id contains forbidden branding")

        section = entry.get("section")
        if not isinstance(section, str) or section not in section_ids:
            errors.append(f"{label}.section references unknown section {section!r}")

        surfaces = entry.get("surfaces")
        surface_set: set[str] = set()
        if not isinstance(surfaces, list) or not surfaces:
            errors.append(f"{label}.surfaces must be a non-empty array")
        else:
            for s in surfaces:
                if not isinstance(s, str) or s not in ALL_SURFACES_SET:
                    errors.append(f"{label}.surfaces contains invalid surface {s!r}")
                elif s in surface_set:
                    errors.append(f"{label}.surfaces duplicates surface '{s}'")
                else:
                    surface_set.add(s)

            if "options" in surface_set and "config" not in surface_set:
                errors.append(f"{label}.surfaces includes 'options' without 'config'")
            if "editor_plugin" in surface_set and "project_settings" not in surface_set:
                errors.append(f"{label}.surfaces includes 'editor_plugin' without 'project_settings'")

            if surface_set != ALL_SURFACES_SET:
                reason = entry.get("surface_exception_reason")
                if not isinstance(reason, str) or not reason.strip() or has_control_char(reason):
                    errors.append(
                        f"{label}: partial surfaces {sorted(surface_set)} require non-empty surface_exception_reason"
                    )
            elif "surface_exception_reason" in entry:
                errors.append(
                    f"{label}: surface_exception_reason is only permitted for partial-surface options"
                )

        if "runtime_default_note" in entry:
            note = entry["runtime_default_note"]
            if not isinstance(note, str) or not note.strip() or has_control_char(note):
                errors.append(f"{label}.runtime_default_note must be a non-empty printable string")
            elif FORBIDDEN_BRAND_RE.search(note):
                errors.append(f"{label}.runtime_default_note contains forbidden branding")

        option_name = entry.get("option_name")
        config_member = entry.get("config_member")
        override_member = entry.get("override_member")
        setting_key = entry.get("setting_key")

        # Surface-specific mapping completeness & uniqueness
        if "options" in surface_set:
            if not isinstance(option_name, str) or not IDENT_RE.match(option_name):
                errors.append(
                    f"{label}.option_name must be a valid identifier when 'options' surface is enabled"
                )
            else:
                if option_name in seen_option_names:
                    errors.append(f"{label}.option_name duplicates '{option_name}'")
                seen_option_names.add(option_name)
                if FORBIDDEN_BRAND_RE.search(option_name):
                    errors.append(f"{label}.option_name contains forbidden branding")
        elif option_name is not None:
            errors.append(
                f"{label}.option_name must be null when 'options' is not in surfaces (got {option_name!r})"
            )

        if "config" in surface_set:
            if not isinstance(config_member, str) or not MEMBER_PATH_RE.match(config_member):
                errors.append(
                    f"{label}.config_member must be a valid member path when 'config' surface is enabled"
                )
            else:
                if config_member in seen_config_members:
                    errors.append(f"{label}.config_member duplicates '{config_member}'")
                seen_config_members.add(config_member)
                if FORBIDDEN_BRAND_RE.search(config_member):
                    errors.append(f"{label}.config_member contains forbidden branding")

            if not isinstance(override_member, str) or not IDENT_RE.match(override_member):
                errors.append(
                    f"{label}.override_member must be a valid identifier when 'config' surface is enabled"
                )
            else:
                if override_member in seen_override_members:
                    errors.append(f"{label}.override_member duplicates '{override_member}'")
                seen_override_members.add(override_member)
                if FORBIDDEN_BRAND_RE.search(override_member):
                    errors.append(f"{label}.override_member contains forbidden branding")
        else:
            if config_member is not None:
                errors.append(
                    f"{label}.config_member must be null when 'config' is not in surfaces"
                )
            if override_member is not None:
                errors.append(
                    f"{label}.override_member must be null when 'config' is not in surfaces"
                )

        if "project_settings" in surface_set or "editor_plugin" in surface_set:
            if not isinstance(setting_key, str) or not SETTING_KEY_RE.match(setting_key):
                errors.append(
                    f"{label}.setting_key must be a valid 'observe/<group>/<name>' key when "
                    f"project_settings/editor_plugin surface is enabled (got {setting_key!r})"
                )
            else:
                if setting_key in seen_setting_keys:
                    errors.append(f"{label}.setting_key duplicates '{setting_key}'")
                seen_setting_keys.add(setting_key)
                if FORBIDDEN_BRAND_RE.search(setting_key):
                    errors.append(f"{label}.setting_key contains forbidden branding")
        elif setting_key is not None:
            errors.append(
                f"{label}.setting_key must be null when neither project_settings nor editor_plugin is in surfaces"
            )

        value_kind = entry.get("value_kind")
        default = entry.get("default")
        if not isinstance(value_kind, str) or value_kind not in VALID_VALUE_KINDS:
            errors.append(f"{label}.value_kind must be one of {sorted(VALID_VALUE_KINDS)} (got {value_kind!r})")
            continue

        # Default type & domain validation (explicitly rejecting bool as int)
        default_valid = True
        if value_kind == "bool":
            if not isinstance(default, bool):
                errors.append(f"{label}.default must be bool for value_kind 'bool' (got {default!r})")
                default_valid = False
        elif value_kind == "string":
            if not isinstance(default, str) or has_control_char(default):
                errors.append(
                    f"{label}.default must be a printable string for value_kind 'string' (got {default!r})"
                )
                default_valid = False
        elif value_kind == "size":
            if not is_strict_int(default) or default < 0 or default > (1 << 63) - 1:
                errors.append(
                    f"{label}.default must be a non-negative int64 for value_kind 'size' (got {default!r})"
                )
                default_valid = False
        elif value_kind == "u32":
            if not is_strict_int(default) or default < 0 or default > 0xFFFFFFFF:
                errors.append(
                    f"{label}.default must be a uint32 integer for value_kind 'u32' (got {default!r})"
                )
                default_valid = False
        elif value_kind == "mask":
            if not is_strict_int(default) or default < 0 or default > 0xFFFFFFFF:
                errors.append(
                    f"{label}.default must be a uint32 bitmask integer for value_kind 'mask' (got {default!r})"
                )
                default_valid = False
        elif value_kind == "severity_level":
            if not is_strict_int(default) or default not in SEVERITY_LEVEL_ENUM_NAMES:
                errors.append(
                    f"{label}.default must be an integer in [0, 5] for value_kind 'severity_level' (got {default!r})"
                )
                default_valid = False
        elif value_kind == "double":
            if isinstance(default, bool) or not isinstance(default, float) or not math.isfinite(default):
                errors.append(
                    f"{label}.default must be a finite float for value_kind 'double' (got {default!r})"
                )
                default_valid = False
        elif value_kind == "string_list":
            if not isinstance(default, list) or not all(
                isinstance(item, str) and not has_control_char(item) for item in default
            ):
                errors.append(
                    f"{label}.default must be an array of printable strings for value_kind 'string_list'"
                )
                default_valid = False

        sensitive = entry.get("sensitive")
        if not isinstance(sensitive, bool):
            errors.append(f"{label}.sensitive must be bool (got {sensitive!r})")
        elif sensitive and default_valid:
            if value_kind == "string" and default != "":
                errors.append(f"{label}: sensitive string option must default to empty string")
            elif value_kind == "string_list" and default != []:
                errors.append(f"{label}: sensitive string_list option must default to empty array")
            elif value_kind not in ("string", "string_list"):
                errors.append(f"{label}: sensitive option must have string or string_list value_kind")

        env_var = entry.get("env_var")
        if env_var is not None:
            if not isinstance(env_var, str) or not ENV_VAR_RE.match(env_var):
                errors.append(f"{label}.env_var must be null or OBSERVE_* identifier (got {env_var!r})")
            else:
                if env_var not in env_allowlist_set:
                    errors.append(f"{label}.env_var '{env_var}' is not present in env_allowlist")
                if env_var in seen_env_vars:
                    errors.append(f"{label}.env_var duplicates '{env_var}'")
                seen_env_vars.add(env_var)
                if "config" not in surface_set:
                    errors.append(f"{label}.env_var '{env_var}' requires 'config' in surfaces")
                if value_kind not in ("bool", "string"):
                    errors.append(
                        f"{label}.env_var '{env_var}' only supports value_kind 'bool' or 'string' (got '{value_kind}')"
                    )

        hint = entry.get("godot_hint")
        hint_string = entry.get("godot_hint_string")
        if not isinstance(hint, str) or hint not in VALID_HINTS:
            errors.append(f"{label}.godot_hint must be one of {sorted(VALID_HINTS)} (got {hint!r})")
        elif not isinstance(hint_string, str) or has_control_char(hint_string):
            errors.append(f"{label}.godot_hint_string must be a printable string")
        else:
            if FORBIDDEN_BRAND_RE.search(hint_string):
                errors.append(f"{label}.godot_hint_string contains forbidden branding")
            if hint == "NONE":
                if hint_string != "":
                    errors.append(
                        f"{label}.godot_hint_string must be empty when godot_hint is 'NONE' (got {hint_string!r})"
                    )
            elif hint == "RANGE":
                if value_kind not in ("size", "u32", "double"):
                    errors.append(
                        f"{label}.godot_hint 'RANGE' is incompatible with value_kind '{value_kind}'"
                    )
                else:
                    bounds = parse_range_hint(hint_string, is_float=(value_kind == "double"))
                    if bounds is None:
                        errors.append(
                            f"{label}.godot_hint_string '{hint_string}' is not a valid RANGE specification"
                        )
                    elif default_valid:
                        min_val, max_val = bounds
                        if float(default) < min_val or float(default) > max_val:
                            errors.append(
                                f"{label}.default ({default}) is outside RANGE [{min_val}, {max_val}]"
                            )
            elif hint == "FLAGS":
                if value_kind != "mask":
                    errors.append(
                        f"{label}.godot_hint 'FLAGS' is only valid for value_kind 'mask' (got '{value_kind}')"
                    )
                else:
                    pairs = parse_key_int_pairs(hint_string)
                    if pairs is None:
                        errors.append(
                            f"{label}.godot_hint_string '{hint_string}' is not a valid FLAGS specification"
                        )
                    else:
                        allowed_mask = 0
                        for flag_name, flag_bit in pairs:
                            if flag_bit <= 0 or flag_bit > 0xFFFFFFFF or (flag_bit & (flag_bit - 1)) != 0:
                                errors.append(
                                    f"{label}.godot_hint_string flag '{flag_name}:{flag_bit}' must be a uint32 power of two"
                                )
                            else:
                                allowed_mask |= flag_bit
                        if default_valid and (default & ~allowed_mask) != 0:
                            errors.append(
                                f"{label}.default ({default}) sets bits outside FLAGS mask {allowed_mask}"
                            )
            elif hint == "ENUM":
                if value_kind not in ("severity_level", "u32", "size"):
                    errors.append(
                        f"{label}.godot_hint 'ENUM' is incompatible with value_kind '{value_kind}'"
                    )
                else:
                    pairs = parse_key_int_pairs(hint_string)
                    if pairs is None:
                        errors.append(
                            f"{label}.godot_hint_string '{hint_string}' is not a valid ENUM specification"
                        )
                    elif default_valid:
                        enum_values = {val for _, val in pairs}
                        if default not in enum_values:
                            errors.append(
                                f"{label}.default ({default}) is not present in ENUM values {sorted(enum_values)}"
                            )

    unused_env_vars = [env for env in env_allowlist if env not in seen_env_vars]
    for env in unused_env_vars:
        errors.append(f"env_allowlist entry '{env}' is not referenced by any option")

    return errors


def cpp_default_constant_name(entry_id: str) -> str:
    return f"kDefault{snake_to_pascal(entry_id)}"


def cpp_default_declaration(entry: dict[str, Any]) -> str:
    const_name = cpp_default_constant_name(entry["id"])
    kind = entry["value_kind"]
    default = entry["default"]

    if kind == "bool":
        literal = "true" if default else "false"
        return f"inline constexpr bool {const_name} = {literal};"
    if kind == "string":
        return f"inline constexpr std::string_view {const_name} = {cpp_quote(default)};"
    if kind == "size":
        return f"inline constexpr std::size_t {const_name} = std::size_t{{{default}ULL}};"
    if kind in ("u32", "mask"):
        return f"inline constexpr uint32_t {const_name} = {default}U;"
    if kind == "severity_level":
        enum_name = SEVERITY_LEVEL_ENUM_NAMES[default]
        return f"inline constexpr SeverityLevel {const_name} = SeverityLevel::{enum_name};"
    if kind == "double":
        return f"inline constexpr double {const_name} = {repr(float(default))};"
    if kind == "string_list":
        if not default:
            return f"inline constexpr std::array<std::string_view, 0> {const_name} = {{}};"
        quoted = ", ".join(cpp_quote(item) for item in default)
        return (
            f"inline constexpr std::array<std::string_view, {len(default)}> "
            f"{const_name} = {{{quoted}}};"
        )
    raise ValueError(f"Unsupported value_kind: {kind}")


def render_cpp_header(data: dict[str, Any]) -> str:
    options: list[dict[str, Any]] = data["options"]
    env_allowlist: list[str] = data["env_allowlist"]

    config_options = [opt for opt in options if "config" in opt["surfaces"]]
    options_props = [opt for opt in options if "options" in opt["surfaces"]]
    project_settings = [opt for opt in options if "project_settings" in opt["surfaces"]]
    project_setting_overrides = [
        opt for opt in options if "project_settings" in opt["surfaces"] and "config" in opt["surfaces"]
    ]
    env_by_name = {opt["env_var"]: opt for opt in options if opt["env_var"] is not None}

    auto_init_opt = next((opt for opt in options if opt["id"] == "auto_init"), None)

    lines: list[str] = [
        "// Copyright (c) 2026 Cafecito Games LLC",
        "// SPDX-License-Identifier: MIT",
        "//",
        "// GENERATED FILE — DO NOT EDIT DIRECTLY.",
        "// Source of truth: scripts/options-schema.json",
        "// Regenerate with: python3 scripts/sync-options-schema.py --write",
        "",
        "// clang-format off",
        "",
        "#pragma once",
        "",
        '#include "core/observe_error.h"',
        "",
        "#include <array>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace observe::core::schema {",
        "",
        "enum class OptionValueKind : uint8_t {",
        "\tBool,",
        "\tString,",
        "\tSize,",
        "\tU32,",
        "\tMask,",
        "\tSeverityLevel,",
        "\tDouble,",
        "\tStringList,",
        "};",
        "",
        "enum class OptionPropertyHint : uint8_t {",
        "\tNone,",
        "\tRange,",
        "\tFlags,",
        "\tEnum,",
        "};",
        "",
        f"inline constexpr std::size_t kSharedOptionCount = {len(config_options)}U;",
        f"inline constexpr std::size_t kProjectSettingCount = {len(project_settings)}U;",
        f"inline constexpr std::size_t kSupportedEnvVarCount = {len(env_allowlist)}U;",
        "",
    ]

    if auto_init_opt is not None:
        lines.append(
            f"inline constexpr std::string_view kSettingAutoInit = {cpp_quote(auto_init_opt['setting_key'])};"
        )
        lines.append("")

    lines.append("inline constexpr std::array<std::string_view, kSupportedEnvVarCount> kSupportedEnvVars = {")
    for env_name in env_allowlist:
        lines.append(f"\t{cpp_quote(env_name)},")
    lines.append("};")
    lines.append("")

    lines.append("// Schema-derived default constants for all options.")
    for opt in options:
        lines.append(cpp_default_declaration(opt))
    lines.append("")
    lines.append("} // namespace observe::core::schema")
    lines.append("")

    # X-macro: all config options (id, config_member, override_member, value_kind, default_const)
    lines.append("#define OBSERVE_FOR_EACH_CONFIG_OPTION(X) \\")
    for idx, opt in enumerate(config_options):
        suffix = " \\" if idx + 1 < len(config_options) else ""
        lines.append(
            f"\tX({opt['id']}, {opt['config_member']}, {opt['override_member']}, "
            f"{CPP_VALUE_KIND_ENUM[opt['value_kind']]}, {cpp_default_constant_name(opt['id'])}){suffix}"
        )
    lines.append("")

    # X-macro: allowlisted env vars in canonical allowlist order
    lines.append("#define OBSERVE_FOR_EACH_ENV_OPTION(X) \\")
    for idx, env_name in enumerate(env_allowlist):
        opt = env_by_name[env_name]
        suffix = " \\" if idx + 1 < len(env_allowlist) else ""
        lines.append(
            f"\tX({cpp_quote(env_name)}, {opt['id']}, {opt['config_member']}, "
            f"{opt['override_member']}, {CPP_VALUE_KIND_ENUM[opt['value_kind']]}){suffix}"
        )
    lines.append("")

    # X-macro: ObserveOptions properties (option_name, config_member, override_member, value_kind)
    lines.append("#define OBSERVE_FOR_EACH_OPTIONS_PROPERTY(X) \\")
    for idx, opt in enumerate(options_props):
        suffix = " \\" if idx + 1 < len(options_props) else ""
        lines.append(
            f"\tX({opt['option_name']}, {opt['config_member']}, {opt['override_member']}, "
            f"{CPP_VALUE_KIND_ENUM[opt['value_kind']]}){suffix}"
        )
    lines.append("")

    # X-macro: all ProjectSettings registrations (id, setting_key, value_kind, default_const, hint, hint_string)
    lines.append("#define OBSERVE_FOR_EACH_PROJECT_SETTING(X) \\")
    for idx, opt in enumerate(project_settings):
        suffix = " \\" if idx + 1 < len(project_settings) else ""
        lines.append(
            f"\tX({opt['id']}, {cpp_quote(opt['setting_key'])}, "
            f"{CPP_VALUE_KIND_ENUM[opt['value_kind']]}, {cpp_default_constant_name(opt['id'])}, "
            f"{CPP_HINT_ENUM[opt['godot_hint']]}, {cpp_quote(opt['godot_hint_string'])}){suffix}"
        )
    lines.append("")

    # X-macro: ProjectSettings overrides mapped into ObserveConfigOverrides
    lines.append("#define OBSERVE_FOR_EACH_PROJECT_SETTING_OVERRIDE(X) \\")
    for idx, opt in enumerate(project_setting_overrides):
        suffix = " \\" if idx + 1 < len(project_setting_overrides) else ""
        lines.append(
            f"\tX({opt['id']}, {cpp_quote(opt['setting_key'])}, {opt['override_member']}, "
            f"{CPP_VALUE_KIND_ENUM[opt['value_kind']]}){suffix}"
        )
    lines.append("")
    lines.append("// clang-format on")
    lines.append("")

    return "\n".join(lines)


def gd_default_literal(entry: dict[str, Any]) -> str:
    kind = entry["value_kind"]
    default = entry["default"]
    if kind == "bool":
        return "true" if default else "false"
    if kind == "string":
        return gd_quote(default)
    if kind in ("size", "u32", "mask", "severity_level"):
        return str(default)
    if kind == "double":
        return repr(float(default))
    if kind == "string_list":
        if not default:
            return "PackedStringArray()"
        items = ", ".join(gd_quote(item) for item in default)
        return f"PackedStringArray([{items}])"
    raise ValueError(f"Unsupported value_kind: {kind}")


def render_editor_plugin_block(data: dict[str, Any]) -> list[str]:
    section_titles = {sec["id"]: sec["title"] for sec in data["sections"]}
    editor_options = [opt for opt in data["options"] if "editor_plugin" in opt["surfaces"]]

    lines: list[str] = []
    current_section: str | None = None
    for opt in editor_options:
        sec_id = opt["section"]
        if sec_id != current_section:
            if current_section is not None:
                lines.append("")
            lines.append(f"\t# {section_titles[sec_id]}")
            current_section = sec_id

        key_lit = gd_quote(opt["setting_key"])
        def_lit = gd_default_literal(opt)
        type_const = GDSCRIPT_TYPE_FOR_KIND[opt["value_kind"]]
        hint = opt["godot_hint"]
        hint_str = opt["godot_hint_string"]

        if hint == "NONE" and hint_str == "":
            lines.append(f"\t_define_setting({key_lit}, {def_lit}, {type_const})")
        else:
            hint_const = GDSCRIPT_HINT_FOR_SCHEMA[hint]
            lines.append(
                f"\t_define_setting({key_lit}, {def_lit}, {type_const}, {hint_const}, {gd_quote(hint_str)})"
            )
    return lines


def render_editor_plugin_file(existing_text: str, data: dict[str, Any]) -> tuple[str | None, str | None]:
    normalized = existing_text.replace("\r\n", "\n")
    raw_lines = normalized.split("\n")
    begin_indices = [i for i, line in enumerate(raw_lines) if line == EDITOR_BEGIN_MARKER]
    end_indices = [i for i, line in enumerate(raw_lines) if line == EDITOR_END_MARKER]

    if len(begin_indices) != 1 or len(end_indices) != 1:
        return (
            None,
            f"{EDITOR_PLUGIN_REL} must contain exactly one '{EDITOR_BEGIN_MARKER.strip()}' "
            f"and one '{EDITOR_END_MARKER.strip()}' marker",
        )
    begin_idx = begin_indices[0]
    end_idx = end_indices[0]
    if begin_idx >= end_idx:
        return (
            None,
            f"{EDITOR_PLUGIN_REL} has '{EDITOR_BEGIN_MARKER.strip()}' after '{EDITOR_END_MARKER.strip()}'",
        )

    generated_lines = render_editor_plugin_block(data)
    updated_lines = raw_lines[: begin_idx + 1] + generated_lines + raw_lines[end_idx:]
    rendered = "\n".join(updated_lines)
    if not rendered.endswith("\n"):
        rendered += "\n"
    return rendered, None


def expected_xml_default(entry: dict[str, Any]) -> str:
    kind = entry["value_kind"]
    default = entry["default"]
    if kind == "bool":
        return "true" if default else "false"
    if kind == "string":
        return f'"{default}"'
    if kind in ("size", "u32", "mask", "severity_level"):
        return str(default)
    if kind == "double":
        return repr(float(default))
    if kind == "string_list":
        if not default:
            return "PackedStringArray()"
        items = ", ".join(f'"{item}"' for item in default)
        return f"PackedStringArray({items})"
    raise ValueError(f"Unsupported value_kind: {kind}")


def validate_options_xml(xml_path: Path, data: dict[str, Any]) -> list[str]:
    if not xml_path.is_file():
        return [f"{OPTIONS_XML_REL}: file not found"]

    try:
        tree = ET.parse(xml_path)
    except ET.ParseError as exc:
        return [f"{OPTIONS_XML_REL}: XML parse error: {exc}"]

    root = tree.getroot()
    if root.tag != "class" or root.attrib.get("name") != "ObserveOptions":
        return [f"{OPTIONS_XML_REL}: expected <class name=\"ObserveOptions\"> root element"]

    members_el = root.find("members")
    if members_el is None:
        return [f"{OPTIONS_XML_REL}: missing <members> section"]

    xml_members: dict[str, dict[str, str]] = {}
    errors: list[str] = []
    for member in members_el.findall("member"):
        name = member.attrib.get("name", "")
        if not name:
            errors.append(f"{OPTIONS_XML_REL}: encountered <member> without name attribute")
            continue
        if name in xml_members:
            errors.append(f"{OPTIONS_XML_REL}: duplicate <member name=\"{name}\">")
            continue
        xml_members[name] = dict(member.attrib)

    expected_options = {
        opt["option_name"]: opt for opt in data["options"] if "options" in opt["surfaces"]
    }

    missing_in_xml = sorted(set(expected_options.keys()) - set(xml_members.keys()))
    extra_in_xml = sorted(set(xml_members.keys()) - set(expected_options.keys()))

    for name in missing_in_xml:
        errors.append(
            f"{OPTIONS_XML_REL}: missing <member name=\"{name}\"> required by options-schema.json"
        )
    for name in extra_in_xml:
        errors.append(
            f"{OPTIONS_XML_REL}: unexpected <member name=\"{name}\"> not present in options-schema.json"
        )

    for name in sorted(set(expected_options.keys()) & set(xml_members.keys())):
        opt = expected_options[name]
        attrs = xml_members[name]
        expected_attrs = {
            "type": XML_TYPE_FOR_KIND[opt["value_kind"]],
            "setter": f"set_{name}",
            "getter": f"get_{name}",
            "default": expected_xml_default(opt),
        }
        for field, expected_val in expected_attrs.items():
            actual_val = attrs.get(field)
            if actual_val != expected_val:
                errors.append(
                    f"{OPTIONS_XML_REL}: member '{name}' attribute '{field}' drift "
                    f"(expected={expected_val!r}, actual={actual_val!r})"
                )

    return errors


def format_diff(rel_path: Path, actual: str, expected: str) -> str:
    diff_lines = difflib.unified_diff(
        actual.splitlines(keepends=True),
        expected.splitlines(keepends=True),
        fromfile=f"a/{rel_path.as_posix()}",
        tofile=f"b/{rel_path.as_posix()}",
    )
    return "".join(diff_lines)


def parse_args(argv: list[str]) -> argparse.Namespace:
    default_repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Validate scripts/options-schema.json and sync derived option surfaces."
    )
    mode_group = parser.add_mutually_exclusive_group()
    mode_group.add_argument(
        "--check",
        action="store_true",
        help="Validate schema and fail if any derived file or ObserveOptions.xml has drifted (default).",
    )
    mode_group.add_argument(
        "--write",
        action="store_true",
        help="Validate schema fail-closed in memory and write deterministic generated files.",
    )
    parser.add_argument(
        "--schema",
        type=Path,
        default=None,
        help="Path to options-schema.json (default: <repo-root>/scripts/options-schema.json).",
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root,
        help="Repository root path (default: parent of scripts/).",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)
    repo_root = args.repo_root.resolve()
    schema_path = args.schema.resolve() if args.schema is not None else repo_root / "scripts" / "options-schema.json"
    write_mode = bool(args.write)

    if not schema_path.is_file():
        print(f"error: schema file not found: {schema_path}", file=sys.stderr)
        return 1

    try:
        with schema_path.open("r", encoding="utf-8") as handle:
            data = json.load(handle)
    except json.JSONDecodeError as exc:
        print(f"error: malformed JSON in {schema_path}: {exc}", file=sys.stderr)
        return 1

    schema_errors = validate_schema(data)
    if schema_errors:
        print(f"error: options schema validation failed ({len(schema_errors)} error(s)):", file=sys.stderr)
        for err in schema_errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    # Render all generated outputs completely in memory BEFORE writing anything.
    expected_cpp_header = render_cpp_header(data)

    editor_plugin_path = repo_root / EDITOR_PLUGIN_REL
    if not editor_plugin_path.is_file():
        print(f"error: missing {EDITOR_PLUGIN_REL} under {repo_root}", file=sys.stderr)
        return 1
    existing_editor_plugin = editor_plugin_path.read_text(encoding="utf-8")
    expected_editor_plugin, marker_err = render_editor_plugin_file(existing_editor_plugin, data)
    if marker_err is not None or expected_editor_plugin is None:
        print(f"error: {marker_err}", file=sys.stderr)
        return 1

    gen_header_path = repo_root / GEN_HEADER_REL
    options_xml_path = repo_root / OPTIONS_XML_REL

    if write_mode:
        gen_header_path.parent.mkdir(parents=True, exist_ok=True)
        with gen_header_path.open("w", encoding="utf-8", newline="\n") as handle:
            handle.write(expected_cpp_header)
        with editor_plugin_path.open("w", encoding="utf-8", newline="\n") as handle:
            handle.write(expected_editor_plugin)
        print(
            f"[ok] wrote {GEN_HEADER_REL.as_posix()} and updated {EDITOR_PLUGIN_REL.as_posix()} "
            f"({len(data['options'])} schema entries)"
        )
        return 0

    # --check mode (read-only)
    drift_found = False

    if not gen_header_path.is_file():
        print(f"error: missing generated header {GEN_HEADER_REL.as_posix()}", file=sys.stderr)
        drift_found = True
    else:
        actual_cpp_header = gen_header_path.read_text(encoding="utf-8")
        if actual_cpp_header != expected_cpp_header:
            print(
                f"error: drift detected in {GEN_HEADER_REL.as_posix()} "
                "(run 'python3 scripts/sync-options-schema.py --write' or 'task docs:update')",
                file=sys.stderr,
            )
            print(format_diff(GEN_HEADER_REL, actual_cpp_header, expected_cpp_header), file=sys.stderr)
            drift_found = True

    if existing_editor_plugin != expected_editor_plugin:
        print(
            f"error: drift detected in {EDITOR_PLUGIN_REL.as_posix()} "
            "(run 'python3 scripts/sync-options-schema.py --write' or 'task docs:update')",
            file=sys.stderr,
        )
        print(format_diff(EDITOR_PLUGIN_REL, existing_editor_plugin, expected_editor_plugin), file=sys.stderr)
        drift_found = True

    xml_errors = validate_options_xml(options_xml_path, data)
    if xml_errors:
        print(f"error: {OPTIONS_XML_REL.as_posix()} drift detected ({len(xml_errors)} issue(s)):", file=sys.stderr)
        for err in xml_errors:
            print(f"  - {err}", file=sys.stderr)
        drift_found = True

    if drift_found:
        return 1

    shared_count = sum(1 for opt in data["options"] if "config" in opt["surfaces"])
    exception_count = len(data["options"]) - shared_count
    print(
        f"[ok] options schema verified ({shared_count} shared options, "
        f"{exception_count} surface exception(s), {len(data['env_allowlist'])} env vars)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
