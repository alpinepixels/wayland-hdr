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
- Evidence: Added the side-effect-free `EvaluatePresentation(snapshot)` boundary with
  typed immutable timing, intent, lifecycle, resource, queue/current/past, real
  `VideoPictureIdentity`, and generation-qualified `RenderFrameHandle` inputs. Its
  typed states, decisions, reasons, skipped/selected units, and clock-correction
  requests are policy data only; metadata capability facts remain opaque and no
  production scheduler call sites were added. Characterization covers the legacy
  early/due/late, pause, frame-advance, reverse, starvation, recovery,
  discontinuity, draining, reconfigure, and shutdown branches. The input is now
  explicitly named `PresentationSchedulerSnapshot`; its queue must already be in
  intended presentation order (nondecreasing PTS forward, nonincreasing reverse),
  and malformed ordering produces a non-mutating `INVALID_INPUT` decision. Renderer
  field/method vocabulary requires explicit adapters at the P3-03 cutover boundary.
- Tests: 19 table-driven and bounded model tests cover fake-time early/due/late,
  empty queues, pause/current retention, frame advance without intent consumption,
  stale timelines and observed generations, forward/reverse selection and skipping,
  equal PTS, malformed ordering, starvation, unavailable
  logical slots, pending physical retirement, recovery boundaries, discontinuity,
  reconfigure, shutdown, opaque metadata transport, repeated determinism, and 256
  fixed-seed snapshots.
- Validation: Release 19/19, ASan 19/19, and TSan 19/19 passed; the Linux
  `videorenderers` production library and `kodi-test` compiled. CMake regenerated
  only to register the new source and test files.
- Risks: P3-02/P3-03 must resolve exact legacy near-due thresholds and lateness
  history, reverse queue/stall policy, sync-to-display correction averaging,
  resource-fact snapshot construction, stale-snapshot rejection during decision
  application, and current/past interlaced-field progression before cutover.

## P3-02 Immutable clock and timing snapshot

- Status: PENDING
- Dependencies: P3-01.
- Goal: Supply one immutable, generation-qualified media/display timing snapshot before
  scheduler cutover.
- Evidence: Added value-only `PresentationTimingSnapshot`, constructed from an
  adapter-owned `PresentationTimingSample` with media/absolute time, speed, direction,
  pause, timeline and playback-state generations, display latency, vsync adjustment,
  frame duration, lateness facts, discontinuity, and recovery. Scheduler evaluation
  reads only this snapshot and has no `CDVDClock` or renderer dependency. Default
  construction is deleted; a validating factory requires nonzero generations, finite
  timing values, positive frame duration, and Kodi-consistent speed/direction/pause
  facts without normalization. `PresentationTimingSample` is adapter input and neither
  owns nor increments generations. Explicit correction requests remain data only.
  Timeline and playback-state generations are the normal invalidation authorities;
  changed speed, direction, pause, discontinuity, or recovery without a state-generation
  advance is classified as a typed generation-contract violation.
- Tests: Deterministic construction, pause/resume, forward/reverse, speed and timeline
  invalidation, state-generation invalidation, exact double precision for latency,
  vsync and frame duration, recovery/discontinuity separation, correction-as-data,
  unchanged-snapshot validity, impossible unqualified construction, zero generations,
  contradictory direction/speed, NaN/infinity, invalid duration, authoritative speed
  invalidation, broken-generation detection, and valid paused semantics.
- Validation: Release 34/34, ASan 34/34, and TSan 34/34 passed across timing and
  scheduler tests; `videorenderers` and `kodi-test` compiled in all three trees.
  CMake regenerated only to register the isolated source and test. No shared clock
  interface changed, so a complete Release application rebuild was not required.
- Risks: P3-03 must define the synchronized production sampling adapter, authoritative
  playback-state generation increments, evaluate/apply revalidation point, and exact
  mapping of existing sync-to-display accumulators. Existing lateness thresholds and
  correction averaging remain intentionally unchanged and outside this package.

## P3-03 Authoritative presentation decision boundary

