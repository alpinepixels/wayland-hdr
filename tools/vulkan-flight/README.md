# Vulkan/Wayland flight recorder

This is opt-in diagnostic instrumentation, not an output-lifecycle or recovery mechanism.
With `KODI_VULKAN_FLIGHT_RECORDER` unset, event recording is disabled. Set it to an absolute
JSONL output path to enable recording; `KODI_VULKAN_FLIGHT_RECORDER_EVENTS` selects capacity
(default 500,000, maximum 4,000,000). The fixed-size records use a bounded prefix plus rolling
tail. Overwritten, torn, or otherwise uncommitted records count as loss; any loss or row-count
mismatch makes the analyzer report the trace as incomplete.

On POSIX, a sibling `<path>.flightbin` is a preallocated `MAP_SHARED` sidecar. The recorder
persists its format header at initialization and then uses ordinary mapped stores and atomic
slot stamps. It does no per-event file I/O, `msync`, GPU synchronization, formatting, allocation,
or waiting on the renderer/Wayland threads. The page-cache mapping survives process abort or
segmentation fault while the OS remains running; it does not promise survival of power loss,
kernel failure, storage failure, or torn in-progress events. A dedicated aborting child-process
test checks event identities/order, prefix/tail recovery, last sequence, and explicit loss. The
analyzer never calls such a partial capture complete. Normal exit additionally writes JSONL.

The offline analyzer accepts JSONL and prefers the sidecar when present. Outputs include a
chronological raw timeline, exact-source `frame_pipeline.csv`, human-readable `report.md`, frame
lifecycle, `scheduler_timing.csv`, source/ticket-linked `gpu_command_timing.csv`, command ownership, PQ output-slot lifecycle,
output-environment/coordinator timeline, `playback_control.csv`, `playback_segments.csv`,
`frame_stage_latency_summary.csv`, audio event timeline, first reject/defer report, and summary.
Producer output also includes `video_producer_hot_path.csv`, a per-stage percentile summary, and
`video_producer_submission_reconciliation.csv`, which joins exact source/ticket phases to the outer
RenderManager submission interval.
Scheduler selection snapshots (RenderManager SELECT reason 10) retain exact source and handle,
source PTS/duration, playback speed/pause state, media clock sample, timeline and playback-state
generation, and scheduler decision. Admission facts append source PTS/duration and sampled clock
and speed while preserving existing fact positions. PTS and media clock use DVD clock units;
elapsed latency uses recorder monotonic nanoseconds. Legacy traces without reason 10 remain
explicitly unable to provide scheduler-to-T latency. `COMPOSITION` records VIDEO_GUI/GUI_ONLY
composition admission, command submission and completion separately, carrying source, GUI and
output target generations, execution context, command owner/runtime and completion timeline where
available. Entry rejection result codes identify the first input gate; defer reasons distinguish
video-read lease admission from output-slot acquisition. This separates composition completion
from PQ output completion. Pipeline joins use exact source S/I/G
and feedback IDs; blank stages are explicitly missing observations rather than inferred failures.
The source timeline counts distinct scheduler advances within each measured stage and separates
output-publication wait, presenter selection, native submission and exact PRESENTED latency.
Nearest-rank latency distributions retain sample and missing-source counts. Recorder reservation
order and source monotonic order are both retained. Numeric codes are stable
at the call site and decoded below; component fact tuples are specified next to their producer. A
readable Kodi-log label remains useful corroboration, but coordinator results no longer depend on
an opaque hash.

RenderManager recorder detail 31 writes `render_manager_submission_timing.csv`, keeping each
`AddVideoPicture()` attempt separate by exact
source S/I/G and reserved slot index/generation. The immutable work-ticket authority/value is
attached from the renderer-submit boundary onward; earlier lock intervals join through that exact
source and generational reservation. It records presentation-lock acquisition/held/reacquisition
intervals, renderer-lifecycle-lock wait/held intervals, and the backend call separately. These
are CPU timestamps, not GPU durations.
Older detail-30 captures retain their original seven-stage interpretation; because they lack a
pre-lock-attempt and post-release event, the analyzer does not label their lifecycle interval as
an exact mutex wait or held duration.

