# Windows export qualification

CI builds each SDK variant once with its own detached symbols. The package
job reuses the exact DLLs loaded by the native job and verifies the symbols
again against the files in the Windows component. The release workflow runs
the same checks with the release version embedded.

## Running the suites

Run the CI workflow and use artifacts from that single run. Windows Crash
Hooks, including its paired suppression tests, must pass before live integration.
To run the suites on Windows Server 2025, check out that commit and extract
the following artifacts.

| Artifact | Destination |
| --- | --- |
| `windows-cafecito-editor` | `build/windows-editor` |
| `windows-templates` | `build/engines` |
| `windows-symbol-runtimes` | `build/windows-symbols` |
| `windows-dll-debug-files` | `build/windows-symbols` |
| `windows-inline` | `build/windows-inline` |
| `windows-wire-fixture` | `build/windows-x86_64-tests/tools` |

Use Git Bash, native Python 3.9 or later on PATH as `python`, and Task.

Run `task integration:windows` for the complete suite. This uses the same
nine suite names and order as `task integration`. The wire fixture, API,
logger, attachments, metrics, tracing and demo share assertions with Linux.
First verify rejections for a missing DLL, an invalid runtime and an
unavailable server. The demo starts without a Godot cache on the pinned
Cafecito editor. Its [control project](testing-strategy.md#windows-editor-imports)
contains no addons. First and second imports must both
succeed and register the SDK before the game starts. The other fixtures
stage their own projects. Each suite uses temporary storage and loopback
services. CI reports pass/fail and durations, excludes raw logs and fails
unless all nine results are present and successful.

To run just the two export and symbolication suites, use these targets.

```sh
task integration:windows:symbolication
task integration:windows:crash-recovery
```

The first suite uses a small controlled inline fixture. The cross-build
records the expected function and source lines from the actual link. A
matching event must resolve the caller and inline frame. A different ID in
an independent Observe project must report missing symbols.

The second suite imports an explicitly registered addon into an isolated
Godot fixture and exports a pack for the matching debug or release template.
The editor checks default suppression. Each game runs in a child process.
The fixture intentionally invokes Godot's crash API during a synchronous
SDK callback so both the game engine and the SDK are on the stack. Run only
in disposable test projects. Never point the suite at a real game's storage.

## Required observations

- An inactive capture leaves no evidence. A damaged source moves to quarantine
  without producing an event.
- Tracked recovery retains the same raw file through an offline launch and a
  lost response. The next acknowledged launch cleans up. A further clean
  launch emits nothing. Untracked recovery must never create a crashed session.
- Query must return one logical event by the frozen ID, the original release,
  the expected session total and the exact attachment bytes and SHA-256.
  Request counts can exceed the number of distinct stored events.
- The runtime module IDs, sizes and ordered frame addresses must agree with
  the accepted artifact and the linked binaries. Matching symbols must resolve
  both the Godot and SDK callers to nonzero source lines.

The jobs report only test outcomes, public build IDs, cache sizes, synthetic
event IDs, counts, attachment digests and resolved locations. Project state
and raw records live in temporary directories and are excluded from CI artifacts.