- Status: COMPLETE
- Dependencies: P3-02.
- Goal: Establish `EvaluatePresentation(snapshot)` and generation-checked
  `ApplySchedulerDecision(snapshot, decision)` as the conceptual boundaries.
- Evidence: `PrepareNextRender()` now constructs one synchronized immutable scheduler
  snapshot, evaluates it once, and applies the resulting policy through an explicit
  RenderManager boundary. Both snapshot and application boundaries hold the recursive
  presentation lock; application immediately revalidates timing generations,
  lifecycle admission, the complete queue/current/past snapshot, decision shape and
  uniqueness, and every authoritative identity, slot, backend handle, and renderer
  generation before mutation. Existing RenderManager transition
  helpers remain the only ownership mutation path; clock correction is applied by the
  owner only after validation. Explicit adapters preserve existing field and
  presentation-method types. Tests cover unchanged one-shot application, queue and
  timing mutation rejection, stale generations, atomic multi-skip failure, duplicate
  and aliased handles, serialized concurrent queue mutation, correction suppression
  on failure, authoritative skipped-frame retirement, force-intent
  preservation/consumption, interlaced current/past progression, lifecycle rejection
  without work, and exactly one evaluation per decision cycle. DVDClock playback-state
  generation now advances only for committed changes to effective speed, pause,
  post-pause speed, speed/vsync adjustment, reset, paused advance, discontinuity, or
  authoritative reference-clock rate. Idempotent calls do not churn the generation;
  reference-rate publication and generation invalidation are sampled atomically.
- Validation: Release 64/64, ASan 64/64 with leak detection disabled, and TSan 64/64
  passed across scheduler, timing, RenderManager flush, frame-advance, and boundary
  tests. `kodi-test` compiled in all three trees and the complete Release
  `kodi-wayland` build passed. `git diff --check` passed.
- Risks: P3-04 still owns separation of logical availability from backend capacity and
  physical retirement. `WaitForBuffer()` and `OutputPicture()` policy, late-frame
  thresholds, GUI cadence, and backend completion behavior remain unchanged.

## P3-04 Resource availability and back-pressure separation

- Status: COMPLETE
- Dependencies: P3-03.
- Goal: Separate logical availability, waiting policy, backend capacity, and exact
  physical completion.
- Evidence: Added value-only resource facts for logical FREE slots, reservable slots,
  backend submission capacity (`UNKNOWN`, `AVAILABLE`, or `BLOCKED`), exact physical
  retirement count, admission state, and typed producer blocking reason. Buffer waits
  now distinguish reservation, already-satisfied paused work, timeout, interruption,
  producer stop, and admission closure; picture submission distinguishes backend
  capacity from rejection and stale ownership. `WaitForBuffer()` only observes, waits,
  and reserves. Legacy GUI-disabled starvation retirement is explicitly invoked as
  presentation policy before waiting. Only generation-qualified terminal retirement
  transitions create FREE capacity, and that transition is the authoritative producer
  wake point. Backend capacity never blocks already queued presentation policy.
- Tests: Logical/backend blocking combinations, retirement versus starvation,
  unknown backend capacity, admission closure between reservation and submission,
  stale reservation rejection, retryable backend block rollback, authoritative
  completion-created capacity, mutation-free timeout across queued/current/past,
  spurious versus completion wake, repeated idempotent observation, and queued
  presentation while backend submission is blocked. Successful generation-qualified
  reservation cancellation now wakes producers after restoring logical capacity.
- Validation: Release 52/52, ASan 52/52 with leak detection disabled, and TSan 52/52
  passed; `kodi-test` compiled in all three trees, the complete Release
  `kodi-wayland` build passed, and `git diff --check` passed.
- Risks: Existing backends default submission capacity to `UNKNOWN` until they expose
  an authoritative preflight signal. P3-05 still owns playback-mode intent and retry
  policy; timeout durations and backend completion contracts remain unchanged.

## P3-05 Playback-mode policy

