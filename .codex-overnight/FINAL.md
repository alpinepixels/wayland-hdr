OVERNIGHT_COMPLETE=YES

# Kodi audio overnight run

## Scope and safety

- Repository inspected: `/home/dana/kodi-wayland-hdr`
- HEAD: `6bd0862b4b4dc13c6b034f9c22428cbae8d066e0`
- Actual branch: `kodi-hdr07-dv5-qualification` (not changed; it differs from
  the historical handoff branch name)
- Kodi, playback runtime, and GUI tests: not launched
- Source files changed by this run: none
- Rollbacks: none; no stage modified source files

## Stage status

| Stage | Status | Files modified by this stage |
| --- | --- | --- |
| A6.5 | BLOCKED_SOURCE | `.codex-overnight/OVERNIGHT_PLAN.md`, `stages/A6.5-*` |
| A6.6 | BLOCKED_SOURCE | ledger and `stages/A6.6-*` |
| A6.7 | BLOCKED_SOURCE | ledger and `stages/A6.7-*` |
| A6.8 | BLOCKED_SOURCE | ledger and `stages/A6.8-*` |
| A6.9 | BLOCKED_SOURCE | ledger and `stages/A6.9-*` |
| A6.10 | SOURCE_COMPLETE_RUNTIME_PENDING | ledger and `stages/A6.10-*` |
| A6.11 | BLOCKED_SOURCE | ledger and `stages/A6.11-*` |
| A6.12 | SKIPPED_RUNTIME | ledger and `stages/A6.12-*` |
| A6.13 | BLOCKED_SOURCE | ledger and `stages/A6.13-*` |
| A6.14 | PLAN_ONLY | ledger and `stages/A6.14-*` |
| A6.15 | PLAN_ONLY | ledger and `stages/A6.15-*` |
| A6.16 | PLAN_ONLY | ledger and `stages/A6.16-*` |

Every stage has a `before` checkpoint and pre/post source-diff artifact.
The reports contain the full audit evidence and next actions.

## Validation

| Command | Result |
| --- | --- |
| `git diff --check` | pass (0) |
| `cmake --build /home/dana/kodi-wayland-hdr-build --target audioengine -j4` | pass (0) |
| `cmake --build /home/dana/kodi-wayland-hdr-build --target kodi-test -j4` | pass (0) |
| focused non-GUI audio test filter | 164 passed, 0 failed (0) |
| `cmake --build /home/dana/kodi-wayland-hdr-build --target kodi -j4` | pass (0) |
| ASan `audioengine` / `kodi-test` build attempts | blocked (2): missing `build/lib/libcrossguid.a` |

No TSan build/test was run because the equivalent sanitizer tree also lacks a
`kodi-test` binary and sanitizer prerequisite repair may require out-of-scope
dependency work.

## Architectural risks discovered

1. `IAESink::AddPackets()` is a frame-count API documented to block.  The
   ActiveAE sink actor sleeps/retries after a zero write, and PipeWire itself
   waits for capacity.  Removing that retry without a retained,
   generation-qualified pending submission would discard the sample when the
   actor returns it to the stream.
2. PCM has no explicit source-to-physical presentation contract after
   remap/resample/partial publication; it must not inherit TrueHD IEC timing.
3. AC3, E-AC3, DTS, and DTS-HD have different IEC carrier and aggregation
   geometry, so generic frontier publication is unproven.
4. Pause has no typed retained-physical-state fact; resume cannot currently
   prove continue-versus-reacquire presentation authority.
5. Reconfiguration lacks an explicit old-stream/new-stream frontier handoff
   result and deterministic cross-stream test suite.

## Runtime work still required

Run the A6.12 matrix: 120 GB partial-cache seek storm, immediate Stop/Alt+F4,
repeated reopen, PCM, and supported passthrough formats.  Then run the Kodi vs
mpv observable-behavior matrix in `stages/A6.15-report.md`.  Capture revision,
device, media identity, debug log, and an explicit result for every iteration.

## First command tomorrow morning

With the 120 GB test asset selected as `<MEDIA>`, begin the required runtime
gate using the built binary:

```bash
LD_LIBRARY_PATH=/home/dana/opt/ffmpeg-9.0.1-kodi-tls/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} \
  /home/dana/kodi-wayland-hdr-build/kodi.bin --debug "<MEDIA>"
```

Before the cache fills, perform the A6.12 ten alternating seeks and immediate
Stop/Alt+F4 cycle.  This is intentionally not an overnight action.

## Current Git state

`git status --short` reports these pre-existing modified files, unchanged by
this run:

```text
xbmc/cores/AudioEngine/Engines/ActiveAE/ActiveAE.cpp
xbmc/cores/AudioEngine/Engines/ActiveAE/ActiveAE.h
xbmc/cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h
xbmc/cores/AudioEngine/Engines/ActiveAE/ActiveAESink.cpp
xbmc/cores/AudioEngine/Engines/ActiveAE/ActiveAEStream.cpp
xbmc/cores/AudioEngine/Engines/ActiveAE/ActiveAEStream.h
xbmc/cores/AudioEngine/Interfaces/AESink.h
xbmc/cores/AudioEngine/Interfaces/AEStream.h
xbmc/cores/AudioEngine/Sinks/pipewire/AESinkPipewire.cpp
xbmc/cores/AudioEngine/Sinks/pipewire/AESinkPipewire.h
xbmc/cores/AudioEngine/Sinks/pipewire/PipewireStream.cpp
xbmc/cores/AudioEngine/Sinks/pipewire/PipewireStream.h
xbmc/cores/AudioEngine/Sinks/test/TestActiveAESinkPassthrough.cpp
xbmc/cores/AudioEngine/Utils/AEUtil.cpp
xbmc/cores/AudioEngine/Utils/AEUtil.h
xbmc/cores/VideoPlayer/AudioSinkAE.cpp
```

Current `git diff --stat`: 16 files changed, 2,138 insertions(+),
45 deletions(-).  `.codex-overnight/` is intentionally ignored by the local
Git exclude file and retains this run's ledger, checkpoints, reports, and
patch artifacts.

The audio program is not complete: runtime and sanitizer gates remain open.
