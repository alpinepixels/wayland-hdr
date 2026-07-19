ENGINEERING PROJECT SCHEDULE

Kodi deterministic presentation ownership, backend lifecycle, and diagnostic integrity

Project: Kodi Wayland HDR / cross-platform VideoPlayer ownership modernization

Working branch: kodi-atc-control-plane

Schedule status: Correctness baseline complete; architectural completion in progress

Active priority: Audio packet lineage and seek-generation integrity

Audience: Engineers joining implementation, validation, or upstream preparation

  --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
  Engineering directive — Do not treat decoder, audio, clock, renderer, or GPU warnings as isolated until packet identity, logical ownership, and physical completion have been verified across the same generation.
  --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

  --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

1. Purpose and desired outcome

This schedule completes a cross-platform redesign of Kodi's playback ownership boundaries. The target system assigns explicit identities to decoded output, reserves presentation slots before producer work begins, validates generation-qualified handles at every transition, and keeps logical retirement separate from physical backend completion. The result must remain compatible with Kodi's existing platform architecture and be suitable for staged upstream review.

-   Prevent stale decoder or callback output from entering a newer seek or playback generation.

-   Prevent render-slot exhaustion caused by lost, duplicated, or prematurely released ownership.

-   Make flush, recovery, reconfiguration, and shutdown behavior deterministic.

-   Ensure audio, clock, and renderer faults cannot silently contaminate video-pipeline diagnosis.

-   Provide automated evidence across synchronous and asynchronous backends.

2. Engineering baseline

The following capabilities are treated as the starting baseline. They must remain intact throughout the remaining schedule. Any regression reopens the relevant correctness work before later phases proceed.

-   Decoded pictures carry epoch, sequence, and timeline identity at the common codec-output boundary.

-   Render slots use authoritative states and generation-qualified handles.

-   Renderer flush results distinguish preserved resources from physically completed releases.

-   Logical retirement remains RETIRING until the backend confirms terminal completion.

-   Paused repeats and frame-advance requests are distinguished by explicit presentation intent.

-   Reused VideoPicture objects clear per-frame HDR and Dolby Vision metadata.

-   WebOS callback pictures receive producer epochs and are blocked during invalidation.

-   Buffer wait, overlays, and backend admission share one generation-qualified reservation.

-   Renderer submission is status-only; rejection cancels the original reservation.

-   libplacebo cache and source-crop state represent the displayed image.

-   Known queue-accounting, demux-abort, and ActiveAE/PipeWire races have been corrected.

3. Governing invariants

-   Every admitted decoded output has a valid producer identity and timeline generation.

-   Every active render slot has exactly one generation-qualified owner.

-   A stale generation may be observed and rejected but may never mutate a newer lifetime.

-   Every reservation ends as QUEUED or is explicitly cancelled to FREE.

-   Flush invalidates logical admission without claiming physical completion that did not occur.

-   Renderer destruction is a terminal ownership boundary only after producer admission has stopped and output threads have joined.

-   Audio and video generated before a seek cannot be mistaken for output generated after that seek.

4. Delivery sequence

  -----------------------------------------------------------------------------------------------------------------------------------------------------------------------
  Phase    Primary outcome                                                     Depends on       Exit gate
  -------- ------------------------------------------------------------------- ---------------- -------------------------------------------------------------------------
  0        Protect baseline and establish repeatable build/test entry points   Current branch   Baseline tests and smoke playback pass

  1        Audio packet lineage and seek-generation integrity                  Phase 0          Audio frame provenance survives FFmpeg reorder and rejects stale output

  2        Fake synchronous/asynchronous renderer harness                      Phase 0          Deterministic ownership scenarios run without GPU hardware

  3        Flush, reconfiguration, and shutdown lifecycle closure              Phases 1–2       All live states terminate without leaks or stale mutation

  4        Platform producer and callback completion                           Phases 2–3       MediaCodec and WebOS late-output tests pass

  5        Backend contract migration and draw-time validation                 Phases 2–4       All target backends express final submission/release semantics

  6        Sanitizer, stress, and cross-platform CI evidence                   Phases 1–5       Required matrix is green and Kodi-owned races are absent

  7        Code cleanup and upstream preparation                               Phase 6          Compatibility scaffolding removed; patch series reviewable
  -----------------------------------------------------------------------------------------------------------------------------------------------------------------------

5. Phase 0 — Baseline protection

Status: COMPLETE

Completion evidence:

