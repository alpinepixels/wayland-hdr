KODI PLAYBACK OWNERSHIP MODERNIZATION
CODING STANDARDS DERIVED FROM THE ENGINEERING REVIEW

Status
======

This document defines mandatory coding standards for changes affecting Kodi's
VideoPlayer, decoders, audio pipeline, clocks, RenderManager, renderers,
platform callbacks, HDR/Dolby Vision metadata, libplacebo, and backend resource
lifetime.

The words MUST, MUST NOT, SHOULD, SHOULD NOT, and MAY are normative.


1. General change discipline
============================

1.1 A change MUST solve one clearly named ownership, identity, lifecycle, or
backend-contract problem.

1.2 Each patch MUST leave the tree in a coherent and buildable state.

1.3 Generic VideoPlayer correctness MUST remain separable from optional Wayland
HDR, libplacebo, Dolby Vision, Vulkan, scaler, or tone-mapping work.

1.4 A focused correction SHOULD be preferred over a broad rewrite when it can
enforce the same invariant without retaining ambiguous compatibility behavior.

1.5 Transitional code MUST state:

- why it exists;
- which callers or backends still require it;
- the evidence required before removal;
- the intended removal point.

1.6 Unrelated formatting, renaming, diagnostic removal, and behavior changes
MUST NOT be mixed into a correctness patch.

1.7 Existing user changes in a working tree MUST be preserved unless explicitly
included in the authorized scope.


2. Type and data-model standards
===============================

2.1 Ownership-relevant concepts MUST use named types. Primitive integers,
booleans, pairs, or tuples MUST NOT carry multi-field ownership meaning.

2.2 A generation-qualified handle SHOULD have a shape equivalent to:

    struct RenderFrameHandle
    {
      int index{-1};
      uint64_t generation{0};

      bool IsValid() const;
    };

2.3 A decoded-output identity SHOULD have named fields for its producer epoch,
sequence, and timeline generation. It MUST provide validity and reset behavior.

2.4 Zero MUST be reserved for an invalid generation. Generation allocation MUST
skip zero after wraparound.

2.5 Aggregate initialization MAY be used when field meaning is obvious and the
type has stable named members. Positional initialization SHOULD NOT be used when
several adjacent members share the same primitive type and could be confused.

2.6 State records MUST keep state and owner together. Code MUST NOT maintain one
container for state and another unrelated container as a competing authority.

2.7 Optional ownership MUST use std::optional or another explicit nullable
value. Sentinel pointers or magic indices MUST NOT represent optional
presentation ownership.

2.8 Per-frame metadata MUST be stored with the frame or presentation it
describes. It MUST NOT be retained in mutable global or renderer state without a
validated cache key.


3. Enum and result-type standards
================================

3.1 Multi-outcome operations MUST return a structured enum or result type, not
a boolean.

3.2 Wait operations MUST distinguish at least:

    enum class BufferWaitResult
    {
      AVAILABLE,
      TIMEOUT,
      INTERRUPTED,
      ABORTED,
    };

3.3 Backend submission MUST distinguish acceptance from rejection and backend
failure. Backends MUST NOT return a replacement RenderManager handle.

3.4 Backend release MUST distinguish at least:

    enum class RendererReleaseStatus
    {
      PENDING,
      RELEASED,
      STALE_HANDLE,
      INVALID_HANDLE,
      BACKEND_ERROR,
    };

3.5 Transition functions MUST return a precise result such as SUCCESS,
STALE_GENERATION, INVALID_SOURCE_STATE, DESTINATION_OCCUPIED, or
BACKEND_NOT_COMPLETE.

3.6 A boolean MAY be used only when exactly two outcomes exist and neither
outcome requires diagnostic detail, rollback information, or ownership
disposition.

3.7 Result values MUST be exhaustively handled. Switch statements over ownership
or backend results MUST NOT rely on a default case that silently ignores new
enumerators.


4. Function and API design
==========================

4.1 A function that mutates ownership MUST make the owner, expected generation,
and transition reason visible in its signature or a single structured request.

4.2 Functions MUST NOT rediscover ownership internally when the caller already
holds a reservation or handle.

4.3 Output parameters SHOULD be avoided for new ownership APIs. Return a
structured result containing status and produced values.

4.4 A successful buffer wait that promises stable availability MUST return a
reservation, not merely AVAILABLE.

4.5 A renderer submission API MUST accept the exact generation-qualified handle
allocated by RenderManager. The renderer may accept or reject it but MUST NOT
substitute another handle.

4.6 Cancellation MUST use one named API. Callers MUST NOT reproduce cancellation
by separately clearing queues, slots, handles, or backend state.

4.7 Methods that only inspect state MUST be const where practical.

