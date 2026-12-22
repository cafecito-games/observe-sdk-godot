# Windows export qualification

The internal Windows build is isolated from packaging while ADR 0011 still
governs release builds. Only the opt-in build enables delivery. Supplying a
release version with `windows_candidate=yes` is an error.

## Running the suites

Run the normal CI workflow. The Linux build verifies the two published engine
pairs, builds the two SDK variants in separate candidate directories and
stages each stripped DLL beside a separate directory of debug files. Neither
candidate artifact matches the release artifact pattern. The native job
downloads only artifacts from the same workflow run. It requires the Windows
Crash Hooks job, including its paired debugger-suppression control, to pass.

To reproduce the native steps on Windows Server 2025, extract the
`windows-template-candidate` artifact into `build/engines` and the
`windows-full-candidate` artifact into `build` in a checkout of the same commit.
Use Git Bash, Python 3.9 or later and Task.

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