- Focused RenderManager suite: 10 passed, 0 failed.
- Release build available and previously exercised.
- ASan build completed; recorded successful runs produced no ASan report.
- Targeted TSan verification found no remaining queue, demux-abort, or ActiveAE/PipeWire race in the tested paths.
- Normal playback, seek, pause, frame advance, flush, and shutdown behaviour were exercised during the F01-F12 workstream.
- This phase remains a regression gate for all later work.

0.1. Freeze observable ownership behavior

Objective: Make the current passing behavior reproducible before extending audio identity or backend tests.

Scope: Build entry points, focused tests, smoke playback, and diagnostic capture only; no architectural change.

Required deliverables

-   One documented local build command for the production binary and kodi-test.

-   One focused ownership test command covering reservations, submission, flush, and frame advance.

-   One repeatable rapid-seek and shutdown stress procedure.

Acceptance criteria

-   The focused ownership suite passes from a clean incremental build.

-   Normal playback, seek, pause, resume, and clean shutdown complete without slot starvation.

-   Logs identify the binary revision and runtime data directory used for the test.

Validation: Local Fedora Wayland build plus existing Windows build workflow.

6. Phase 1 — Audio packet lineage

  ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
  Priority rationale — Audio faults can cause misleading clock discontinuities, seek stalls, recovery behavior, and apparent renderer failures. Audio lineage is therefore completed before broader GPU/backend work.
  ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

  ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

1.1. Define the audio lineage contract

Objective: Give every decoded audio frame enough provenance to identify the demux packet and playback timeline that produced it.

Scope: Demux packet ingress, FFmpeg packet/frame opaque metadata, DVDAudioFrame, and VideoPlayerAudio admission.

Required deliverables

-   An AudioPacketIdentity value containing packet sequence and timeline generation.

-   Explicit validity and reset semantics; zero is reserved for invalid or unavailable identity.

-   Documented behavior for codecs that emit multiple frames per packet or delayed frames after drain.

Acceptance criteria

-   Identity is assigned before decoder submission and is never inferred solely from PTS.

-   The identity survives FFmpeg packet-to-frame reordering when supported.

-   Unsupported codec paths fail visibly or use an explicitly documented fallback; they do not fabricate provenance.

Validation: Unit tests for validity/reset plus an FFmpeg-path inspection test.

Primary risk: Assuming one output frame per packet would produce incorrect lineage for buffered and reordered codecs.

1.2. Propagate identity through FFmpeg

Objective: Carry audio packet lineage through avcodec_send_packet() and avcodec_receive_frame().

Scope: DVDAudioCodecFFmpeg open, packet submission, AVBufferRef ownership, decoded-frame extraction, flush, reset, and dispose.

Required deliverables

-   Enable AV_CODEC_FLAG_COPY_OPAQUE before avcodec_open2() when the linked FFmpeg supports the contract.

-   Attach an owned identity payload through AVPacket::opaque_ref.

-   Read AVFrame::opaque_ref into DVDAudioFrame without retaining an unsafe pointer.

-   Clear identity state on flush, reset, codec reopen, and failed receive operations.

Acceptance criteria

-   No AVBufferRef leak, double free, or pointer lifetime dependency exists.

-   Delayed output retains the identity selected by FFmpeg rather than the most recently submitted packet.

-   Frames with absent or malformed opaque metadata are marked invalid and logged at a bounded rate.

Validation: Focused codec tests, ASan run, and seek stress using compressed audio with decoder delay.

1.3. Enforce timeline admission in VideoPlayerAudio

Objective: Prevent decoded audio from an invalidated timeline from entering the active audio engine.

Scope: Audio output loop, seek/flush transitions, codec drain, resync, and stream reopen.

Required deliverables

-   Compare each decoded frame's timeline generation with the active VideoPlayer timeline.

-   Discard stale frames through one named boundary with bounded diagnostics.

-   Track stale-discard counts separately from decoder errors and ordinary drop decisions.

Acceptance criteria

-   A frame produced after a seek from a pre-seek packet is rejected.

-   A valid post-seek frame is not rejected because of PTS discontinuity alone.

-   Audio clock initialization and resync use only admitted frames.

Validation: Rapid forward/backward seek, pause/resume, stream switch, and shutdown under TSan/ASan where practical.

7. Phase 2 — Deterministic renderer harness

2.1. Implement fake synchronous and asynchronous renderers

Objective: Control backend timing without depending on VAAPI, Mesa, a compositor, or GPU scheduling.

Scope: Test-only renderer factory, programmable submission outcomes, release outcomes, completion queue, and inspection API.

Required deliverables

-   Synchronous accept/reject modes.

-   Asynchronous accept with delayed, reordered, stale, failed, or absent completion.

-   Programmable flush dispositions and resource-preservation reports.

