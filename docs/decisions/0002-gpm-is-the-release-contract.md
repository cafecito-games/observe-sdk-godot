# ADR 0002: `gpm` Components Are the Primary Release Contract

- Status: accepted
- Date: 2026-12-11

## Decision

Every SDK release publishes `gpm-index.toml`, mandatory `core`, exact supported platform slices,
and required shared artifacts. A monolithic zip is optional and secondary.

## Reasons

- Consumers should download only their editor host and declared export targets.
- Android's AAR can be stored once while both ABI slices depend on it.
- Each component is checksum-pinned and reproducible.
- The reassembled `.gdextension` is deterministic and can be validated in a scratch game.

## Consequences

- Release packaging must use a staged shippable tree because `gpm` has no general exclusion rule.
- `packaging/gpm-package.toml` stays out of the repository root.
- Git sources are not called sliced installations.
- Package reproducibility and idempotent installation are release-blocking tests.

