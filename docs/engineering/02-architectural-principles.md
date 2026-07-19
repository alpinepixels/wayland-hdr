KODI PLAYBACK OWNERSHIP MODERNIZATION
ARCHITECTURAL PRINCIPLES

## Purpose

These principles govern all future code affecting Kodi's decoder, audio, clock,
playback-control, presentation, renderer, backend, HDR, Dolby Vision, and
libplacebo paths. They apply to new implementations, refactoring, platform
adapters, tests, and diagnostic code.

Correctness takes precedence over compatibility shortcuts, inferred ownership,
or apparently successful playback. Code is acceptable only when its identity,
ownership, concurrency, invalidation, and terminal-lifetime behavior can be
explained and tested.


## 1. Identity must be explicit

1.1 Every decoded audio or video output admitted to playback must carry a valid
producer identity.

1.2 Identity must distinguish at least:

- the playback or decoder epoch;
- the producer sequence;
- the active timeline generation where applicable.

1.3 Timestamps are timing information, not ownership identity. PTS, DTS, frame
number, queue position, memory address, or buffer index must never substitute
for an explicit identity.

1.4 Zero or an empty value is reserved for invalid or unavailable identity. It
must never be silently promoted into a valid generation.

1.5 Identity must be assigned at the earliest common ownership boundary and
must survive reordering, buffering, delayed output, and asynchronous callbacks.

1.6 Reused objects must reset their identity before they are populated for a
new output.


## 2. The timeline must have one authority

2.1 Seek, flush, stream change, decoder reopen, playback restart, and other
invalidation events must advance or replace the timeline through one
authoritative mechanism.

2.2 Audio and video must observe the same playback timeline authority while
retaining their own producer sequence identities.

2.3 Code must not infer a timeline change independently from PTS movement,
queue state, clock discontinuity, or decoder behavior.

2.4 Output belonging to an invalidated timeline must be rejected before it can
alter the active audio engine, presentation queue, overlays, clocks, or player
state.


## 3. Ownership must have one authoritative representation

3.1 Every live resource must have exactly one logical owner.

3.2 Render-slot state is authoritative. Derived queues, current/past handles,
backend maps, and diagnostics must agree with that state but must not become
competing ownership authorities.

3.3 Ownership must be generation-qualified. A slot index alone never identifies
a live presentation.

3.4 Containers must not imply ownership merely because an object appears in
them. Every container entry must resolve to the authoritative generation and
legal state.

3.5 Ownership transfers must be explicit. Clearing a container, resetting a
pointer, or destroying a wrapper is not a valid ownership transition unless the
resource has reached its defined terminal boundary.


## 4. State transitions must be closed and enforceable

4.1 Production code must change ownership state only through named transition
helpers.

4.2 Every transition must specify:

- expected source state;
- destination state;
- generation-qualified owner;
- transition reason;
- success or precise failure result.

4.3 Illegal transitions must fail visibly. They must never be repaired by
silently clearing state or accepting whichever representation appears newest.

4.4 Direct writes to slot state, presentation records, backend handles, or
queue membership are prohibited outside authoritative transition code.

4.5 Tests may inspect internal state through controlled test access, but must
not define a second production transition mechanism.


## 5. Every reservation must terminate

5.1 FREE to SUBMITTING creates an owned reservation, not an observation that a
slot happened to be free.

5.2 A reservation must end in exactly one of two outcomes:

- accepted and committed to QUEUED; or
- explicitly cancelled and returned to FREE.

5.3 Every early return, timeout, interruption, stale request, backend rejection,
flush, reconfiguration, and shutdown path must preserve or cancel the
reservation deliberately.

5.4 Overlay processing and backend submission for one picture must use the same
reservation and generation.

5.5 A caller must not search for another free slot after reservation. Slot
substitution hides ownership defects and is prohibited.


## 6. Logical lifetime and physical lifetime are different

6.1 Logical invalidation does not prove that a backend texture, imported buffer,
decoder surface, GPU operation, or mapping is physically complete.

6.2 RETIRING is a live ownership state. A retiring generation remains owned
until the backend reports terminal completion or backend destruction provides a
proven terminal boundary.

6.3 Flush results must distinguish:

- logical invalidation;
- buffer preservation;
- texture or mapping preservation;
- GPU completion;
- terminal physical release.

6.4 A backend may report PENDING, RELEASED, STALE_HANDLE, INVALID_HANDLE, or a
specific backend failure. Ambiguous boolean completion is not sufficient.

6.5 Destruction must not be used as routine cleanup for ownership the state
machine failed to reconcile.


## 7. Stale generations may never mutate current ownership

