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

#### Validation plan

- Build `kodi-test` and the TSan `kodi-wayland` target.
- Run `TestRenderManagerFlush.*:TestRenderManagerFrameAdvance.*`.
- Repeat the interlaced H.264 rapid-seek and normal/Alt-F4 exit stress.
- Confirm TSan no longer reports:
  - `DVDMessageQueue.cpp` / `GetDataSize()`;
  - `SystemClock.h:80` from `CDVDDemuxFFmpeg::Abort()`;
  - `CServiceBroker::RegisterAE()` against `CPipewireNode::Param()`.
