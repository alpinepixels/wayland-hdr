# Video Pipeline Explicit Ownership WIP

## Purpose

This document records the current ownership pipeline redesign.

## Core finding

VAAPI failures may be downstream symptoms.

Possible chain:

ownership leak
    |
    v
render buffers exhausted
    |
    v
decoder cannot obtain surfaces
    |
    v
VAAPI timeout

The decoder should not be modified until ownership correctness is established.

## Current ownership model

Frames now carry:

- epoch
- sequence
- timeline generation

Render handles carry:

- slot index
- generation

Ownership transitions:

FREE
 |
 v
SUBMITTING
 |
 v
QUEUED
 |
 v
PRESENT
 |
 v
RETIRING
 |
 v
FREE

## Current audit targets

- m_presentsource lifetime
- m_presentsourcePast lifetime
- m_retiring transitions
- reset paths
- discard paths
- renderer release ownership
- legacy buffer release paths



## Diagnostic hygiene changelog

### 2026-07-19 — queue accounting, demux abort, and AudioEngine lifecycle

These fixes were discovered while validating F-11 with ThreadSanitizer. They are recorded here
because each defect could imitate or obscure a video-pipeline ownership failure in ordinary,
non-sanitized runs.

#### DVD message queue data-size synchronization

- TSan found `CDVDMessageQueue::Put()` updating `m_iDataSize` under `m_section` while
  `GetDataSize()` read it without synchronization on the VideoPlayerVideo thread.
- `GetDataSize()` now takes the queue's existing critical section.
- Consequences before the fix included undefined behaviour and inconsistent queue-pressure
  decisions during concurrent packet delivery.
- Validation: the seven RenderManager flush/frame-advance tests passed, and a repeated TSan
  interlaced rapid-seek run produced no `DVDMessageQueue` finding.
- Commits: `cf8ed7e1b19cb832642d439743234d4d1b7268e4`,
  `87d46b9596406fe7ee4f7b99e6cd8c32bf0ca692`.

#### Persistent FFmpeg demux abort

- TSan found `CDVDDemuxFFmpeg::Abort()` calling `m_timeout.SetExpired()` from the main
  thread while the VideoPlayer thread called `m_timeout.Set(20s)` around
  `av_read_frame()`.
- The shared timeout could lose an abort when a concurrent read or seek installed a new
  deadline, potentially delaying exit, stalling a seek, or generating misleading downstream
  decoder/VAAPI timeout symptoms.
- Cross-thread cancellation now uses a dedicated atomic abort flag. The FFmpeg interrupt
  check observes that flag independently of the demux thread's ordinary read deadline.
- The flag is cleared only on an explicit demux reset before reopen; an abort arriving during
  reset remains latched.
- Commits: `a013487f19b8e8b50653afac97a8cff8c2b74e89`,
  `d547b46aef74b2385446abb8c2b753d73bf9c1c6`,
  `78ec8e2dcb73d51cb2d3ffe9adf69834910f0c56`.

#### PipeWire and ActiveAE lifetime synchronization

- TSan found PipeWire's callback thread reading and dereferencing
  `CServiceBroker::m_pActiveAE` while the main thread published it through
  `RegisterAE()`.
- The PipeWire thread starts before ActiveAE registration and remains active into shutdown,
  so the same unsynchronized raw-pointer path could also overlap AudioEngine teardown.
- ActiveAE registration, lookup, unregistration, and PipeWire device-count notifications
  are now serialized with a recursive broker mutex.
- PipeWire notifications execute through `NotifyAEDeviceCountChange()`; consequently,
  `UnregisterAE()` cannot complete while a notification is dereferencing ActiveAE.
- Expected benefits include deterministic audio-device initialization and removal of
  restart-dependent startup or shutdown behaviour that could contaminate video stress tests.
- Commits: `c41694dd707ac0e6d1ada8be7472272ce651e25e`,
  `a007b383624cc737b4c8d6ffe3bf3374dc1b8f89`,
  `f64e7fc39b0f85506506c5d9b9659ea1ae7182a8`,
  `45af83cec850e0a6e1c318c6d12bb107feb18928`.

