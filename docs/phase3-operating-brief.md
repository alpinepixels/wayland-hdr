# Phase 3 Operating Brief

## Workspace and baseline

- Source: `/home/dana/kodi-wayland-hdr`
- Release: `/home/dana/kodi-wayland-hdr-build`
- ASan: `/home/dana/kodi-wayland-hdr-asan`
- TSan: `/home/dana/kodi-wayland-hdr-tsan`
- Branch: `kodi-atc-control-plane`
- Phase 1 identity/provenance is structurally confirmed and tested.
- Phase 2 logical and physical ownership contracts are complete.
- Preserve the deferred Windows implementation on branch
  `p2-windows-completion-pending-build`.

Do not use sudo, install, push, commit, rewrite history, or perform destructive Git
operations unless explicitly requested. Do not mix unrelated Vulkan, libplacebo,
tone-mapping, scaler, or UI work into Phase 3.

## Governing contracts

- Frame identity, timeline generation, and metadata are independent of timestamps,
  slot indices, pointers, and mutable stream state.
- RenderManager owns logical slot transitions. Renderers own physical resources.
- `RETIRING` is unavailable until exact-generation physical completion.
- A stale identity, reservation, scheduler snapshot, or backend completion may be
  rejected but may never mutate a newer lifetime.
- The scheduler is pure policy. It never mutates slots, claims backend completion,
  reinterprets metadata, or changes the clock.
- Media-time eligibility, presentation policy, logical resource availability, and
  physical completion are distinct inputs or stages.
- Production cutover requires an immutable clock/timing snapshot.
- `EvaluatePresentation(snapshot)` is the authoritative policy boundary.
  `ApplySchedulerDecision(snapshot, decision)` is the generation-checked mutation
  boundary. `FrameMove()` may initially orchestrate both but is not the conceptual API.
- A changed queue or generation invalidates the decision before application.

## Per-package workflow

1. Confirm branch, HEAD, and worktree status.
2. Inspect only the direct ownership, timing, or metadata chain in scope.
3. Characterize current behavior with deterministic tests.
4. Make the smallest coherent correction.
5. Run focused Release, ASan, and TSan tests and relevant Linux-native compile checks.
6. Build the complete Release target when runtime or shared-interface code changes.
7. Update the Phase 3 ledger with evidence, risks, and compatibility status.
8. Stop before the next package and do not commit unless explicitly requested.

## P3-00 Metadata integrity baseline

- **Goal:** Prove that metadata remains attached to the exact decoded frame identity
  through decoder output, `VideoPicture`, reservation/submission, queued state,
  current/past selection, and renderer/backend consumption.
- **Code areas:** Decoder output adapters; `VideoPicture`; picture reset/copy/move paths;
  RenderManager presentation records; renderer submission; VAAPI/DRM PRIME/GL metadata
  consumption. Audit colour primaries, transfer, matrix, range, mastering display,
  content light, dynamic HDR, Dolby Vision profile/state, bit/sample depth and bit
  shift, chroma location, fields/interlace, and present-to-absent transitions.
- **Architectural change:** First establish observation seams at production,
  submission, queued, selected current/past, and backend boundaries. Correct only
  defects proven by characterization. Metadata remains part of the frame-qualified
  payload selected by identity.
- **Invariants:** Reused storage cannot retain old metadata; absence explicitly clears
  prior values; seek, flush, reconfigure, and invalidation cannot cross-attach
  metadata; rejected/stale frames cannot update renderer-visible state; the scheduler
  cannot synthesize or replace metadata. Confirm whether historical F-06 stale dynamic
  HDR/Dolby Vision reset behavior is already fixed.
- **Tests:** Consecutive synthetic A/B/C frames: A has HDR10 metadata, B has none, C
  has distinct HDR or Dolby Vision metadata. Verify exact values at every boundary
  during normal playback, present-to-absent transition, seek/timeline change, stale
  rejection, pause/frame advance, and renderer reconfiguration.
- **Validation:** Focused metadata and ownership tests in Release/ASan/TSan; affected
  Linux renderer targets; complete Release build for runtime-interface changes.
- **Exit criteria:** Every audited field has a documented owner/reset rule and boundary
  evidence; F-06 is either proven fixed or corrected with a regression test.
