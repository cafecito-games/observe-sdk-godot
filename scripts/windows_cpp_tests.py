#!/usr/bin/env python3
# Copyright (c) 2026 Cafecito Games LLC
# SPDX-License-Identifier: MIT
# /// script
# requires-python = ">=3.9"
# dependencies = []
# ///

"""Shared MinGW build selection, artifact preflight and native doctest runner."""

import argparse
import os
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

SUITES = (
    "tests/api/test_crash_recovery.cpp",
    "tests/core/test_attachments_policy.cpp",
    "tests/core/test_auto_metrics.cpp",
    "tests/core/test_foundation.cpp",
    "tests/core/test_lifecycle_tracer.cpp",
    "tests/core/test_logger_throttle.cpp",
    "tests/core/test_records_scope.cpp",
    "tests/core/test_recovery_ledger.cpp",
    "tests/core/test_tracing_sessions.cpp",
    "tests/platform/test_apple_bridge.cpp",
    "tests/platform/test_fs.cpp",
    "tests/platform/test_random.cpp",
    "tests/platform/test_windows_artifact.cpp",
    "tests/transport/test_batch_builder.cpp",
    "tests/transport/test_client_report_coordinator.cpp",
    "tests/transport/test_delivery_scheduler.cpp",
    "tests/transport/test_flush_tracker.cpp",
    "tests/transport/test_http_windows.cpp",
    "tests/transport/test_shutdown_policy.cpp",
    "tests/transport/test_spool_coordinator.cpp",
    "tests/transport/test_spool_defaults.cpp",
    "tests/windows/test_provider_failures.cpp",
    "tests/windows/test_thread_runtime.cpp",
    "tests/wire/test_wire_encoder.cpp",
)

# Link the portable core and Windows HTTP adapter. Attachment policy, recovery ledger
# and spool need POSIX. Native crash handlers and the runtime stay out.
LIBRARY_SOURCES = (
    "src/api/observe_crash_recovery_coordinator.cpp",
    "src/api/observe_delivery_backend_sink.cpp",
    "src/api/observe_main_thread_dispatcher.cpp",
    "src/api/observe_producer_pipeline.cpp",
    "src/api/observe_runtime_hub.cpp",
    "src/api/observe_scope_bridge.cpp",
    "src/api/observe_session_coordinator.cpp",
    "src/api/observe_span_collector.cpp",
    "src/core/observe_attachment_policy.cpp",
    "src/core/observe_capabilities.cpp",
    "src/core/observe_config.cpp",
    "src/core/observe_hooks.cpp",
    "src/core/observe_ids.cpp",
    "src/core/observe_lifecycle.cpp",
    "src/core/observe_lifecycle_tracer_core.cpp",
    "src/core/observe_logger_throttle.cpp",
    "src/core/observe_metrics_scheduler.cpp",
    "src/core/observe_recovery_ledger.cpp",
    "src/core/observe_sampler.cpp",
    "src/core/observe_scope.cpp",
    "src/core/observe_session_manager.cpp",
    "src/core/observe_trace_context.cpp",
    "src/core/observe_validation.cpp",
    "src/core/observe_version.cpp",
    "src/platform/observe_android_jni.cpp",
    "src/platform/observe_apple_bridge.cpp",
    "src/platform/observe_crash_windows.cpp",
    "src/platform/observe_debug_images.cpp",
    "src/platform/observe_fs.cpp",
    "src/platform/observe_fs_windows.cpp",
    "src/platform/observe_pe_images.cpp",
    "src/platform/observe_platform.cpp",
    "src/platform/observe_random.cpp",
    "src/platform/observe_windows_artifact.cpp",
    "src/platform/observe_windows_filter.cpp",
    "src/platform/observe_windows_sources.cpp",
    "src/transport/observe_attempt_runner.cpp",
    "src/transport/observe_batch_builder.cpp",
    "src/transport/observe_client_report_coordinator.cpp",
    "src/transport/observe_delivery_engine.cpp",
    "src/transport/observe_delivery_scheduler.cpp",
    "src/transport/observe_flush_tracker.cpp",
    "src/transport/observe_http.cpp",
    "src/transport/observe_http_windows.cpp",
    "src/transport/observe_retry.cpp",
    "src/transport/observe_shutdown_policy.cpp",
    "src/transport/observe_spool.cpp",
    "src/transport/observe_spool_coordinator.cpp",
    "src/transport/observe_stats.cpp",
    "src/transport/observe_transport.cpp",
    "src/wire/observe_envelope.cpp",
    "src/wire/observe_json.cpp",
    "src/wire/observe_wire.cpp",
)

WIRE_DIR = "tests/fixtures/wire"
WIRE_FIXTURES = (
    "client_report.envelope",
    "event_with_attachment.envelope",
    "feedback.envelope",
    "logs.envelope",
    "metrics.envelope",
    "session.envelope",
    "transaction.envelope",
)


def select_suites(root=ROOT, suites=SUITES):
    """Map unique executable names to checked-in sources for SCons and CI."""
    if not suites:
        raise ValueError("empty Windows test selection")
    selected = {}
    for source in suites:
        if not re.fullmatch(r"tests/[a-z_]+/test_[a-z0-9_]+\.cpp", source) or not (root / source).is_file():
            raise ValueError(f"invalid Windows test source: {source}")
        name = f"observe_{Path(source).stem}.exe"
        if name in selected:
            raise ValueError(f"duplicate Windows test executable: {name}")
        selected[name] = source
    return selected


def check_files(directory):
    selected = select_suites()
    binaries = [directory / name for name in selected]
    for path in binaries + [ROOT / WIRE_DIR / name for name in WIRE_FIXTURES]:
        if path.is_symlink() or not path.is_file() or not path.stat().st_size:
            raise ValueError(f"missing or invalid file: {path}")
    for binary in binaries:
        if not os.access(binary, os.X_OK):
            raise ValueError(f"not executable: {binary}")
    extras = sorted(path.name for path in directory.iterdir() if path.name not in selected)
    if extras:
        raise ValueError(f"unexpected files in Windows test directory: {extras}")
    return binaries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin_dir", type=Path)
    parser.add_argument("--check-only", action="store_true", help="verify the upload before transfer")
    args = parser.parse_args()
    try:
        binaries = check_files(args.bin_dir.resolve())
        if args.check_only:
            return
        for binary in binaries:
            print(f"[doctest] {binary.name}", flush=True)
            result = subprocess.run([str(binary)], cwd=ROOT)
            if result.returncode:
                raise SystemExit(f"error: {binary.name} exited with status {result.returncode}")
    except (OSError, ValueError) as error:
        raise SystemExit(f"error: {error}") from error
    print(f"[ok] all {len(binaries)} Windows C++ doctest binaries passed")


if __name__ == "__main__":
    main()