-   Recorded call history containing generation-qualified handles.

Acceptance criteria

-   The harness never bypasses the public renderer contract used by production backends.

-   Tests can advance backend completion one event at a time.

-   No wall-clock sleeps are required for deterministic ownership tests.

Validation: kodi-test on Linux and Windows CI.

2.2. Complete the ownership scenario matrix

Objective: Prove every state transition and rollback path under controlled backend timing.

Scope: Reservation, submission, queueing, current/past presentation, retirement, completion, flush, reuse, and shutdown.

Required deliverables

-   Acceptance, rejection, interruption, timeout, and explicit cancellation tests.

-   Flush tests for SUBMITTING, QUEUED, PRESENT_CURRENT, PRESENT_PAST, and RETIRING.

-   Stale completion after slot-generation reuse.

-   Backend completion after timeline invalidation or renderer replacement.

Acceptance criteria

-   Each test asserts slot state, generation, queue membership, backend ownership, and final accounting.

-   Every scenario terminates with no unexplained transient slot.

-   A stale handle cannot release or overwrite a current owner.

Validation: Deterministic unit suite with transition-failure diagnostics enabled.

8. Phase 3 — Lifecycle closure

3.1. Make reservation rollback structurally complete

Objective: Ensure every FREE-to-SUBMITTING transition ends in QUEUED or explicit cancellation.

Scope: WaitForBuffer, overlays, AddVideoPicture, callback producers, renderer rejection, exceptions/early returns, flush, and stop.

Required deliverables

-   A scoped reservation or equivalent single-owner rollback mechanism.

-   One cancellation API with a required transition reason.

-   Tests proving cancellation on every pre-admission exit path.

Acceptance criteria

-   No caller can silently abandon a valid reservation.

-   Cancellation of a stale reservation cannot affect a newer generation.

-   Overlay attachment cannot outlive or cross the reservation it references.

Validation: Fake-renderer suite plus rapid-seek runtime stress.

3.2. Close flush and reconfiguration races

Objective: Define exactly what happens when flush or renderer replacement overlaps backend admission.

Scope: Main thread, VideoPlayerVideo producer, renderer/data locks, backend submission, flush result application, and reconfigure.

Required deliverables

-   A documented lock and ownership boundary around admission.

-   Generation-safe handling of an accepted submission that completes after flush.

-   Reconfiguration tests with queued and retiring resources.

Acceptance criteria

-   Flush cannot report a resource complete merely because logical admission was invalidated.

-   An in-flight submission cannot repopulate the new timeline after flush.

-   Renderer replacement preserves or terminally reconciles every live backend generation.

Validation: Fake asynchronous renderer, TSan, and real VAAPI rapid-seek tests.

3.3. Verify shutdown ordering

Objective: Stop new admission and join all producer/output threads before renderer destruction.

Scope: Application stop, VideoPlayer close, codec/output threads, callback producers, RenderManager flush/uninit, and backend destruction.

Required deliverables

-   Explicit admission-closed state before thread joins.

-   Drain or reconcile every live slot state.

-   Tests for shutdown while submitting, queued, current, and retiring.

Acceptance criteria

-   No callback or decoder thread can call into a destroyed renderer.

-   No live generation disappears without cancellation or terminal backend reconciliation.

-   Normal and forced exits produce bounded, actionable diagnostics.

Validation: Fake-renderer shutdown matrix, ASan, TSan, and repeated Alt-F4/stop stress.

9. Phase 4 — Platform producers and callbacks

4.1. Complete MediaCodec producer generations

Objective: Apply the common identity and invalidation model to Android asynchronous output.

Scope: MediaCodec output callbacks, codec flush/reopen, surface replacement, stream change, and shutdown.

Required deliverables

-   Producer epoch advanced at every invalidation boundary.

-   Sequence assignment for every admitted output callback.

-   Late callback rejection before presentation reservation.

Acceptance criteria

-   Pre-flush callback output cannot enter the post-flush timeline.

-   Surface replacement does not reuse stale presentation ownership.

-   Android-targeted compilation and mock callback tests pass.

Validation: Android CI/cross-build plus mocked callback ordering.

4.2. Complete WebOS callback evidence

Objective: Validate the implemented WebOS producer epoch under adversarial callback ordering.

Scope: FRAMEREADY after flush, close, reopen, duplicate callback, and exhausted reservation pool.

Required deliverables

-   Mockable callback entry point or focused pipeline test seam.

-   Tests for late, duplicate, and reservation-starved callback behavior.

-   WebOS-targeted compile coverage.

Acceptance criteria

