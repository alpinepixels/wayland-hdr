# Phase 3 Ledger

- Current HEAD: `bbcab0ff6d`
- Phase 2: COMPLETE; foreign-platform and hardware evidence remains explicitly deferred.
- Active package: P3-00 Metadata integrity baseline
- Foreign-platform campaign: DEFERRED until P3-08 interface freeze.
- Preserved Windows work: branch `p2-windows-completion-pending-build`.

## Known verification gaps

- HDR and Dolby Vision metadata propagation is partially implemented but not proven
  end to end across every frame-qualified boundary.
- Hardware output signalling is not fully runtime verified.
- VAAPI/EGL and DRM/KMS terminal-completion behavior still needs hardware smoke tests.
- Windows requires authoritative MSVC/Windows SDK build, link, and D3D runtime evidence.

## P3-00 Metadata integrity baseline

- Status: COMPLETE
- Dependencies: Phase 1 identity and Phase 2 ownership contracts.
- Goal: Prove exact-frame metadata propagation and clearing from decoder output through
  renderer/backend consumption, including the historical F-06 dynamic HDR/DV reset case.
- Audited paths: FFmpeg and DRM PRIME decoder output; `VideoPicture` reset/copy;
  VideoPlayerVideo fresh decode publication; RenderManager reservation, submission,
  queued/current/past handles; Linux OpenGL per-slot storage; VAAPI import; legacy GL
  shader and libplacebo consumption.
- Fields confirmed: primaries, transfer, matrix, range, mastering display, content
  light, Dolby Vision payload/state, source bit depth, libplacebo sample depth/bit
  shift derivation, chroma location configuration, and interlace/field selection.
- Result: The existing frame-local metadata integrity path is confirmed from decoded
  picture production through generation-qualified renderer-slot consumption.
- Defects found: Linux OpenGL treated content-light metadata as absent when `MaxCLL`
  was zero, losing an explicitly present record and possible `MaxFALL`.
- Fixes made: OpenGL now preserves the authoritative `hasLightMetadata` flag in its
  generation-owned picture buffer.
- Tests added: A/B/C copy/reuse clearing, independent OpenGL slot metadata, and
  explicit content-light presence with zero `MaxCLL`.
- Validation: Focused metadata tests passed Release 5/5, ASan 5/5, and TSan 5/5;
  `LinuxRendererGL.cpp`, VAAPI renderer dependencies, `kodi-test`, and the complete
  Release `kodi-wayland` target compiled successfully.
- Limitation: `VideoPicture` currently retains an HDR10+ type indication but not the
  full dynamic HDR10+ payload. The Phase 3 interfaces must accommodate that payload
  capability before the P3-08 interface freeze; full HDR rendering and output policy
  is outside P3-00.
- Risks: Chroma siting and output HDR/DV signalling remain configuration or hardware
  dependent. Hardware-backed VAAPI/EGL, DRM/KMS, and display signalling remain
  runtime gaps.

## P3-01 Scheduler vocabulary and pure decision kernel

- Status: ACTIVE
- Dependencies: P3-00.
- Goal: Define pure scheduler inputs, outputs, states, decisions, and reason codes.
- Evidence: Pending table-driven fake-time and fixed-seed model tests.
- Validation: Pending Release/ASan/TSan and Linux compile.
- Risks: Accidental codification of incidental legacy behavior.

## P3-02 Immutable clock and timing snapshot

- Status: PENDING
- Dependencies: P3-01.
- Goal: Supply one immutable, generation-qualified media/display timing snapshot before
  scheduler cutover.
- Evidence: Pending fake-clock characterization.
- Validation: Pending clock/scheduler Release/ASan/TSan and complete Release build.
- Risks: Sync-to-display precision and clock-lock behavior.

## P3-03 Authoritative presentation decision boundary

- Status: PENDING
- Dependencies: P3-02.
- Goal: Establish `EvaluatePresentation(snapshot)` and generation-checked
  `ApplySchedulerDecision(snapshot, decision)` as the conceptual boundaries.
- Evidence: Pending queue-generation and stale-snapshot tests.
- Validation: Pending RenderManager/scheduler Release/ASan/TSan and complete Release.
- Risks: Interlaced progression and GUI cadence.

## P3-04 Resource availability and back-pressure separation

- Status: PENDING
- Dependencies: P3-03.
- Goal: Separate logical availability, waiting policy, backend capacity, and exact
  physical completion.
- Evidence: Pending fake-renderer completion and reservation tests.
- Validation: Pending focused Release/ASan/TSan and complete Release build.
- Risks: Wake ordering, deadlock, and decoder throughput.

## P3-05 Playback-mode policy

- Status: PENDING
- Dependencies: P3-04.
- Goal: Centralize normal, pause, frame advance, seek, recovery, reverse, and
  discontinuity policy while retaining frame-advance intent until submission succeeds.
- Evidence: Pending deterministic playback-mode sequences.
- Validation: Pending scheduler, admission, and provenance suites in all three builds.
- Risks: Menu playback and trick-play compatibility.

## P3-06 Late-frame and starvation policy

- Status: PENDING
- Dependencies: P3-05.
- Goal: Make frame selection, skipping, holding, and starvation reason-coded decisions.
- Evidence: Pending threshold, overdue-frame, live, and starvation tests.
- Validation: Pending focused Release/ASan/TSan and complete Release build.
- Risks: Smoothness and low-latency regressions.

## P3-07 Lifecycle integration

- Status: PENDING
- Dependencies: P3-06.
- Goal: Integrate seek, timeline invalidation, reconfigure, shutdown, and reopen with
  deterministic scheduler state transitions.
- Evidence: Pending evaluate/apply race and lifecycle model tests.
- Validation: Pending Phase 1, Phase 2, and scheduler suites in all builds.
- Risks: Cross-thread ordering and bounded retry behavior.

## P3-08 Interface freeze, diagnostics, compatibility ledger, and Linux stress

- Status: PENDING
- Dependencies: P3-07.
- Goal: Freeze shared interfaces, add reason-coded diagnostics, complete Linux stress,
  and classify behavior before expensive platform validation.
- Evidence: Pending fixed-seed model/stress tests and compatibility classifications for
  sync-to-display, interlaced fields, menu and reverse playback, paused repeat, frame
  advance, accurate/inaccurate seek, live/low-latency playback, decoder back-pressure,
  reconfigure, and shutdown.
- Compatibility states: `PRESERVED`, `INTENTIONALLY_CHANGED`, `UNCERTAIN`,
  `HARDWARE_DEPENDENT`.
- Validation: Pending full Linux Release/runtime, Release/ASan/TSan stress,
  GBM/GLES/VAAPI compile checks, and normal-terminal LeakSanitizer.
- Risks: Hardware-only behavior and premature interface freeze.

## Final foreign-platform campaign

- Status: DEFERRED
- Dependencies: P3-08 interface freeze.
- Goal: Run authoritative Windows/MSVC, macOS, Android, webOS, hardware HDR/DV,
  VAAPI/EGL, and DRM/KMS validation without destabilizing frozen shared interfaces.
- Evidence: Pending platform build, runtime, and hardware reports.
- Risks: Platform-specific corrections may require an explicitly reviewed interface
  freeze exception.
