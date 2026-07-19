# Follow-up review: `kodi-atc-control-plane`

Review date: 19 July 2026
Repository: `mckida/kodi-wayland-hdr`
Authoritative head: [`6164e4fc9e202bf0da7f55b454b055cca0c4d58a`](https://github.com/mckida/kodi-wayland-hdr/commit/6164e4fc9e202bf0da7f55b454b055cca0c4d58a)

## 1. Executive verdict

**Major revision required.**

The branch has moved materially beyond the architecture reviewed at `ff661c6749`. It now contains a genuine logical control plane: decoded-picture identity for the FFmpeg path, generation-qualified render handles, an authoritative slot registry, typed transition reasons/results, transactional submission, explicit current/past/retiring roles, and a renderer-completion protocol. On the main Linux desktop GL/VAAPI path, those concepts are substantially coherent and more deterministic than Kodi's old index-and-container conventions.

It is not ready for upstream preparation in its current state. Static analysis finds two immediate blockers: non-FFmpeg decoders do not produce the now-mandatory `VideoPictureIdentity` and therefore have every picture rejected, and the VDPAU renderer calls a removed `CLinuxRendererGL::Flush(bool)` overload. There are also high-severity defects in non-GL flush reconciliation, shutdown ordering, frame advance, per-frame Dolby Vision metadata reset, WebOS callback identity, invalidation gating, and libplacebo interlaced rendering. These are not cosmetic objections; they can cause black video, a compile failure, use-after-free, permanently stranded slots, suppressed frame stepping, stale metadata application, and duplicated interlaced fields.

The right response is focused repair, not a rewrite. Retain the identity/slot/retirement direction, make identity assignment decoder-independent, finish the terminal renderer contract across all backends, reserve a slot atomically before overlays and submission, and establish a deterministic stop-drain-destroy sequence. Only then should the work be rebuilt as a small staged patch series.

## 2. Review baseline

### Resolved branch state

| Item | Resolved value |
|---|---|
| Branch | `kodi-atc-control-plane` |
| Full HEAD | `6164e4fc9e202bf0da7f55b454b055cca0c4d58a` |
| Short HEAD | `6164e4fc9e` |
| HEAD title | `VideoPlayer: reconfigure for static color-state changes` |
| HEAD date | 18 July 2026, 23:47:27 UTC |
| Fork default branch | `dana-wayland-hdr-wip` at `07af68136fecc2cb0e2eefcca5297839a660ae00` |
| Upstream Kodi merge/comparison base | [`bd71b628f9632d17aef03b2322780f95a1ae292b`](https://github.com/xbmc/xbmc/commit/bd71b628f9632d17aef03b2322780f95a1ae292b) |
| Relationship to upstream base | 160 ahead, 0 behind |
| Relationship to fork default | 157 ahead, 0 behind |
| Cumulative files changed | 100 |
| Cumulative line delta | +7,546 / -586; 8,132 changed lines |
| Test files changed | 0 |

The correct comparison is [`bd71b628…6164e4fc`](https://github.com/mckida/kodi-wayland-hdr/compare/bd71b628f9632d17aef03b2322780f95a1ae292b...6164e4fc9e202bf0da7f55b454b055cca0c4d58a), not merely the fork's default HDR branch. The latter already contains three Wayland HDR precursor commits. The previously reviewed `ff661c6749` is 50 commits behind the current head and is not representative of the final architecture.

### Scope and major subsystems

The cumulative diff affects:

- demux packet timestamps, provenance, and timeline normalization;
- `DVDClock`, cache/speed control, master-clock recovery, audio timing, subtitles, and frame advance;
- video decoder interfaces, FFmpeg, VAAPI, direct DRM PRIME, Android/platform codecs, and video-codec addons;
- `VideoPicture`, Dolby Vision/HDR metadata, and bitstream conversion;
- `VideoPlayerVideo` decoder recovery, eligibility, output, and renderer admission;
- `RenderManager`, renderer base interfaces, slot state, presentation roles, retirement, capture, and overlays;
- desktop GL/GLES, VAAPI, VDPAU, DRM PRIME, Windows, Android MediaCodec, VideoToolbox, Starfish/WebOS, and associated platform implementations;
- libplacebo source/target construction and GL compositing;
- Wayland colour management, EGL surface switching, HDR GUI composition, shaders, skin/UI, and process-info diagnostics;
- unrelated or separable PipeWire, GUI, process-info, subtitle, and clock changes.

The largest files are `RenderManager.cpp` (+2,091/-154), `LinuxRendererGL.cpp` (+1,039/-14), `VideoPlayerVideo.cpp` (+389/-42), `WinSystemWaylandEGLContextGL.cpp` (+312), and `VideoPlayer.cpp` (+223/-35).

### Commit-history assessment

All 160 commits were inspected in order and grouped by resulting purpose:

| Range, oldest to newest | Count | Resulting purpose | Assessment |
|---|---:|---|---|
| `1dfd14bc19`…`07af68136f` | 3 | Wayland HDR EGL switching and GUI composition | Foundational precursor work |
| `9b2f7dc097`…`4fe49018c8` | 38 | libplacebo/Dolby Vision spikes, metadata, renderer split/refactors | Exploratory; many commits are explicitly `Spike` or later superseded |
| `dd8fd26d24` | 1 | Player process-info dialog fix | Unrelated |
| `d782fe8377`…`471e982d6b` | 7 | Plane mapping, DV preservation, target generation, diagnostic cleanup | Useful fixes but should be folded into feature commits |
| `6e585391fb`…`b0d670e786` | 34 | Persistent picture identity, queue records, provenance, initial ownership WIP | Exploratory architecture construction |
| `a3e5e9797e` | 1 | WIP ownership documentation | Stale at current head |
| `d2144cf76e`…`ff661c6749` | 26 | Generation propagation, presentation state, renderer ownership | Initial reviewed architecture plus corrections |
| `5db11f9a8d`…`f01f722fa3` | 19 | Authoritative slot registry, typed transitions, transactional submission, handle-aware GL boundary | Coherent consolidation layer |
| `44fecd52e9`…`34c51f2605` | 9 | Packet provenance, timing/ownership diagnostics, recovery boundary | Mixed production logic and temporary tracing |
| `2b91c7935f`…`0dff0d5a1a` | 12 | Terminal-release protocol and backend migrations | Incomplete cross-platform migration |
| `d220d68601`…`a12444497c` | 7 | VAAPI fence fix plus unrelated PipeWire/audio/subtitle/clock hardening | Must be split by subsystem |
| `4eed24f838`…`6164e4fc9e` | 3 | HDR metadata clearing, Wayland description readiness, colour-state reconfigure | Valid finishing work, but does not address older lifecycle gaps |

The history is accumulated exploratory work, not an upstream-reviewable progression. It contains `WIP` and `Spike` commits, per-frame diagnostics, a duplicate `dovi: carry RPU metadata to GL renderer` title, dozens of commits that correct earlier ownership commits, and drive-by AudioEngine, subtitle, clock, process-info, and GUI changes. Final-source review is meaningful; review of the current 160-commit series is not.

### Methodology and evidence limits

The head, complete history, cumulative comparison, and each high-risk current source path were resolved through GitHub at the pinned SHA. The review traces data and control flow across decoder, VideoPlayer, RenderManager, renderer, GPU, Wayland, and shutdown boundaries. Source links in this report are pinned to the authoritative head.

No branch CI checks or PR workflow runs were present at HEAD. The private fork could not be anonymously cloned as a complete build tree, so this is a static architecture and code review, not a claim that the branch was compiled or exercised. The VDPAU failure is nevertheless a direct C++ symbol mismatch; runtime findings are labelled by confidence.

## 3. Current architecture

### End-to-end frame flow

| Stage | Current implementation | Owner / identity / lifetime | Control and completion |
|---|---|---|---|
| Demux | `ReadPacket` assigns a global packet sequence, preserves source PTS/DTS, then applies `TimelineNormalizer` | Demux message owns packet; `{packetSequence, timelineGeneration}` | Player thread; reset of the normalizer increments the timeline generation |
| Decoder input | FFmpeg copies `{pictureEpoch, packetSequence, timelineGeneration}` into `AVPacket::opaque_ref` | Packet identity is value-owned by `AVBufferRef` | Modern FFmpeg copies opaque data through decode/reorder |
| Decoded output | FFmpeg recovers packet provenance from `AVFrame::opaque_ref`, increments decoded-picture sequence, fills `VideoPictureIdentity` | `VideoPictureIdentity{epoch, sequence, timelineGeneration}` plus diagnostic packet sequence | `VideoPlayerVideo` rejects invalid or wrong-epoch output |
| Platform decoder output | Most non-FFmpeg codecs return a `VideoPicture` without assigning the new identity | Identity is absent | Current generic rejection makes these paths non-functional |
| Eligibility | `VideoPlayerVideo` checks identity, epoch, timestamps, drop flags, recovery state, then waits for a render buffer | Decoder/video thread temporarily owns `VideoPicture` and its referenced `CVideoBuffer` | Wait can time out, be interrupted, or abort; result is later collapsed at submission |
| Admission | `RenderManager` finds a free slot and creates `RenderFrameHandle{index,generation}` | Slot registry stores a `PresentationFrame`; slot 0 is permanently reserved | `m_presentlock`, then `m_datalock`; no persistent reservation is returned by the preceding wait |
| Submission | `FREE -> SUBMITTING`, renderer `SubmitVideoPicture`, then `SUBMITTING -> QUEUED` | Renderer acquires physical `videoBuffer`; logical registry owns presentation state | Rejection rolls back to `FREE`; accepted commit failure goes to `RETIRING`; mismatched acceptance remains `SUBMITTING` |
| Selection | GUI `FrameMove/PrepareNextRender` selects due queued frames | `m_queued`, `m_current`, and `m_past` are generation-qualified views over registry state | Compound helpers validate roles before mutating current/past states |
| Presentation | Snapshot passes current and past handles to renderer | Registry remains logical owner; renderer holds physical buffer/texture/import state | Renderer draws; migrated GL records generation-aware GPU fences |
| Retirement | Queued/current/past becomes `RETIRING` once no longer presentable | Presentation remains in slot record until backend completion | `TryReleaseBuffer(handle)` returns pending/released/stale/invalid/error |
| Physical completion | Backend releases decoder buffer, texture/import mapping, and GPU work | Renderer is physical owner until completion | Only `RELEASED` permits `RETIRING -> FREE`; generation rejects ABA/stale completion |
| Slot reuse | `ReleaseRetiringFrame` clears backend handle, overlay, and presentation | New generation is assigned on next submission | Logical reuse is correctly downstream of physical completion on migrated paths |

The relevant source is concentrated in [`VideoPlayer.cpp:L1190-L1252`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayer.cpp#L1190-L1252), [`DVDVideoCodecFFmpeg.cpp:L1064-L1103`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp#L1064-L1103), [`VideoPlayerVideo.cpp:L875-L918`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayerVideo.cpp#L875-L918), and [`RenderManager.cpp:L1252-L1470`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L1252-L1470).

### Identity layers

| Identity | Producer | Change boundary | Intended use | Assessment |
|---|---|---|---|---|
| Packet sequence | `CVideoPlayer::ReadPacket` | Every demuxed packet | Provenance/debug; recovery trace | Useful; not presentation identity |
| Timeline generation | `TimelineNormalizer::Reset` | Synchronous flush/seek/restart boundaries | Reject pre-invalidation work and prevent cross-seek satisfaction | Sound concept; zero is not rejected and not every reset-like event is symmetric |
| Picture epoch | `VideoPlayerVideo::StartNewDecoderGeneration` | Codec reset, flush, reopen, stream change | Reject output from an old decoder lifetime | Sound, but assignment is FFmpeg-specific |
| Decoded sequence | FFmpeg `GetPictureCommon` | Every decoded output | Distinguish display pictures after reordering | Correct on FFmpeg; missing elsewhere |
| Render generation | `RenderManager::AddVideoPicture` | Every slot reservation | Prevent ABA when a numerical slot is reused | Necessary and well applied on migrated backends |
| Current/past role | Slot state plus generation handle | Presentation selection | Logical presentability | Correctly separate from renderer resource ownership |

The smallest defensible model is not one all-purpose tuple. Keep intrinsic decoded identity as `DecodedPictureId{epoch, sequence}`; carry `TimelineGeneration` as presentation eligibility/provenance; and keep `RenderFrameHandle{slot,generation}` as physical-slot lifetime. `sourcePacketSequence` should remain diagnostic. This separation makes comparisons explicit instead of encouraging every operation to compare all fields.

### State machine

The registry states are:

`UNAVAILABLE`, `FREE`, `SUBMITTING`, `QUEUED`, `PRESENT_CURRENT`, `PRESENT_PAST`, `RETIRING`.

The permitted single-slot edges are:

| From | To | Normal initiator | Backend action | Rollback / terminal path |
|---|---|---|---|---|
| `FREE` | `SUBMITTING` | submission reservation | none yet | rejection returns to `FREE` |
| `SUBMITTING` | `QUEUED` | renderer accepted exact handle | renderer acquired resource | later selected or retired |
| `SUBMITTING` | `FREE` | renderer rejected without ownership | cleanup/none | reusable immediately |
| `SUBMITTING` | `RETIRING` | accepted but logical queue commit failed | terminal release required | backend completion to `FREE` |
| `QUEUED` | `PRESENT_CURRENT` | due-frame selection | later render | current to past or retiring |
| `QUEUED` | `PRESENT_PAST` | skipped/late retention | may be used for interpolation/blend | retiring |
| `QUEUED` | `RETIRING` | discard/flush | terminal release | backend completion |
| `PRESENT_CURRENT` | `PRESENT_PAST` | retain current during next selection | keeps physical resource | retiring |
| `PRESENT_CURRENT` | `RETIRING` | replacement/discard | terminal release | backend completion |
| `PRESENT_PAST` | `RETIRING` | presentation idle/replaced | terminal release | backend completion |
| `RETIRING` | `FREE` | backend `RELEASED` or complete flush disposition | destroy/release physical resource | new generation on next reservation |

Compound replacement helpers validate both source roles and uniqueness before commit, which is materially safer than independent container mutation. The registry is mostly authoritative, but `m_queued`, `m_current`, `m_past`, and especially `m_backendHandles` remain secondary views that must be kept synchronized. `SUBMITTING` also lacks a universal cancellation/teardown exit.

### Startup, control transitions, and shutdown

- Startup pre-initializes the renderer, opens the codec, begins with a nonzero picture epoch, and waits for normal sync/recovery before clock ownership is committed.
- Pause leaves current presentation owned and uses `IsPlaybackClockPaused()` to suppress what it considers repeated output. Recovery is exact-picture; normal paused output is only epoch+timeline-specific.
- A synchronous seek resets the timeline normalizer, advances the decoder epoch through video flush, retires outstanding presentations, and requests recovery. Non-sync flush preserves the timeline by policy.
- Decoder `VC_FLUSHED` and `VC_REOPEN` advance epoch and call `ResetPresentation`; `GENERAL_RESET` and stream change do not do the equivalent retirement.
- Renderer flush asks for a `RendererFlushResult`; only Linux desktop GL and VAAPI GL currently provide meaningful per-slot disposition.
- Reconfiguration waits for presentation idle, deletes/recreates/configures the renderer, and reconstructs slot state; its safety depends on no concurrent video submission.
- Shutdown currently aborts inputs and destroys the renderer before the player/video threads have been joined, which violates that dependency.

## 4. Improvement since the initial review

The following improvements are real at current HEAD:

1. **The slot registry is authoritative for allocation and transition validation.** The old free-list model has been replaced by a per-slot state record. Mutations go through `TransitionSlot` or compound checked helpers, with source-state, legal-edge, and generation validation ([`RenderManager.cpp:L2220-L2339`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L2220-L2339)).
2. **Slot reuse is generation-qualified.** Queue/current/past references and renderer submission/release can reject stale numerical indices. This directly addresses ABA-style reuse.
3. **Submission is explicitly staged.** `FREE -> SUBMITTING -> QUEUED` makes partial ownership visible and allows clean rollback on ordinary renderer rejection.
4. **Logical retirement is distinct from physical completion.** `RETIRING` remains owned until `TryReleaseBuffer` reports `RELEASED`; Linux GL/VAAPI use generation-aware GL fences.
5. **Compound current/past updates validate before mutation.** Replacement and retention helpers avoid half-updated role state.
6. **Modern FFmpeg preserves packet identity through B-frame reordering.** `AV_CODEC_FLAG_COPY_OPAQUE` and `opaque_ref` associate output with the input packet that produced it rather than relying on PTS or decode order.
7. **Timeline correction has one owner.** `TimelineNormalizer` retains source timestamps, cumulative correction, and a generation boundary.
8. **Recovery clock commitment follows renderer admission.** The branch no longer commits recovery timing before knowing the picture was admitted.
9. **Recovery admission is narrower than normal paused repetition.** Exact sequence matching prevents an old same-timeline picture from satisfying a distinct recovery retry.
10. **Progressive libplacebo target reuse is generation-qualified.** A target cannot be reused merely because the numerical slot matches an older picture.
11. **Static colour-state comparison is materially broader.** Current HEAD accounts for mastering and content-light metadata changes and waits for Wayland image-description readiness.

These improvements justify preserving the architectural direction. They do not compensate for the incomplete decoder and renderer migrations.

## 5. Critical findings

| ID | Severity | Finding | Confidence | Primary consequence |
|---|---|---|---|---|
| F-01 | BLOCKER | Mandatory picture identity is implemented only by FFmpeg | Proven | Black video on Android, addons, and direct non-FFmpeg decoders |
| F-02 | BLOCKER | VDPAU calls removed `CLinuxRendererGL::Flush(bool)` | Proven | VDPAU-enabled build failure |
| F-03 | HIGH | Non-GL false flush clears backend generations but cannot report completion | Proven | `RETIRING` slots can be stranded permanently |
| F-04 | HIGH | Renderer is destroyed before video/player threads stop | Proven race | Concurrent submission can dereference a deleted renderer |
| F-05 | HIGH | Normal paused satisfaction suppresses frame advance | Proven control flow | Frame step drains/decodes without displaying the requested frame |
| F-06 | HIGH | `VideoPicture::Reset` leaves dynamic DV/HDR state behind | Proven | Metadata from an earlier frame can be applied to a later frame |
| F-07 | HIGH | WebOS submits callback pictures with no valid epoch/sequence | Proven | Stale callback frames can bypass the intended identity model |
| F-08 | HIGH | Reset/stream invalidation is asymmetric and `ShowVideo(false)` no longer gates selection | High-confidence | Old presentations may remain visible/selectable during resync |
| F-09 | HIGH | Wait, overlays, and submission do not share a reservation | Proven TOCTOU | Overlays can attach to another slot; priority/abort can lose the race |
| F-10 | HIGH | Accepted mismatched renderer handle permanently quarantines `SUBMITTING` | Proven | Pool capacity loss with no normal exit path |
| F-11 | HIGH | VAAPI unmaps imports before base GL flush reaches GPU completion | High-confidence | Imported image can be destroyed while GL still references it |
| F-12 | HIGH | libplacebo target cache ignores field and discards source crop | Proven | BOB can duplicate one field; padded/cropped video can render incorrectly |

The complete evidence, remedies, regression risks, and tests are in section 18.

## 6. Identity model assessment

### Decoded-picture identity

For modern FFmpeg, the model is correct in principle. Epoch is set before packet admission, packet/timeline identity travels in `opaque_ref`, output sequence increments in display-output order, and the player rejects an invalid or wrong epoch. PTS is no longer treated as a unique identity. Copies of `VideoPicture` and `PresentationFrame` carry the identity by value, so queueing cannot detach it.

The implementation boundary is wrong: the base codec's `SetPictureEpoch` is a no-op, while `VideoPlayerVideo` unconditionally requires a valid identity. Any codec not derived from the FFmpeg implementation is incompatible. Stable decoded-picture identity is a player-level invariant and must be stamped at the common output boundary, not delegated solely to a codec subclass. Codec-specific packet provenance may remain optional.

Preferred shape:

```cpp
struct DecodedPictureId
{
  uint32_t epoch;       // decoder/playback lifetime; non-zero
  uint64_t sequence;    // common output sequence; non-zero
};

struct PresentationKey
{
  DecodedPictureId picture;
  uint64_t timelineGeneration;
};
```

After any codec returns `VC_PICTURE`, `VideoPlayerVideo` should stamp `picture.id = NextPictureId()` unless a codec-supplied identity is explicitly validated as belonging to the current epoch. FFmpeg's opaque data should populate `sourcePacketSequence` and `timelineGeneration`, not own the common sequence allocator. This removes a cross-platform obligation from every decoder while preserving reordering provenance.

### Timeline identity

`TimelineNormalizer::Reset` increments generation and resets accumulated offset; every normal demux packet receives the current generation. Synchronous seek/flush mirrors it into the clock. This is clearer than scattered timestamp offsets and correctly prevents a pre-seek picture from satisfying a new seek preview.

Remaining issues:

- `VideoPictureIdentity::IsValid()` requires only nonzero epoch and sequence, so timeline zero is accepted. That is defensible for bypass paths only if zero explicitly means “not timeline-qualified”; the current code does not document or consistently handle that meaning.
- Equivalent invalidations are asymmetric: decoder flush/reopen reset presentations, but `GENERAL_RESET` and stream change only advance epoch and rely on a now-ineffective `ShowVideo(false)`.
- RenderManager consults `DVDClock::IsPlaybackClockPaused()` directly. Cache pause, user pause, and frame advance become indistinguishable admission contexts.

### Render-slot generation

`RenderFrameHandle{index,generation}` is necessary and correctly independent of decoded identity. Generation is nonzero, monotonically allocated, and compared at renderer submit, identity query, terminal release, capture, and most render boundaries. Slot zero is documented as reserved and excluded from allocation.

The main weakness is migration: compatibility virtuals silently discard generation, and `m_backendHandles` duplicates the registry's handle. The correct logical authority is the registry's `slot.presentation->handle`; renderer-local generation is the physical authority. A parallel RenderManager array adds no independent truth.

## 7. Ownership model assessment

### Ownership table

| Object/resource | Logical owner | Physical owner | Release/completion | Assessment |
|---|---|---|---|---|
| `DemuxPacket` | DVD message queue | packet allocation | message destruction | Clear |
| FFmpeg opaque identity | `AVPacket`/`AVFrame` buffer ref | FFmpeg | `AVBufferRef` lifetime | Clear for libavcodec >= 60 |
| `VideoPicture` | `VideoPlayerVideo` working record | referenced `CVideoBuffer` | `Release`/`CopyRef` | Metadata reset is unsafe |
| Presentation record | slot registry | value data | transition to `FREE` | Clear |
| Queue/current/past views | RenderManager | non-owning generation handles | deterministic role update | Mostly clear; duplicated views require validation |
| Renderer buffer | backend slot | renderer holds `CVideoBuffer` or platform reference | `TryReleaseBuffer` | Clear only on migrated backends |
| VAAPI surface/import | VAAPI picture plus renderer texture mapping | decoder/backend and GL import | fence then unmap/release | Normal render good; flush order wrong |
| DRM PRIME buffer/import | backend slot | renderer | backend-specific release | Structured release exists; flush disposition incomplete |
| GL texture/FBO | renderer slot | GL renderer | fence or synchronous finish | Desktop GL substantially explicit |
| libplacebo source frame | transient wrapper over renderer textures | renderer/source `CVideoBuffer` | source remains held through renderer fence | Progressive path is improved |
| libplacebo target | renderer slot and slot generation | GL renderer | destroyed/reset on release/reconfigure | Field/crop identity incomplete |
| GPU work | backend/GL command stream | GL context/driver | `GLsync` or `glFinish` | Explicit on desktop GL, implicit/default elsewhere |
| WebOS callback picture | platform pipeline record | Starfish pipeline | callback/platform lifetime | No playback epoch token; stale callback risk |

### Logical versus physical completion

The branch now represents the distinction explicitly: removing a frame from queue/current/past changes it to `RETIRING`; it becomes `FREE` only after backend release. That is the right control-plane model.

It is only as sound as the backend contract. Desktop GL records a fence after the complete render path, including libplacebo composition, and uses the generation to reject a completion for a reused slot. That is a real safety improvement. The base compatibility path, however, infers completion from old `NeedBuffer`/`HasBufferOwnership` methods and a boolean `ReleaseBuffer`, and default flush carries neither a completion token nor slot disposition. Backends that clear their local generation during a synchronous false flush make the logical record impossible to reconcile.

The completion contract should be explicit and required for every core renderer:

```cpp
enum class ReleaseState { Pending, Released, Stale, Failed };

struct SlotDisposition
{
  RenderFrameHandle handle;
  bool resourcePreserved;
  bool gpuComplete;
};

virtual SubmitResult Submit(const VideoPicture&, RenderFrameHandle) = 0;
virtual ReleaseState PollTerminalRelease(RenderFrameHandle) = 0;
virtual FlushResult Flush(FlushRequest) = 0;
```

Synchronous backends may immediately report `Released`; asynchronous backends return `Pending` with renderer-owned completion state. Flush must snapshot old handles before destroying local state and report each disposition against those handles.

## 8. State-machine assessment

The state enum and legal-edge table are coherent. Active records retain `PresentationFrame`; `FREE` and `UNAVAILABLE` clear it; generation is checked before transitions; compound current/past transitions validate all involved roles before commit. This is considerably better than implicit state from membership in several index containers.

The following gaps prevent the machine from being total:

1. **`SUBMITTING` is not terminally manageable.** `RetirePresentationFrame` rejects it. An accepted mismatched handle deliberately leaves it there, and reset/flush/shutdown do not enumerate and cancel every submitting slot.
2. **Backend rejection rollback assumes no ownership.** A `RETRY_LATER` or partially accepted resource has no cancellation protocol; all non-accepted statuses invalidate the backend handle and return the logical slot to `FREE`.
3. **Wait does not reserve.** `WaitForBuffer` observes `FREE`, releases an overlay for that index, and returns only `AVAILABLE`. Overlay submission and picture submission repeat free-slot discovery later.
4. **`m_backendHandles` is a competing logical view.** A stale array entry blocks retirement before the renderer is even asked. Flush can clear renderer generation without clearing or completing this array.
5. **Completion does not notify buffer waiters.** `RETIRING -> FREE` mutates the predicate but omits `m_presentevent.notifyAll()`.
6. **Stale/backend-error release has no escalation.** The code logs and retries forever. Safety is preserved, but liveness is not.

A small RAII reservation closes the most important gaps:

```cpp
class SubmissionReservation
{
public:
  RenderFrameHandle Handle() const;
  SubmitResult Commit(const VideoPicture&, OverlayBatch&&);
  void Cancel(); // FREE if backend untouched; otherwise RETIRING
  ~SubmissionReservation() { if (!committed) Cancel(); }
};

WaitResult<SubmissionReservation> WaitAndReserve(
    const AdmissionContext&, std::chrono::milliseconds);
```

`ProcessOverlays` should bind to the returned handle. Every return path then has exactly one rollback owner.

## 9. Concurrency assessment

### Threads and observed lock hierarchy

Relevant participants are the main/player thread, video decoder/output thread, GUI/render process thread, renderer/GPU driver, WebOS/platform callback thread, and clock internals.

The intended hierarchy visible in multi-lock code is:

1. `m_statelock`
2. `m_presentlock`
3. `m_datalock`
4. renderer/context-specific synchronization

`AddVideoPicture` uses `present -> data`; process-thread flush uses `state -> present -> data`; `FrameMove` releases state before taking present. No direct reverse acquisition was proven in the reviewed source. The hierarchy is undocumented and its scope is too broad.

| Path | Locks held | Call made under lock | Risk |
|---|---|---|---|
| `AddVideoPicture` | present, then data | renderer `SubmitVideoPicture`; `WantsDoublePass`; recovery wait while present remains held | Backend latency/re-entry stalls all logical transitions |
| `FrameMove` retirement loop | present | renderer `TryReleaseBuffer`, GL fence query, player-port update, overlay preparation | GPU/driver and callback work under control-plane lock |
| `Flush` | state, present, data | renderer flush including `glFinish`; overlay/debug flush | Whole control plane blocked on GPU |
| `PrepareNextRender` | present | DVDClock, graphics context/FPS, player callbacks/log formatting | Cross-component lock coupling |
| `UnInit` | state only | overlay/debug destruction and `DeleteRenderer` | Does not exclude concurrent present/data submission |
| `WaitForBuffer` | present | application GUI query, clock query, interrupt callback | Callback may acquire external locks; fast path misses abort check |

### Proven race

`CVideoPlayer::CloseFile` sets abort flags, then calls `m_renderManager.UnInit()`, and only afterward calls `StopThread()`. `UnInit` holds only `m_statelock` while deleting `m_pRenderer`. At the same time, the video thread can be inside `AddVideoPicture` under `m_presentlock`/`m_datalock` and dereference that renderer. The locks do not intersect. This is a concrete use-after-free race, regardless of how narrow its practical window is.

### Safer arrangement

- Document `state -> present -> data` and prohibit renderer callbacks from acquiring an earlier lock.
- Make shutdown first set an admission-stopped state visible under `m_presentlock`, notify waits, abort decoder output, and join the video thread. Only the render/process thread may then drain/cancel slots and destroy the renderer.
- For terminal polling, snapshot generation-qualified retiring handles under `m_presentlock`, release it, query renderer completion under renderer/context synchronization, reacquire present, and commit only if the same generation is still `RETIRING`.
- Do not call player callbacks while holding `m_presentlock`.
- Keep `m_datalock` for renderer pointer/configuration lifetime, but avoid holding it and `m_presentlock` across `glFinish`.
- Add lock-order assertions in debug builds.

### Wait and notification correctness

`WaitForBuffer` uses a predicate loop and therefore tolerates spurious wakeups. Timeout and in-loop priority/abort exits are explicit. However:

- the abort/priority checks occur only while there is no free slot; an already-free fast path admits stale work after a priority reset is queued;
- `ReleaseRetiringFrame` creates a free slot without notifying;
- GUI-disabled mode returns `AVAILABLE` after discard without proving a slot became free;
- process-thread `Flush` signals `m_flushEvent` only inside `if (m_pRenderer)`, while the function's earlier null-renderer return can leave a previously posted waiter dependent on timing;
- recovery waits hold the presentation lock in 20 ms increments and return accepted even if the requested flip did not occur before timeout.

The predicate should be “a reservation was acquired or a terminal condition occurred,” not “a free slot was observed.” All transitions to `FREE`, admission stop, flush completion, and renderer teardown must notify after state mutation.

## 10. Playback-control assessment

### Pause and resume

Retaining a current presentation during pause is correct. Ordinary paused admission, however, treats any `SUBMITTING`, `QUEUED`, or current picture in the same epoch and timeline as satisfying every new normal picture; it deliberately ignores decoded sequence. That rule is broader than “repeat the current frame.” It is acceptable only for an explicit `PAUSED_REPEAT` request.

Resume generally works because clock speed and stream-player speed are restored before normal selection resumes. The design would be clearer if VideoPlayer created an immutable `AdmissionContext` rather than RenderManager querying clock pause directly:

```cpp
enum class PresentationIntent
{
  Normal,
  PausedRepeat,
  FrameAdvance,
  RecoveryExact,
  SeekPreview
};

struct AdmissionContext
{
  PresentationIntent intent;
  PresentationKey key;
  bool aborting;
};
```

### Frame advance

`PLAYER_FRAME_ADVANCE` leaves the clock paused, sets a process-info flag, and advances the pause clock. The video thread decodes because the flag is true, but submits with ordinary `NORMAL`. If a current picture exists on the same epoch/timeline, `IsPausedPresentationSatisfied` returns true without comparing sequence. `AddVideoPicture` therefore reports success without a new renderer submission. The flag remains set until a later speed command, so multiple pictures can be consumed invisibly.

Add `FRAME_ADVANCE` intent, require a sequence newer than the current/queued/submitting picture, and consume a frame-advance counter only after admission (preferably after presentation acknowledgement). This is an immediate correctness fix, not optional API polish.

### Seek, paused seek, and recovery

The synchronous seek path is substantially improved: timeline generation changes, epoch changes, queued/current/past work retires, stale FFmpeg output is rejected, and exact recovery cannot be satisfied by a different same-timeline frame. Rapid repeated paused seeks are therefore safer on FFmpeg/desktop GL than in the initially reviewed architecture.

Remaining risks are the no-reservation interruption window, non-FFmpeg identity failure, incomplete flush implementations, stale per-frame metadata, and reset paths that advance epoch without retiring presentations. `ShowVideo(false)` is only written and logged; `PrepareNextRender` no longer uses it to prevent ordinary pre-sync selection. Restore a semantic guard such as:

```cpp
if (!m_showVideo && !m_forceNext && !m_forceNextFrame)
  return;
```

and pair every decoder/timeline invalidation with explicit presentation retirement. Recovery/seek-preview requests may bypass the guard by explicit intent; ordinary stale queued work may not.

### Cache and clock integration

Cache starvation pauses clock and stream players; the video thread normally stops decoding, so the broad paused-satisfaction rule is less visible there. Nevertheless, RenderManager cannot distinguish cache pause from user pause or frame advance. `DVDClock` should expose time, not presentation policy. VideoPlayer should own the interpretation and pass intent with each request.

Master-clock boundary hardening and committing timing after sink/renderer admission are sensible. The many `LOGWARNING` clock/cache/recovery traces are development instrumentation and should become component-debug logging or tests before upstream submission.

## 11. Renderer and backend assessment

### Interface assessment

The new renderer vocabulary is directionally good: `RenderFrameHandle`, `RendererSubmissionResult`, `RendererReleaseStatus`, and `RendererFlushResult` describe identity and completion better than bare indices and booleans. The migration strategy is unsafe because the base class provides permissive defaults:

- `SubmitVideoPicture` calls the legacy index overload and unconditionally returns `ACCEPTED`;
- `IsPictureIdentityCurrent` returns false by default;
- structured `RenderUpdate` logs `LOGERROR` and drops both generations before calling the old index overload;
- `FlushWithDisposition` wraps the old boolean but provides no per-slot completion and leaves `gpuIdle` false;
- `TryReleaseBuffer` infers completion from legacy `NeedBuffer` and `HasBufferOwnership`.

This lets an unmigrated renderer compile while either losing generation safety, logging an error on every frame, rejecting identity later, or stranding flush state. Core renderer implementations should have pure virtual structured methods. If out-of-tree compatibility is needed, put old behavior in an explicitly named `CLegacyRendererAdapter` that debug-asserts its limitations.

### Cross-platform audit

| Backend | Generation/identity | Release/completion | Flush/reconfigure | Current assessment and migration |
|---|---|---|---|---|
| Linux desktop GL software | Structured submit, render, identity, capture | Generation-aware GL fence; terminal poll | Per-slot `FlushWithDisposition` | Best-migrated path; keep, reduce lock scope and hot diagnostics |
| VAAPI GL | Inherits structured GL plus VAAPI resources | Fence protects normal rendering | Unmaps VAAPI textures before base `glFinish` | High-severity ordering fix: complete GPU work before unmapping |
| VDPAU GL | Partially inherits GL | Has local fences/unmap | Calls nonexistent base `Flush(bool)` | Build blocker; implement structured flush and correct unmap order |
| Linux GLES software | Structured submit/identity/release | `NeedBuffer` adapter; generation stored | Legacy false flush clears generation; structured render falls back | Complete structured render and flush disposition |
| VAAPI GLES | Inherits GLES | Backend-specific `NeedBuffer`/release | Inherits incomplete GLES flush/render | Migrate after common GLES contract |
| DRM PRIME direct | Structured submit/release/render/identity | Backend ownership query and release | Legacy false flush clears physical state without disposition | Return captured per-handle synchronous completion |
| DRM PRIME GLES | Structured submit/release/identity | Backend fence/ownership hooks | Legacy false flush; structured render fallback | Complete both interfaces |
| Windows/D3D11 | Structured outer submit/render/release/identity | Wrapper retains handle generation | Legacy boolean flush clears generation; past handle generation is not consistently enforced inside old renderer | Add per-slot disposition and generation-aware current/past draw contract |
| Android MediaCodec Surface | Structured renderer handle path | Platform release modeled by renderer | No meaningful structured flush override | Renderer is closer to migrated, but decoder pictures have invalid identity; add platform callback epoch/token and flush result |
| Android MediaCodec texture | Inherits GLES migration gaps | GLES/SurfaceTexture completion conventions | Incomplete GLES flush/render | Fix generic decoder identity first, then migrate GLES terminal contract |
| VideoToolbox GL | Inherits desktop GL | GL completion path | Inherits GL disposition | Likely viable statically; must compile/run on Apple |
| VideoToolbox GLES | Inherits GLES | GLES completion path | Incomplete GLES flush/render | Migrate and test on actual platform |
| Starfish/WebOS renderer | Structured slot generation and identity storage | Platform handle-aware release | Callback pipeline not generation-qualified | Renderer-local changes are insufficient; producer callback needs playback epoch |
| Addon video codec + renderer combinations | Renderer-dependent | Renderer-dependent | Renderer-dependent | All decoded pictures currently fail identity before renderer admission |
| Dummy/test renderers | No changed test implementation | No test completion simulator | None | Add a deterministic fake renderer before further state-machine changes |

The source establishes the compatibility defaults in [`BaseRenderer.h:L103-L183`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/BaseRenderer.h#L103-L183) and the per-frame fallback error in [`BaseRenderer.cpp:L42-L58`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/BaseRenderer.cpp#L42-L58). The definite VDPAU mismatch is at [`RendererVDPAU.cpp:L103-L108`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererVDPAU.cpp#L103-L108), while the desktop GL class declares only structured flush at [`LinuxRendererGL.h:L77-L93`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h#L77-L93).

### Backend migration order

1. Make the structured methods mandatory for in-tree renderers and add a fake synchronous/asynchronous renderer used by tests.
2. Correct and lock down desktop GL and VAAPI GL as the reference asynchronous implementation.
3. Complete common GLES so software, VAAPI GLES, MediaCodec texture, VideoToolbox GLES, and DRM PRIME GLES inherit a sound baseline.
4. Implement explicit synchronous dispositions for DRM PRIME direct and Windows; validate both current and past generation at draw.
5. Repair VDPAU against the final GL contract.
6. Add platform producer epochs for MediaCodec and WebOS; test late callback after flush/reopen.
7. Compile every platform configuration in CI before removing the compatibility adapter.

## 12. libplacebo assessment

### What is implemented now

The current branch implements a Wayland + desktop OpenGL libplacebo render option, not a renderer-independent libplacebo subsystem. It:

- discovers/builds against libplacebo and exposes auto/legacy/libplacebo mode selection;
- constructs source frames from Kodi software GL textures and VAAPI-imported planes;
- derives plane count, texture format, component/sample depth, chroma dimensions, color range, primaries, transfer, and HDR metadata;
- maps supported Dolby Vision metadata into libplacebo when residual processing is not required;
- maintains persistent libplacebo context/renderer state;
- renders each slot into an RGBA16F GL target and composites that target through Kodi's shader path;
- keys target validity by render-slot generation, preventing a target from an older picture in the same numerical slot from being treated as current;
- falls back to the legacy GL render path if source/target construction or libplacebo rendering fails;
- inserts renderer completion after the complete render/fallback path, so the source buffer remains referenced until GL completion in normal desktop GL playback.

This is meaningful functionality. It is still experimental and backend-specific. It is not available on GLES, Windows, or other renderer families and should not be presented as a general VideoPlayer rendering abstraction.

### Correctness gaps

1. **Interlaced field identity.** `RenderSinglePass` chooses field-specific planes, but target validity is only `{slot,generation}`. In BOB, the second field pass can reuse the target rendered from the first field. Key the cache by `{generation, field}` or disable libplacebo for field rendering until a field-aware target exists ([`LinuxRendererGL.cpp:L1470-L1504`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L1470-L1504)).
2. **Crop/padding.** Source construction overwrites the image crop with full texture width/height rather than using each `CYuvPlane::rect` and visible picture dimensions. VAAPI padding and software crop can be exposed; chroma crop must be scaled per subsampling ([`LinuxRendererGL.cpp:L3528-L3568`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L3528-L3568), [`L3671-L3672`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L3671-L3672)).
3. **VAAPI flush lifetime.** The VAAPI subclass unmaps every import before the base flush performs GPU completion. Reverse the phases: wait/finish, then unmap, then report disposition ([`RendererVAAPIGL.cpp:L111-L120`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererVAAPIGL.cpp#L111-L120)).
4. **Fallback semantics.** The fallback retains the same source resource and normal fence ordering, which is good, but target invalidation/error policy is spread through the render function. Return a typed result (`Rendered`, `Fallback`, `Unsupported`, `Fatal`) and keep lifetime actions identical for the first three.
5. **Resource churn.** `RenderLibplaceboTarget` allocates/deletes vertex and index buffers every draw. Store persistent geometry/VAO objects. First-render GL state probing and error loops should be outside the hot path.
6. **Dead diagnostic/cache fields.** `m_sourceTextureReadThisRender` is written but not read; source texture arrays are not used to validate target reuse. Remove them or make the intended invariant real.
7. **Target colour model.** Wayland output uses broad PQ/BT.2020 versus SDR choices; it does not yet model display peak/black capabilities as a libplacebo tone-map target. Treat display-aware tone mapping as future work.

### Upstreamable shape

Do not upstream the current 38-commit spike/refactor history. First submit independent colour metadata plumbing and lifetime/handle infrastructure. Then submit a progressive desktop GL libplacebo renderer behind an explicit feature flag, with crop, fallback, reconfiguration, and fence tests. Interlaced support should be either correct in that patch or explicitly unsupported. Wayland HDR surface/compositing can be reviewed separately from the renderer algorithm.

## 13. Dolby Vision assessment

### Exact capability at current head

| Capability | Status | Evidence/qualification |
|---|---|---|
| RPU detection/extraction | Implemented on relevant HEVC/FFmpeg paths | RPU side data is copied into `VideoPicture` |
| Profile/type observation | Partially implemented | Header/mapping inspection labels MEL/FEL; branch does not implement full profile capability negotiation |
| Base-layer decode | Implemented via normal FFmpeg/platform decode | Produces the base image |
| Enhancement-layer decode/merge | **Not implemented** | Secondary UHD Blu-ray enhancement video is discarded; no FEL/MEL residual merge pipeline |
| RPU conversion | Implemented for selected bitstream-converter/platform cases | P7 RPU can be converted to P8.1 while EL is dropped where configured |
| Metadata preservation | Implemented by value through `VideoPicture` and renderer slots | Broken by incomplete per-frame reset |
| Dolby Vision reshaping | Partially implemented | libplacebo maps metadata only when `disable_residual_flag` permits single-layer processing |
| RPU-only handling | Incomplete | A frame with RPU but no `AV_FRAME_DATA_DOVI_METADATA` is marked DV, but libplacebo has no mapped metadata object for reshape |
| HDR10 fallback | Effectively implemented | Output image is processed PQ/BT.2020; base-layer/legacy fallback remains available |
| Dolby Vision output signalling | **Not implemented** | Wayland colour manager signals transfer/primaries/mastering/light, not a DV vendor output mode |

### Metadata trace

1. Bitstream/demux code recognizes RPU/EL-related NAL units and may convert RPU/drop EL for selected platform pipelines.
2. FFmpeg exposes `AV_FRAME_DATA_DOVI_RPU_BUFFER` and/or `AV_FRAME_DATA_DOVI_METADATA` on the reordered output frame.
3. `GetPictureCommon` associates packet/timeline identity with that reordered `AVFrame`, then copies RPU bytes, metadata blob, maximum PQ value, HDR type, and MEL/FEL description into `VideoPicture`.
4. `VideoPlayerVideo` carries the same picture to admission; renderer submission copies metadata into the generation-owned renderer slot.
5. `PresentationFrame` retains identity/handle; the metadata itself remains renderer-slot state associated with that handle.
6. Linux GL source construction maps `AVDOVIMetadata` into libplacebo only when `disable_residual_flag` is true.
7. libplacebo reshapes/renders the base image into a PQ/BT.2020 intermediate; Kodi composites it.
8. Wayland submits a generic HDR image description, not Dolby Vision signalling.

For modern FFmpeg progressive playback, association with the intended reordered picture is conceptually correct. The critical defect is object reuse: `VideoPicture::Reset` does not clear `hdrTypeAlt`, `strDVELType`, `hasDoviMetadata`, `doviMaxPqY`, `doviRpuData`, `doviMetadataBlob`, `pixelFormat`, or original primaries, and FFmpeg does not reset all per-frame state at the start of `GetPictureCommon`. A later frame with no DV side data can inherit an earlier frame's metadata ([`DVDVideoCodec.cpp:L27-L62`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.cpp#L27-L62), [`DVDVideoCodecFFmpeg.cpp:L1174-L1193`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp#L1174-L1193)).

### Required correction and honest readiness statement

Introduce `ResetFrameMetadata()` and invoke it before filling every `VC_PICTURE`, without accidentally releasing the buffer being populated. Default-initialize every primitive field in `VideoPicture`; separate stream-static defaults from frame-dynamic metadata. Add tests for DV→HDR10→SDR, missing side data, RPU-only output, seek/reopen, and slot reuse.

The honest feature statement is: **the branch transports Dolby Vision RPU/metadata and can use libplacebo for supported single-layer reshape into a generic HDR output; it does not decode or merge an enhancement layer and does not signal Dolby Vision at the display.** The architecture benefits DV because generation and picture identity can bind metadata to a physical resource, but current metadata hygiene prevents claiming correctness.

## 14. Flush, reconfiguration and shutdown assessment

### Flush dimensions that must stay separate

| Dimension | Current representation | Problem |
|---|---|---|
| Timeline invalidation | `TimelineNormalizer::Reset`, video flush policy | Not symmetric across every reset/stream event |
| Decoder lifetime invalidation | picture epoch | Correct concept; non-FFmpeg producer gap |
| Logical presentation retirement | `DiscardBuffer`/`ResetPresentation`, `RETIRING` | Does not cover every `SUBMITTING` path |
| Texture/buffer preservation | `saveBuffers`, `buffersPreserved` | Still an ambiguous boolean at API boundary |
| Per-slot physical preservation | `RendererFlushSlotDisposition` | Implemented only on a subset |
| GPU completion | `gpuComplete`, `gpuIdle`, GL fences/finish | Defaults do not communicate synchronous completion |
| Mapping/import destruction | texture/mapping flags | Flags are logged but not materially consumed by RenderManager |
| Renderer destruction | `DeleteRenderer` | Not sequenced after output-thread stop |
| Reconfiguration | wait idle, delete/configure | Can race submission and depends on incomplete terminal drain |

Replace `Flush(bool wait, bool saveBuffers)` with a request that names the caller's intent:

```cpp
enum class FlushCause { Seek, DecoderReset, DisplayLoss, Reconfigure, Shutdown };
enum class Preservation { None, PresentableFrames };

struct FlushRequest
{
  FlushCause cause;
  Preservation preservation;
  bool waitForGpu;
};
```

The renderer returns dispositions keyed by the handles captured before local state is changed. RenderManager alone decides logical retirement/freeing. A renderer must never zero its generation first and leave RenderManager to query that old generation afterward.

### Reconfiguration

Static colour changes are now included in picture parameter comparison, which is correct when output mode truly changes. Reconfiguration still tears down a large renderer graph and can be triggered by per-frame MaxCLL/mastering changes. Separate parameters that require resource format/output-mode reconfiguration from metadata consumed per frame; otherwise legitimate dynamic metadata can cause repeated expensive teardown.

Before deletion, stop new admission and drain/cancel every slot. Preserve the old renderer until new configuration succeeds or define a clean rollback to unconfigured state. No renderer call should race `AddVideoPicture`.

### Deterministic shutdown sequence

1. Under `m_presentlock`, set `admissionState = Stopping`; notify all buffer/recovery waits.
2. Set video output abort and enqueue/perform decoder abort so no new `VC_PICTURE` can reach admission.
3. Join the video decoder/output thread and player workers that can call RenderManager.
4. On the process/render thread, snapshot and cancel `SUBMITTING`; retire queued/current/past.
5. Poll/wait physical completion with a bounded policy. For shutdown, a renderer-specific blocking drain is acceptable outside logical locks.
6. Reconcile every old generation, clear overlays and captures, and assert all allocatable slots are `FREE` or explicitly force-destroyed after GPU idle.
7. Delete renderer and platform objects.
8. Mark state unconfigured and signal init/flush completion events.

This sequence removes the use-after-free race and makes shutdown behavior independent of which state a slot occupied.

## 15. Performance assessment

### Material risks

- `glFinish` under all three RenderManager locks is a measurable latency and contention risk. GLES performs two finishes in flush; desktop GL also uses full finishes in terminal paths.
- Per-frame `FRAMEOWNER`, `VIDEOPACKET`, `VIDEOPRESENT`, timing, and state-string logs add formatting and I/O pressure. The base structured-render fallback emits `LOGERROR` on every frame for affected GLES-derived renderers.
- `RenderLibplaceboTarget` creates and deletes VBO/IBO objects on each draw. Persistent geometry is a straightforward correction.
- Renderer calls and driver fence queries under `m_presentlock` can block decoder output and increase buffer-wait latency.
- Reconfiguring on dynamic mastering/content-light values may cause multi-frame stalls and allocation churn.
- Dynamic metadata vectors are copied from FFmpeg frame to `VideoPicture` and again into renderer state. The payloads are usually small; fix correctness first, then profile before introducing shared immutable storage.

### Low-risk/theoretical concerns

- Linear scans over at most `NUM_BUFFERS` (normally no more than eight) are cheaper and clearer than auxiliary maps; do not optimize them.
- `std::optional<PresentationFrame>` and small deque operations are not material without measurement.
- 64-bit packet/render sequences have negligible practical wrap risk; the existing skip-zero pattern is adequate where used.

### Evidence to collect

Benchmark progressive software and VAAPI at 1080p and 4K, with legacy and libplacebo renderers, measuring decode-to-submit latency, presentation-lock hold time, GPU-wait duration, dropped frames, allocations/frame, and log volume. Include pause/resume, rapid seek, metadata changes, and renderer flush. Use trace counters in debug builds rather than normal-warning logs.

## 16. Code-quality and maintainability assessment

### Positive qualities

- Scoped enums and named transition reasons/results improve auditability.
- `PresentationFrame` and `RenderFrameHandle` are small value types with useful formatting.
- Compound transition helpers localize multi-role invariants.
- Decoder provenance, timeline normalization, and recovery state are more explicit than the previous implicit behavior.
- The latest changes clear absent content-light metadata and compare static colour state more carefully.

### Technical debt to remove

- Base renderer defaults conceal incomplete migration and retain too many overloads for bare index, index+generation, and handle.
- `m_backendHandles` duplicates registry state.
- `m_showVideo` is a dead control flag: it is written/logged but not used to gate presentation.
- `LogPresentationState` is a public diagnostic-only surface.
- Validators only log; they do not assert in debug, recover in release, or validate all backend/identity facts.
- `docs/VIDEO_PIPELINE_OWNERSHIP_WIP.md` describes an earlier, simpler state chain and still labels settled/current work as WIP.
- Normal lifecycle events use `LOGWARNING`; hot paths format full state repeatedly.
- Several libplacebo fields are write-only, and persistent renderer geometry is not used.
- Public APIs still use ambiguous booleans (`wait`, `saveBuffers`) where the branch already has typed intent elsewhere.
- The branch mixes ownership architecture with PipeWire partial writes/capability restart, subtitle admission, master-clock serialization, process-info UI, skin, and GUI control fixes.

Before upstream submission, update comments to describe present invariants rather than development history, run formatting/static analysis, remove diagnostic artifacts, and split every unrelated change. Default virtual compatibility should be temporary and explicitly scheduled for deletion.

## 17. Scenario matrix

State shorthand: `F` free, `S` submitting, `Q` queued, `C` current, `P` past, `R` retiring. `E` is picture epoch, `T` timeline generation, and `G` render-slot generation.

| # | Scenario | Expected state / identity / ownership | Actual at current head | Result, confidence, correction |
|---:|---|---|---|---|
| 1 | Normal progressive software playback | `F→S→Q→C→R→F`; stable `E/T`, new picture sequence and `G`; renderer holds buffer through completion | Desktop GL follows this sequence. GLES follows it during normal release but loses structured generation at default render boundary | **Pass on GL; incomplete on GLES, high confidence.** Implement GLES structured render/flush and test software GL/GLES |
| 2 | Normal VAAPI playback | Same logical sequence; VAAPI surface/import retained until post-render fence | Normal VAAPI GL records fence and releases by exact `G` | **Pass in normal path, high confidence.** Preserve; add real VAAPI fence test |
| 3 | Interlaced playback | `Q→C`, distinct field passes over same picture; source crop retained; completion after both | libplacebo cache uses only `G`; second BOB field can reuse first target; crop becomes full texture | **Fail, proven.** Add field to cache key and use plane rectangles/chroma crop |
| 4 | Startup | Nonzero `E/T`; first eligible picture queues; `ShowVideo` gates ordinary output until sync/recovery | FFmpeg identity works, but `ShowVideo(false)` has no selection effect; non-FFmpeg pictures are rejected | **Fail cross-platform; likely early-selection defect.** Generic identity plus explicit startup intent/gate |
| 5 | Pause | Current remains `C`; only exact repeat is considered satisfied; no new resource churn | Any normal picture with same `E/T` is considered satisfied regardless sequence | **Partially works, proven over-broad.** Use `PAUSED_REPEAT` intent |
| 6 | Prolonged pause | Current resource stays owned by design; bounded queue; no reuse before completion | Current remains owned. This can retain one decoder surface indefinitely but is intentional | **Pass with resource-pressure caveat, high confidence.** Document and stress-test small decoder pools |
| 7 | Resume | Clock/player speed restored; due `Q` replaces `C`, old goes `P/R→F` | Normal sequence is present; broad paused rule stops applying | **Likely pass, high confidence.** Test ordering and AV sync |
| 8 | Repeated paused seek | Each seek advances `T` and `E`, retires old roles; each preview is distinct and exact recovery eligible | Synchronous flush does this on FFmpeg/structured GL; stale metadata and incomplete backends remain | **Improved but not generally correct.** Fix metadata and backend flush; stress repeated seeks |
| 9 | Rapid seek while preview queued | Priority invalidation wins; old `Q→R`; new `E/T`; no stale submit after reset | If a free slot exists, wait skips priority check and can submit one old picture before message processing | **Fail race, proven.** Abort/interrupt before reservation and at commit |
| 10 | Frame advance | While paused, admit exactly the next sequence, present it once, consume one step | Submitted as `NORMAL`; existing same-`E/T` current satisfies request, so no new frame is queued | **Fail, proven.** `FRAME_ADVANCE` intent/counter consumed after presentation |
| 11 | Normal seek | Advance `T/E`; old `Q/C/P→R`; stale decoder output rejected; exact recovery admitted | Works on modern FFmpeg + desktop GL; `ShowVideo` and non-GL flush gaps weaken other paths | **Conditional pass, high confidence.** Finish invalidation and backend contracts |
| 12 | Cache starvation | Cache owns pause intent; current held; video decode stops; resume restores normal admission | Clock pause is used as presentation policy; usually safe because video speed pauses, but indistinguishable from user pause/step | **Likely pass with architectural ambiguity.** Pass explicit cache/pause intent |
| 13 | Decoder flush | Advance `E`; reset presentation; replay from owned recovery boundary; old physical refs retire | `VC_FLUSHED`/`VC_REOPEN` do this; `GENERAL_RESET` advances `E` but omits reset | **Asymmetric, proven.** Centralize `BeginDecoderGeneration(cause)` and retirement |
| 14 | Renderer flush | Logical active frames reconcile against per-`G` preservation/completion | Desktop GL reports dispositions; GLES/DRM/Windows clear local `G` and default result says incomplete | **Fail on several backends, proven.** Mandatory per-slot flush result |
| 15 | Renderer reconfiguration | Stop admission; drain/cancel all states; build new renderer; rollback on failure | Waits for idle and recreates, but submission/destruction exclusion and terminal drain are incomplete | **Risk, high confidence.** Reconfigure under explicit admission stop and deterministic drain |
| 16 | Stream change | New decoder `E`, deliberate old-frame policy, new stream `T`/eligibility, no stale callback | Drains/opens and advances `E`, but does not reset presentations; `ShowVideo(false)` is ineffective | **Incomplete, high confidence.** Define retain-last-frame vs invalidate policy explicitly and implement it |
| 17 | End of stream | Drain decoder, present final frame, retire during stop after GPU completion | Final current may remain until shutdown; shutdown destroys renderer before worker join | **Unsafe terminal path.** Apply stop-drain-destroy sequence |
| 18 | Trick play | Each admitted picture has new sequence; late/drop decisions retire safely; no stale reuse | Identity/slot logic is compatible; no distinct new defect proven | **Likely pass on GL, medium confidence.** Test forward/rewind with B-frames and small pool |
| 19 | GUI-disabled video path | Headless path either synchronously drops/releases or continues polling completion before claiming availability | Wait discards then returns `AVAILABLE` without proving `F`; if `FrameMove` is absent, `R` may not be polled | **Plausible liveness defect.** Add headless drain/release path returning a real reservation |
| 20 | Renderer rejection | `S→F` only if backend acquired nothing; retry remains retry; partial ownership goes `R` | All non-accepted results roll back to `F`; caller sees false/drop. Exact accepted-handle mismatch stays `S` | **Fail policy/atomicity.** Add cancellation ownership bit and preserve typed outcome |
| 21 | Wait timeout | No state mutation; caller retries; diagnostics are bounded | Returns `TIMEOUT/OUTPUT_AGAIN`; missing free notification can add avoidable timeout/latency | **Functionally safe, latency defect.** Notify on every `→F`; test timed completion |
| 22 | Priority-message interruption | Priority message prevents any later slot/overlay/backend mutation | Checked only in no-free wait loop; free fast path bypasses it | **Fail race, proven.** Check before and after atomic reservation |
| 23 | Decoder abort | Abort wakes wait and prevents submission; reservation cancels deterministically | `bStop` checked only in no-free loop and recovery wait; fast path can submit after abort | **Fail race, proven.** Admission-stopped predicate plus RAII cancellation |
| 24 | Stale release | Exact old `G` rejected without touching new owner; control plane escalates persistent inconsistency | Renderer/registry reject stale handles, but slot remains `R` forever and only logs | **Safe but not live.** Count/escalate to controlled renderer teardown |
| 25 | Stale backend completion | Old completion cannot free a reused slot | Migrated backends compare `G`; parallel `m_backendHandles` can diverge and prevent polling | **Core safety works on migrated paths.** Remove duplicate handle array and test ABA |
| 26 | Shutdown while submitting | Stop admission; cancel/retire `S`; join submitter; destroy after completion | `UnInit/DeleteRenderer` can race submission; mismatched accepted `S` has no exit | **Fail, proven race.** Join output then cancel/drain |
| 27 | Shutdown while queued | `Q→R`, backend release, `R→F`, renderer destruction | Renderer deleted without explicit logical drain and before thread join | **Fail deterministic ownership requirement.** Unified shutdown drain |
| 28 | Shutdown while retiring | Poll/block completion, then destroy; bounded forced-idle fallback | Backend destructor behavior is relied upon; registry does not own a deterministic completion sequence | **Incomplete, high confidence.** Renderer `DrainForShutdown` outside logical locks |
| 29 | libplacebo renderer failure/fallback | Same picture/`G` falls back to legacy; source remains owned; one completion covers chosen path | Normal GL fallback keeps the source and later fence; target invalidates | **Pass in progressive GL, high confidence.** Return typed render outcome and fault-injection test |
| 30 | Dolby Vision metadata across a seek | `T/E` reject old picture; every new picture starts with empty dynamic metadata; exact metadata follows frame | Identity rejects old FFmpeg output, but reused `VideoPicture` can retain DV fields/blob when new frame lacks side data | **Fail, proven.** Complete per-frame reset and seek/profile-transition tests |

## 18. Complete findings list

### F-01 — Mandatory decoded-picture identity exists only on the FFmpeg codec path

| Required field | Assessment |
|---|---|
| Severity / confidence | **BLOCKER — proven** |
| File and symbol | [`CDVDVideoCodec::SetPictureEpoch`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h#L162-L180); FFmpeg override and `GetPictureCommon`; Android `CDVDVideoCodecAndroidMediaCodec::GetPicture`; [`CDVDVideoCodecAddon::GetPicture`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecAddon.cpp#L361-L445); direct [`CDVDVideoCodecDRMPRIME::GetPicture`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecDRMPRIME.cpp#L605-L668); [`CVideoPlayerVideo::ProcessDecoderOutput`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayerVideo.cpp#L875-L918) |
| Control-flow path | Video thread sets epoch through a base no-op; non-FFmpeg codec returns `VC_PICTURE` without assigning identity; common output code calls `IsValid()` and immediately releases/rejects the picture. |
| Violated invariant / principle | A common player invariant cannot depend on an optional codec override. Every admitted decoded picture must have a current, unique identity. |
| Concrete failure scenario | Select Android MediaCodec, direct DRM PRIME codec, or a VideoCodec addon. Every produced frame has epoch/sequence zero and is dropped before renderer configuration/admission. |
| User/developer impact | Black video on affected platforms/backends with repeated invalid-identity errors; codec switching may additionally reject stale carried state. |
| Upstream significance | Absolute cross-platform blocker. Kodi cannot accept a generic VideoPlayer change that disables supported decoder families. |
| Minimum safe correction | Implement epoch/sequence assignment in every in-tree codec and make the base method pure virtual so omissions fail compilation. |
| Preferred correction | Stamp `DecodedPictureId{epoch, sequence}` in `VideoPlayerVideo` after every successful `VC_PICTURE`; keep packet/timeline provenance codec-specific and optional. |
| Suggested implementation | Add a common `NextDecodedPictureId()` allocator owned by `VideoPlayerVideo`. On `VC_PICTURE`, first clear/stamp common identity, then merge validated decoder provenance. Reject a codec-supplied epoch that does not equal the current epoch. |
| Optional longer-term improvement | Extend addon ABI with optional packet/timeline provenance after the common player identity is stable; version the ABI rather than silently changing assumptions. |
| Regression risk | Medium: moving sequence ownership can change diagnostics/comparisons and must preserve FFmpeg reorder provenance. It does not require renderer API churn. |
| Tests required | Unit test common stamping; FFmpeg B-frame reorder; Android mock; direct DRM PRIME; addon codec; stream switch; reset/reopen; stale output after epoch advance. |

### F-02 — VDPAU calls a removed `CLinuxRendererGL::Flush(bool)` overload

| Required field | Assessment |
|---|---|
| Severity / confidence | **BLOCKER — proven** |
| File and symbol | [`CRendererVDPAU::Flush`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererVDPAU.cpp#L103-L108); [`CLinuxRendererGL` interface](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h#L77-L93) |
| Control-flow path | VDPAU's legacy `Flush(bool)` unmaps textures and calls `CLinuxRendererGL::Flush(saveBuffers)`, but the base now exposes `FlushWithDisposition(bool)` and no matching `Flush` member. |
| Violated invariant / principle | Every affected backend must compile against the new renderer contract; subclass cleanup must respect the same physical-completion order as its base. |
| Concrete failure scenario | Build Kodi on Linux with VDPAU enabled and compile `RendererVDPAU.cpp`. Member lookup cannot resolve the base call. |
| User/developer impact | Compile failure; VDPAU users cannot test or use the branch. |
| Upstream significance | Immediate CI/platform rejection and evidence that the renderer migration was not compiled across configurations. |
| Minimum safe correction | Change VDPAU to implement `RendererFlushResult FlushWithDisposition(bool)` and call the existing base method. Do not merely rename the call without checking unmap order. |
| Preferred correction | Use a protected desktop-GL flush primitive with phases: wait/finish GPU, release subclass mappings, clear base textures/state, produce per-generation dispositions. |
| Suggested implementation | Snapshot active VDPAU handle generations; call `CompleteOutstandingGpuWork()`; unmap VDPAU textures; invoke `ResetGlSlots(snapshot, saveBuffers)`; return one `SlotDisposition` per captured handle. |
| Optional longer-term improvement | Share the phased flush helper with VAAPI GL to prevent subclass-before-base ordering mistakes. |
| Regression risk | Medium: changing unmap timing can affect retained-buffer behavior; keep semantics explicit in result fields. |
| Tests required | VDPAU compile target; software-mocked flush ordering; active-frame flush; save/discard variants; shutdown with pending fence. |

### F-03 — Legacy false flush clears physical generations without a usable completion disposition

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven** |
| File and symbol | [`CBaseRenderer::FlushWithDisposition`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/BaseRenderer.h#L139-L146); [`CLinuxRendererGLES::Flush`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.cpp#L555-L575); DRM PRIME/GLES and `CWinRenderer::Flush`; [`CRenderManager::ApplyRendererFlushResult`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L3009-L3092) |
| Control-flow path | Renderer synchronously finishes/releases resources and zeros its generation, returns false through the legacy API; default result says buffers not preserved but neither `gpuIdle` nor per-slot completion is true; RenderManager moves roles to `RETIRING` and retains them; later release sees the renderer's zero/stale generation. |
| Violated invariant / principle | Physical state must not be destroyed before the logical owner receives a generation-qualified completion record. Every retired state needs a reachable terminal exit. |
| Concrete failure scenario | Renderer flush on Linux GLES, direct DRM PRIME/GLES, or Windows with active current/queued frames. Those slots remain `RETIRING`; future `TryReleaseBuffer(oldG)` returns stale or cannot prove completion. |
| User/developer impact | Permanent buffer-pool loss, output timeouts, black/frozen video after display loss, seek/reopen, or renderer flush. |
| Upstream significance | Cross-platform lifetime regression and a direct contradiction of the branch's central logical/physical separation. |
| Minimum safe correction | For synchronous flushes, capture old handles, finish GPU/backend work, and return `gpuComplete=true` for each captured generation before clearing local state. |
| Preferred correction | Make structured flush mandatory and remove boolean fallback from in-tree renderers. Renderer returns dispositions; RenderManager performs all logical transitions. |
| Suggested implementation | `FlushResult result = SnapshotSlots(); Finish(); DestroyPhysical(); for (h : snapshot) result.slots.push_back({h, false, true}); result.gpuIdle=true;` Preserve slots only when both resource and generation remain valid. |
| Optional longer-term improvement | Split display-loss, seek, reconfigure, and shutdown requests so preservation and wait policy are not a `saveBuffers` boolean. |
| Regression risk | Medium-high: backend cleanup code is platform-specific. Phase migration backend by backend with assertions comparing snapshot and result. |
| Tests required | Fake sync/async renderer flush; Linux GLES; DRM PRIME/DRM PRIME GLES; Windows; preserved and discarded modes; repeated flush; flush with `Q/C/P/R`; post-flush reuse. |

### F-04 — Shutdown destroys the renderer before threads that can submit have stopped

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven race** |
| File and symbol | [`CVideoPlayer::CloseFile`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayer.cpp#L830-L863); [`CRenderManager::UnInit`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L535-L559); `CRenderManager::AddVideoPicture` |
| Control-flow path | Close sets abort flags, calls `UnInit/DeleteRenderer` under `m_statelock`, then joins through `StopThread`. Video output submission holds `m_presentlock`/`m_datalock`, neither of which excludes `UnInit`, and dereferences `m_pRenderer`. |
| Violated invariant / principle | A resource owner must outlive all threads that can access it; destruction must be synchronized with submission and terminal callbacks. |
| Concrete failure scenario | Close playback while video thread has passed `WaitForBuffer` or is inside `SubmitVideoPicture`; process thread deletes the renderer concurrently. |
| User/developer impact | Use-after-free, crash, backend callback into destroyed state, or unreleased decoder/GPU resource. |
| Upstream significance | Memory-safety blocker for an architecture that newly moves renderer submission onto a worker-thread path. |
| Minimum safe correction | Have `UnInit` acquire `state→present→data`, mark unconfigured/stopping before deletion, and ensure `AddVideoPicture` cannot overlap. This reduces the race but may block under backend calls. |
| Preferred correction | Stop admission, notify/abort waits, join video/output threads, drain renderer ownership on process thread, then destroy renderer. |
| Suggested implementation | Add `BeginShutdown()` under present lock; `CVideoPlayer::CloseFile` calls video `AbortOutput()` and joins; then `RenderManager::DrainAndUnInit()` cancels `S`, retires roles, waits GPU outside logical locks, and deletes. |
| Optional longer-term improvement | Use a renderer lifetime token/shared guard for asynchronous platform callbacks, but do not substitute shared ownership for proper join ordering. |
| Regression risk | Medium-high: shutdown ordering interacts with graphics-context ownership and existing Kodi thread teardown. Implement in small steps and preserve process-thread destruction. |
| Tests required | Barrier-controlled fake renderer paused inside submit; close at each `F/S/Q/C/P/R` state; pending GPU completion; renderer reconfiguring; ThreadSanitizer/ASan run. |

### F-05 — Paused normal-admission semantics suppress frame advance

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven** |
| File and symbol | [`CVideoPlayer::PLAYER_FRAME_ADVANCE`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayer.cpp#L3487-L3503); [`CRenderManager::IsPausedPresentationSatisfied`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L1522-L1566); `VideoPlayerVideo::OutputPicture` |
| Control-flow path | Frame advance leaves playback clock paused and enables decoding. Output request remains `NORMAL`; any active `S/Q/C` picture with the same epoch/timeline satisfies normal paused admission without comparing sequence; add returns success without submission. |
| Violated invariant / principle | Admission must distinguish a repeated paused presentation from a request to display a genuinely new picture. Success must mean the requested semantic action occurred. |
| Concrete failure scenario | Pause with a current frame, request one frame step. The next decoded frame is treated as already satisfied; the step flag remains set and subsequent pictures may be consumed without display. |
| User/developer impact | Frame-step appears broken or skips unpredictably; overlays/timing can move without the image. |
| Upstream significance | Visible core player regression and evidence that request semantics remain encoded indirectly in clock state. |
| Minimum safe correction | For frame advance, bypass broad same-timeline satisfaction and require sequence mismatch/newness. Clear the boolean after successful add. |
| Preferred correction | Add `PresentationIntent::FrameAdvance` plus a step counter; consume one step on presentation acknowledgement, not mere decode or duplicate satisfaction. |
| Suggested implementation | `IsSatisfied`: exact key for recovery, exact current key for paused repeat, never satisfied by an older sequence for frame advance/seek preview. Return admitted handle so flip acknowledgement can decrement the counter. |
| Optional longer-term improvement | Replace process-info boolean with a player-owned frame-step queue and report completion to UI. |
| Regression risk | Low-medium: isolated to paused admission but timing/field-step expectations need specification. |
| Tests required | Single/multiple step; B-frame content; interlaced field policy; queued picture at pause; seek then step; overlay alignment; resume after step. |

### F-06 — Reused `VideoPicture` retains Dolby Vision and other per-frame metadata

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven** |
| File and symbol | [`VideoPicture` fields](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h#L37-L91); [`VideoPicture::Reset`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.cpp#L27-L62); [`CDVDVideoCodecFFmpeg::GetPictureCommon`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp#L1064-L1193) |
| Control-flow path | The same output `VideoPicture` is reused. Reset clears `hdrType` and two static-metadata booleans but not alternate HDR type, DV flags/strings/vectors/max value, pixel format, or original primaries. FFmpeg assigns DV fields only when side data exists. |
| Violated invariant / principle | Dynamic metadata must start empty for every decoded frame and remain associated with exactly that picture identity. Default construction must not leave primitives indeterminate. |
| Concrete failure scenario | A DV frame is followed by a frame/stream with absent DV side data, especially across seek or splice. Old metadata/blob survives and can trigger DV reshape/type on the new base image. |
| User/developer impact | Wrong colour/brightness, metadata applied to the wrong picture, profile misreporting, nondeterministic configuration changes. |
| Upstream significance | Invalidates the correctness claim for HDR/DV metadata transport—the feature motivating much of the branch. |
| Minimum safe correction | Clear every dynamic field and default-initialize every `VideoPicture` primitive; explicitly reset HDR/DV state at the start of `GetPictureCommon`. |
| Preferred correction | Separate `ResetFrameMetadata()` from buffer/resource reset and define stream-static defaults independently. Every codec calls it before populating `VC_PICTURE`. |
| Suggested implementation | Reset `hdrType`, `hdrTypeAlt`, `strDVELType`, `hasDoviMetadata`, `doviMaxPqY`, both vectors, display/light values/flags, pixel format, color fields, and identity/provenance as appropriate. Preserve only an intentionally held `videoBuffer`. |
| Optional longer-term improvement | Encapsulate dynamic HDR metadata in a value type with a correct default constructor and equality operation used for per-frame vs reconfigure decisions. |
| Regression risk | Low-medium: clearing state may expose codecs that incorrectly relied on stream defaults. Reapply those defaults explicitly after reset. |
| Tests required | DV→DV missing side data; DV→HDR10; DV→SDR; HDR10+ alternation; RPU-only; seek/reopen; reused output object; renderer-slot reuse. |

### F-07 — WebOS callback submission has no playback/timeline identity

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven** |
| File and symbol | [`CMediaPipelineWebOS` picture configuration and callback](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/MediaPipelineWebOS.cpp#L740-L770); frame callback [`L1644-L1659`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/MediaPipelineWebOS.cpp#L1644-L1659); `CRendererStarfish` |
| Control-flow path | Platform callback writes PTS and directly calls RenderManager admission using a persistent picture record without assigning epoch/sequence/timeline or sharing normal `WaitForBuffer`/decoder output validation. |
| Violated invariant / principle | Every asynchronous producer callback must carry a generation token for the playback/load that registered it; invalid identity must be rejected before physical acquisition. |
| Concrete failure scenario | Flush/reload WebOS pipeline while a callback from the old load is in flight. Callback submits zero/stale identity after the new playback has started. Starfish can store and compare the same all-zero identity. |
| User/developer impact | Old frame after seek/stream change, wrong PTS image, or platform-specific bypass of stale-operation protection. |
| Upstream significance | Generic control-plane guarantees cannot exclude a supported platform pipeline. |
| Minimum safe correction | Assign a nonzero WebOS playback epoch and monotonically increasing callback sequence; reject callbacks whose captured load token is not current. Validate picture identity in RenderManager admission. |
| Preferred correction | Route platform callbacks through the same `AdmissionContext`/reservation API as decoder output, with producer epoch, timeline generation, and abort token. |
| Suggested implementation | Registration captures `PipelineGeneration`; callback checks it atomically, creates `PresentationKey`, calls `WaitAndReserve`, binds overlay/picture, and cancels if flush/stopping changed generation before commit. |
| Optional longer-term improvement | Generalize platform callback lifetime token for MediaCodec/other asynchronous pipelines. |
| Regression risk | Medium: callback threading and platform PTS behavior are specialized. Keep token validation lock-free but commit synchronized. |
| Tests required | WebOS mock late callback after flush/reload/close; duplicate callback; callback during no-free wait; stream change; invalid identity rejection. |

### F-08 — Presentation invalidation is asymmetric and `ShowVideo(false)` no longer controls selection

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — high-confidence** |
| File and symbol | [`CVideoPlayerVideo` reset/flush/stream-change handlers](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayerVideo.cpp#L458-L563); `VC_FLUSHED`/`VC_REOPEN` handlers; [`CRenderManager::ShowVideo`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L294-L304); `PrepareNextRender` |
| Control-flow path | `VC_FLUSHED` and `VC_REOPEN` advance epoch and reset presentation. `GENERAL_RESET` advances epoch but only calls `ShowVideo(false)`; stream change advances epoch after opening but likewise relies on display gating. Current `PrepareNextRender` logs `m_showVideo` but does not use it as a guard. |
| Violated invariant / principle | Equivalent decoder/timeline invalidations must produce an explicit, equivalent ownership transition, or an intentional retain-last-frame policy must be enforced. A control flag must affect control flow. |
| Concrete failure scenario | General reset or stream change leaves an old current/queued presentation logically eligible for selection/display during new-stream resynchronization because the intended hide gate is dead. |
| User/developer impact | Stale pre-reset image/queued frame displayed during seek/recovery or stream transition; inconsistent behavior depending on which reset signal occurred. |
| Upstream significance | Central timeline correctness gap and dead legacy API in a branch claiming deterministic invalidation. |
| Minimum safe correction | Restore the `ShowVideo` guard in selection, allowing only explicit force/recovery intents to bypass, and call `ResetPresentation` for `GENERAL_RESET`. |
| Preferred correction | Centralize `BeginDecoderGeneration(cause, presentationPolicy)` so epoch advance, recovery, queue retirement, and display policy cannot diverge. For stream change, choose and document `RetainCurrentUntilFirstNew` or `InvalidateImmediately`. |
| Suggested implementation | `BeginDecoderGeneration` increments epoch, stops ordinary admission, applies `PresentationDisposition`, resets metadata/recovery, then re-enables with an explicit first-frame/recovery token. |
| Optional longer-term improvement | Remove `ShowVideo` atomic after all callers use typed presentation policy. |
| Regression risk | Medium: Kodi may intentionally retain the last frame during some transitions. Encode that behavior rather than applying a blanket reset. |
| Tests required | General reset, sync/non-sync flush, stream change, seek, decoder reopen, retain-last policy, first-frame recovery, paused transition. |

### F-09 — Buffer wait, overlay attachment, interruption, and submission are not one transaction

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven TOCTOU; GUI-disabled liveness aspect plausible** |
| File and symbol | [`CRenderManager::WaitForBuffer`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L1572-L1655); [`AddOverlay`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L1473-L1486); `AddVideoPicture`; [`VideoPlayerVideo::OutputPicture`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayerVideo.cpp#L1242-L1277) |
| Control-flow path | Wait observes the first free index, releases its overlay, and returns `AVAILABLE` without reserving it. Overlay processing independently finds a free slot; picture submission finds again. GUI processing or another transition can change which index is first. Abort/priority are checked only while no slot is free. GUI-disabled mode discards and returns available without proving free state. |
| Violated invariant / principle | Admission must atomically bind semantic request, slot generation, overlay batch, renderer ownership, and cancellation. Observation is not reservation. An abort/priority message must win before any backend mutation. |
| Concrete failure scenario | A lower-numbered retiring slot becomes free between wait and add: overlays attach there while picture submits to another slot. Or a priority flush arrives when a slot is already free; fast path submits one stale picture. In headless mode, all slots may be retiring but wait still reports availability. |
| User/developer impact | Missing/wrong-frame subtitles, stale post-seek submission, unexplained drop, or buffer starvation in GUI-disabled playback. |
| Upstream significance | Submission atomicity remains incomplete despite the new `SUBMITTING` state; affects required interruption and GUI-disabled scenarios. |
| Minimum safe correction | Check abort/priority before returning on every path and again under `m_presentlock` immediately before `FREE→SUBMITTING`; pass the chosen index explicitly to overlays and add. |
| Preferred correction | `WaitAndReserve` returns an RAII reservation containing the generation handle. Overlay processing and renderer submission consume the same reservation; destructor cancels. |
| Suggested implementation | Under present lock: test stop/interrupt, find free, create handle and `F→S`, release lock. Build overlay batch for that handle. Under data/renderer guard submit, then atomically `S→Q`; cancellation chooses `F` vs `R` according to backend ownership. |
| Optional longer-term improvement | Make GUI-disabled mode a first-class `DropAndRelease` consumer that polls physical completion rather than pretending availability. |
| Regression risk | Medium-high: changes call signatures and overlay timing. It simplifies rather than expands state once complete. |
| Tests required | Free-slot changes between phases; overlay/picture handle equality; priority and abort on free/no-free paths; timeout; GUI disabled with no FrameMove; reservation destructor; shutdown during overlay build. |

### F-10 — An accepted mismatched renderer handle strands the slot in `SUBMITTING`

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven** |
| File and symbol | [`CRenderManager::AddVideoPicture`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L1306-L1345); [`RetirePresentationFrame`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L2848-L2927) |
| Control-flow path | Renderer reports `ACCEPTED` with a handle other than requested. RenderManager logs and intentionally leaves the original slot `SUBMITTING`. Retirement rejects `SUBMITTING`; ordinary reset/flush selection loops do not provide controlled teardown for it. |
| Violated invariant / principle | Every transitional state needs a bounded exit. Once a backend may own a resource, cancellation must be generation-qualified and explicit. |
| Concrete failure scenario | Buggy/mis-migrated renderer returns accepted index or generation incorrectly once. One slot is permanently quarantined; repeated events can consume the entire pool. |
| User/developer impact | Progressive buffer starvation, waits/timeouts, frozen video; diagnostic says controlled teardown but no such path exists. |
| Upstream significance | State machine is non-total; the comment overstates implemented recovery. |
| Minimum safe correction | Treat mismatched acceptance as fatal renderer protocol error, stop admission, and schedule full renderer drain/recreate; include `SUBMITTING` in teardown enumeration. |
| Preferred correction | Renderer may only return `ACCEPTED` for the requested handle. Add `CancelSubmission(requestedHandle)`/ownership disposition and let RAII reservation transition to `R` when ownership might exist. |
| Suggested implementation | `SubmitResult {status, acceptedHandle, ownership}`; if handle mismatch, `admissionState=Failed`, call renderer blocking drain on process thread, reconcile all slots, never continue normal playback with quarantined `S`. |
| Optional longer-term improvement | Make renderer's accepted result omit the handle entirely—success semantically acknowledges the input handle—leaving only error status/ownership. |
| Regression risk | Low for fail-fast minimum; medium for cancellation API. A protocol violation is already exceptional. |
| Tests required | Fault-injected mismatched index/generation; accepted then queue-commit failure; shutdown/reset with `S`; repeated protocol violation; pool recovery. |

### F-11 — VAAPI GL flush unmaps imported resources before GPU completion

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — high-confidence** |
| File and symbol | [`CRendererVAAPIGL::FlushWithDisposition`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererVAAPIGL.cpp#L111-L120); [`CLinuxRendererGL::FlushWithDisposition`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L669-L708) |
| Control-flow path | VAAPI subclass unmaps every `CVaapi2Texture`/EGL import, then enters base GL flush. The base's first physical completion action is `glFinish`. Outstanding GL commands may therefore still reference an import when it is destroyed. |
| Violated invariant / principle | Imported decoder surfaces/textures must outlive all GPU reads. Subclass destruction cannot precede base completion of shared GPU work. |
| Concrete failure scenario | Flush or reconfigure immediately after rendering a VAAPI frame/libplacebo source while the GPU command queue has not completed. |
| User/developer impact | GPU/driver error, corruption, hang, or intermittent crash; behavior is timing/driver dependent. |
| Upstream significance | Physical lifetime safety issue on the branch's primary target backend. |
| Minimum safe correction | Call a GL completion primitive before `Unmap`; then perform base logical/texture reset without a second contradictory phase. |
| Preferred correction | Refactor desktop GL flush into `SnapshotHandles`, `CompleteGpuWork`, subclass `ReleaseImports`, and `ResetSlots/BuildResult` phases. |
| Suggested implementation | `auto snapshot=SnapshotActiveSlots(); FinishGpu(snapshot); for (mapped : vaapi) mapped.Unmap(); return ResetAfterCompletedFlush(snapshot, save);` Ensure dispositions use snapshot generations. |
| Optional longer-term improvement | Replace global `glFinish` with per-slot fences and bounded waits during non-shutdown flush. |
| Regression risk | Medium: EGL/VAAPI drivers vary, and save-buffer semantics may require retaining mappings. Tests must cover both preserve/discard requests. |
| Tests required | Instrumented ordering test; active VAAPI render then flush; libplacebo and legacy; preserve/discard; repeated reconfigure; driver validation on Intel/AMD where supported. |

### F-12 — libplacebo field cache and source crop do not represent the displayed image

| Required field | Assessment |
|---|---|
| Severity / confidence | **HIGH — proven** |
| File and symbol | [`CLinuxRendererGL::RenderSinglePass`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L1470-L1504); libplacebo source construction [`L3460-L3568`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L3460-L3568) and crop [`L3671-L3672`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L3671-L3672) |
| Control-flow path | Field-specific source planes are selected, but cached target validity checks only slot generation. The second BOB pass sees the same generation and draws the first target. Source `image.crop` is set to full plane texture dimensions instead of Kodi's calculated `plane.rect`/visible crop. |
| Violated invariant / principle | A cached render result must be keyed by every input dimension that changes its pixels; source frame geometry must describe visible image, not storage padding. |
| Concrete failure scenario | Interlaced BOB uses top then bottom field from one picture: bottom pass reuses top result. Padded VAAPI/software texture exposes border pixels or wrong chroma region. |
| User/developer impact | Duplicated field/judder, incorrect crop/aspect edges, possible coloured borders. |
| Upstream significance | libplacebo cannot be enabled generally while a common interlaced mode is wrong; demonstrates current integration is progressive-only. |
| Minimum safe correction | Disable libplacebo when rendering `FS_TOP/FS_BOT` and use legacy path; derive crop from existing plane rectangles. |
| Preferred correction | Cache target by `{generation, field, crop, sourceFormatState}` or render both fields separately; map luma crop and scale chroma crop according to subsampling/pixel-per-texture. |
| Suggested implementation | `TargetKey{handle.generation, field, normalizedCrop, colorStateHash}`; rebuild on key inequality. Construct `pl_frame.crop` from visible luma coordinates and keep plane dimensions as allocation extent. |
| Optional longer-term improvement | Add an explicit progressive-only capability flag until deinterlacing is moved before libplacebo or fully modeled. |
| Regression risk | Medium: coordinate conventions (normalized vs pixel) and chroma siting need careful validation. Disabling interlaced is low risk. |
| Tests required | Top/bottom BOB patterns; blend/single; odd dimensions; cropped software frames; padded VAAPI P010/NV12; chroma siting; fallback equivalence. |

### F-13 — `RETIRING→FREE` does not notify buffer waiters

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven** |
| File and symbol | [`CRenderManager::FrameMove` retirement loop](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L415-L482); [`ReleaseRetiringFrame`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L2812-L2845); `WaitForBuffer` |
| Control-flow path | GUI polls backend, receives `RELEASED`, changes slot to `FREE`, clears overlay/handle, but does not call `m_presentevent.notifyAll()`. Wait predicate has become true while video thread remains asleep until timeout or unrelated notification. |
| Violated invariant / principle | Every mutation that can satisfy a condition-variable predicate must notify waiters after the mutation. |
| Concrete failure scenario | Pool is full/retiring and video thread waits. A fence completes and FrameMove frees a slot, with no queue flip or other event afterward. |
| User/developer impact | Avoidable output latency up to the configured wait (commonly 500 ms), drops/timeouts, seek/startup stutter. |
| Upstream significance | Deterministic wait/notification bug in core playback, simple to correct. |
| Minimum safe correction | Call `m_presentevent.notifyAll()` after successful `RETIRING→FREE`. |
| Preferred correction | Centralize notifications in `CommitSlotTransition` based on whether the destination changes an admission or presentation predicate. |
| Suggested implementation | Mutate under present lock, set a local `notify` flag for `FREE`, ready/idle, and stopping transitions, then notify after coherent views are updated. |
| Optional longer-term improvement | Add transition counters to debug traces, not per-frame string dumps. |
| Regression risk | Low; may increase wakeups slightly. Pool size is small and waiters recheck predicates. |
| Tests required | Fake pending fence then release; no unrelated event; spurious wake; multiple waiters if supported; notification occurs after state/view update. |

### F-14 — Compatibility renderer defaults conceal incomplete backend migration

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven design defect with visible backend effects** |
| File and symbol | [`CBaseRenderer` structured defaults](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/BaseRenderer.h#L103-L183); [`CBaseRenderer::RenderUpdate(handle)`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/BaseRenderer.cpp#L42-L58); GLES-derived renderers |
| Control-flow path | Unmigrated/partially migrated renderer compiles via defaults: submit is reported accepted, structured render logs error and strips generations, identity query defaults false, flush has no completion. Linux GLES and derivatives do not override every structured boundary. |
| Violated invariant / principle | A safety contract must fail at compile time when missing; it cannot silently downgrade the identity/lifetime guarantee. |
| Concrete failure scenario | GLES-derived MediaCodec texture or VTB renderer receives per-frame structured render and goes through the error fallback; future/new renderer forgets identity override and queues frames that later fail current-identity validation. |
| User/developer impact | Error-log flood, generation-blind rendering, black frames or stuck completion depending on backend. |
| Upstream significance | Maintainers cannot reason which backends actually implement the claimed contract; platform regressions escape compilation. |
| Minimum safe correction | Override structured submit/render/release/flush/identity in every in-tree renderer and add debug assertions to defaults. |
| Preferred correction | Make core structured methods pure virtual; keep legacy overloads only in an explicit adapter during a time-bounded migration. |
| Suggested implementation | Define `IRendererFrameLifecycle`; make renderer factories return implementations that satisfy it. Adapter documents synchronous release/no-generation limitation and is prohibited for production backends after migration. |
| Optional longer-term improvement | Use a small backend capability descriptor for synchronous vs asynchronous completion, not virtual-method inference. |
| Regression risk | Medium: compile churn exposes all missing platforms at once, which is desirable but must be scheduled. |
| Tests required | Compile matrix for every renderer factory; fake forgotten override should fail; runtime generation/render/release contract per backend. |

### F-15 — `m_backendHandles` duplicates authority and stale release errors have no liveness policy

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven duplication; high-confidence liveness risk** |
| File and symbol | [`RenderManager.h` slot storage](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.h#L339-L352); retirement precheck and release-status switch [`RenderManager.cpp:L415-L480`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L415-L480) |
| Control-flow path | Registry presentation already stores exact handle, but a parallel array is set/cleared separately and must match before renderer poll. Divergence causes logging/continue. Renderer `STALE_HANDLE`, `INVALID_HANDLE`, or `BACKEND_ERROR` also only logs/continues indefinitely. |
| Violated invariant / principle | There should be one logical authority. Safe stale rejection must be paired with a bounded recovery/escalation policy so ownership cannot remain permanently stranded. |
| Concrete failure scenario | Flush clears backend-local generation or misses array reconciliation; retiring record is valid but `m_backendHandles` differs. Every FrameMove skips/polls stale forever. |
| User/developer impact | Pool capacity leak, persistent log spam, eventual playback freeze. |
| Upstream significance | Duplicated authority is precisely the architecture's stated target to remove; logging is not recovery. |
| Minimum safe correction | Derive the expected logical handle from `slot.presentation`; use the parallel array only as a debug assertion. After repeated backend error, stop admission and reinitialize renderer. |
| Preferred correction | Remove `m_backendHandles`. Registry owns logical handle; renderer owns its physical generation. Add explicit `ReleaseFailurePolicy` with retry budget and controlled drain. |
| Suggested implementation | Poll `(slot.presentation->handle)`; on stale/error increment per-slot failure count; one unexpected stale is fatal protocol mismatch, schedule process-thread drain, never free the slot without proven GPU idle. |
| Optional longer-term improvement | Record last transition/error in debug-only slot telemetry for postmortem without hot logs. |
| Regression risk | Low-medium: remove all array assumptions and ensure renderer identity checks remain. Escalation can cause playback restart rather than hang. |
| Tests required | Artificial array divergence before removal; stale/invalid/backend-error poll; retry then teardown; stale completion after slot reuse; no unsafe free. |

### F-16 — Renderer submission outcomes are collapsed to `bool` and ordinary drop accounting

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven** |
| File and symbol | `RendererSubmissionStatus`; [`CRenderManager::AddVideoPicture`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L1252-L1470); [`CVideoPlayerVideo::OutputPicture`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoPlayerVideo.cpp#L1272-L1277) |
| Control-flow path | Renderer has typed statuses such as retry/invalid/stale/unsupported, but RenderManager returns only false. VideoPlayerVideo counts every false as an output drop. Wait interruption/abort/timeout are distinguishable, but the later submission stage is not. |
| Violated invariant / principle | A richer result is justified when callers have different correct actions. Retry, invalid contract, unsupported resource, shutdown, and intentional drop are not equivalent. |
| Concrete failure scenario | Backend transiently returns `RETRY_LATER`; VideoPlayer records a dropped frame rather than retrying. Protocol error is treated as an ordinary drop and playback continues with potentially inconsistent state. |
| User/developer impact | Unnecessary frame drop, misleading statistics, hidden backend failure, weaker recovery. |
| Upstream significance | Existing type work does not reach the policy owner, increasing complexity without delivering semantic control. |
| Minimum safe correction | Return a small RenderManager outcome distinguishing `Accepted`, `Retry`, `Dropped`, `Aborted`, and `Fatal`; map current statuses explicitly. |
| Preferred correction | Make reservation commit return ownership-aware `AdmissionResult` that VideoPlayer can convert to `OUTPUT_NORMAL/AGAIN/DROPPED/ABORT`. |
| Suggested implementation | `AdmissionResult { AdmissionStatus status; optional<RenderFrameHandle> handle; }`; retry leaves picture eligible, fatal triggers renderer recovery, only policy drop increments drop gain. |
| Optional longer-term improvement | Add structured diagnostic reason counters instead of per-event warning strings. |
| Regression risk | Low-medium: caller control flow changes but statuses already exist. Guard against retry loops with bounded deadline. |
| Tests required | Each renderer status; retry then accept; timeout budget; unsupported format causing reconfigure/fallback; fatal protocol mismatch; drop-stat assertions. |

### F-17 — Logical locks are held across renderer, GPU, clock, and callback work

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — architectural risk; shutdown race separately proven** |
| File and symbol | `CRenderManager::FrameMove`, `Flush`, `AddVideoPicture`, `PrepareNextRender`; locks in [`RenderManager.h:L210-L224`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.h#L210-L224) |
| Control-flow path | Present/data locks remain held through renderer submit, fence poll, `glFinish`, renderer flush, clock/window queries, log state formatting, and player-port callbacks. Recovery also waits while holding present lock. |
| Violated invariant / principle | Logical-state locks should protect short state mutations, not unbounded driver/callback work; cross-component calls under locks make inversion and latency hard to reason about. |
| Concrete failure scenario | Slow GPU flush or platform callback stalls video admission and GUI state; future renderer callback re-enters a RenderManager/player path and deadlocks. No current inverse was conclusively proven. |
| User/developer impact | Stutter, long shutdown/seek latency, hard-to-reproduce deadlock as backends evolve. |
| Upstream significance | Kodi maintainers will resist a central lock whose scope spans every backend and clock/window subsystem without a documented hierarchy. |
| Minimum safe correction | Document/assert `state→present→data`; prohibit re-entry; move player callbacks and expensive formatting outside present lock. |
| Preferred correction | Snapshot generation-qualified work under present lock, call backend outside it under renderer/context synchronization, reacquire and conditionally commit if generation/state still match. |
| Suggested implementation | For release polling: collect `R` handles, unlock, poll, relock, apply only to unchanged `R` handle. For submit, reservation protects `S` while backend work is outside logical lock; cancellation validates generation. |
| Optional longer-term improvement | Add measured lock-hold histograms in debug/perf builds. |
| Regression risk | Medium-high: unlocking introduces races unless every commit is generation/state checked. Apply one path at a time with fake renderer barriers. |
| Tests required | Lock-order debug checks; reentrant fake callbacks; slow submit/fence/flush; concurrent reset/shutdown; ThreadSanitizer stress. |

### F-18 — Flush completion event can be left unsignalled when the renderer disappears

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — plausible race from proven control flow** |
| File and symbol | [`CRenderManager::Flush`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp#L562-L647) |
| Control-flow path | Non-process caller observes renderer, resets event, posts flush, and waits. If renderer is removed before process-thread handling, the handler re-enters `Flush`, hits the top-level null-renderer return, and does not set `m_flushEvent`. Event setting is inside a later `if (m_pRenderer)`. |
| Violated invariant / principle | Completion signals acknowledge the request, not the presence of a resource. Every processed or cancelled request must complete its waiter. |
| Concrete failure scenario | Flush races UnInit/reconfiguration; process thread receives the posted message after renderer deletion. |
| User/developer impact | Spurious one-second flush timeout during close/reopen/display loss; misleading error. |
| Upstream significance | Wait lifecycle must be deterministic before adding more asynchronous control messages. |
| Minimum safe correction | Set `m_flushEvent` on all process-thread exits, including no renderer. |
| Preferred correction | Give each posted flush request its own completion/future and result (`Completed`, `NoRenderer`, `Cancelled`, `Failed`) instead of a shared reusable event. |
| Suggested implementation | Scope guard on process-thread handler always signals; carry request generation so an older completion cannot satisfy a newer wait. |
| Optional longer-term improvement | Consolidate init/flush/uninit messages behind a serialized renderer-control queue. |
| Regression risk | Low for scope guard; medium for per-request token migration. |
| Tests required | Flush/no renderer; renderer removed after post; two overlapping flush requests; uninit race; event always resolves exactly once. |

### F-19 — Per-frame colour metadata can trigger heavyweight renderer reconfiguration

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — high-confidence performance/semantics risk** |
| File and symbol | `VideoPicture::IsSameParams`/metadata comparison in [`DVDVideoCodec.cpp`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.cpp); `CRenderManager::Configure` and latest colour-state reconfigure change |
| Control-flow path | Picture parameter comparison includes mastering/content-light metadata. A difference can enter renderer reconfiguration, which waits idle and destroys/rebuilds resources. Content-light/mastering data may change by scene/frame or alternate between present/absent. |
| Violated invariant / principle | Only resource-format/output-mode changes should require renderer teardown; per-frame metadata should travel with the presentation and be consumed dynamically where supported. |
| Concrete failure scenario | HDR stream alternates MaxCLL or metadata presence across frames. Each change is treated as static configuration and repeatedly reconfigures the renderer/Wayland description. |
| User/developer impact | Stutter, black flashes, buffer drain, excessive Wayland description churn. |
| Upstream significance | Latest correctness fix may trade stale state for reconfiguration instability; policy must be explicit. |
| Minimum safe correction | Separate comparison of allocation/static output parameters from per-frame metadata; only reconfigure for fields the backend proves static. |
| Preferred correction | `RendererConfigKey` for format/size/bit depth/output transfer/primaries and `FrameColorMetadata` for mastering/light/dynamic DV/HDR10+ data. Wayland output-description changes should be rate-limited/coalesced and capability-driven. |
| Suggested implementation | `NeedsReconfigure(oldConfig,newPicture)` ignores dynamic values; renderer slot stores full metadata; output controller updates static display state only on stable mode transition. |
| Optional longer-term improvement | Add policy for scene metadata vs display-description support and libplacebo target luminance. |
| Regression risk | Medium: some compositors may require metadata in immutable descriptions. Use platform capability and test actual protocol behavior. |
| Tests required | Alternating MaxCLL/mastering presence; SDR/HDR mode switch; DV/HDR10 transition; count renderer reconfigurations and Wayland description changes. |

### F-20 — Validators, diagnostics, and documentation do not enforce the claimed invariants

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven maintainability issue** |
| File and symbol | `ValidateSlotRegistry`, `ValidateCompatibilityViews`, public `LogPresentationState`, hot `FRAMEOWNER/VIDEOPACKET/VIDEOPRESENT` logging; [`VIDEO_PIPELINE_OWNERSHIP_WIP.md`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/docs/VIDEO_PIPELINE_OWNERSHIP_WIP.md) |
| Control-flow path | Validators scan and log errors but do not assert/recover, do not comprehensively verify valid active picture identity/backend generation, and run only on selected mutations. Hot playback paths format detailed strings. WIP document omits `SUBMITTING` and current/past distinctions. |
| Violated invariant / principle | Pure internal invariant violations should fail loudly in debug/tests; external/backend invalid data needs release-safe recovery. Logs and stale prose are not enforcement. |
| Concrete failure scenario | Registry/view divergence occurs; playback continues after an error log, then fails later. Normal playback floods logs, hiding actionable events and adding overhead. Maintainer follows obsolete state diagram. |
| User/developer impact | Hard diagnosis, noisy logs, performance cost, false confidence in runtime validation. |
| Upstream significance | Current instrumentation exposes exploratory history and will be rejected or demand extensive cleanup. |
| Minimum safe correction | Convert pure invariant checks to debug assertions plus unit-test helpers; retain release validation at renderer/platform boundaries; demote/remove hot logs; update docs. |
| Preferred correction | One side-effect-free `CheckInvariants(StateSnapshot)` used by tests/debug, structured component trace behind opt-in logging, and explicit controlled recovery for protocol failures. |
| Suggested implementation | Validate uniqueness, state/presentation compatibility, queue/current/past references, identity validity, generation, and renderer disposition. Return an error set in tests; `assert(empty)` in debug. |
| Optional longer-term improvement | Add a compact ring buffer of state transitions dumped only after a fatal invariant failure. |
| Regression risk | Low; assertions may expose real latent defects, which is desired before upstream. |
| Tests required | Deliberately corrupt each invariant in test fixture; verify debug failure/error set; log-volume benchmark; documentation checked against enum/edges. |

### F-21 — libplacebo and diagnostic hot paths perform avoidable per-frame work

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven operations; impact needs measurement** |
| File and symbol | [`CLinuxRendererGL::RenderLibplaceboTarget`](https://github.com/mckida/kodi-wayland-hdr/blob/6164e4fc9e202bf0da7f55b454b055cca0c4d58a/xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGL.cpp#L2001-L2110); per-frame logs and GL state/error probes; metadata vector copies |
| Control-flow path | Each libplacebo target composite allocates and deletes vertex/index buffers; render paths repeatedly query/restore GL state and format trace messages; metadata vectors are copied through several records. |
| Violated invariant / principle | Persistent renderer state should own persistent geometry; production hot paths should not perform diagnostic allocation/I/O without opt-in. |
| Concrete failure scenario | 4K60 HDR/DV playback with libplacebo and debug logging: driver object churn and formatting increase CPU/driver overhead and frame-time variance. |
| User/developer impact | Potential dropped frames/stutter and excessive logs, particularly on slower CPUs/drivers. |
| Upstream significance | Performance evidence will be required for a large render-path change; easy churn should be removed first. |
| Minimum safe correction | Persist composite VBO/IBO/VAO and demote per-frame diagnostics to opt-in component trace. |
| Preferred correction | Small GL state-guard abstraction, initialization-time geometry, fault-only error checks in release, and measured metadata ownership optimization only if material. |
| Suggested implementation | Create geometry in renderer initialization, delete in uninit/context loss; preallocate trace-free target draw; benchmark before converting metadata vectors to shared immutable objects. |
| Optional longer-term improvement | Replace global finishes with per-slot waits and expose GPU timing counters. |
| Regression risk | Low for persistent geometry/log cleanup; medium for GL state abstraction. |
| Tests required | GL context loss/recreate; no object leak; output pixel equivalence; CPU/allocation/frame benchmark; 4K60 legacy vs libplacebo. |

### F-22 — The branch adds no tests or CI evidence for a 100-file control-plane migration

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven evidence gap** |
| File and symbol | Cumulative branch diff: 100 files, +7,546/-586, zero test-path changes; no HEAD status checks or PR workflow runs found |
| Control-flow path | State/identity/backend behavior is changed across all platforms without a fake renderer, deterministic transition tests, backend compile matrix, or attached runtime evidence. The VDPAU compile error and decoder identity omission are failures such coverage should catch. |
| Violated invariant / principle | Cross-platform lifecycle architecture must be specified and regression-tested independently of timing and hardware. |
| Concrete failure scenario | A backend compiles through compatibility defaults or fails compilation; only the author's VAAPI GL path is exercised; regressions reach review late. |
| User/developer impact | High regression probability and slow debugging; maintainers cannot distinguish design issue from platform implementation omission. |
| Upstream significance | Tests and platform builds are prerequisites for staged upstream review, not post-merge polish. |
| Minimum safe correction | Add state/identity unit tests and compile every affected renderer configuration before further feature work. |
| Preferred correction | Deterministic fake renderer supporting accept/retry/reject, sync/async completion, stale generation, flush disposition, and barriers; scenario tests drive RenderManager without GPU hardware. |
| Suggested implementation | Table-driven transition tests for every legal/illegal edge; death/assert tests for invariants; integration fixtures for VideoPlayerVideo intents; CI matrix for Linux GL/GLES/VAAPI/VDPAU/DRM, Windows, Android, Apple/WebOS compile targets where available. |
| Optional longer-term improvement | Hardware smoke suite and trace replay of seek/pause/shutdown races. |
| Regression risk | Low; testability refactors should be kept independent of behavior. |
| Tests required | This finding is the required suite itself; section 19 enumerates priority coverage. |

### F-23 — FFmpeg versions without opaque-frame propagation cannot provide the promised provenance

| Required field | Assessment |
|---|---|
| Severity / confidence | **LOW — proven compatibility limitation** |
| File and symbol | `CDVDVideoCodecFFmpeg::AddData`/`GetPictureCommon` preprocessor paths around `LIBAVCODEC_VERSION_MAJOR >= 60` |
| Control-flow path | Modern builds attach/copy opaque packet identity through reorder. Older builds cannot recover packet/timeline identity and fall back to current epoch with zero timeline/packet sequence at output. |
| Violated invariant / principle | A supported compatibility path should document which identity guarantees it cannot meet; zero semantics must not masquerade as a fully qualified timeline. |
| Concrete failure scenario | Build with older libavcodec and decode reordered frames across a seek/correction. Output lacks packet timeline generation. |
| User/developer impact | Weaker stale/provenance diagnostics and possible admission ambiguity if such builds are supported. |
| Upstream significance | Likely small if Kodi's minimum bundled/system FFmpeg is already >=60, but the code should not imply universal support. |
| Minimum safe correction | Confirm minimum FFmpeg policy; if >=60, remove fallback and compile-time ambiguity. If older is supported, explicitly mark provenance unavailable and rely on common player epoch/sequence. |
| Preferred correction | Keep common picture identity indeppgrep -af kodi-waylandendent of opaque propagation; make optional `PacketProvenance` nullable rather than encoding absence as zero fields in a valid identity. |
| Suggested implementation | `optional<PacketProvenance>` populated only when recovered; presentation eligibility gets timeline from a defined player boundary or is conservatively invalidated on reset. |
| Optional longer-term improvement | Backport an alternate reorder association only if a supported platform actually requires it; do not build a second mapping speculatively. |
| Regression risk | Low after confirming dependency policy. |
| Tests required | Compile both version branches if retained; B-frame reorder; absence semantics; seek invalidation with no provenance. |

### F-24 — The 160-commit branch history is not an upstream-reviewable patch series

| Required field | Assessment |
|---|---|
| Severity / confidence | **MEDIUM — proven upstream-quality issue** |
| File and symbol | Entire branch history `bd71b628…6164e4fc`; WIP/spike/diagnostic and unrelated subsystem commits |
| Control-flow path | Foundational changes are repeatedly corrected by later commits; diagnostics and temporary APIs are interleaved; unrelated audio, subtitle, clock, UI, PipeWire, GUI, and process-info work shares the branch. Individual intermediate commits are not a meaningful review or likely build sequence. |
| Violated invariant / principle | Upstream commits should be independently reviewable, tested, bisectable, and limited to one behavioral purpose with dependencies in order. |
| Concrete failure scenario | Maintainer reviews early identity/ownership commit that is invalidated dozens of commits later, or bisects into a known broken intermediate backend migration. |
| User/developer impact | Review fatigue, hidden regressions, poor bisection and backporting. |
| Upstream significance | Even after code correctness, the current history should not be submitted. |
| Minimum safe correction | Squash fixups/diagnostics into their owning changes and remove unrelated commits from the ownership/libplacebo series. |
| Preferred correction | Rebuild from upstream base as the dependency-ordered series in section 20, with tests in each behavior-changing commit. |
| Suggested implementation | Create a clean integration branch; cherry-pick/reimplement final-source units, compile/test each commit, and compare final tree intentionally rather than mechanically preserving every line. |
| Optional longer-term improvement | Submit unrelated PipeWire/clock/subtitle/UI fixes as their own PRs with issue rationale. |
| Regression risk | Medium: history reconstruction can accidentally omit a hidden dependency. Use range-diff and full scenario tests against current head. |
| Tests required | Every proposed commit builds relevant targets; final tree behavioral comparison; range-diff review; bisect smoke test. |

## 19. Recommended corrections

### Immediate correctness work

Execute in this order; do not extend libplacebo or DV feature scope until these are green.

1. **Restore cross-platform decode output.** Move epoch/sequence assignment to the common `VC_PICTURE` boundary, retain FFmpeg packet/timeline provenance, and reject invalid identity at RenderManager as a second safety check. This closes F-01 and provides tokens for WebOS/platform work.
2. **Fix `VideoPicture` initialization/reset.** Clear every dynamic HDR/DV field at every picture production boundary (F-06).
3. **Repair VDPAU compile and establish a backend build matrix** (F-02, F-22).
4. **Make flush dispositions correct on every backend currently clearing its generation.** GLES, DRM PRIME, Windows, and VDPAU must snapshot handles and report physical completion (F-03).
5. **Correct shutdown order.** Stop admission and join output threads before renderer destruction; drain every state (F-04).
6. **Add frame-advance intent** so a new sequence cannot be suppressed as a paused repeat (F-05).
7. **Fix VAAPI flush order** and temporarily disable libplacebo for interlaced output until field/crop correctness is implemented (F-11/F-12).
8. **Restore explicit invalidation behavior.** Centralize decoder-generation changes and make startup/reset/stream-change last-frame policy explicit (F-08).

Exit criterion: all affected platform configurations compile; deterministic tests cover each blocker/high finding; no slot remains `SUBMITTING` or `RETIRING` after bounded fake-backend completion; ASan/TSan shutdown stress is clean.

### Architectural completion

1. Replace observe-then-add with `WaitAndReserve`; attach overlays and picture to the same handle; check priority/abort at reservation and commit (F-09).
2. Add an ownership-aware cancellation result and total exit for `SUBMITTING` (F-10).
3. Propagate typed admission outcomes to `VideoPlayerVideo` (F-16).
4. Remove `m_backendHandles`; registry handle is the logical authority and renderer generation is the physical authority (F-15).
5. Make terminal release/flush structured and mandatory; add bounded protocol-error escalation.
6. Pass `AdmissionContext` from VideoPlayer rather than querying DVDClock pause inside RenderManager.
7. Centralize notification policy and signal every admission predicate change (F-13/F-18).
8. Shorten logical lock scope using handle snapshots and conditional commits; document/assert lock hierarchy (F-17).

Exit criterion: state machine tests cover every legal/illegal edge, cancellation/failure edge, stale generation, and notification; every transitional state has a normal or controlled teardown exit.

### Backend migration

1. Treat desktop GL as the reference asynchronous implementation after VAAPI/flush corrections.
2. Complete common GLES structured render and per-slot flush; inherit the fix into software GLES, VAAPI GLES, DRM PRIME GLES, MediaCodec texture, and VTB GLES.
3. Implement direct DRM PRIME and Windows synchronous dispositions and validate both current/past handles at draw.
4. Repair VDPAU with the phased GL flush helper.
5. Add playback/load generations to WebOS and other callback-based platform pipelines.
6. Verify VideoToolbox GL/GLES, MediaCodec Surface/texture, Starfish, addons, and dummy/test renderers through compile and targeted runtime tests.

Exit criterion: no production renderer reaches a base compatibility default; generation is carried at submit, render, capture, identity query, release, flush, reconfigure, and shutdown.

### Upstream cleanup

1. Split PipeWire, audio timing, subtitle admission, master-clock, process-info, GUI controls, skin, and unrelated GUILib work into independent branches/PRs.
2. Remove WIP/spike history, public diagnostic-only APIs, dead flags/fields, and hot normal-warning logs.
3. Separate `RendererConfigKey` from per-frame colour metadata to avoid teardown churn (F-19).
4. Update ownership documentation from generated/tested transition tables.
5. Rebuild the history from upstream base; do not submit the existing 160 commits (F-24).

### Tests and validation

Minimum automated suite:

- table-driven slot transitions and compound current/past replacement;
- fake renderer with synchronous/asynchronous completion, submit rejection/retry/partial ownership, stale handle, and flush disposition;
- decoder identity for FFmpeg reorder, Android, DRM PRIME, addons, WebOS callback generation, reset/reopen/stream change;
- pause/repeat, frame advance, cache pause, normal/paused/rapid seek, recovery exactness;
- interruption/abort before wait, during wait, after reservation, during submit, and at commit;
- flush/reconfigure/shutdown from `F/S/Q/C/P/R` and pending GPU completion;
- per-frame HDR/DV metadata transitions and seek/reuse;
- libplacebo progressive crop, odd/padded planes, failure fallback, and interlaced field patterns;
- condition-variable notification and no-renderer control-message completion;
- compile matrix and hardware smoke tests for Linux GL/GLES/VAAPI/VDPAU/DRM, Windows, Android, Apple, and WebOS where infrastructure permits;
- ASan, UBSan, TSan where supported, plus lock-hold and 4K60 performance measurements.

## 20. Proposed patch series

This is a clean sequence to reconstruct from upstream. Unrelated fixes should not be prerequisites. Tests belong in the commit that introduces the behavior unless a small fixture-only commit is explicitly identified.

| # | Proposed commit title | Purpose / files or subsystem | Dependencies | Behavioral change | Tests | Why independently reviewable |
|---:|---|---|---|---|---|---|
| 1 | `VideoPlayer: fully initialise per-frame video metadata` | `VideoPicture`, codec output reset; fix HDR/DV leakage | None | Every produced picture starts with deterministic empty dynamic metadata | Metadata reset/copy/profile-transition unit tests | Small correctness fix useful without ownership architecture |
| 2 | `VideoPlayer: assign decoded-picture identity at common output` | `VideoPlayerVideo`, `VideoFrameIdentity`, codec interface | 1 | All decoder families receive nonzero epoch/sequence; stale old-epoch output rejected | Fake FFmpeg/platform/addon outputs, reset/reopen | Establishes one invariant without touching renderers |
| 3 | `VideoPlayer: carry optional packet and timeline provenance through FFmpeg` | demux packet, timeline normalizer, FFmpeg opaque ref | 2 | B-frame output retains source packet/timeline; provenance absence is explicit | Reorder, correction, seek, FFmpeg-version policy | Optional provenance can be reviewed separately from identity |
| 4 | `VideoPlayer: centralise decoder-generation invalidation` | `VideoPlayer`, `VideoPlayerVideo`, recovery/stream change | 2–3 | Reset/flush/reopen/stream change use explicit epoch and presentation policy | Event-equivalence matrix; retain/invalidate last frame | Removes asymmetric control behavior before renderer changes |
| 5 | `VideoRenderers: add generation-qualified render frame handles` | handle value type and renderer-facing signatures | 2 | Numerical slots acquire ABA-resistant generations; no state machine yet | Handle validity/wrap/stale comparison; compile adapters | Mechanical semantic foundation with narrow scope |
| 6 | `RenderManager: introduce authoritative slot registry` | `RenderManager` records, enum, legal edges, invariant fixture | 5 | Allocation and single-slot mutation derive from one registry | Every legal/illegal edge; reserved slot; uniqueness | State representation is reviewable before submission policy |
| 7 | `RenderManager: make presentation-role replacement atomic` | queue/current/past compound helpers | 6 | Multi-slot changes validate before commit; views remain non-owning | Current/past/late-skip cases and rollback | One invariant class and no backend completion yet |
| 8 | `RenderManager: reserve and submit pictures transactionally` | `WaitAndReserve`, overlay binding, admission results | 6–7 | `F→S→Q`, interruption and overlay use one handle; rejection/commit failure deterministic | Race barriers, retry/reject, overlay equality, GUI-disabled | Solves admission atomicity as a contained feature |
| 9 | `VideoPlayer: express paused repeat, frame advance and recovery intent` | `AdmissionContext`, VideoPlayer/VideoPlayerVideo policy | 8 | Request semantics replace clock-derived broad boolean behavior | Pause/step/recovery/seek-preview/cache matrix | Playback policy separated from backend lifetime |
| 10 | `VideoRenderers: add terminal release and structured flush contract` | base renderer contract, fake renderer, RenderManager retirement | 8 | Logical `R` waits for generation-qualified physical completion; typed flush | Sync/async fake, stale/error, all active states, notifications | Contract can be reviewed with fake backend before platform code |
| 11 | `VideoRenderers/GL: implement generation-aware completion` | Linux desktop GL, capture/render/release, fences | 10 | GL resources remain held until post-render fence; structured flush | Software GL progressive, fallback, fence pending/release | Reference asynchronous backend is isolated |
| 12 | `VideoRenderers/VAAPI,VDPAU: complete GL lifetime integration` | VAAPI GL and VDPAU mapping/fence/flush | 11 | GPU completes before imports unmap; VDPAU builds | Compile, active flush, mapping-order instrumentation | Hardware-import specifics are reviewed together after GL contract |
| 13 | `VideoRenderers/GLES,DRMPRIME: implement lifecycle contract` | common GLES and DRM direct/GLES | 10 | Structured render/release/flush; synchronous dispositions where applicable | Compile and backend fixtures; post-flush reuse | Shared GLES migration prevents repeated partial adapters |
| 14 | `VideoRenderers: migrate Windows, Android, Apple and WebOS` | Win/D3D, MediaCodec, VTB, Starfish/WebOS | 10, 13 where GLES-derived | Full generation/flush/callback epoch support across platforms | Platform compile matrix, late callback, sync/async completion | Platform changes can be reviewed by maintainers after stable contract |
| 15 | `VideoPlayer: drain presentation ownership before renderer destruction` | close, reconfigure, RenderManager control queue | 10–14 | Stop/join/drain/destroy ordering; no submitting/retiring leak | Shutdown/reconfigure from every state, ASan/TSan | Terminal lifecycle reviewed after all backends can drain |
| 16 | `VideoRenderers/GL: add progressive libplacebo rendering` | libplacebo utils, GL source/target, crop, fallback, persistent geometry | 11–12, 15 | Opt-in progressive GL render with identical lifetime/fallback contract | Software/VAAPI plane formats, crop, failure, context loss, perf | Feature is downstream of, not interleaved with, ownership foundation |
| 17 | `VideoPlayer: map supported Dolby Vision metadata for libplacebo` | bitstream/FFmpeg metadata and libplacebo mapping | 1, 3, 16 | Supported single-layer metadata reshape; explicit unsupported EL/residual paths | P5/P8.1, RPU-only, P7 fallback, seek/profile transitions | DV claims and limitations reviewable separately from renderer core |
| 18 | `Wayland: signal HDR output and composite Kodi GUI correctly` | colour manager, EGL surface/context, GUI shader | 16–17 only where metadata consumed | PQ/BT.2020 HDR output description and GUI composition; no DV signalling claim | Compositor readiness, focus/menu/OSD, SDR/HDR switch | Window-system protocol work stays separate from VideoPlayer state |
| 19 | `VideoPlayer: add ownership diagnostics and maintainer documentation` | debug-only invariant checker, component trace, final docs | 4–18 | No normal playback behavior; removes temporary warnings/public log hooks | Invariant fault fixtures; log-volume check | Cleanup accurately documents the final tested model |

PipeWire partial-write/restart, subtitle admission, master-clock serialization, process-info, skin, and GUILib changes should each be separate series with their own rationale and tests. They are not commits 20+ in this architecture series.

## 21. What should be retained, simplified or removed

| Category | Component | Decision and reason |
|---|---|---|
| Retain | Authoritative per-slot registry and legal transition table | This is the clearest improvement and makes ownership auditable. Add total exits/tests. |
| Retain | Generation-qualified `RenderFrameHandle` | Necessary for stale release/completion and slot ABA safety. Make it mandatory at all backend boundaries. |
| Retain | Logical `RETIRING` distinct from physical completion | Correct central principle; finish the backend contract rather than reverting to immediate free. |
| Retain | FFmpeg opaque packet/timeline provenance | Correctly survives decode reordering on supported FFmpeg. Treat it as optional provenance, not common identity. |
| Retain | Timeline normalizer and source timestamps | Provides one owner for correction and a real invalidation generation. Clarify zero/absence. |
| Retain | Commit recovery clock/timing after renderer/sink admission | Prevents timing state from claiming work the backend rejected. |
| Retain with correction | `PresentationFrame` and current/past generation handles | Good value representation; keep metadata association and remove competing handle array. |
| Retain with correction | Structured flush result | Right idea; make it required, handle-keyed, and populated by every backend. Replace boolean request. |
| Retain with correction | Desktop GL/VAAPI fences | Good normal-path physical completion; fix subclass flush ordering and lock scope. |
| Retain with correction | Progressive libplacebo target per slot generation | Safe basis for progressive frames; add field/crop/color key, persistent geometry, and explicit capability. |
| Retain with correction | Dolby Vision metadata transport | Useful and identity-friendly after complete reset; describe supported single-layer processing honestly. |
| Simplify | `VideoPictureIdentity` | Use intrinsic `{epoch,sequence}` plus separate timeline eligibility; packet sequence remains diagnostics. |
| Simplify | Renderer overload family | One structured submit/render/release/flush API per operation; temporary legacy adapter only. |
| Simplify | Diagnostics | Opt-in component trace and debug assertions; no public logging API or hot normal warnings. |
| Replace | `WaitForBuffer` + independent AddOverlay/AddVideoPicture | Replace with RAII `WaitAndReserve` transaction. |
| Replace | Broad paused same-timeline satisfaction | Explicit `PausedRepeat`, `FrameAdvance`, `RecoveryExact`, `SeekPreview` intent. |
| Replace | `Flush(wait, saveBuffers)` | Typed cause/preservation/wait request and per-handle disposition. |
| Replace | Shutdown `UnInit` before `StopThread` | Stop admission, join producers, drain physical ownership, then delete. |
| Remove | `m_backendHandles` | Duplicates registry handle and creates divergence. Renderer-local generation is sufficient physical authority. |
| Remove | Dead `m_showVideo` implementation in its present form | Restore semantics temporarily, then replace with explicit first-frame/presentation policy. |
| Remove | WIP/spike docs, unused libplacebo fields, per-frame temporary logs | They encode development history or add hot-path noise. |
| Remove | Existing 160-commit submission history | Reconstruct final behavior as reviewable patches. Preserve branch only as development reference. |
| Defer | Enhancement-layer/FEL decode and merge | Distinct decoding project; do not imply current ownership work implements it. |
| Defer | Dolby Vision display signalling | Requires platform/vendor protocol and capability negotiation beyond generic HDR Wayland signalling. |
| Defer | General libplacebo abstraction across all renderers | First prove a correct progressive desktop GL implementation; avoid speculative cross-platform framework. |
| Defer | Metadata-copy micro-optimization | Payload copying is secondary to correctness; profile before shared-storage complexity. |

## 22. Upstream maintainer concerns

### “This is too much generic VideoPlayer complexity for a Wayland/libplacebo experiment.”

That objection is reasonable against the current 100-file/160-commit branch. The answer is not that all complexity is inherently necessary. Generation-qualified slot lifetime and logical retirement solve generic asynchronous backend problems; they should be submitted and tested independently of Wayland/libplacebo. Wayland HDR and libplacebo should be downstream consumers. If the generic series cannot demonstrate platform-neutral tests and backend benefits, it should not be upstreamed merely to support one renderer.

### “Why are there epoch, sequence, timeline generation, packet sequence, and render generation?”

The current tuple is harder to explain than needed. The technically honest answer is that they address three distinct domains: decoded object identity `{epoch,sequence}`, timeline eligibility, and physical slot lifetime `{index,generation}`. Packet sequence is provenance only. The upstream proposal should name and separate those domains, not ask every operation to compare a five-field identity.

### “Does explicit state actually improve correctness, or just move old containers into an enum?”

It improves correctness where the registry is authoritative, compound transitions validate before commit, and `RETIRING→FREE` waits for physical completion. The current branch undermines that answer with `m_backendHandles`, incomplete backend dispositions, non-total `SUBMITTING`, and log-only validation. Those must be corrected before claiming the architecture is complete.

### “How can this be safe on platforms the author does not run?”

At present, it cannot be established: the branch contains a VDPAU compile error and disables non-FFmpeg decoder paths. The required answer is a pure-logic fake renderer, platform compile matrix, and named maintainers/testers for Windows, Android, Apple, WebOS, DRM, and VDPAU. Compatibility defaults are not evidence.
~/kodi-wayland-hdr-build/kodi-wayland -p 2>&1 | tee ~/kodi-start.log
### “Why is renderer submission under RenderManager locks and shutdown reordered from established Kodi behavior?”

There is no satisfactory defense for the current shutdown race. Submission needs a reservation token so backend work can occur without holding the entire logical lock, and producer threads must be joined before renderer destruction. The proposed phased correction preserves process-thread GL ownership while restoring a standard stop-before-destroy lifetime.

### “Is Dolby Vision support being overstated?”

It must not be. The implemented feature is metadata/RPU transport and supported single-layer libplacebo reshape into generic PQ/BT.2020 HDR. There is no enhancement-layer decode/merge and no Dolby Vision output signalling. Current per-frame reset is also defective. Feature naming and release notes must reflect that.

### “Why should libplacebo be upstreamed before interlaced and crop behavior is correct?”

It should not be generally enabled before those defects are fixed. A progressive-only experimental option could be reviewed after the ownership foundation, with explicit fallback and crop tests. Interlaced input must either use a correct field-aware implementation or an explicit legacy fallback.

### “Can the current history be reviewed or bisected?”

No. The final design can be reconstructed into independently building commits, but the existing history records exploration. Range-diff and final-tree/scenario comparison can preserve behavior while replacing that history.

### “Where is the performance evidence?”

It is currently missing. Before formal review, provide lock-hold, GPU-wait, allocation, dropped-frame, and 4K60 CPU/GPU measurements for legacy versus libplacebo and before/after control-plane changes. Remove obvious per-frame object/log churn first.

## 23. Final recommendation

1. **Is the architecture viable?** Yes. The slot registry, generation handles, explicit retirement, and decoder/timeline identity direction form a viable architecture after focused repair. The current implementation is not viable as a cross-platform submission.
2. **Is it more deterministic than upstream Kodi?** On the migrated modern-FFmpeg + desktop GL/VAAPI normal path, yes: identity, transition legality, and physical completion are materially more explicit. Across the whole branch, no—the missing decoder identity, flush defaults, dead invalidation gate, and shutdown race make several platforms less deterministic or non-functional.
3. **Is the complexity justified?** The core three-domain model—decoded identity, timeline eligibility, render-slot lifetime—is justified. Duplicate authority, compatibility overloads, diagnostic APIs, indirect clock-derived intent, and the exploratory history are not.
4. **Do libplacebo and Dolby Vision materially benefit?** Yes. A generation-owned renderer slot can keep source textures and exact metadata alive through GPU completion and reject stale reuse. That benefit is real for progressive supported paths. It does not establish enhancement-layer decode, display DV signalling, or correct interlaced processing.
5. **What must happen next?** Fix F-01 through F-12, add the fake renderer/state/identity suite, complete backend compile and flush migration, then correct admission/shutdown/lock scope. Freeze new feature work until the immediate correctness exit criteria pass.
6. **What should be submitted first?** Start with the small, platform-neutral `VideoPicture` metadata reset and decoder-independent decoded-picture identity with tests. Follow with optional FFmpeg provenance and centralized invalidation. Submit render-slot infrastructure only after the fake lifecycle tests exist. Wayland/libplacebo/DV changes come later.
7. **What evidence is still missing?** Full multi-platform builds, hardware/runtime results, deterministic race tests, sanitizer runs, per-backend completion/flush evidence, 30-scenario execution traces, metadata/profile test vectors, compositor tests, and performance measurements.

**Maintainer decision:** do not open a formal upstream PR from the current branch. Preserve it as a development reference, repair the proven defects in place to validate the design, then reconstruct and submit the staged series above. The project has earned continuation, but not yet upstream review.
