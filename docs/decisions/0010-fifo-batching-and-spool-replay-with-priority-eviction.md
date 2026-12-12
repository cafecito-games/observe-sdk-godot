# ADR 0010: Preserve FIFO Through Mixed Batching and Spool Replay While Retaining Priority Eviction

- Status: accepted
- Date: 2026-12-12

## Context

`docs/architecture.md` §7 states two distinct delivery invariants:

1. **FIFO ordering**: FIFO sequence order is preserved through batching and recovery, and startup
   schedules valid recovered entries oldest first.
2. **Priority protection under pressure**: The spool uses explicit priority classes
   (`Crash > Error > Standard`) so crash and error evidence survives ordinary telemetry pressure
   via oldest-first eviction of lower-priority entries.

During SDK review of `main`, two ordering conflicts were identified against those invariants:

1. **Spool replay reordered by priority**: `SpoolStore::reconcile()` used the same priority-first
   comparator (`Crash < Error < Standard`, then ascending sequence) for deduplication candidate
   selection and for final replay ordering. As a result, a newer crash envelope (for example,
   sequence 2) overtook an older retained standard envelope (sequence 1) during startup recovery
   even when no spool pressure occurred.
2. **Mixed telemetry batching reordered by record type**: `build_telemetry_batch()` separated mixed
   pending records into per-type vectors (`metrics`, `logs`, `events`, `feedbacks`, `transactions`,
   `sessions`) without preserving admission order, and `encode_batch()` emitted all metrics before
   all logs and all events. Enqueueing `log A`, `event B`, `metric C`, `log D` changed outbound
   item order even without restart.

## Decision

1. **Separate spool comparators by responsibility**:
   - **Deduplication candidate selection**: Keep the priority-first comparator
     (`candidate_priority_order_less`: `Crash < Error < Standard`, then ascending sequence, then
     filename) before deduplication so colliding sequence numbers or colliding 32-hex event IDs
     retain the deterministic higher-priority/older winner and quarantine duplicates before final
     replay sorting.
   - **Pressure eviction**: Keep priority ranking authoritative in both `SpoolStore::reconcile()`
     and `SpoolStore::persist()`, evicting lower priority first (`Standard` before `Error` before
     `Crash`) and oldest persisted sequence first among equal priorities. Every eviction is counted
     once and produces a client report.
   - **Final replay order**: Sort surviving entries in `SpoolStore::reconcile()` and
     `SpoolStore::list_entries()` by `replay_order_less` (ascending persisted `sequence`, then
     priority rank, then filename). `DeliveryEngine::start()` assigns contiguous 1-based recovery
     ordinals after final sorting so flush accounting remains independent of sequence gaps left by
     eviction. Replay never rewrites persisted sequences, IDs, or envelope payloads.
2. **Preserve admission order through mixed batching via ordered item runs**:
   - Extend `core::TelemetryBatch` with `ordered_entries`, recording each non-client-report item's
     `(kind, index)` in exact queue admission order.
   - `build_telemetry_batch()` populates `ordered_entries` while keeping typed vectors, promoted
     batch priority, per-record trace identity, category counts, event IDs, and sequence bounds.
   - `encode_batch()` validates `ordered_entries` fail-closed when present, resolves the default
     envelope `event_id` in admission order, emits items in exact `ordered_entries` order while
     coalescing contiguous runs of `LogRecord` into one `log` item and contiguous runs of
     `MetricRecord` into one `trace_metric` item, and appends any `client_report` items last.
     Direct `TelemetryBatch` callers that leave `ordered_entries` empty keep the existing
     typed-vector order and golden wire fixtures unchanged.
   - Preserve attachment isolation in `select_next_batch()`, left-to-right FIFO subdivision in
     `split_batch_in_half()`, and per-record enqueue timestamps (`PendingRecord::enqueued_at`) so
     interval-triggered draining after partial batches never introduces an extra flush interval per
     run.

## Consequences

- Live mixed batches emit items in relative admission order across size, interval, explicit flush,
  background, and shutdown triggers while contiguous logs and metrics still batch into single wire
  items without adding extra HTTP requests or flush intervals.
- Forced envelope splitting and attachment isolation preserve admission order, attachment-to-event
  associations, byte bounds, client report accounting, in-flight queue capacity, and byte-identical
  retries.
- Recovered spool envelopes always drain before new live work in ascending persisted sequence
  order, while priority classes remain authoritative for surviving spool cap pressure.
- No spool filename format migration or envelope re-encoding is required; existing spooled files
  remain valid and immutable.
- FIFO ordering applies to SDK dispatch and outbound envelope item order; query presentation order
  remains outside SDK control.