- **Principal risks:** Backend-specific metadata conversion and unavailable HDR/DV
  hardware output signalling.
- **Dependencies:** Phase 1 identity and Phase 2 ownership baseline.

## P3-01 Scheduler vocabulary and pure decision kernel

- **Goal:** Define a deterministic, side-effect-free scheduler.
- **Code areas:** New scheduler types adjacent to RenderManager; existing identity,
  presentation, and timing types.
- **Architectural change:** Inputs include immutable timing, playback intent, ordered
  frame descriptors, timeline identity, logical availability, and separately reported
  physical status. States include empty, waiting, ready, paused, recovering, starved,
  draining, and stopped. Decisions include wait, present, skip, hold, reject stale,
  request capacity, and blocked. Reason codes include early, due, late, superseded,
  pause, frame advance, recovery, stale timeline, starvation, no slot, physical
  retirement pending, reconfigure, and shutdown.
- **Invariants:** Decisions contain policy and qualified frame identity, never slot
  mutation or completion claims.
- **Tests:** Table-driven fake-time cases and fixed-seed model tests.
- **Validation:** Scheduler unit tests in Release/ASan/TSan; Linux compile.
- **Exit criteria:** All inputs, outputs, states, decisions, and reasons are typed and
  deterministic.
- **Principal risks:** Accidentally encoding incidental legacy behavior as policy.
- **Dependencies:** P3-00.

## P3-02 Immutable clock and timing snapshot

- **Goal:** Give the scheduler a stable view of media and display time.
- **Code areas:** `DVDClock`, master/reference-clock interaction, display latency,
  vsync adjustment, playback speed, and discontinuity state.
- **Architectural change:** Produce one immutable snapshot containing media time,
  absolute time, speed, pause state, timeline generation, frame interval, display
  latency, and clock-adjustment inputs. Clock corrections remain explicit owner actions.
- **Invariants:** Evaluation cannot reread or mutate the clock; old-generation snapshots
  cannot apply corrections.
- **Tests:** Fake clock for pause/resume, rate change, discontinuity, vsync, and stale
  snapshots.
- **Validation:** Clock/scheduler Release/ASan/TSan tests; complete Release build.
- **Exit criteria:** Production scheduler inputs contain no opportunistic clock reads.
- **Principal risks:** Sync-to-display rounding and clock-lock interactions.
- **Dependencies:** P3-01.

## P3-03 Authoritative presentation decision boundary

- **Goal:** Make one evaluation the authority for selecting presentation work.
- **Code areas:** `FrameMove`, `PrepareNextRender`, queue/current/past transitions.
- **Architectural change:** Gather a snapshot, call `EvaluatePresentation`, then call
  `ApplySchedulerDecision`; application revalidates queue identity and generations.
- **Invariants:** One decision per snapshot; stale application has no side effects;
  existing authoritative slot transitions remain the only mutation path.
- **Tests:** Due/early selection, changed queue between evaluation/application,
  current/past progression, and stale decision rejection.
- **Validation:** RenderManager and scheduler tests in all three builds; complete Release.
- **Exit criteria:** `PrepareNextRender` no longer owns independent policy.
- **Principal risks:** Interlaced field steps and GUI render cadence.
- **Dependencies:** P3-02.

## P3-04 Resource availability and back-pressure separation

- **Goal:** Remove policy from buffer waiting.
- **Code areas:** `WaitForBuffer`, reservation/cancellation, renderer availability and
  completion reporting.
- **Architectural change:** Report logical capacity, backend capacity, physical pending,
  interruption, timeout, and shutdown separately; waiting only waits and reserves.
- **Invariants:** Every reservation commits or cancels; `RETIRING` is never free; no
  boolean backend result becomes completion.
- **Tests:** Fake renderer completion, exhaustion, wake, timeout, interruption, stale
  reservation, and shutdown races.
- **Validation:** Focused RenderManager Release/ASan/TSan; complete Release build.
- **Exit criteria:** Back-pressure facts and presentation policy are independent.
- **Principal risks:** Decoder throughput and wake/deadlock regressions.
- **Dependencies:** P3-03.

## P3-05 Playback-mode policy

- **Goal:** Centralize normal, pause, frame advance, seek, recovery, reverse playback,
  and discontinuity behavior.