4.8 Functions SHOULD have one ownership responsibility. A function SHOULD NOT
both choose an owner and perform unrelated renderer configuration or clock
correction.

4.9 An API that can fail because of stale asynchronous state MUST return a safe
non-mutating stale result.

4.10 Compatibility overloads MUST delegate to the structured API without
inventing identity, generation, or completion facts.


5. State-transition implementation
==================================

5.1 Production state changes MUST pass through transition helpers.

5.2 A transition helper MUST validate before mutation:

- index range;
- non-zero generation;
- full handle equality;
- expected source state;
- presence or absence of presentation data;
- queue/current/past uniqueness;
- destination availability.

5.3 The helper MUST either complete the whole logical transition or leave state
unchanged.

5.4 State, presentation record, queue membership, current/past references, and
backend-handle bookkeeping MUST be updated as one coherent operation under the
required lock.

5.5 Direct assignments such as the following are prohibited outside transition
implementation and controlled test setup:

    slot.state = ...;
    slot.presentation = ...;
    m_current = ...;
    m_past = ...;
    m_queued.push_back(...);
    m_backendHandles[index] = ...;

5.6 Transition reason enums MUST describe why the transition occurred, not the
calling function name.

5.7 Illegal transitions MUST produce a bounded error containing expected and
actual state plus the full generation-qualified owner.


6. Reservation and rollback standards
=====================================

6.1 A reservation MUST represent an actual FREE-to-SUBMITTING transition.

6.2 Reservation types MUST contain the generation-qualified handle and decoded
output identity they reserve.

6.3 Reservation validity MUST require both a valid handle and valid identity.

6.4 Code MUST NOT call FindFreeSlotIndex() after it already owns a reservation
for the same picture.

6.5 Every path after reservation MUST do exactly one of the following:

- commit the same reservation to QUEUED;
- transfer it through another explicitly defined state; or
- cancel it to FREE.

6.6 Scoped rollback SHOULD be used where multiple early returns exist. If RAII
is not practical, the function MUST have one auditable cancellation exit.

6.7 A cancellation attempt MUST validate the reservation generation before
mutating the slot.

6.8 Backend rejection MUST cancel the original reservation. It MUST NOT leave it
quarantined in SUBMITTING indefinitely.


7. Identity propagation standards
=================================

7.1 Identity MUST be assigned before decoder or asynchronous producer
submission.

7.2 FFmpeg identity propagation SHOULD use AV_CODEC_FLAG_COPY_OPAQUE with owned
AVBufferRef payloads where the linked FFmpeg contract supports it.

7.3 Raw pointers to stack, packet-local, or mutable shared identity objects MUST
NOT be stored in AVPacket::opaque, AVPacket::opaque_ref, AVFrame metadata, or
platform callbacks.

7.4 Decoded output MUST copy identity values into its own lifetime-safe record.
It MUST NOT depend on the source AVBufferRef after extraction unless ownership is
explicitly retained.

7.5 Missing or malformed identity MUST be represented as invalid. Code MUST NOT
guess identity from the most recently submitted packet.

7.6 Delayed and reordered decoder output MUST retain the packet identity chosen
by the decoder contract, not a mutable decoder-global current identity.

7.7 Flush, reset, reopen, and dispose MUST clear cached identity state.


8. Metadata initialization and reuse
====================================

8.1 Reused VideoPicture, DVDAudioFrame, AVFrame-derived wrappers, callback
pictures, and renderer cache records MUST be reset at each production boundary.

8.2 Reset functions MUST clear all per-output fields, including identity,
timestamps, dynamic HDR/Dolby Vision metadata, crop, field, mastering data,
content-light data, and temporary buffer references as applicable.

8.3 Stream-static configuration MUST be stored separately from per-frame
metadata and named accordingly.

8.4 CopyRef or equivalent reference-copy methods MUST state which fields are
copied, retained, or reset.

8.5 Adding a new per-frame field requires updating initialization, reset, copy,
flush, and reuse tests.


9. Concurrency and locking
==========================

9.1 Every class with shared ownership state MUST document its lock or thread
confinement rule.

9.2 Code MUST follow the established lock hierarchy. Where applicable, acquire:

    state lock -> presentation lock -> renderer/data lock

9.3 A path that requires a different order MUST document the reason and prove it
cannot participate in a cycle.

9.4 Validation and mutation of one ownership operation MUST occur within a lock
scope that keeps the validated generation stable.

9.5 Code MUST NOT validate a reservation, release the protecting lock, and later
mutate by index unless a separate token or owner guarantees stability.

9.6 Locking an individual field does not make a multi-field invariant safe.
Related state and generation checks MUST be synchronized together.

9.7 Atomics MAY be used for independent flags or counters. They MUST NOT replace
a lock protecting a compound state transition.

