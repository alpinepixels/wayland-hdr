# Stage 4 — Presentation Execution Ownership Model

Status: **design and execution-path audit only**. No source implementation is
authorized by this document. It preserves the completed O-01 slot lifecycle,
`RenderFrameHandle`, `VideoPictureIdentity`, `RETIRING`, and stale-generation
rejection as the authoritative ownership model.

## Decision

Stage 4 does not create a renderer lifecycle or replace RenderManager slot
ownership. It introduces one immutable **PresentationTransaction** at the
existing renderer admission boundary and makes it the only authority permitted
to cross from prepared work into native libplacebo execution. The transaction
binds one `VideoPictureIdentity` and one `RenderFrameHandle` to the exact
colour/metadata contract, resource lifetime, presentation authorization, and
completion obligations for that execution.

The implementation must reuse the already-present `QualifiedVideoExecution`,
`PresentationResourceSet`, `RendererWorkIdentity`, completion provider, and
RenderManager authorization validation. It must not introduce a global HDR or
Dolby Vision state, a second slot registry, or a slot-index-only path.

## Scope and non-goals

In scope:

- the bridge from prepared libplacebo work to authorized native execution;
- immutable per-frame colour/HDR/Dolby Vision facts and output contract at that
  bridge;
- exact completion evidence and qualified renderer-resource release;
- seek, reset, renderer-replacement, and output-contract invalidation.

Out of scope:

- changing the O-01 RenderManager state machine or reservation model;
- changing policy selection in `VideoColorPolicy`;
- BL/EL pairing, FEL reconstruction, renderer dual-resource staging, or Dolby
  Vision display signalling;
- a renderer rewrite or a generic replacement for libplacebo.

## Existing ownership domains

These domains remain separate and are compared only where an explicit boundary
requires them:

| Domain | Existing authority | Meaning |
|---|---|---|
| Decoded frame | `VideoPictureIdentity` | Immutable decoded-picture provenance and timeline eligibility. |
| Presentation slot | `RenderFrameHandle` | RenderManager slot index plus ABA-protecting generation. |
| Renderer-local resource | `RendererSlotHandle` and `PresentationResourceLease` | Imported-resource lifetime; not a decoded identity. |
| GPU work | `RendererWorkIdentity` | One issued physical render operation, including its work generation and field realization. |
| Native context | `GraphicsExecutionContextIdentity` / execution domain | Exact backend/context lifetime. |
| Output environment | Existing renderer, display, settings, and output-image-description generations | Output policy and Wayland qualification, not frame or resource ownership. |

PTS remains scheduling information. It is never a transaction key, metadata
key, resource key, or completion key.

## Audited current execution path

The current source already has much of the required material:

```text
VideoPicture + VideoPictureIdentity
  -> RenderManager reservation / PresentationFrame
  -> QualifiedVideoExecution (source + processing + desired output + generations)
  -> CRendererLibplacebo::SubmitVideoPicture
  -> CLibplaceboRendererSlots::ReserveCurrentExecution + StageSubmission
  -> imported resource bundle + retained qualified execution
  -> CLibplaceboRenderWorkCoordinator::Reserve
  -> CLibplaceboRenderExecutor::ExecutePrimary
  -> completion-provider reservation / attach-after-issue
  -> CLibplaceboPresentationCoordinator / OpenGL presenter
  -> completion polling and RendererSlots retirement
  -> CRendererLibplacebo::TryReleaseBuffer
  -> RenderManager RETIRING -> FREE
```

The relevant local boundaries are:

- `CRendererLibplacebo::SubmitVideoPicture()` validates the supplied picture,
  `RenderFrameHandle`, and `QualifiedVideoExecution`, reserves a renderer-local
  slot, and retains a `VideoPicture::CopyRef` only for import/staging.
- `CLibplaceboRendererSlots::StageSubmission()` retains exact qualified
  execution independently from the temporary decoder-picture reference.