`VIDEO_PRODUCER` spans break the Vulkan `SubmitVideoPicture()` call into admission, frame import,
target reserve/realization, timeline semaphore creation, libplacebo renderer creation, render setup,
`pl_render_image()`, `pl_gpu_flush()`, and completion/retirement calls. Span identities retain the
source S/I/G, immutable ticket authority/value, RenderManager slot generation, renderer/runtime/
execution-context generations, target generation and renderer work generation. The reconciliation
CSV compares the observed span union with the outer RenderManager call and reports uncovered time;
nested phase durations are not summed as if they were disjoint. A target factory invocation marks
realization/allocation; successful reserve without a factory span means the existing target resource
was reused. Semaphore and `pl_renderer` create/destroy spans show whether those objects are created
anew per producer transaction.

The libplacebo queue callback records measured queue-mutex acquisition wait inside
`VulkanQueueAuthority::Acquire()` and held time separately until its matching unlock callback. The
wider callback interval also includes admission checks. These CPU intervals are not GPU execution.
`pl_gpu_flush()` is timed as a CPU call; its return is not treated as GPU completion. The work-ticket
and renderer work generation plus exact timeline signal value correlate the libplacebo operation to
its completion. The current libplacebo hooks do not expose its internal Vulkan command-buffer or
`vkQueueSubmit` instance/result, so no Kodi command-instance identity or submission success is
invented. Completion remains a separate exact timeline poll/reconcile observation. When the recorder
is disabled, producer spans and per-log timing scopes stay inactive; only an opt-in-state check is
performed at producer and queue diagnostic boundaries.

VIDEO_GUI composition emits a compact source/ticket-to-command-instance link; PQ submit/complete
events carry the same ticket, completion-token and command-instance identities. Vulkan command
polls record each exact PENDING result and the first COMPLETE result. The analyzer joins by command
instance plus execution context, verifies the completion token, and reports submit-to-observed-
completion, the last-PENDING-to-COMPLETE bound, and observed-completion-to-high-level-reconcile.
The last-pending/first-complete interval brackets when the GPU timeline became available; it is not
a GPU hardware timestamp. Source 49's composition-complete-to-PQ-submit gap is also a direct
monotonic interval, with scheduler advances inside it counted separately. PQ slot defer/reject
transitions remain the evidence for actual capacity backpressure; elapsed time alone is not.

Explicit user pause/play actions are recorded as an admission and applied-state pair in
`PLAYBACK_CONTROL`; scheduler clock snapshots remain independent observations of paused state.
These action records are chronological, not directly source-joined, because Application does not
own the RenderManager's current-frame identity. Internal/cache/recovery pauses are therefore not
mislabelled as user actions, but their exact initiating owner remains a separate instrumentation
gap. `playback_segments.csv` merges explicit applied-state boundaries with scheduler snapshots.
An explicit boundary has no source identity or media-clock sample; those fields remain blank until
a scheduler snapshot independently observes them. If the scheduler observes a contradictory
state later, that observation is represented as a separate boundary rather than rewriting the
earlier control event.

## PQ slot event facts

`OUTPUT_SLOT` lifecycle records are keyed by `(poolGeneration, slot, slotGeneration,
targetGeneration)`. Pool transitions carry runtime owner, runtime generation, execution-context
generation, before/after state, and exact completion timeline/queue facts where applicable.
Reason 10 binds that exact slot generation to video source S/I, composed source T, candidate owner,
runtime generation and execution context. Reasons 1–9 are pool transitions: acquired, no-free
defer, submitted/pending, released acquired, GPU complete, completed lease retired, consumer-read
submitted, contained, and abandoned acquired. FREE and RETIRING are explicit terminal/lifetime
states rather than inferred from event names.