7.1 Every draw, submission, release, completion, callback, and flush result must
validate the full generation-qualified handle before using backend resources or
changing state.

7.2 A stale event may be logged and discarded. It may not:

- free a reused slot;
- release a newer buffer;
- replace current or past presentation;
- attach an overlay;
- advance a clock;
- update playback state.

7.3 Generation mismatch is an expected asynchronous condition and must have a
safe, non-mutating result.


## 8. Flush is an invalidation protocol, not a container clear

8.1 Flush must stop or invalidate admission for the affected timeline before
new output can enter it.

8.2 Flush must reconcile every active state, including SUBMITTING, QUEUED,
PRESENT_CURRENT, PRESENT_PAST, and RETIRING.

8.3 Flush must preserve physical ownership until the backend disposition proves
completion.

8.4 Output accepted or completed after flush must still carry its original
generation and be rejected if stale.

8.5 Save-buffer behavior must be expressed as structured preservation facts,
not inferred from a legacy boolean.


## 9. Shutdown and reconfiguration must follow ownership order

9.1 New admission must close before producer or callback threads begin
shutdown.

9.2 Decoder, output, audio, and callback threads must stop and join before the
renderer or services they call are destroyed.

9.3 All live logical states must be drained, cancelled, retired, or terminally
reconciled before backend destruction.

9.4 Renderer replacement is a lifecycle transition, not an excuse to discard
old generations.

9.5 Shutdown must be testable while every active ownership state is present.


## 10. Asynchronous producers require epochs

10.1 Platform callbacks such as MediaCodec and WebOS FRAMEREADY must carry a
producer epoch and monotonic sequence.

10.2 Flush, close, reopen, surface replacement, and destruction must invalidate
the old callback epoch before new callbacks are accepted.

10.3 Late or duplicate callbacks must be rejected before reservation, overlay
processing, clock changes, or backend submission.

10.4 Callback code must not reuse mutable member pictures without resetting all
identity and per-frame state.


## 11. Audio and video require equivalent provenance discipline

11.1 Audio must not be treated as exempt because it does not use RenderManager
slots.

11.2 Audio packet sequence and timeline generation must survive decoder delay,
packet-to-frame reordering, draining, and multi-frame output.

11.3 FFmpeg opaque metadata must use owned lifetime-safe storage. Raw pointers to
temporary packet identity are prohibited.

11.4 Pre-seek audio output must not initialize clocks, enter ActiveAE, or
influence resync after the timeline has changed.

11.5 Audio errors must be classified separately from clock correction, queue
pressure, ordinary drops, and stale-timeline rejection.


## 12. Per-frame metadata must be reset and scoped

12.1 HDR, Dolby Vision, color, crop, field, mastering, content-light, and other
dynamic metadata belong to one decoded output unless explicitly documented as
stream-static.

12.2 Reused VideoPicture, AVFrame-derived wrappers, renderer cache entries, and
callback pictures must clear per-frame metadata before reuse.

12.3 Renderer configuration caches must represent the image actually displayed,
including source crop and field selection.

12.4 Metadata from an invalidated generation must not affect later pictures,
renderer reconfiguration, tone mapping, or output color state.


## 13. Backend behavior must be explicit

13.1 Every backend must state whether submission and release are synchronous or
asynchronous.

13.2 Every backend must implement the same structured ownership contract. A
compatibility adapter is temporary migration scaffolding, not a final design.

13.3 Backends may own physical resources and completion mechanisms. They may not
allocate, substitute, or reinterpret RenderManager generations.

13.4 An accepted submission must refer to the exact reservation provided by
RenderManager.

13.5 Backend-specific shortcuts must not weaken generic ownership invariants.


## 14. Validate at the point of use

14.1 Early validation is required but not sufficient for asynchronous state.

14.2 Generation and state must be revalidated immediately before:

- backend submission;
- overlay attachment;
- drawing current or past frames;
- buffer or texture lookup;
- physical release;
- applying completion or flush results.

14.3 Validation failure must return a precise non-mutating result.


## 15. Concurrency must be designed, not discovered

15.1 The lock hierarchy must be documented and consistent across normal,
callback, flush, reconfiguration, and shutdown paths.

15.2 Where the established order is state, presentation, then renderer/data,
new code must follow that order unless a documented design proves another path
safe.

15.3 Lock scope must protect the invariant it claims to protect. Validation
followed by unlocking and later mutation is unsafe unless another owner or token
keeps the state stable.

15.4 Blocking backend operations should not occur while holding broad locks
unless required by the ownership protocol and covered by deadlock tests.

15.5 Atomics must represent genuinely independent values. They must not be used
to approximate a multi-field state transition that requires a lock or
generation check.