- Status: COMPLETE
- Dependencies: P3-04.
- Goal: Centralize normal, pause, frame advance, seek, recovery, reverse, and
  discontinuity policy while retaining frame-advance intent until submission succeeds.
- Evidence: Replaced scheduler-facing combinations of pause, frame-advance, recovery,
  force, direction, and speed booleans with one immutable typed playback mode per
  decision cycle: normal forward, paused hold, frame advance, reverse, recovery,
  forced presentation, and forward/reverse trick play. Frame-advance and recovery
  intent is retained only on the generation-qualified queued presentation; the former
  duplicate global recovery flag was removed. Forced intent remains manager-owned.
  Application revalidates the authoritative current mode and timing generation before
  mutation. Contradictory mode/timing facts and non-front one-shot intent are rejected.
  One-shot intent remains queued through recovery clock correction and is consumed only
  by successful application; stale or failed application leaves it intact. Lifecycle
  and resource facts remain separate, and existing timing/skip thresholds are unchanged.
- Tests: Paused hold, frame-advance success and retry preservation, forced one-shot
  presentation, recovery boundary, reverse and trick-play compatibility, speed-change
  invalidation, contradictory mode facts, non-front intent rejection, slot reuse after
  retirement/reset, draining/shutdown no-work decisions, duplicate evaluation with
  one application, deterministic repeated evaluation, and unchanged paused/interlaced
  current/past policy.
- Validation: Release 66/66, ASan 66/66 with leak detection disabled, and TSan 66/66
  passed across playback policy, scheduler/application, timing, frame-advance, and
  resource suites. `kodi-test` compiled in all three trees, the complete Release
  `kodi-wayland` build passed, and `git diff --check` passed.
- Risks: P3-06 still owns late-frame thresholds, starvation, and skip policy. Menu and
  unusual trick-play runtime compatibility remain for P3-08 stress evidence.

## P3-06 Late-frame and starvation policy

- Status: COMPLETE
- Dependencies: P3-05.
- Goal: Make frame selection, skipping, holding, and starvation reason-coded decisions.
- Evidence: The pure scheduler now names the exact legacy lateness policy constants:
  a strict one-frame near-due window, a `0.98 * frameDuration` stable-history skip
  threshold, and late-history cutoff `6` (history above it uses zero skip threshold).
  Decisions explicitly distinguish early, near-due, due, late with the exact selected
  frame and skipped prefix; empty input, logical exhaustion, physical retirement, and
  backend capacity remain separate. Forward prefix skipping preserves equal-PTS input
  order, and reverse playback cannot enter the forward skip path. Late history is
  immutable observed input. One-shot boundaries reject action rather than permitting a
  cross-boundary skip. GUI-disabled starvation remains an explicit pre-wait RenderManager
  policy outside generic waiting.
- Tests: Exact near-due and skip boundaries on both sides, history cutoff `6/7`, exact
  skipped prefix, equal-PTS stability, one-shot boundary rejection, reverse compatibility,
  empty/logical/retirement/backend starvation distinctions, queued presentation while
  producer capacity is blocked, stale atomic multi-skip application, and fixed-seed
  deterministic evaluation.
- Validation: Release 58/58, ASan 58/58 with leak detection disabled, and TSan 58/58
  passed across scheduler policy, validated application, playback-mode, resource, and
  frame-advance suites. `kodi-test` compiled in all three trees, the complete Release
  `kodi-wayland` build passed, and `git diff --check` passed.
- Risks: P3-07 still owns seek/reconfigure/shutdown integration. Live/low-latency and
  GUI-disabled starvation runtime smoothness remain P3-08 stress evidence.

## P3-07 Lifecycle integration

- Status: COMPLETE
- Dependencies: P3-06.
- Goal: Integrate seek, timeline invalidation, reconfigure, shutdown, and reopen with
  deterministic scheduler state transitions.