9.8 Calls into potentially blocking external libraries SHOULD occur outside
broad locks unless the ownership protocol requires the lock to remain held.
Such cases MUST have bounded waits and deadlock coverage.

9.9 Threads and callbacks MUST NOT dereference service pointers while another
thread can register, replace, or unregister them without synchronization.


10. Wait and notification implementation
========================================

10.1 Wait predicates MUST read the authoritative state changed by the notifying
transition.

10.2 The state mutation MUST occur before notification.

10.3 Waits MUST be bounded unless an external contract explicitly requires an
unbounded wait.

10.4 Timeout, interruption, and abort MUST be separate outcomes.

10.5 Timeout recovery MUST NOT clear ownership containers or manufacture free
slots.

10.6 A notification helper MUST be called on every transition that can satisfy
or terminate the associated wait.

10.7 Interrupt callbacks used by wait predicates MUST be safe to call while the
documented lock is held.


11. Flush, reconfiguration, and shutdown code
=============================================

11.1 Flush code MUST enumerate every active state it reconciles.

11.2 A flush implementation MUST NOT use clear(), reset(), or container
replacement as a substitute for retiring or cancelling live owners.

11.3 Renderer flush APIs MUST return structured preservation and completion
facts for each relevant generation.

11.4 Applying a flush result MUST match both slot index and generation.

11.5 Reconfiguration MUST reconcile existing backend resources before replacing
the renderer.

11.6 Shutdown order MUST be visible in code:

1. close admission;
2. request producer/output stop;
3. join threads and callbacks;
4. reconcile logical ownership;
5. obtain or establish terminal backend completion;
6. destroy renderer and services.

11.7 A destructor MUST NOT conceal missing lifecycle work that belongs in an
explicit stop, flush, drain, or uninitialize method.


12. Renderer and backend implementation
=======================================

12.1 Backends MUST treat the RenderManager handle as immutable input.

12.2 Backends MUST validate generation immediately before buffer lookup, draw,
release, and completion reporting.

12.3 Backend resource maps MUST be keyed or validated by generation, not only by
slot index.

12.4 Submission results MUST be status-only unless additional returned fields
describe backend facts that cannot alter logical ownership.

12.5 Flush disposition MUST state buffer, texture, mapping, and GPU-completion
facts where those distinctions exist.

12.6 Synchronous backends MUST report synchronous completion explicitly.
Asynchronous backends MUST retain and later report the same generation.

12.7 A fallback renderer path MUST preserve the original presentation identity
and ownership. It MUST NOT resubmit under a newly allocated handle.

12.8 Platform-specific code MUST NOT weaken generic invariants to accommodate a
legacy implementation. The platform implementation must be migrated or kept
behind a clearly temporary adapter.


13. Error handling and recovery
===============================

13.1 Error handling MUST preserve the state needed to diagnose the original
failure.

13.2 Code MUST NOT convert an ownership failure into apparent success by
clearing state, substituting a slot, or retrying under a new generation without
an explicit invalidation boundary.

13.3 Recovery actions MUST be bounded and return a result.

13.4 Every failed transition MUST leave state unchanged or complete a documented
rollback.

13.5 Exceptions MUST NOT cross C callback or external ABI boundaries.

13.6 Error paths MUST receive the same tests and review depth as success paths.


14. Logging and diagnostic standards
====================================

14.1 Ownership errors SHOULD log:

- operation;
- expected state;
- actual state;
- slot index and generation;
- producer epoch and sequence;
- timeline generation;
- transition reason or backend status.

14.2 Log messages MUST use the project vocabulary: reservation, submission,
presentation, retirement, physical completion, cancellation, and invalidation.

14.3 Per-frame INFO, WARNING, or ERROR logs are prohibited unless every event is
independently actionable.

14.4 Repeated expected stale events SHOULD be rate-limited or summarized.

14.5 Diagnostics MUST NOT alter ownership, call unsafe accessors, or acquire
locks in a different order from the code being observed.

14.6 Temporary diagnostics MUST have a removal gate and MUST be removed before
performance conclusions are drawn.

14.7 Logs MUST distinguish Kodi-owned failures from third-party driver or
library warnings. Correlation does not prove causation.


15. Test coding standards
=========================

15.1 New ownership behavior MUST include deterministic unit tests.

15.2 Timing-sensitive tests MUST use a programmable fake backend rather than
wall-clock sleeps.

15.3 A test MUST assert the complete relevant state, including:

- slot state;
- handle generation;
- decoded identity;
- timeline generation;
- queue/current/past membership;
- backend ownership or completion;
- terminal accounting.

15.4 Tests MUST include stale and failure cases, not only successful playback.

15.5 Test helpers MAY access internals only through one controlled access class
or friend boundary.