15.6 Data-race freedom is mandatory even when current hardware appears to make
the race harmless.


## 16. Waits and notifications must have explicit outcomes

16.1 A wait must distinguish AVAILABLE, TIMEOUT, INTERRUPTED, and ABORTED.

16.2 Availability must return an owned reservation where subsequent work
requires stable ownership.

16.3 Wait predicates must observe the same authoritative state changed by the
notifying transition.

16.4 Every wait must be bounded unless an external API contract explicitly
requires otherwise.

16.5 Timeout handling must preserve ownership and produce bounded diagnostic
state, not clear containers in an attempt to recover.


## 17. Failure paths are part of the architecture

17.1 Backend rejection, allocation failure, invalid metadata, interrupted wait,
codec error, and shutdown are normal control-flow outcomes that require defined
ownership behavior.

17.2 Success-path correctness is insufficient if an error path can leak a
reservation, lose a backend generation, or admit stale output.

17.3 Rollback must be centralized and generation-aware.

17.4 Recovery must not conceal the original violated invariant. It must report
the failure before attempting a bounded correction.


## 18. Tests must control timing

18.1 Timing-sensitive ownership behavior must be tested with programmable fake
synchronous and asynchronous backends.

18.2 Deterministic tests must not depend on wall-clock sleeps to arrange races.

18.3 Tests must assert state, identity, generation, queue membership, backend
ownership, and terminal accounting—not merely that playback did not crash.

18.4 Mandatory scenarios include acceptance, rejection, cancellation, flush in
every active state, stale completion, generation reuse, late callback,
reconfiguration, and shutdown.

18.5 Real-hardware stress complements deterministic tests. It does not replace
them.


## 19. Diagnostics must expose invariants without changing timing

19.1 Errors must identify the operation, expected state, actual state, slot,
generation, producer identity, timeline, and transition reason where relevant.

19.2 High-frequency success logging is prohibited in production paths.

19.3 Repeated expected stale events and third-party noise must be rate-limited
or summarized without hiding new Kodi-owned failures.

19.4 Diagnostic code must be race-free and must not acquire locks in an order
different from the code it observes.

19.5 Warnings from audio, clocks, decoders, renderers, or GPU drivers must be
correlated through identity and generation before a root cause is assigned.


## 20. Cross-platform behavior must remain first-class

20.1 Generic interface changes must account for Linux GL, GLES, VAAPI, DRM
PRIME, Windows D3D, MediaCodec, WebOS/Starfish, and VDPAU before compatibility
code is removed.

20.2 Platform code may express different physical completion behavior but must
preserve the same logical ownership invariants.

20.3 Every affected platform must have compile coverage or a documented local
verification procedure.

20.4 A backend that is rarely built must not be silently left on an ambiguous
legacy contract.


## 21. Optional renderer features must not bypass ownership

21.1 HDR, Dolby Vision, libplacebo, Vulkan, scalers, tone mapping, deinterlacing,
and direct-plane paths must consume the same validated presentation identity and
backend ownership contract.

21.2 Optional features may add metadata or rendering decisions. They may not
create a parallel presentation lifecycle.

21.3 Fallback from an optional renderer path must preserve the same generation
and must not resubmit or release a picture under a different owner.

21.4 Feature development must stop when it exposes an unresolved ownership or
lifecycle defect in the shared pipeline.


## 22. Changes must be incremental and reviewable

22.1 Each change should address one ownership concept and leave the tree in a
coherent, buildable state.

22.2 Tests must accompany or precede the behavior they protect.

22.3 Generic VideoPlayer correctness must remain separable from optional Wayland
HDR, libplacebo, Dolby Vision, or Vulkan feature work.

22.4 Transitional adapters and diagnostics must have explicit removal gates.

22.5 Code must use precise names and comments that explain ownership decisions,
not restate syntax or preserve historical ambiguity.


## 23. Definition of architectural compliance

New code is architecturally compliant only when all of the following can be
answered unambiguously:

1. What is the object's identity?
2. Which timeline produced it?
3. Who owns it now?
4. What state is it in?
5. Which generation qualifies that state?
6. Which transitions may occur next?
7. What cancels or invalidates it?
8. What proves physical completion?
9. What happens if an old callback or completion arrives later?
10. Which lock or token keeps the answer stable?
11. How is every failure path rolled back?
12. Which deterministic test proves the behavior?
13. Which platform configurations compile and validate the contract?

If any answer depends on timing luck, an implicit container, a timestamp,
object reuse, a raw pointer, an unqualified index, or backend destruction, the
design is incomplete and must not be merged.