- Evidence: RenderManager now owns a generation-qualified scheduler lifecycle fact under
  the presentation lock. Reconfigure and shutdown advance that authority only when the
  effective lifecycle state changes; repeated state requests are idempotent. Timeline
  generation remains the separate DVDClock authority for seek/resync, while queue/reset
  mutation independently makes old presentation snapshots stale. Successful
  initialization/configuration is the only return to `RUNNING`. Snapshot application
  revalidates lifecycle state and generation before mutation. Reservation, final
  submission, and resource snapshots all require `RUNNING`, so a pre-reconfigure or
  pre-shutdown reservation is cancelled without backend work.
  Existing typed flush transitions remain the sole logical retirement authority, exact
  backend dispositions remain the sole physical-completion authority, and terminal
  shutdown still gates reopen through `m_terminalShutdownPending`.
- Tests: Seek/reset between evaluate/apply, reconfigure no-work policy and reservation
  rejection, final submission after reconfigure, repeated reset ownership idempotence,
  intent retention with its retiring owner, typed flush retirement, shutdown timeout and
  reopen gating, exact-generation completion, and authoritative completion wake paths.
- Validation: Release 90/90, ASan 90/90 with leak detection disabled, and TSan 90/90
  passed across lifecycle, flush, reconfigure, shutdown, scheduler/application, resource,
  playback-mode, and frame-advance suites. `kodi-test` compiled in all three trees, the
  complete Release `kodi-wayland` build passed, and `git diff --check` passed.
- Risks: P3-08 still owns cross-package fixed-seed lifecycle stress, live/low-latency
  runtime evidence, reason-coded diagnostics, compatibility classification, and deferred
  hardware/foreign-platform validation. End-of-stream decoder draining remains existing
  playback behavior until shutdown closes producer admission; no new drain policy was
  introduced here.

## P3-08 Interface freeze, diagnostics, compatibility ledger, and Linux stress

- Status: ACTIVE — interfaces frozen; remaining evidence is environment/platform bound.
- Dependencies: P3-07.
- Goal: Freeze shared interfaces, add reason-coded diagnostics, complete Linux stress,
  and classify behavior before expensive platform validation.
- Frozen boundary: The value-only timing, lifecycle, playback-intent, resource,
  presentation-unit, decision/reason types and pure `EvaluatePresentation()` are the
  shared policy interface. RenderManager snapshot construction, validated application,
  slot transitions, clock actions, and backend reconciliation remain private owner
  adapters. Platform work must not add ownership or completion behavior to the policy API.
- Diagnostics: Replaced the generic stale-decision message with a structured, read-only
  failure record that labels observed snapshot resources/queue separately from current
  authoritative lifecycle, queue/current/past, and logical/backend slot generations. It
  also records timing generations, decision/reason, selected/skipped handles, and the
  application result. Handle vectors are deterministically ordered and bounded by slot
  storage, with omitted counts reported. Normal successful cycles perform no diagnostic
  formatting and diagnostics are never behavior or timing input.
- Model/stress: Added a 1,024-case fixed-seed adversarial pure-policy model spanning
  every playback mode, lifecycle state, resource condition and decision type, ordered
  forward/reverse queues, malformed input, timeline/generation staleness, logical
  exhaustion, physical retirement, backend blocking, one-shot boundaries, slot-reuse
  observations, selection, skipping, and empty input. Repeated evaluation is checked for
  identical results and no snapshot mutation; authoritative slot reuse remains covered by
  the generation-checked RenderManager application tests.
  Release focused 107/107 passed for 20 consecutive runs; ASan and TSan focused 107/107
  each passed for 10 consecutive runs. The complete Release application build passed.
- Full-test evidence: `ctest --output-on-failure --parallel 2` in the Release tree ran all
  1,095 registered tests; 974 passed and 121 failed or crashed outside the focused Phase 3
  set. Many visible failures require unavailable media/XML/archive/web fixtures or network
  services, but the 121 were not individually adjudicated and therefore are not all
  classified as fixture-only. The exact inventory is
  `Testing/Temporary/LastTestsFailed.log` in the Release tree. All 107 focused Phase 3
  tests passed. Direct unfiltered `kodi-test` is likewise not a clean full-suite signal in
  this environment.