-   Invalid callbacks do not create overlays, advance clocks, or submit pictures.

-   Valid callbacks use one identity and one reservation through admission.

-   Close/reopen produces a new epoch before callbacks are accepted.

Validation: Mock callback suite and WebOS cross-build.

10. Phase 5 — Backend contract migration

Each backend must explicitly implement the final submission, flush, release, and completion contract. A backend is not considered migrated merely because it compiles through a compatibility adapter.

  --------------------------------------------------------------------------------------------------------------------------------
  Backend                 Required contract result                               Evidence
  ----------------------- ------------------------------------------------------ -------------------------------------------------
  Desktop GL / VAAPI GL   Reference asynchronous implementation                  Local AMD VAAPI runtime + CI compile

  Common GLES             Structured submission and release semantics            GLES build + fake-renderer contract tests

  DRM PRIME direct        Explicit synchronous/asynchronous disposition          DRM PRIME build; hardware smoke where available

  Windows D3D             Explicit synchronous disposition and flush reporting   Windows x64 GitHub build

  MediaCodec Surface      Callback generation plus backend disposition           Android build + mock callbacks

  Starfish / WebOS        External-pipeline ownership and late callbacks         WebOS cross-build + mock callbacks

  VDPAU                   Repair against final GL contract                       VDPAU compile target + focused audit
  --------------------------------------------------------------------------------------------------------------------------------

5.1. Validate generations at draw and release

Objective: Prevent stale current, past, or retirement handles from reaching backend resource lookup.

Scope: RenderUpdate, texture/buffer lookup, current/past references, release polling, and flush completion application.

Required deliverables

-   Generation validation immediately before draw/resource lookup.

-   Stale-handle result that does not mutate ownership.

-   Bounded diagnostic containing requested and current generations.

Acceptance criteria

-   Stale current/past handles are rejected before backend dereference.

-   A stale release cannot free a reused slot.

-   Normal rendering adds no per-frame high-volume diagnostics.

Validation: Fake renderer, backend unit tests, and platform builds.

11. Phase 6 — Validation and CI

6.1. Establish sanitizer baselines

Objective: Keep Kodi-owned memory and concurrency defects visible without drowning in third-party reports.

Scope: ASan/UBSan and TSan build/run scripts, suppressions, report extraction, and ownership-focused summaries.

Required deliverables

-   Version-controlled or documented sanitizer launch procedures.

-   Narrow suppressions for known external libraries such as Mesa, PulseAudio, DBus, and system services.

-   Automated extraction of unsuppressed Kodi-owned summaries.

Acceptance criteria

-   Suppression rules do not hide broad Kodi namespaces.

-   Queue, demux-abort, ActiveAE/PipeWire, audio-lineage, and RenderManager findings remain absent.

-   Reports capture the tested revision and runtime scenario.

Validation: Repeatable sanitizer runs on the interlaced rapid-seek stress file and normal shutdown.

6.2. Run the playback stress matrix

Objective: Exercise timing-sensitive ownership paths on real hardware after deterministic tests pass.

Scope: Progressive/interlaced video, B-frames, HDR/Dolby Vision metadata, passthrough/non-passthrough audio, pause/step, seeks, reopen, and exit.

Required deliverables

-   Short reproducible media corpus with expected behavior.

-   Automated log capture for ownership, decoder recovery, clock, and audio lineage.

-   Pass/fail checklist for every scenario.

Acceptance criteria

-   No persistent slot exhaustion or unexplained SUBMITTING/RETIRING owner remains.

-   No pre-seek audio or video output is admitted after timeline invalidation.

-   Decoder recovery and application exit complete without core dump or sanitizer finding.

Validation: Fedora Wayland on AMD VAAPI plus available platform hardware.

6.3. Expand the backend build matrix

Objective: Prevent platform-specific contract drift before compatibility code is removed.

Scope: Linux GL/GLES, Windows D3D, Android, WebOS, DRM PRIME, and VDPAU configurations where toolchains are available.

Required deliverables

-   Named CI jobs for each supported ownership interface.

-   Focused unit tests executed in jobs that can run them.

-   Failure logs retained long enough for backend-specific diagnosis.

Acceptance criteria

-   All mandatory interface implementations compile without compatibility overloads.

-   Windows and Linux reference jobs remain continuously green.

-   Unavailable proprietary/hardware targets have documented local verification procedures.

Validation: GitHub Actions or replacement CI plus local cross-toolchains.

12. Phase 7 — Cleanup and upstream preparation

7.1. Normalize code and diagnostics

Objective: Leave one understandable ownership vocabulary and remove instrumentation that changes runtime timing.

