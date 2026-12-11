# ADR 0001: Build the Godot SDK in a Separate Repository

- Status: accepted
- Date: 2026-12-11

## Decision

Develop and release the Godot SDK from `cafecito-games/observe-sdk-godot` rather than under
`sdk/godot` in the Observe monorepo.

## Reasons

- The addon has an independent engine/platform dependency and release cadence.
- Native CI spans C++, Godot, Swift/Xcode, Java/Gradle/NDK, crash backends, and `gpm` packaging.
- `gpm` treats slicing and publishing as the addon repository's responsibility.
- Ordinary `vX.Y.Z` tags and a dedicated GitHub release page are clearer for consumers.
- The repository can use the canonical `addons/observe` authoring layout without mixing shipped
  addon files into a server monorepo.

## Consequences

- Server and SDK changes cannot be atomic commits.
- Compatibility is enforced through pinned live-server black-box tests and golden fixtures.
- The Observe repository retains server/DIF work and a program-level epic; this repository owns
  SDK implementation issues and releases.
- Release notes must state the minimum compatible Observe server version.