- **Code areas:** `CVideoPlayerVideo`, scheduler intents, seek/recovery messages.
- **Architectural change:** Replace scattered force/retry booleans with typed intents
  and reasoned decisions.
- **Invariants:** Frame-advance intent persists until successful submission; recovery
  rejects pre-boundary and stale frames; pause preserves ownership rules.
- **Tests:** Pause/repeat, successful and retried frame advance, accurate/inaccurate
  seek, recovery, reverse playback, and discontinuity.
- **Validation:** Scheduler, video admission, and Phase 1 provenance tests in all builds.
- **Exit criteria:** Playback modes enter the scheduler as explicit state.
- **Principal risks:** Menu playback and trick-play compatibility.
- **Dependencies:** P3-04.

## P3-06 Late-frame and starvation policy

- **Goal:** Make skipping, holding, and starvation explicit and explainable.
- **Code areas:** Late-frame calculation, dropping statistics, queued-frame selection,
  GUI-disabled starvation, and discard paths.
- **Architectural change:** Return the selected frame, skipped identities, and reason;
  apply retirement separately through generation-checked transitions.
- **Invariants:** Skips never silently free physical ownership; current/past retention
  is explicit; metadata follows the selected identity.
- **Tests:** Threshold boundaries, multiple overdue frames, decoder-drop gain, empty
  queues, live/low-latency starvation, and recovery.
- **Validation:** Focused Release/ASan/TSan and complete Release build.
- **Exit criteria:** No incidental skip loop or starvation policy remains in waiting.
- **Principal risks:** Smoothness and low-latency behavior changes.
- **Dependencies:** P3-05.

## P3-07 Lifecycle integration

- **Goal:** Integrate scheduler state with seek, invalidation, reconfigure, and shutdown.
- **Code areas:** Typed flush transactions, admission, `ResetPresentation`, configure,
  and terminal shutdown.
- **Architectural change:** Typed lifecycle events invalidate snapshots and place the
  scheduler in recovering, draining, or stopped state.
- **Invariants:** Phase 2 retirement remains authoritative; shutdown creates no work;
  stale decisions and callbacks cannot mutate newer generations.
- **Tests:** Seek during wait, reconfigure with queued work, late completion, shutdown
  between evaluate/apply, repeated shutdown, and reopen.
- **Validation:** Phase 1, Phase 2, and scheduler focused suites under all sanitizers;
  complete Release build.
- **Exit criteria:** Every lifecycle operation has a deterministic scheduler transition.
- **Principal risks:** Cross-thread ordering and retry termination.
- **Dependencies:** P3-06.

## P3-08 Interface freeze, diagnostics, compatibility ledger, and Linux stress

- **Goal:** Freeze shared interfaces and establish Linux evidence before the final
  foreign-platform campaign.
- **Code areas:** Scheduler API, RenderManager boundary, reason-coded diagnostics,
  counters, tests, and compatibility records.
- **Architectural change:** Stabilize snapshot/decision/lifecycle interfaces and add
  bounded diagnostics. Maintain a behavioral compatibility ledger classifying each
  behavior as **preserved**, **intentionally changed**, **uncertain**, or
  **hardware-dependent**.
- **Invariants:** Freeze only after deterministic ownership, metadata, and lifecycle
  tests pass; diagnostics cannot drive behavior.
- **Tests:** Fixed-seed model and stress sequences covering sync-to-display, interlaced
  field progression, menu playback, reverse playback, paused repeat, frame advance,
  accurate/inaccurate seek, live/low-latency playback, decoder back-pressure,
  reconfigure, and shutdown.
- **Validation:** Full Linux Release build and runtime smoke; focused and stress
  Release/ASan/TSan; GBM/GLES and VAAPI compile checks; normal-terminal LeakSanitizer.
- **Exit criteria:** Interfaces frozen, compatibility ledger complete, Linux evidence
  green, and foreign-platform test instructions versioned.
- **Principal risks:** Hardware-only behavior and premature interface freeze.
- **Dependencies:** P3-07.

## Final foreign-platform campaign

After P3-08 interface freeze, validate Windows/MSVC and the preserved P2-06 branch,
macOS, Android, webOS, and other supported expensive platforms. Include HDR/Dolby
Vision output signalling and VAAPI/EGL and DRM/KMS hardware-backed completion smoke.
Do not churn shared interfaces during this campaign without reopening the freeze.

