F01–F12 Workstream Summary

The original one-to-one label definitions for F01–F12 are not present in the surviving project documents, so the exact number-to-title mapping cannot be verified safely. The following is the confirmed functional completion record for that workstream and should be treated as authoritative by a new agent.

Completed work
Decoded-frame identity
Introduced VideoPictureIdentity.
Frames carry a producer epoch and sequence identity.
Identity is preserved through queueing, rendering, presentation, recovery, and relevant callbacks.
Reused pictures reset their identity fields before reuse.
Generation-qualified renderer handles
Introduced RenderFrameHandle, combining slot index and generation.
Replaced index-only ownership operations across the principal renderer boundary.
Stale handles cannot release or mutate a newer occupant of the same slot.
Authoritative RenderManager slot registry
Added a central registry for renderer-slot ownership.
Ownership state and generation are maintained together.
Legacy containers were initially mirrored into the registry while the new model was established.
Invalid transitions receive diagnostics rather than silently changing ownership.

Explicit slot-state model

The ownership lifecycle now distinguishes states equivalent to:

UNAVAILABLE
FREE
SUBMITTING
QUEUED
PRESENT_CURRENT
PRESENT_PAST
RETIRING

Slot transitions are validated rather than inferred solely from container membership.

Transactional producer reservation
Producers reserve a specific generation-qualified slot.
A reserved slot is excluded from other producers.
Exhausted pools cannot issue observation-only or duplicate reservations.
Failed or rejected submission rolls the reservation back to FREE.
Explicit renderer submission result
Renderer submission reports success or rejection.
RenderManager does not assume that a submitted picture was accepted.
Rejection returns the reserved slot to the free pool.
Submission carries the complete frame handle rather than a separated slot index.
Presentation ownership tracking
Presentation records carry frame identity and slot ownership.
Current, past, queued, and retiring presentations retain their qualified handles.
Presentation identity is not reconstructed from timestamps or slot indices.
Paused repeat and frame-advance retries use explicit sequence identity.
Retirement and physical-release handling
Frames remain RETIRING until backend release or bounded completion is established.
ResetPresentation() retires queued/current/past frames instead of discarding ownership records.
Stale-generation completion cannot free the current owner.
Incomplete physical release remains represented rather than being hidden by a container clear.
Flush and recovery ownership preservation
Flush reconciles queued, current, past, submitting, and retiring ownership.
Preserved current generations survive the appropriate flush path.
Recovery and decoder reopen no longer erase outstanding ownership merely by resetting presentation containers.
VAAPI is treated as a backend symptom/participant, not as the source of generic ownership truth.
Interruptible buffer waiting
Replaced polling-style buffer waits with explicit results:
AVAILABLE
TIMEOUT
INTERRUPTED
ABORTED
Priority messages, flush, shutdown, and output cancellation wake waits promptly.
Waiting no longer depends on repeated 50 ms priority polling.
Starvation diagnostics were reduced to bounded, useful warnings.
Renderer boundary migration

Complete generation-qualified handles were propagated through relevant renderer operations, including:

ownership queries;
buffer release;
debug queries;
render capture;
picture submission.

Linux GL and VAAPI paths validate generations. Compatibility behaviour remains for backends not yet requiring specialized ownership logic.

Cross-platform producer and backend coverage
Audited GL, GLES, DRM PRIME, VDPAU, Windows/D3D, MediaCodec Surface, and webOS/Starfish paths.
Starfish external-pipeline presentation ownership was made explicit.
Backend submission contracts now report acceptance instead of relying on implicit success.
Windows x64/D3D compiled successfully in the backend build matrix.
Local Linux backend build directories were created for GL/Wayland, GLES, DRM PRIME, and VDPAU validation.
Additional correctness fixes found during validation

ThreadSanitizer exposed several pre-existing races that could interfere with ownership testing. The following targeted issues were corrected:

CDVDMessageQueue queue-size race.
FFmpeg demux abort timer race involving EndTime::Set() and SetExpired().
ActiveAE registration race with the PipeWire callback thread.
Related ActiveAE/PipeWire lifecycle notification ordering.

Post-fix TSan checks reported:

PASS: no DVDMessageQueue TSan finding
PASS: no targeted lifecycle race found
PASS: no queue, demux-abort, or ActiveAE/PipeWire race found

These results do not claim Kodi is globally TSan-clean; third-party Mesa, PulseAudio, DBus, libudev, and unrelated Kodi findings remain separate.

Focused test coverage

The final focused suite contained ten passing tests:

TestRenderManagerReservation: 2 passed
TestRenderManagerSubmission:  1 passed
TestRenderManagerFlush:       4 passed
TestRenderManagerFrameAdvance: 3 passed

Covered behaviour includes:

exclusive producer reservations;
exhausted-pool rejection;
submission rollback;
retirement after incomplete physical release;
bounded completion;
flush preservation;
stale-generation completion rejection;
paused-repeat handling;
new frame-advance sequences;
duplicate frame-advance suppression.
Overall status

The F01–F12 workstream established the core correctness baseline:

Decoded identity
    → qualified reservation
    → explicit submission
    → authoritative slot state
    → presentation ownership
    → retirement
    → generation-validated release

The remaining project schedule begins beyond this baseline: audio packet lineage, deterministic fake-renderer testing, complete shutdown/reconfiguration closure, remaining platform callback migration, draw-time backend validation, broader sanitizer/stress coverage, and final cleanup.