- `CLibplaceboRenderExecutor::ExecutePrimary()` validates exact source,
  primary lease, execution context, target, field realization, then reserves
  work and completion evidence before issuing libplacebo work.
- `CLibplaceboCompletionCoordinator` reconciles only exact completion tokens
  against renderer slot and target work records.
- `CRendererLibplacebo::RetireFrame()` and `TryReleaseBuffer()` preserve the
  existing logical-retire / physical-release distinction.

## Missing execution transition

The current chain does not yet have one immutable object that proves all facts
from scheduler authorization through native execution and later release.

1. `PrepareQualifiedOutputRenderTarget(handle, fieldFlags)` can call
   `RealizeStandaloneTarget()` and issue `ExecutePrimary()` from a handle and
   field realization before it receives a `RendererPresentationAuthorization`.
   It can rediscover identity from staged state, but does not carry an exact
   scheduler authorization token. This is the missing **prepared -> authorized
   execution** transition.
2. The staged `VideoPicture`, retained `QualifiedVideoExecution`, imported
   resource, output-preparation publication, work reservation, and later
   presentation authorization are individually validated but not represented
   as one immutable ownership record.
3. `RenderUpdate(..., authorization, validator)` validates authorization at
   draw time, but the presentation result is not returned to RenderManager as
   an ownership-aware completion/failure outcome. Pre-GPU failure has a
   `RendererFrameRealizationResult` path; issued-work and presentation results
   need the same explicit boundary without falsely declaring GPU completion.
4. `VideoColorRenderRequest` transports source metadata by value and has
   renderer/display/settings generations, but it has no named transaction
   binding that also records the exact output-image-description publication and
   metadata snapshot used for this particular issue. A future execution path
   must not look up mutable colour or DV state after authorization.

## Proposed transaction model

`PresentationTransaction` is a renderer-internal immutable value created only
after RenderManager has accepted a `PresentationFrame` and before any importer,
libplacebo, presenter, or backend completion reservation is issued.

Conceptual shape (names are deliberately provisional until implementation):

```cpp
struct PresentationTransaction
{
  VideoPictureIdentity identity;
  RenderFrameHandle frame;
  double pts;
  RendererFieldRealizationIdentity field;

  QualifiedVideoExecution execution;       // source colour, policy, output contract
  PresentationResourceSet resources;        // exact primary lease; auxiliary remains unused
  GraphicsExecutionContextIdentity context;
  LibplaceboExecutionDomain executionDomain;
  RendererPresentationAuthorization authorization;

  // Value snapshots, never renderer-global lookups.
  FrameMetadataSnapshot metadata;           // static HDR, HDR10+, DV/RPU mapping facts
  OutputContractSnapshot output;            // output colour contract + image-description publication

  PresentationTransactionState state;
};
```

`FrameMetadataSnapshot` is not a global metadata state. It is a value copied
from the already immutable source/processing facts in `QualifiedVideoExecution`
and is qualified by the same `VideoPictureIdentity`. Its metadata version, if
needed for diagnostics or cache matching, is allocated at the frame-metadata
production boundary and is distinct from slot, renderer, display, and context
generations.

`OutputContractSnapshot` carries the existing output contract values and their
existing independent display/settings/output-image-description publication
generations. It must not allocate a replacement global output generation.

The constructor/factory must reject unless all of the following agree exactly:

- transaction identity equals `PresentationFrame.identity`, the execution
  identity, and the renderer-slot presentation identity;
- transaction handle equals the presentation handle, qualified execution
  handle, primary lease handle, and scheduler authorization handle;
- source metadata is structurally valid for the selected processing path;
- output contract, renderer generation, renderer-execution generation,
  display/settings generations, context, and output-image-description
  publication are valid and current at authorization time;
- the resource set is structurally valid and every resource belongs to the
  exact renderer-local slot lifetime;
- no current slot or resource is `RETIRING`.

