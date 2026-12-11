# ADR 0003: Pin Initial Parity to sentry-godot 2.6.0

- Status: accepted
- Date: 2026-12-11

## Decision

Use sentry-godot 2.6.0 at commit `dc25bf634b50dd52334bef3b5c761e6529aa0934` as the initial
capability baseline.

Parity is outcome-based for Cafecito's supported targets. It does not require Sentry-named public
APIs, Sentry runtime dependencies, or support for the upstream repository's wider platform matrix.

## Reasons

- A pinned version makes acceptance finite and testable.
- 2.6.0 includes session control, native crash configuration, event extras, version inspection, and
  desktop crash-report UX that a vague older baseline could miss.
- Moving upstream releases can be evaluated after v1 rather than silently expanding active work.

## Consequences

- The parity matrix lists every required capability and intentional difference.
- Later upstream changes enter a gap review and future milestone.
- Release notes identify the baseline and do not use an unqualified "latest parity" claim.