15.6 Test setup MAY assign internal state directly when constructing a precise
fixture. Production code MUST NOT copy that technique.

15.7 Every regression test SHOULD fail on the unfixed behavior for the intended
reason.

15.8 Hardware stress tests MUST record the tested revision, build configuration,
runtime path, media scenario, and relevant logs.


16. Sanitizer standards
=======================

16.1 Kodi-owned ASan, UBSan, or TSan findings MUST be investigated before they
are suppressed.

16.2 Suppressions MUST be narrow and identify a known third-party symbol or
library. Broad Kodi namespaces MUST NOT be suppressed.

16.3 Sanitizer exit status MUST NOT be described as an application crash without
checking the generated report.

16.4 A sanitizer fix MUST be rerun with the original finding unsuppressed to
prove its disappearance.

16.5 Sanitizer launch scripts SHOULD capture runtime output and the newest
report path automatically.


17. Cross-platform coding standards
===================================

17.1 Shared interface changes MUST inventory every implementation before the
interface is modified.

17.2 New pure virtual behavior MUST be introduced only with a migration plan for
Linux GL, GLES, VAAPI, DRM PRIME, Windows D3D, MediaCodec, WebOS/Starfish, and
VDPAU as applicable.

17.3 Platform conditionals MUST be as narrow as practical. Generic ownership
semantics SHOULD remain outside #ifdef blocks.

17.4 A platform implementation that cannot be run locally MUST receive compile
coverage or a documented external verification procedure.

17.5 Code MUST NOT assume that Linux/VAAPI behavior represents all backends.

17.6 Platform-specific completion behavior MAY differ, but returned disposition
must map unambiguously into the shared lifecycle.


18. Naming and comment standards
================================

18.1 Names MUST describe ownership role and lifetime. Preferred terms include:

- identity;
- epoch;
- sequence;
- timeline generation;
- reservation;
- submission;
- presentation;
- retirement;
- completion;
- cancellation;
- invalidation.

18.2 The terms release, discard, reset, and flush MUST NOT be used
interchangeably. The name must state the actual semantic effect.

18.3 A boolean name MUST read as a true/false proposition. A boolean MUST NOT
encode several states such as saved, complete, preserved, or stale.

18.4 Comments SHOULD explain why an ownership boundary exists, which invariant
it protects, or why a lock must remain held.

18.5 Comments MUST NOT claim physical completion when the code proves only
logical invalidation.

18.6 Historical comments and TODOs that contradict the final contract MUST be
removed or rewritten during migration.


19. Formatting and maintainability
==================================

19.1 Code MUST follow the surrounding Kodi style and formatting tools.

19.2 Lock scopes and transition blocks SHOULD remain visually compact and easy
to audit.

19.3 Deeply nested ownership logic SHOULD be split into named validation,
transition, or rollback helpers.

19.4 Repeated identity comparisons SHOULD use a named equality operation or
helper rather than manually comparing fields at many call sites.

19.5 Repeated state descriptions SHOULD use one ToString or formatting helper.

19.6 Compiler warnings introduced by a change MUST be corrected, not hidden by
casts or disabled warnings without documented justification.


20. Review checklist
====================

Every review affecting the playback pipeline MUST answer:

1. Where is identity assigned?
2. How does it survive buffering, reordering, or callbacks?
3. Which object is the authoritative owner?
4. Is every handle generation-qualified?
5. Are state changes centralized?
6. Can any early return abandon a reservation?
7. Does flush reconcile every active state?
8. What proves physical completion?
9. Can a stale event mutate a newer generation?
10. Is validation repeated at the point of use?
11. Is the lock order consistent?
12. Are waits bounded and outcomes explicit?
13. Is shutdown ordered before destruction?
14. Are reused identity and metadata fields reset?
15. Are audio and video timeline rules consistent?
16. Does every backend express the contract explicitly?
17. Are failure and stale paths tested deterministically?
18. Are diagnostics bounded and race-free?
19. Which platform builds validate the change?
20. What temporary code must later be removed?

A change MUST NOT be approved when any relevant answer depends on timing luck,
an unqualified slot index, the latest timestamp, mutable reused state, an unsafe
raw pointer, a container clear, or backend destruction.


21. Required pre-merge gates
============================

Before merge, an ownership-affecting change MUST satisfy all applicable gates:

- formatting and static checks pass;
- focused unit tests pass;
- deterministic stale/failure scenarios pass;
- affected local backend builds pass;
- required cross-platform compile jobs pass;
- sanitizer findings introduced by the change are resolved;
- runtime smoke playback and clean shutdown pass;
- diagnostics added for development are reduced to bounded actionable output;
- design documentation is updated when the state model or contract changes;
- compatibility scaffolding has a stated removal gate.

Passing playback alone is not sufficient evidence of correctness.