The transaction is immutable after `AUTHORIZED`. A new display mode, HDR/DV
contract, renderer/context, seek, or decoder generation creates a new
transaction or revokes the old one; it never edits one already authorized.

## Required state transitions

The existing RenderManager slot state remains authoritative. Transaction state
adds execution facts only and must map to that slot state:

```text
RenderManager QUEUED/PRESENT_* + renderer-local OCCUPIED
  PREPARED          staged picture and immutable execution copied; no native work
      |
      | exact scheduler authorization + current output contract
      v
  AUTHORIZED         native issue may begin; producer cannot mutate transaction
      |
      | completion reservation established before libplacebo/native issue
      v
  EXECUTING          work/presentation token attached; source and target retained
      |
      | exact backend completion token reconciled
      v
  COMPLETED          native work is complete; logical presentation may still be current
      |
      | RenderManager logical retire, seek/reset/replacement/output revocation
      v
  RETIRING           never authorizes work; waits for every exact obligation
      |
      | all resource work, presentation use, and imports terminal
      v
  RELEASED           renderer reports RELEASED; RenderManager may do RETIRING -> FREE
```

- `PREPARED -> RETIRING` is the only pre-issue failure route. It drops staging
  and retires the exact resource without manufacturing completion.
- `AUTHORIZED -> EXECUTING` may occur only after completion reservation
  succeeds. If the reservation fails, cancel the pre-issue work reservation
  and keep source ownership unchanged.
- A failed native call after commands may have been issued enters `EXECUTING`
  with contained completion evidence, never the pre-GPU cancellation path.
- `RETIRING` has no edge back to `PREPARED`, `AUTHORIZED`, or `EXECUTING`.
- Completion and release compare the complete transaction key. An old token
  may be recorded as stale/contained but may never mutate a reused handle.

## Ownership transfer

| Boundary | Owner before | Owner after accepted transition | Required proof |
|---|---|---|---|
| Decoder -> VideoPlayer | codec output | `VideoPlayerVideo` | valid `VideoPictureIdentity`, timeline, frame-local metadata. |
| VideoPlayer -> RenderManager | VideoPlayer | O-01 presentation slot | accepted exact `RenderFrameHandle`; existing submission result. |
| RenderManager -> renderer staging | RenderManager logical slot | renderer-local `RendererSlotStagedSubmission` | one exact identity + handle + qualified execution. |
| Prepared -> authorized | renderer staging | immutable transaction | current `RendererPresentationAuthorization`, output contract, context, and resource lease. |
| Authorized -> executing | transaction | renderer/backend | pre-issue `RendererCompletionReservation`, then attached exact token. |
| Completion -> release | renderer/backend | renderer-local retiring resource | completed exact work and presentation-use tokens only. |
| Qualified release | renderer-local retiring resource | RenderManager may free slot | `TryReleaseBuffer` returns `RELEASED` for the same `RenderFrameHandle`. |

No producer, policy object, metadata cache, or renderer may mutate a
transaction after accepted submission. Source and dynamic HDR/DV values are
copied into it; imported images and GPU targets are retained through their
existing resource/work records.

## Invalidation and failure rules

| Event | Transaction action | Existing ownership result |
|---|---|---|
| Seek / timeline change | close authorization for old timeline; move current transaction to `RETIRING` | old RenderManager roles retire; only exact completions may drain them. |
| Decoder reset, reopen, stream change | revoke old decoded identity/metadata snapshot | no old staged transaction may authorize; issued work remains retiring. |
| HDR10 -> SDR, SDR -> HDR, DV -> HDR10, HDR -> SDR | revoke old output-contract authorization before new contract is published | old transaction cannot draw again; it retires with its own metadata/resources. |
| Renderer/context replacement | close admission by renderer-execution/context generation; drain old graph | no old context completion can alter new renderer state. |
| Pre-issue import/authorization failure | cancel exact pre-issue records; retire logical resource | no leaked staging or slot reservation. |
| Post-issue render/present failure | attach/retain contained completion obligation, then retire | never free based on a failed boolean or unknown GPU state. |
| Stale completion / release | return typed stale result, no mutation | newer slot generation remains intact. |