Reasons 201–209 capture output-graph decisions: 201 completion reconciliation without a fresh
completed result (including whether a publication remains); 202 state-change-only producer
admission/block snapshot; 203 completed PQ output rejected because scheduler-current source does
not match, with both identities and exact slot; 204 incoming source blocked by the existing slot
owner, including held source and blocker; 205 completed output published; 206 exact publication
transferred to the presentation executor; 207 state-change-only presentation readiness and exact
rejection code; 209 failed publication because the single-consumer publication was occupied;
211 exact ACTIVE-playback supersession decision for a completed, mailbox-owned VIDEO_GUI output,
including old/new source S/I, slot and runtime identity. Only an exact newer source on the same
epoch/timeline can retire it, and only while producer completion and pool ownership are terminal;
negative results are state-change-only. A publication already transferred to the presentation
executor, an outstanding GPU/read token, or unknown identity remains protected.
The unchanged no-result/publication snapshot (201) and admission snapshot (202) are recorded
only when their exact captured state changes. These are observations only: they do not retire
stale output, free a slot, or alter readiness.
Reason 208 records the exact PQ output selected immediately before the presentation executor may
consume the single-consumer publication. Its feedback ID preserves source and slot lineage if the
later presenter-disposition event occurs after `ReadyOutput()` is empty.

Kodi's high-level presenter disposition uses `WAYLAND_PRESENT` reason 110 for the PQ route and
111 for another presenter route. These records include the completed source identity, candidate,
runtime, target, scheduler-current frame, feedback ID, and readiness result. Reason 100 is the
lower-level `vkQueuePresentKHR` boundary and intentionally has no video source identity. The
analyzer uses only the source-bearing Kodi disposition for source/current comparisons; it does
not misclassify source-less low-level queue records as source-less PQ output.

## Other recorded boundaries

- Decoder output/admission, accepted video frame and RenderManager slot/current transitions.
- Video renderer target-T qualification, composition/PQ output submission and completion.
- Vulkan command recording origin, queue submission and consumed completion identity.
- Exact Wayland presenter disposition, swapchain acquire/present-release, and native feedback
  callback plus owner-thread consumption.
- Stable output-authority comparison components, adapter/surface/metadata/target facts,
  coordinator active/pending identities and output request semantics, and explicit recipe-refresh
  waiting reasons with controller/runtime/candidate state.
- Repeated identical recipe waits are recorded as a start, 1024-observation checkpoints, and an
  end/change event with a repeat count; an abruptly ending capture uses the last checkpoint as a
  lower bound instead of claiming an exact final count.
- ActiveAE stream sync measurements, audio queue admission/consumption attempts, backend sink
  submission result, transport prefix/completion, and flush/resynchronization requests.

This is not yet complete full-system coverage. Remaining blind spots include demux packet
admission and detailed FFmpeg decode internals; authoritative physical audio-device acceptance,
underrun detection and all master-clock selection/correction transitions; every graphics queue
wait/signal semaphore edge; full image barrier/allocation lifecycle; Wayland surface attach/commit
and `wl_buffer.release` association across every path; exact global resource-borrow graphs; and
pixel readback or deep color/alpha/blend validation. GPU completion is only as complete as the
recorded Vulkan completion authority; it does not imply compositor presentation. Native present
submission does not imply Wayland PRESENTED. Missing recorder events are not proof that an
uninstrumented operation did not occur.

## Fedora/KDE Wayland collection

The collector saves source identity/diff, build logs, binary checksum and host/session data,
then requires explicit confirmation before launching. This task has not launched Kodi. It records
launch time in both local ISO form and integer epoch seconds; journal and coredump commands use
`@epoch` timestamps to avoid malformed fractional/local-time parsing. Journal availability still
depends on permissions and host retention.

```bash
tools/vulkan-flight/collect-fedora-wayland.sh --renderer=vulkan --decode=vulkan --gui=sdr
```

The collector builds `rendering_vulkan_test`, `rendering_vulkan`, `kodi-test`, and `kodi` before
asking whether to launch. Do not interpret a build/package-only archive as a runtime capture.