#### webOS callback picture generations (F-07)

- Starfish `FRAMEREADY` callbacks reused the pipeline's member `VideoPicture` and passed it
  to `CRenderManager::AddVideoPicture()` without assigning a valid epoch/sequence identity.
- The webOS media pipeline now owns a callback-picture epoch and monotonic sequence. Video
  open, flush, close, and destruction advance the epoch and reset the sequence.
- Callback admission is serialized with generation changes. Frame-ready events are rejected
  while the pipeline is flushed or the video stream is closed, preventing callbacks from
  repopulating RenderManager during invalidation.
- Every admitted callback resets the reused picture identity and assigns a fresh identity before
  overlays, submission, and clock discontinuity processing.
- Commits: `7e7ea32f964d8e06506babf3b6b32889bd61a008`,
  `f2ba387ae10ef14334183360850033b4fe5a2b4e`,
  `c6ed5401edd7a809eeaa247e27a9cca0a9159815`,
  `9ef19e5ce22ef32377bb6d61ade70dcf7e2f174a`,
  `c70eb8d50def0aa210bc5b692d601fd737475cab`,
  `dcb8373815888f5c7d5bb4c9966b3f47149af3b5`.

#### Renderer submission handle contract (F-10)

- `RendererSubmissionResult` previously returned both a status and a handle even though
  RenderManager exclusively owns slot reservation and handle generation.
- An accepted result containing a different handle left the original reservation quarantined in
  `SUBMITTING`, permanently reducing the available render pool until teardown.
- Submission results are now status-only. A backend can accept or reject the exact reservation it
  was given, but can no longer express ownership under a substituted handle.
- All GL, GLES, Windows, DRMPRIME, MediaCodec Surface, and Starfish implementations use the
  status-only contract.
- Rejected submissions now pass through one `CancelSubmission()` boundary, which invalidates the
  backend handle and transitions the reservation from `SUBMITTING` to `FREE`.
- `TestRenderManagerSubmission.RejectionReturnsReservedSlotToFree` verifies that cancellation
  leaves no transient slot behind.
- Commits: `2591b9264c504797a4a3767990034ce8f2094761` through
  `265cc683f03677cb0fd07a066db12f209ab8c640`.

#### Producer reservation coverage (F-09)

- Buffer admission previously only observed that a free slot existed. Overlay processing and
  picture submission then selected a slot independently, so concurrent producers or a flush could
  make one decoded picture span different slot lifetimes.
- `WaitForBuffer()` now returns a generation-qualified `PresentationReservation` and changes
  the selected slot from `FREE` to `SUBMITTING` before releasing the presentation lock.
- Overlay attachment and backend picture admission require that same reservation and validate its
  picture epoch, sequence, timeline generation, slot index, and slot generation.
- The webOS Starfish callback path obtains the same nonblocking reservation before processing
  overlays or submitting its callback picture.
- Rejection and cancellation return the exact `SUBMITTING` generation to `FREE`; accepted
  admission changes that same generation to `QUEUED`.
- Paused playback may return an invalid reservation only when an existing pending/current
  presentation already satisfies the request. A valid reservation can never satisfy its own
  paused-admission check.
- Presentation ownership remains locked through overlay attachment, preventing a flush from
  invalidating the reservation between validation and overlay insertion.
- Tests cover mutually exclusive producer reservations and complete pool exhaustion without an
  observation-only admission.
- Commits: `2aa57f902691a63ccbfec403c0d38d502dc57371` through
  `e0bde10acb41720e2f99aba588ad05918f454074`.

#### Validation plan

- Build `kodi-test` and the TSan `kodi-wayland` target.
- Run `TestRenderManagerFlush.*:TestRenderManagerFrameAdvance.*`.
- Repeat the interlaced H.264 rapid-seek and normal/Alt-F4 exit stress.
- Confirm TSan no longer reports:
  - `DVDMessageQueue.cpp` / `GetDataSize()`;
  - `SystemClock.h:80` from `CDVDDemuxFFmpeg::Abort()`;
  - `CServiceBroker::RegisterAE()` against `CPipewireNode::Param()`.