## AOSP BufferQueue lessons applied

The supplied AOSP sources are used as design evidence, not copied code:

- fixed `mSlots` storage informs Kodi's existing fixed renderer slot registry;
  the slot position is storage, not a lifetime identity;
- producer `dequeue/request/queue` and consumer `acquire/release` establish
  explicit transfer boundaries: after queueing the producer cannot mutate the
  submitted buffer, and consumer release controls reuse;
- `BufferItem` frame identity and `releaseBuffer(slot, frameNumber, fence)`
  show that release must validate an exact incarnation and completion proof,
  not only a slot number;
- acquire/release fences are the model for Kodi's completion reservation and
  `RendererCompletionToken`: native completion is asynchronous evidence, not
  inferred from logical dequeue/retirement.

Kodi differs deliberately: it uses `RenderFrameHandle` and renderer work
identities rather than AOSP slot/frame numbers, and its logical `RETIRING`
state remains visible until its own backend contract proves terminal release.

## mpv lessons applied

The inspected mpv gpu-next path separates decoded image ownership from its
libplacebo frame queue, supplies explicit map/unmap/discard callbacks for
hardware frames, and issues rendering from a frame description whose colour,
crop, and metadata are local to that image. Its swapchain/presentation timing
is a separate concern from decoded-frame storage.

Kodi adopts the principles only:

- prepare an immutable frame description at submission;
- retain imported resources until the backend completion boundary;
- keep scheduling time separate from resource identity;
- do not mutate an upstream decoded object after handing it to rendering.

Kodi must retain stricter generation checks than a direct mpv transcription:
every execution, presentation, completion, and release is qualified by both
`VideoPictureIdentity` and `RenderFrameHandle` plus its relevant independent
context/output generations.

## Kodi implementation mapping

| Existing component | Stage 4 role | Required narrow change after approval |
|---|---|---|
| `RendererSlots` / `PresentationResources` | renderer-local exact resource/work lifetime | retain as the physical resource authority; add transaction attachment and validate it at every work/presentation transition. |
| `LibplaceboRenderWorkCoordinator` | atomically reserves exact work/content | reserve only from an authorized transaction; preserve current pre-issue cancellation. |
| `LibplaceboRenderExecutor` | native libplacebo issue | accept an authorized transaction rather than independently assembled arguments; return typed issue/contained-failure result. |
| `LibplaceboSourceFrameDescription` | value-only source description | consume transaction metadata snapshot; no late decoder/global metadata lookup. |
| `LibplaceboPresenter` | final draw and presenter-use completion | accept the same transaction/authorization and return its exact outcome to the caller. |
| `RendererLibplacebo` | bridge owner | replace handle-only blocked preparation with prepare-only work, then issue only from authorized `RenderUpdate`; map result to existing realization/retirement contract. |
| `RenderManager` | scheduling and logical slot authority | create/revoke authorization, receive typed transaction outcome, and continue to be the only owner of `RETIRING -> FREE`. |
| `VideoColorPolicy` | policy producer | continue producing immutable request values; do not become global execution state. |

## Affected tests and required additions

Existing coverage already exercises renderer-slot generation reuse, stale
resource/context rejection, retirement, pre-issue cancellation, post-issue
completion containment, qualified execution transport, source descriptions,
and execution/presentation paths. Stage 4 adds deterministic tests through the
same public/internal seams:

1. **Identity:** same slot/different generation; stale transaction handle;
   duplicate transaction/work rejection; mismatched transaction identity vs
   handle; stale completion after slot reuse.
2. **Ownership:** producer mutation rejected after `AUTHORIZED`; no early
   `RELEASED` while render or presenter use is pending; completion required
   before renderer resource terminalization and RenderManager `FREE`.