- Fedora Wayland runtime: Build `d47be8526f` was exercised against
  `/home/dana/.kodi-p3-runtime/temp/kodi.log` with multiple HDR and Dolby Vision files,
  replacement of active playback, `1080i50-h264-stress.mkv`, repeated forward/backward
  seeks, seek while paused followed by resume, and rapid seek followed by `Alt+F4`.
  Recovery/timeline processing reached timeline 55; repeated queue/current/retiring resets
  recovered; replacement output threads terminated normally; final `CloseFile`, thread
  joins, and application exit completed cleanly. No scheduler stale-decision dump,
  `INVALID` scheduler result, `WaitForBuffer` timeout, ownership-rejection loop,
  crash, assertion, deadlock, or corruption message was observed. Wayland HDR/SDR surface
  switching occurred. This verifies Fedora Wayland runtime behavior for seek/reset/recovery,
  pause/resume, interlaced playback, rapid file replacement, and shutdown only.
- Compatibility states: `PRESERVED`, `INTENTIONALLY_CHANGED`, `UNCERTAIN`,
  `HARDWARE_DEPENDENT`.
- Behavioral compatibility: sync-to-display `PRESERVED`; interlaced progression,
  seek/reset/recovery, pause/resume, rapid file replacement, and shutdown have verified
  Fedora Wayland runtime evidence; reverse, frame advance, menu playback,
  live/low-latency playback, and long-soak stability remain `UNCERTAIN`; decoder
  back-pressure remains `PRESERVED`. DV reshaping/signalling, dynamic HDR metadata,
  hardware HDR/DV signalling, and direct scanout remain unverified or
  `HARDWARE_DEPENDENT`.
- Platform evidence: Wayland/GL `verified` for the bounded Fedora runtime scenarios above,
  but not for the explicitly excluded playback/signalling cases; VAAPI `deferred hardware`;
  GBM/KMS `compile-only`; DRM PRIME
  `compile-only`; GLES `compile-only`; VDPAU `blocked` (disabled in available builds and
  the isolated configuration could not reproduce the established dependency setup);
  Windows, macOS, Android, and webOS `deferred platform`. Current GBM/GLES builds compiled
  `videorenderers_hwdec` and `windowing_gbm`, including DRM PRIME, DRM PRIME GLES, and
  VAAPI GLES production units.
- Diagnostic readability: a large unset timestamp/boundary sentinel appeared in
  diagnostics. This is a possible P3-08 readability issue, not a demonstrated runtime
  defect.
- Closure requirements: fixture-backed clean CTest; remaining Wayland playback covering
  frame advance, reverse/trick play, menu, live/low-latency, and long-soak behavior;
  available VAAPI/HDR runtime including DV and dynamic-metadata signalling; direct-scanout
  evidence; and the final foreign-platform campaign. P3-08 remains active until that
  evidence exists.
- Validation: Focused stress loops used fail-fast command chains so a failed iteration or
  nonzero sanitizer exit terminated the run. Release/ASan/TSan stress and the complete
  Release build passed; `git diff --check` passed. Full fixture-backed CTest and hardware
  runtime remain open.
- Final campaign order: restore full test fixtures/services; Wayland/GL playback smoke;
  VAAPI/EGL and HDR/DV; GBM/KMS direct scanout and DRM PRIME/GLES; VDPAU compile/runtime;
  Windows/MSVC plus the preserved P2-06 branch; macOS; Android; webOS.
- Risks: Sandbox fixture/service failures, unverified playback modes and long-soak
  behavior, hardware-only completion/signalling behavior, diagnostic sentinel
  readability, and deferred foreign-platform builds.

## Final foreign-platform campaign

- Status: DEFERRED
- Dependencies: P3-08 interface freeze.
- Goal: Run authoritative Windows/MSVC, macOS, Android, webOS, hardware HDR/DV,
  VAAPI/EGL, and DRM/KMS validation without destabilizing frozen shared interfaces.
- Evidence: Pending platform build, runtime, and hardware reports.
- Risks: Platform-specific corrections may require an explicitly reviewed interface
  freeze exception.