Scope: Naming, transition reasons, direct state writes, lock hierarchy, logs, compatibility adapters, and design documentation.

Required deliverables

-   One vocabulary: reservation, submission, presentation, retirement, physical completion, cancellation, and invalidation.

-   Direct production writes to slot state restricted to transition helpers.

-   Documented lock order and callback exceptions.

-   Per-frame exploratory logs removed; invariant failures and bounded summaries retained.

Acceptance criteria

-   No compatibility adapter remains after every target backend is migrated.

-   The ownership document matches executable state transitions.

-   Logging volume does not materially alter playback timing.

Validation: Full focused suite, stress matrix, and build matrix after cleanup.

7.2. Prepare a staged upstream series

Objective: Present independently reviewable corrections with evidence and minimal unrelated churn.

Scope: Patch ordering, commit messages, test evidence, platform notes, and separation of core correctness from HDR/libplacebo features.

Required deliverables

-   Small dependency-ordered patches with one ownership concept per change.

-   Tests introduced with or before the behavior they protect.

-   Clear distinction between generic VideoPlayer correctness and optional Wayland HDR/libplacebo work.

Acceptance criteria

-   Each patch builds and leaves the tree in a coherent state.

-   Maintainers can review generic correctness without accepting optional renderer features.

-   Known limitations and unavailable platform evidence are stated explicitly.

Validation: Clean rebuilds and CI for each proposed series boundary.

13. Required test scenarios

  -------------------------------------------------------------------------------------------------------
  Area                Mandatory scenarios
  ------------------- -----------------------------------------------------------------------------------
  Admission           Accept, reject, interrupt, timeout, cancel, pool exhaustion

  Playback control    Pause, repeat, single/multiple frame step, resume, cache transition

  Seek/recovery       Forward/backward seek, boundary acquisition, decoder reopen, stale delayed output

  Flush               Each active slot state; preserve and non-preserve; incomplete physical release

  Generation safety   Slot reuse, stale draw, stale completion, stale callback, duplicate callback

  Audio               Decoder delay, multi-frame packet, drain, stream switch, pre/post-seek lineage

  Video formats       Progressive, interlaced, B-frame, HDR10, Dolby Vision metadata continuity

  Lifecycle           Stop, Alt-F4, renderer reconfigure, backend failure, shutdown during each state
  -------------------------------------------------------------------------------------------------------

14. Risk controls

False confidence from hardware-only tests: Require deterministic fake-renderer coverage before accepting timing-sensitive ownership changes.

Third-party sanitizer noise: Use narrow suppressions and report Kodi-owned summaries separately; never suppress broad Kodi namespaces.

Cross-platform regression: Keep compatibility paths until each backend compiles and states its release disposition explicitly.

Audio/video timeline divergence: Use a shared timeline authority while retaining distinct audio and video producer sequence identities.

Logging changes timing: Retain bounded transition failures; remove per-frame exploratory logs before final performance validation.

Scope expansion into renderer features: Separate generic ownership correctness from future Vulkan, libplacebo controls, or Dolby Vision enhancement work.

15. Definition of done

-   Audio and video decoded output carry valid, generation-aware provenance through admission.

-   Every render reservation has a deterministic terminal path.

-   Flush, reconfiguration, recovery, and shutdown are covered for every active ownership state.

-   Stale draw, release, completion, and callback events cannot mutate current ownership.

-   Every supported backend implements the final structured contract or is explicitly excluded with rationale.

-   Focused unit tests, sanitizer checks, runtime stress, and the cross-platform build matrix pass.

-   Temporary instrumentation and compatibility scaffolding are removed.

-   The ownership design document and code use the same states, transitions, and terminology.

-   The work can be submitted as a dependency-ordered upstream series without requiring optional HDR/libplacebo adoption.

16. New-engineer starting procedure

1.  Build the production binary and focused test target; record the exact revision and build directory.

2.  Run the existing ownership tests and one normal playback/seek/shutdown smoke test.

3.  Read the authoritative RenderManager slot states, transition helpers, flush disposition types, and presentation reservation API.

4.  Trace one decoded video picture and one decoded audio frame from demux packet to renderer/audio-engine admission.

5.  Begin with Phase 1 audio lineage; do not change renderer behavior as part of that patch unless required by a proven shared contract.

6.  Add tests alongside each new identity or rejection rule before moving to the deterministic renderer harness.

  -----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
  First active milestone — A decoded audio frame must carry packet sequence and timeline generation through FFmpeg reordering, and VideoPlayerAudio must reject output belonging to an invalidated timeline without relying on PTS alone.
  -----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

  -----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