3. **Metadata:** HDR static/HDR10+ and DV snapshot follow the transaction;
   wrong metadata snapshot/version rejects before issue; wrong output-image
   description publication rejects presentation; no later mutable lookup.
4. **Transitions:** HDR10 -> SDR, SDR -> HDR, DV -> HDR10, and HDR -> SDR
   revoke old authorization, prevent a stale redraw, and retain old resources
   until exact completion.
5. **Failure/lifecycle:** authorization rejection, import failure, completion
   reservation failure, post-issue failure, seek/reset, renderer replacement,
   and output change from `PREPARED`, `AUTHORIZED`, and `EXECUTING`.

Tests must use the existing fake completion/provider seams and explicit
barriers, not wall-clock sleeps or an actual GPU.

## Incremental implementation sequence after design approval

1. Add the transaction value, factory/validator, typed state/result, and
   focused tests only. It should be an adapter over existing values with no
   behavior change.
2. Make blocked output preparation prepare/import only; prohibit it from
   issuing libplacebo work without transaction authorization.
3. Route authorized `RenderUpdate` through transaction issue and return a
   typed realization/execution result to RenderManager. Preserve existing
   pre-GPU retirement semantics and add contained post-issue semantics.
4. Bind presenter completion and renderer-resource completion to the same
   transaction. `TryReleaseBuffer` remains the sole renderer answer to
   RenderManager's terminal-release poll.
5. Add invalidation/replacement/output-transition tests and run the FFmpeg-9
   build's focused ownership/libplacebo suite before any wider changes.

## Risks and review gates

- The output-preparation bootstrap currently couples target realization to
  output image-description readiness. Splitting prepare from issue must retain
  the established bootstrap behavior without allowing un-authorized rendering.
- Dynamic HDR/DV values must remain frame-local snapshots. Do not add a global
  metadata cache merely to obtain a generation number.
- Releasing the RenderManager lock around backend work is not part of this
  design-only phase. Any later lock-scope change needs separate barrier tests.
- Renderer replacement and Wayland context loss must drain old completion
  records; context destruction is not evidence that a new transaction may
  reuse the old handle.

Implementation may begin only after review confirms this transaction maps to
the existing O-01 reservation/retirement APIs without a second ownership
authority.

## Implementation checkpoint — 2026-08-21

Implemented the approved execution bridge without changing RenderManager slot
ownership:

- `PresentationTransaction` binds one diagnostic transaction generation to the
  existing `VideoPictureIdentity`, `RenderFrameHandle`, renderer-local slot,
  qualified execution value, resource set, context/domain, PTS, and field
  realization. Only its validated `PREPARED -> AUTHORIZED` transition permits
  native issue. `CANCELLED` and `ABORTED` are terminal pre-execution states.
- Blocked output-target preparation now publishes only target qualification
  facts derived from the exact staged qualified execution. It neither imports
  a decoded picture nor calls `ExecutePrimary`.
- Authorised `RenderUpdate` creates the exact transaction before target
  realization. Native issue rejects any disagreement among transaction,
  handle, picture identity, renderer slot, resource lease, field, context, or
  execution domain.
- Every issued render completion is checked against the transaction's exact
  renderer slot/resource/context. The pre-existing renderer work/completion
  records and `TryReleaseBuffer` remain the only physical completion/release
  authority; the transaction never releases a RenderManager slot.

The implementation deliberately does not add mutable HDR/DV metadata state,
change output policy, or introduce FEL/BL+EL behavior.

Validation is blocked from claiming a fully clean adjacent suite by one
pre-existing dirty-tree failure outside this change:
`LibplaceboRenderExecutionTest.CurrentContentBlocksOverwriteAndExplicitRetirementIssuesNewIdentity`.
Its modified test and implementation are `TestLibplaceboRenderExecution.cpp`
and `LibplaceboRenderWork.cpp`; neither is altered by this checkpoint.
