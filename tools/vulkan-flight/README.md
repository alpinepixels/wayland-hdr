# Vulkan/Wayland flight recorder

This is opt-in diagnostic instrumentation, not an output-lifecycle or recovery mechanism.
With `KODI_VULKAN_FLIGHT_RECORDER` unset, event recording is disabled. Set it to an absolute
JSONL output path to enable recording; `KODI_VULKAN_FLIGHT_RECORDER_EVENTS` selects capacity
(default 500,000, maximum 4,000,000). `KODI_VULKAN_FLIGHT_PROFILE` selects `FULL` (general
troubleshooting default), `OWNER_PROGRESS`, `CLOCK_CADENCE`, `VULKAN_PRESENTATION`,
`SHUTDOWN_OWNERSHIP`, `SLOT_ADMISSION`, `RENDERER_COMPARISON`, `GUI_NAVIGATION`, `VIDEO_QUALIFICATION`, or
`AV_STARTUP_QUALIFICATION`, `DATABASE_PERFORMANCE`, or `MEMORY_PERFORMANCE`; focused profiles filter before
timestamping and recorder reservation. The fixed-size records use a bounded prefix plus rolling
tail. Schema-4 headers reconcile attempted, selected, filtered, recorded, overwritten, dropped,
writer-failure and peak-occupancy counts. Any overwrite, drop, invalid profile, counter mismatch,
or incomplete row count makes a qualification capture invalid; intentional filtering is counted
separately and never described as event loss.
`DATABASE_PERFORMANCE` (profile ID 12) and `MEMORY_PERFORMANCE` (ID 13) are isolated diagnostic
profiles. They aggregate into a fixed 1,024-key table and emit summaries plus one health record at
normal recorder shutdown. The health row must report the exact occupied-slot count, zero overflow,
zero saturation and the 1,024-slot capacity. Duplicate same-key slots caused by simultaneous slot
initialization are merged by the offline analyser; the raw occupied count remains visible. These
captures are not video or playback qualification. They contain no raw SQL, database paths, item
labels or paths. SQLite query families and database families are one-way numeric digests; caller
IDs denote instrumentation API paths, not application call sites. SQLite statement counters are
sampled before finalize. Kodi's MySQL backend does not yet expose equivalent query-stage,
statement-counter or per-caller measurements; MySQL measurements must not be inferred from the
SQLite profile. The memory report's texture byte values estimate manager-tracked width×height×4
plus object size; they are not allocator totals or GPU VRAM. Nested FileItem/tag copy timings are
inclusive and must not be summed.
`GUI_NAVIGATION` is an explicit diagnostic profile; it is not selected by the standard default.
Both `CLOCK_CADENCE` and `VULKAN_PRESENTATION` include the existing
`SDR_OUTPUT_LIFECYCLE` and `PQ_GUI_COORDINATOR` events so selected-source traces retain the
downstream SDR/PQ output and publication transitions.
The supervised collector also records `KODI_FLIGHT_SCENARIO` in its diagnostic configuration
file; it is a capture label only and does not affect Kodi behavior.
Text diagnostics are independent and disabled by default. For an engineering flight that needs
per-frame text records, pass `--diagnostics=video,color` (or a comma-separated set of supported
categories) to `collect-fedora-wayland.sh`; `--diagnostics=all` enables all ordinary categories.
`--diagnostics=subtitle` traces the subtitle path (demuxer stream enable/discard, subtitle
packets, the overlays the video thread hands to the renderer, and libass output) as
`SUBTITLE-DIAG` lines.
The selected value is recorded with the flight configuration and is not required for FlightRecorder
capture. Do not set this option for ordinary playback.

The supervised collector defaults to capture first and does not run the potentially expensive
analyzer unless `--analyze-after-capture` or `KODI_FLIGHT_ANALYZE=1` is supplied. The raw
`.tar.zst` archive is created before optional analysis, so analysis failure or cancellation cannot
prevent evidence preservation. Analysis writes beside the immutable flight directory; it can be
repeated later with `collect-fedora-wayland.sh --analyze-only FLIGHT_DIRECTORY
[ANALYSIS_DIRECTORY]`. A sibling status file distinguishes `COMPLETED`, `FAILED`, `INTERRUPTED`
and `SKIPPED`. `--capture-only` launches the supervised capture but skips all Kodi/helper builds and
post-capture analysis; `KODI_FLIGHT_SKIP_BUILD=1` remains available when using a selected existing
binary. Before a `kodi` build target, the wrapper refuses to overwrite an existing runtime binary
unless `KODI_FLIGHT_ALLOW_BINARY_REBUILD=1` is explicitly set. Capture records the selected binary
SHA-256/build ID and exact launch command. A normal Kodi exit is not evidence of successful physical
playback; the wrapper records that playback observation separately for operator review.
Resource-admission events use owner-local attempt IDs and slot observations. The analyzer emits
`admission_attempts.csv`, `resource_admission_slots.csv`,
`resource_admission_owner_state.csv`, and `resource_admission_summary.csv`; a missing slot record
makes that attempt's occupancy snapshot incomplete rather than implying free capacity. Composition
and PQ slot records use their emitter-specific `facts[]` layouts. Their observations are not an
atomic cross-owner snapshot and are not joined by timestamp alone.
The Desktop capture wrapper requires an independently supplied executable SHA for `--run` and
uses `validate_capture.py` to reject missing/malformed schema or integrity counters, incomplete
archives, and mismatched source/binary provenance. Incomplete archives are retained for diagnosis.
The supervised Fedora collector defaults to the recorder's bounded 4,000,000-event maximum
(environment override supported). Set `KODI_VULKAN_FLIGHT_PROFILE` explicitly for focused
captures. `KODI_FLIGHT_BUILD_TARGETS` accepts a space-separated subset of the four supported
targets (`rendering_vulkan_test`, `rendering_vulkan`, `kodi-test`, `kodi`); absent that setting,
the collector builds all four and streams progress to the terminal while retaining the full log.
The analyzer reports emitter attempts, profile-selected events, recorded events, intentionally
filtered events, overwritten events, writer failures, uncommitted events, and peak logical
occupancy. In recorder schema 4, `attempted = selected + filtered` and
`selected = recorded + overwritten + dropped`; the collector cross-checks these equations against
the sidecar. Selected sequence numbers are allocated after filtering, so intentional profile
filtering cannot create sequence gaps. Qualification fails on any overwritten, dropped, or failed
mandatory record.
Every general analysis run also writes `analysis_stage_timings.csv` and
`analysis_stage_timings.json`. Named report-builder durations include nested builders; CSV write
durations overlap their parent stage and must not be summed. The largest observed stages are also
listed in `report.md`, so scaling problems can be localized without profiling the entire analyser.
The `VULKAN_PRESENTATION` profile omits routine per-predicate Wayland `CanPresent` STATE records
(reason 283), but its cross-profile safety rule still retains REJECT/REVOKE events for that reason.
The incomplete Track-B flight therefore contains reason-283 REJECT rows. `SLOT_ADMISSION` filters
reason 283 explicitly because its call-level reason-271 decision preserves the ordered result and
first-failed predicate.

`OWNER_PROGRESS` keeps scheduler decisions, exact RenderManager capacity-attempt spans, owner wait
boundaries, wake-signal generations, relevant callback request/done/cancel events, source/target
ownership and GPU/output/native lifetime transitions. Its repeated Wayland reason-0 `SELECT`
event is excluded in this profile only: that event is a per-`PresentRender` PQ-readiness snapshot,
not a transition; the profile's exact scheduler, admission, publication, callback, native-feedback
and lifetime records remain enabled. Reason-0 feedback COMPLETE/REJECT events are retained.

The OWNER_PROGRESS analyzer emits `owner_wait_observations.csv` and
`producer_capacity_waits.csv`. Reason 301 uses a diagnostic attempt identity and exact source
identity. Its SPAN_BEGIN/STATE/SPAN_END records cover immediate availability as well as every
existing timeout, interruption, stop, closure, paused-satisfied, and reservation outcome. A
capacity snapshot not emitted because paused output was already satisfied remains explicitly
`UNKNOWN_OR_NOT_SAMPLED`. The wait report correlates generation notifications only when signal
instance and generation match. It preserves multiple possible notifiers and labels readiness
during the wait UNKNOWN; an earlier scheduler decision describes only its exact snapshot. The
signal's process-local address is a diagnostic correlation key, not an ownership identity.

`SLOT_ADMISSION` is a separate opt-in profile for exact source/slot/admission/GPU/output/native
presentation joins. It records from recorder initialization through normal process shutdown; a
safe mid-session arm/disarm API does not exist because the recorder has no authoritative
snapshot/reset contract for outstanding work. A supervised direct-media Kodi launch can avoid a
long menu preamble while still recording before the first picture transaction. The strict
validator rejects overwritten or otherwise incomplete captures. The profile filters repeated GUI
GUI-output and PresentRender owner snapshots (reasons 343–347), per-predicate CanPresent detail
(reason 283), callback-gate polling, selected
owner-entry snapshots, video detail records, and queue-lock timing; it retains source selection,
resource-admission events, target ownership, submissions/completions, output lifecycles,
publication, native WSI/feedback, revocation, and terminal events. See the Desktop S0-D.1 coverage
matrix and physical runbook for per-group policy and bounded capture guidance.

`RENDERER_COMPARISON` retains renderer-independent application/RenderManager source progression,
source-bound backend `RenderUpdate` spans, callback-gate and Wayland feedback milestones, and a
bounded set of backend output/submission lifecycle events. Backend-specific records remain tagged
by component; this profile does not reinterpret an OpenGL draw as a Vulkan output publication.
RenderManager reasons 300/302 retain the exact shared scheduler clock/resource snapshot, 301 retains
the exact source-slot producer-admission span, and 360/361 bracket the same selected-frame backend
call under either renderer.
Wayland reasons 362/363 describe EGL swap versus callback-only commit; reasons 364/365 preserve the
protocol feedback ID and reported presentation clock facts. Capacity must still be validated from
the actual capture header; no fixed event-count guarantee is implied.
The analyzer writes `renderer_comparison_timeline.csv` with exact within-run RenderManager
backend spans, EGL opportunity/result rows and Wayland feedback rows. EGL opportunity and protocol
feedback join by feedback ID; Vulkan source/native joins remain in the existing presenter reports.
Independent runs must be compared by media PTS/order and within-run intervals, not raw host-clock
origins or process-local source counters. `pts_dvd_time` is the source PTS as Kodi's DVD-time
double (normally microseconds), not seconds or a host timestamp. No GPU/host conversion is implied.

`GUI_NAVIGATION` retains the sparse input/action dispatch (including before/after window and
focus identities) and GUI-content records, GUI-navigation
composition records, exact composition submit/completion tokens, exact Vulkan output
submit/completion tokens, correlated WSI enqueue records, and Wayland PRESENTED/DISCARDED
feedback. Action-dispatch records include window and focus before/after identities; the profile
does not enable a per-frame GUI-window inventory. Navigation records are bounded to eight samples
per stage and exact watermark. Feedback remains at display cadence because it carries the
compositor feedback identity. The collector preflight prints the selected profile, enabled event
families, capacity, text-diagnostics setting, executable SHA-256, and source HEAD/diff identities.
After capture it asks whether Home navigation was exercised and fails diagnostic qualification if
any required correlation family is absent. A conservative estimate is below 20,000 records for
100 navigation watermarks plus 40 seconds of 144 Hz feedback; use the actual attempted, retained,
overwritten, and dropped counters for each run. Broad per-frame ownership and GUI process/render
families are excluded.

`FULL` is the superset profile: watermark-bounded GUI navigation snapshot submissions and
typed Vulkan command-stage associations are retained in FULL as well as in the focused
profiles. The GUI navigation snapshot cap remains eight observations per stage and exact
watermark; this corrects the former call-site gate that omitted these records from FULL even
though FULL accepts all recorder event families.

`VIDEO_QUALIFICATION` is explicitly selected with `KODI_VULKAN_FLIGHT_PROFILE=VIDEO_QUALIFICATION`.
Strict qualification is currently supported for Vulkan, whose structured producers provide the
required FQ, contributor, libplacebo-submit and PQ/WSI lineage. GL can select the same profile only
with `KODI_FLIGHT_NON_QUALIFICATION=1`; this records the existing GL FEL/libplacebo and decoder
messages in `kodi.log`/`console.log`, but the archive is always marked
`NOT_QUALIFIED_DIAGNOSTIC`. The GL log path should be enabled with
`--diagnostics=video,color,ownership,output,presentation`. This is the supported mode for the
current GL+VAAPI visual FEL diagnostic; it does not claim BL/EL pixel hashes or verified output
pixels.

`VIDEO_QUALIFICATION` retains the exact authorized processing operation, a source-bound RPU
metadata status/role/payload-length record, and contributor identities,
signal-envelope decision, producer work spans, libplacebo execution, PQ output submission and
completion, WSI submission and PRESENTED/DISCARDED feedback, and lifecycle/rejection/revocation
transitions. It also requires the sparse composition-start, exact video-frame resolution,
frame-transfer, and paired resolution-state observations (reasons 245–248), deduplicated by
source/ticket/target/generation/result before slot reservation. It filters known unchanged poll
records before reserving slots: Wayland reason 283,
RUNTIME reason 260 inventories, producer pool/reader/queue-lock observations, and
VIDEO_DIAGNOSTIC owner-opportunity polls (reasons 240–244 and 249). It does not filter rejection
or revocation records. The
collector requires every positive lineage family to appear and rejects any overwrite or loss; a
healthy capture need not emit a failure record.

`AV_STARTUP_QUALIFICATION` extends that video chain with bounded audio and shared-startup
evidence. It records timeline resets, the audio/video clock-frontier choice, sent resyncs, audio
reset decisions, demux packet admission/drop, codec input/output, ActiveAE submission and
PLAYER_STARTED, sink handoff/backend outcomes, sink-open results, audio transport terminal states, physical audio
receipts where the backend exposes them, and changed PipeWire underrun counts sampled outside its
real-time callback. Existing stream/timeline, packet sequence, renderer/runtime, target and WSI
identities remain separate; no replacement cross-subsystem authority ID is introduced. Repeated
RenderEx spans, PQ/WSI readiness snapshots, GUI redraw inventories and pool-selection snapshots are
filtered before slot reservation. Exact video FQ, source-work, PQ, WSI submission, feedback,
rejection, revocation and lifecycle records remain selected. The collector requires the video
lineage plus timeline, clock decision/resync, audio packet/codec, ActiveAE, sink handoff/backend
and sink-open families. Absence of a successful physical receipt is reported as a zero-count
outcome rather than treated as proof of playback. The 4,000,000-slot capacity remains bounded and
the capture is invalid if any selected event is overwritten, dropped, or fails to write. A replay
of the preserved 0uhlWi retained rows yields about 2.95 million AV-profile video rows before
adding successful audio records; that estimate comes from an already truncated trace, not a
capacity guarantee. Check the recorder counters and family counts for every capture.
`CDVDMsgGeneralSynchronize` emits sparse `AUDIO_SYNC_BARRIER` events (reason 610): barrier
creation, the first arrival of each participant, each wait outcome, local-timeout message
requeue/internal retry, and abort. Outcome values distinguish local timeout, all participants
arrived and global timeout; the required and arrived participant masks identify any missing
audio/video participant. Facts carry the barrier and per-wait diagnostic IDs, playback timeline,
trigger ID/kind, timeout bounds and wait-start monotonic timestamp. A synchronized flush reuses
the exact trigger ID in its timeline-boundary event; demux synchronization and message-queue drain
use distinct trigger kinds. Unchanged retry-entry snapshots are suppressed, while every timeout
and abnormal exit remains recorded. The collector now requires this family for AV startup
qualification when at least one barrier record proves it was exercised. If no barrier event was
recorded, the validator reports `NOT_EXERCISED` only when the build sidecar and exact source
fingerprint prove the barrier producer was present; otherwise the capture is `SOURCE_UNVERIFIED`.

ActiveAE emits bounded `AUDIO_SYNC_CORRECTION` observations (reason 613) only on a fresh
correction window or sync-state change, with a 512-event process cap. Facts are stream ID, exact
submission generation/sequence, clock timeline generation, sync state at entry/after decision,
observed and residual error, correction delta, last sync error, source ordinal, and submission
class. Result values identify mute, RAW negative correction, RAW positive pause, or PCM adjustment.
This is decision evidence, not an additional clock or playback authority.

VIDEO/AV profiles additionally suppress consecutive identical readiness/reconciliation
observations at the recorder ingress. The comparison omits only per-poll opportunity/iteration IDs;
it retains the first observation, every changed result or reason, and changes to the exact runtime,
source, target, ticket, surface, callback, lease and generation fields carried by each producer.
The fixed per-thread comparison table is bounded and performs no allocation or locking. Real
submission, completion, presentation, failure and retirement records are not passed through this
deduplicator. Suppressed observations increment `filtered` before a storage slot is reserved.

Set `KODI_FLIGHT_NON_QUALIFICATION=1` only for an explicitly diagnostic capture where strict
build/source provenance or a backend's structured event coverage is unavailable. Diagnostic
archives preserve the actual executable hash, Build ID, runtime Git identity, source snapshot and
precise provenance mismatch values, but always remain `NOT_QUALIFIED_DIAGNOSTIC`; missing values
are recorded as unavailable rather than inferred. Strict captures fail preflight with the specific
build-record and observed-source values.

Each `kodi` build writes `<binary>.build-provenance.json` after linking. It binds the executable
SHA-256 and ELF Build ID to the embedded Kodi identity, source HEAD, tracked diff, untracked source
content and dirty-source fingerprint. Qualification-profile preflight and archive validation fail
closed if that sidecar does not match the launched executable and current source. The collector
preserves a raw archive first, then writes `qualification-summary.json` and a status that separates
`CAPTURED` from `VALID_FOR_QUALIFICATION`; zero loss and complete evidence are required for the
latter.

Database and memory performance captures retain the collector's once-per-second process and
system metrics. /proc process status records VmRSS, VmHWM, VmData, and the kernel's RssAnon,
RssFile, and RssShmem buckets; DRM fdinfo and supported driver telemetry are captured separately
for per-process and device GPU-memory evidence. These kernel accounting buckets are resident-memory
observations, not allocator attribution. Use the separate heaptrack capture for allocation stacks
and live-allocation attribution; its timings are not production baselines.

On POSIX, a sibling `<path>.flightbin` is a preallocated `MAP_SHARED` sidecar. The recorder
persists its format header at initialization and then uses ordinary mapped stores and atomic
slot stamps. It does no per-event file I/O, `msync`, GPU synchronization, formatting, allocation,
or waiting on the renderer/Wayland threads. The page-cache mapping survives process abort or
segmentation fault while the OS remains running; it does not promise survival of power loss,
kernel failure, storage failure, or torn in-progress events. A dedicated aborting child-process
test checks event identities/order, prefix/tail recovery, last sequence, and explicit loss. The
analyzer never calls such a partial capture complete. Normal exit additionally writes JSONL.

The supervised collector now defaults to a private sidecar directory under `XDG_RUNTIME_DIR`.
It requires that the directory is owned by the current user, has private permissions, is on a
`tmpfs` mount, and has space for `80 + capacity * 136` bytes plus a 128 MiB reserve. The total
sidecar-plus-reserve budget is capped at 1 GiB; an optional perf trace reserves another 256 MiB.
The collector exports `KODI_VULKAN_FLIGHT_RECORDER_SIDECAR` and
`KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR=1`; the recorder fails closed to disabled recording
instead of silently using heap storage if that required mapping cannot be opened. Completed or
recoverable sidecar and metric files are copied into the evidence directory and archived before
the private tmpfs directory is removed. If copy or archive preservation fails, the runtime
directory is retained and its path is recorded for recovery. Tmpfs preflight failure stops before
Kodi starts. The documented explicit fallback is `--recorder-storage=disk`; its manifest labels
the run disk-backed and never calls it tmpfs-isolated.

The JSONL file remains at the evidence path. Source inspection shows that it is serialized only
from the process `atexit` handler, after runtime shutdown, rather than during playback. The active
record path is the mapped sidecar; its writes are ordinary shared-memory stores. The collector
records both paths and filesystems. This bounds tmpfs use to the fixed sidecar and low-rate
metrics rather than duplicating the much larger JSONL serialization in memory.

`record_capture_metrics.py` samples once per second with monotonic timestamps: dirty/writeback
pages, I/O PSI totals/averages, Kodi process I/O counters, recorder attempted/overwritten/failure
counters from the sidecar header, Kodi `VmRSS`/`VmHWM`, and remaining space on the recorder
filesystem. Metrics are small and are written to the private runtime directory during tmpfs
capture, then copied into the raw archive. Optional `--perf-kernel[=SECONDS]` captures
`block_rq_issue`, `sched_switch`,
`sched_wakeup`, and `sched_waking` for at most 60 seconds, with a 256 MiB file-size limit. It
records available tracepoint schemas, the Kodi PID/TID set at attach, perf permissions/status and
raw perf data. Scheduler events are filtered to the enumerated Kodi TIDs; block issue is global
because writeback may execute in a worker context. The scheduler filter covers only threads
present when perf attaches; threads created later are not guaranteed to be included. Missing
perf, tracepoints or permissions are recorded as unavailable/failed and do not invalidate the
basic flight. A perf trace is optional and can itself perturb scheduling; it is not enabled for
ordinary flights.

The collector validates the JSONL row count against the recorder header, checks sidecar layout
and counter agreement, requires a present video-path trace, and rejects overwrites, uncommitted
events, writer failures, malformed headers and missing sidecars. The raw archive is still created
before this qualification failure is returned.

The offline analyzer accepts JSONL and prefers the sidecar when present. Outputs include a
chronological raw timeline, exact-source `frame_pipeline.csv`, human-readable `report.md`, frame
lifecycle, `scheduler_timing.csv`, source/ticket-linked `gpu_command_timing.csv`, command ownership, PQ output-slot lifecycle,
output-environment/coordinator timeline, `playback_control.csv`, `playback_segments.csv`,
`frame_stage_latency_summary.csv`, audio event timeline, first reject/defer report, and summary.
Producer output also includes `video_producer_hot_path.csv`, a per-stage percentile summary, and
`video_producer_submission_reconciliation.csv`, which joins exact source/ticket phases to the outer
RenderManager submission interval.

The producer target pool records `CAPACITY_SNAPSHOT` (reason 40) only on an actual bounded-pool
exhaustion. Its `snapshot_identity` links one `CAPACITY_ENTRY` (41) per materialized pool entry and
the exact `CAPACITY_READER` (42) records owned by each target. `producer_capacity_exhaustion.csv`
joins exclusively on that snapshot identity plus entry index; it lists each occupied pool state,
source/slot/target generation, borrow count, and reader type/identity/state. Reader types distinguish
producer render use, presentation use and preparation read. Pool transitions (reasons 43–47, 49–50)
record reserve, commit, release request, cancellation, exact reclaim-to-FREE, stable promotion and
presentation-use marking. `RESERVATION_RESULT` (48) carries the exact attempted source/ticket and
target identity. Generic render-target ownership records do not themselves own the numeric backend
completion token; where that token matters, join the source/work generation to the exact producer
completion/timeline record. The analyzer deliberately does not fill it by timing proximity.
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
its completion. With the recorder enabled, the real libplacebo Vulkan import receives a custom
`get_proc_addr` that interposes only `vkQueueSubmit`, `vkQueueSubmit2`, and
`vkQueueSubmit2KHR`. Each wrapper records the exact queue, queue-local sequence, command buffers,
waits/signals, timeline values when supplied, stage masks, fence, API, host entry timestamp and
native `VkResult`, then returns that result unchanged. All other Vulkan entry points resolve through
the original loader. A stable execution-context ID is joined to the physical-device/context
generation; source/ticket is attached only when the existing synchronous Kodi work-ticket trace
scope is active, keyed by execution ID and queue sequence. No source is inferred from timestamp
proximity. These are host submit observations, not GPU execution timestamps or completion evidence.
Completion remains the separate exact timeline poll/reconcile observation. When the recorder is
disabled, the original loader proc-address path is passed directly to libplacebo.

`vulkan_submission_dependencies.csv` records each Kodi `vkQueueSubmit` through the command pool and
completion-marker authority, with a queue-local sequence, queue handle/family/index, command
recording instance, runtime/context, result, completion value, and one row for every binary/timeline
wait and signal (including semaphore handle, value, and wait stage mask). A source-binding record
joins PQ conversion and native presentation commands to exact S/I/G, ticket and output target; the
composition executor already records the same command-instance/source/ticket mapping. Marker-only
submits are explicit, and plain command submissions link to their subsequently submitted completion
marker by both queue-local sequence and command instance. Queue handles are process-local identifiers,
not portable device identities. Libplacebo rows use record types `libplacebo_submission`,
`libplacebo_command`, `libplacebo_wait`, and `libplacebo_signal` in the same CSV, with
`execution_id`, submit API, native result, and exact source/ticket only when explicitly bound.
`libplacebo_execution_contexts.csv` maps the execution ID to the Vulkan physical-device identity,
context generation and queue coordinate. A legacy `VkTimelineSemaphoreSubmitInfo` means a value
was supplied; it does not by itself classify the semaphore handle as timeline versus binary.
Wayland acquire reason 101 now includes the exact acquire-semaphore handle in facts[10], and present
reason 100 includes the exact render-finished wait semaphore and present-queue handle in facts[8:10].
This permits an exact semaphore-handle join from acquire → presentation-copy submit → present.

`queue_gap_analysis.csv` reports long same-queue intervals between timestamped Kodi command
buffers, retaining host completion-observation and GPU timestamp gaps as separate clock domains.
It joins the next composition to its exact command recording and source/ticket, includes
intervening Kodi and libplacebo queue submissions, and lists the recorded dependency edges for
that composition. Owner eligibility/action fields come only from matching source/ticket
`RUNTIME_PROGRESS_CALL` facts. Cause labels are conservative: a libplacebo submission proves
queue work was submitted, not that it executed for the full interval; absent dependency or
eligibility evidence remains unknown rather than attributed by timestamp proximity.

`shutdown_presentation_ownership.csv` snapshots exact PQ presentation requests still owned when
runtime quiescence is waiting. It joins source/ticket, target slot/generation, acquired swapchain
image generation, presentation-copy command/completion, native present fence/operation, and
acquire synchronization handle and matching callback feedback ID. The acquire handle is labeled
as a generic sync handle because the production path can record either its acquire semaphore or
host-observable acquire fence; the executor snapshot separately records the fence handle.
A matching PRESENTED/DISCARDED callback is separate from WSI image
release. Release is reported only from the exact present-fence completion event or exact
reacquisition of the same image generation; otherwise it remains explicitly unknown or pending.
Rows are observational snapshots and do not imply terminalization or grant release authority.
Only requests with a shutdown snapshot event are reported; the analyzer does not infer missing
ownership rows from unrelated events.

When the selected queue family reports nonzero `timestampValidBits`, the device reports a positive
`timestampPeriod`, and the opt-in recorder is enabled during command-pool initialization, each Kodi
command buffer receives TOP_OF_PIPE and BOTTOM_OF_PIPE timestamp queries. Results are read only
after the exact completion token is observed complete, with no WAIT flag or GPU wait added. The
analyzer writes raw ticks, valid-bit width, period, command duration, and the same-queue gap from the
previous timestamped command. These timestamps bound the whole command buffer; explicit semaphore
edges remain the authority for identifying waits, and TOP_OF_PIPE is not claimed to be a precise
post-semaphore start for every wait stage. The host completion-poll interval remains a separate
observation bound. Query-pool creation failure or unsupported timestamps is recorded as capability
state and does not fail command-pool initialization.

Queued VIDEO_GUI preparation bridge observations use `VIDEO_PRODUCER` reasons 210–226. Reason 210
is a transition-keyed empty-candidate observation: its source, ticket, slot, renderer and work fields
are zero because no producer candidate exists; facts 8–11 carry runtime generation, execution
context generation, presentation-target generation and runtime owner. The owner emits it once per
unchanged empty state, and a changed owner/runtime/target context creates a new observation. Other
reasons retain the exact producer ticket and source tuple. This makes an absent candidate distinct
from an owner bridge that was not visited, without borrowing CURRENT identity or logging per frame.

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
VIDEO_DIAGNOSTIC reason 242 records each VIDEO_ONLY presenter readiness evaluation (including
repeated checks): result 1 is READY; 2–12 identify the exact first blocker. Its facts join the
completed output source/ticket, RenderManager CURRENT source/ticket, and runtime owner/generation.
This event observes the result already selected by the production predicate; it does not
reimplement readiness or confer presentation authority.
Reason 243 records the exact duration of the existing source-correlated Wayland frame-callback
pacing call between the two readiness checks, so publication-to-native delay can be separated
from owner execution time without adding a wait or changing pacing.
Reason 244 records every steady-state PresentRender current-T reconciliation opportunity without
deduplicating repeated sources. `result` is the exact observation category; facts preserve the
CURRENT source/ticket, pending or retained producer source/ticket, the production reconciliation
status and pending count, plus before/after producer transaction, submission and exact-T state.
The analyzer joins the next same-thread continuation-mask record where available and writes
`current_t_reconciliation.csv`. In that continuation mask, bit zero now means exact CURRENT-T
readiness, while the result records whether progression was actually admitted; remaining bits
show whether the other continuation guards passed. The reconciliation record separately retains
whether a producer completion was polled and reconciled. A PENDING status is genuine provider
evidence; absence of a poll is never interpreted as completion.
Reason 208 records the exact PQ output selected immediately before the presentation executor may
consume the single-consumer publication. Its feedback ID preserves source and slot lineage if the
later presenter-disposition event occurs after `ReadyOutput()` is empty.

Kodi's high-level presenter disposition uses `WAYLAND_PRESENT` reason 110 for the PQ route and
111 for another presenter route. These records include the completed source identity, candidate,
runtime, target, scheduler-current frame, feedback ID, and readiness result. Reason 100 is the
lower-level `vkQueuePresentKHR` boundary and intentionally has no video source identity. The
analyzer uses only the source-bearing Kodi disposition for source/current comparisons; it does
not misclassify source-less low-level queue records as source-less PQ output.

`WAYLAND_PRESENT` reason 0 callback records use schema version 1 in `facts[9]`:
`[feedbackId, authorityIdentity, callbackArrivalMonotonicNs, compositorTimestampNs,
refreshIntervalNs, compositorSequence, presentationFlags, presentationClockId,
timestampValid, schemaVersion, recorderClockId, presentationClockKnown]`. Discarded feedback has
no compositor timestamp, refresh interval, or sequence. `callbackArrivalMonotonicNs` is sampled
at callback entry; it is not a substitute for the compositor timestamp. The recorder uses
`CLOCK_MONOTONIC` on Linux. The analyzer computes physical phase only when the compositor has
reported its clock ID and that ID matches the recorder clock ID; otherwise raw timestamp/clock
identity remain available while physical phase stays blank. The protocol-provided compositor
timestamp is preserved unchanged.

`wayland_frame_callback_timeline.csv` joins each existing frame-callback request, its actual
`on_done` wake and every 50 ms owner wait using a recorder-local diagnostic generation.
`wait_outcome` is the actual `CEvent::Wait` result (`TIMEOUT` or `SIGNALED`), not an inferred
wakeup. Native-present and high-level presenter events between request and callback are temporal
counts only, not protocol commit associations. The actual Wayland/Vulkan commit identity remains
unavailable.

`physical_presentation.csv` joins accepted high-level native presenter attempts to callback
records using the exact feedback ID. Native attempt ID is the flight event sequence. Source work
ticket is joined from the exact source-bearing PQ completion record; target slot/generations are
joined from the output-selection record. RenderManager PTS/media-time snapshots are in DVD clock
units (1,000,000 units/second); projected PTS monotonic is derived from the snapshot's monotonic
time, media time, PTS and playback speed. `physical_presentation` in `report.json` reports
timestamp-phase, callback-delivery, physical-interval and refresh-sequence distributions, source
ordering, and the fraction of measured sequence steps that are two or three refreshes. Use
`--presentation-start-ns` and `--presentation-end-ns` to restrict this analysis to a steady
interval using RenderManager CURRENT monotonic time when available. Legacy callback-only records
remain joinable by ID but do not provide compositor phase.

`VIDEO_QUALIFICATION` also retains two activation-time `WAYLAND_PRESENT` state records,
`FlightWaylandOutputDiagnosticReason::OUTPUT_SELECTION` (350) and `REALIZED_CONTRACT` (351).
The analyzer emits `wayland_output_routing.csv`, joined by runtime owner/generation and exact
surface/swapchain generation. The selection record carries the surface's unique entered
`wl_output` global name, the FNV-1a-64 hash of its backend connector ID, display-output and
output-environment generations, the captured capability query and its policy-snapshot match,
plus output-policy identity. The realized-contract record carries the successful swapchain's
signal, encoding, primaries, transfer, range, depth and authority facts. The analyzer joins
`VulkanWaylandSwapchain` reason-100 `vkQueuePresentKHR` records by exact surface and swapchain
generations to expose the actual per-generation `VkFormat`, `VkColorSpaceKHR`, image generation
and image-index values. Reason 100 has no runtime-owner field, so this is a resource-identity
join, not a timestamp join. Vulkan WSI accepts the selected format/color-space tuple at swapchain
creation; these records do not claim the television's final electrical signalling. The query's
HDR bits are client-observed colour-manager capabilities; `effective_kodi_hdr_enabled` is the
Kodi policy snapshot, not a direct KWin or display-panel HDR-mode observation.

The same profile writes `video_color_policy_decisions.csv` with the exact per-source
`hdrOutputPreference`, `display.hdrOutputRouteEnabled`, tone-map method and `CanToneMap()` evaluation/result,
alongside source and policy generations and the selected route. It also writes
`wayland_image_description_presentations.csv`: the full candidate image-description identity
when attachment reaches `MARSHALLED`, then its exact identity binding to feedback ID and WSI
surface/swapchain/present serial, joined to reason-100 `vkQueuePresentKHR` and reason-318
presentation feedback. The feedback ID is carried by the same synchronous pre-present binding
callback and the later feedback event. The analyzer additionally joins the result-2 reason-118
WSI-owned local commit trace by feedback, surface, swapchain, runtime and target identities.
Other reason-118 results describe separate Kodi-issued commits and are never joined through their
application-iteration field. Vulkan WSI does not expose its internal protocol-level
`wl_surface.commit` request serial, so the raw protocol identity remains unavailable. No
timestamp-based association is made.

## Other recorded boundaries

- Decoder output/admission, accepted video frame and RenderManager slot/current transitions.
- Video renderer target-T qualification, composition/PQ output submission and completion.
- Vulkan command recording origin, queue-local submit order, semaphore dependency edges, optional
  supported GPU timestamp brackets and consumed completion identity.
- `gpu_command_timing.csv` and `cadence_timing_breakdown.csv` include one bounded exact-command
  completion-poll summary: poll opportunities, pending results, first/last pending poll, and the
  maximum interval between poll starts. No event is emitted for each poll; unresolved submissions
  remain distinguishable from completed commands and are not inferred complete.
- `cadence_timing_breakdown.csv` joins source-stage host times to the next observed CURRENT
  transition and reports remaining host-clock margin. Queue-local GPU ticks and host monotonic
  timestamps remain separate unless a calibrated-correlation record is present; the analyzer does
  not infer GPU start latency from incomparable clocks.
- Shutdown `shutdown_owner_admission.csv` snapshots are observations of existing ColorManager and
  Wayland owners only. Bounded accepted task IDs carry diagnostic purpose labels (or UNKNOWN); they
  grant no close, retirement, or release authority. GUI retirement rows include the exact owner
  instance; final-shutdown progress rows identify the first unmet predicate or the exact
  `CompleteGuiCompositeRetirement` status. These records report calls already made by the existing
  owner path and never initiate or authorize retirement.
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

## VIDEO_ONLY diagnostic comparison

The Vulkan-only startup selector is `KODI_VULKAN_VIDEO_MODE`; it defaults to `NORMAL`, and only
the exact value `VIDEO_ONLY` opts in. The value is immutable within the process. During active
video, VIDEO_ONLY suppresses new GUI frame admission, initial GUI target materialization and
Vulkan GUI draw-sink submissions. The GUI executor is still polled to reconcile work and release
any GUI leases admitted before the playback-mode boundary. GUI_ONLY navigation before and after
video remains enabled. GUI traversal may still perform application-side CPU work, so this
experiment isolates Vulkan GUI target production and VIDEO_GUI composition, not all GUI update
or traversal CPU cost.

VIDEO_ONLY is a **conversion route**, not a direct PQ input. The video producer publishes an exact
sampled Vulkan T image in the qualified linear working domain, with source/ticket, target/image
generation and completion/read ownership. The PQ graph does not accept that T image: its input
contract requires the completion-tracked `VulkanCompositionTargetPool` target and a transform
bound to that exact target identity/layout/domain. A dedicated one-input VIDEO_ONLY fragment pass
applies the canonical source crop, destination geometry, rotation and sampling into the existing
`R16G16B16A16_SFLOAT` linear composition target. It binds no GUI descriptor, lease, image, content
generation or GUI reference-white authority. The ordinary PQ executor, output target, native
permit, Vulkan present and Wayland feedback path remain unchanged. Conversion cost remains part of
the diagnostic and is not mislabeled as direct input.

The collector saves the resolved mode in `kodi/video-diagnostic-config.txt`, the process
environment and command line, and saves HEAD plus hashes of the captured tracked diff and
untracked-source archive in `source-tree-provenance.txt`. The analyzer writes
`video_diagnostic_mode.csv`: a flight-mode selection record, exact source/ticket mode records,
and GUI-suppression transitions. It separately counts VIDEO_ONLY conversion submissions and
flags a VIDEO_GUI submission for a source explicitly classified VIDEO_ONLY. A flight with such a
same-source violation is not a valid VIDEO_ONLY comparison.

For comparable A1 NORMAL, B VIDEO_ONLY, A2 NORMAL flights, use the collector's actual renderer,
decoder and GUI options. It remains interactive and will not launch Kodi until confirmed:

```bash
KODI_VULKAN_VIDEO_MODE=NORMAL tools/vulkan-flight/collect-fedora-wayland.sh --renderer=vulkan --decode=vulkan --gui=sdr
KODI_VULKAN_VIDEO_MODE=VIDEO_ONLY tools/vulkan-flight/collect-fedora-wayland.sh --renderer=vulkan --decode=vulkan --gui=sdr
KODI_VULKAN_VIDEO_MODE=NORMAL tools/vulkan-flight/collect-fedora-wayland.sh --renderer=vulkan --decode=vulkan --gui=sdr
```

Use the same HDR10 reference file, output resolution/refresh/HDR mode and playback interaction
for all three. Confirm the archive's `selected_mode`, source HEAD/diff fingerprints, runtime
selection evidence, and analyzer's zero VIDEO_GUI violation count before comparing rates.
# GUI semantic-to-presentation provenance

Component 22 (`gui_output_lifecycle`) carries immutable links from the GUI snapshot consumed
by an accepted output transaction. Reasons 101/102 record SDR/PQ publication; reasons 103/104 record
accepted SDR/PQ native presentation attempts. These are deliberately disjoint from reasons 1–6
used by GUI preparation and candidate events. Publication records carry output identity and
target generation followed by GUI pool/slot/slot-generation/target-generation, content
generation, and the navigation mutation identity captured with that completed GUI target.
Native-attempt records carry the same output and GUI identities plus the exact feedback ID.
The analyzer writes `gui_semantic_presentation.csv`, joining these records to compositor
feedback by feedback ID. The output row's content generation is not inferred from current GUI
state. Old captures without component-22 records remain historically unjoined; zero semantic
mutation/input fields on a completed GUI snapshot are classified as missing semantic linkage,
not as malformed target identity.

## FQ-F operation signatures and Stage 11 matrix

`operation_signature.py` validates strict schema `fqop-v1` descriptors and hashes the canonical
operation contract. Its allowlist includes processing/fallback/reconstruction, exact contributor
topology and RPU binding, representation/packing, field realization/cadence, output/envelope
rule and required backend capabilities. Source labels, decoder/import paths, frame identities
and generations are associated evidence only; the signature is descriptive and is never used as
an admission whitelist.

`stage11_operation_matrix.py` reads `stage11_operation_catalog.json` and optional JSONL exact
evidence. It generates deterministic JSON and Markdown. Evidence levels SOURCE, REGRESSION,
EXECUTION, PRESENTATION and VISUAL remain separate. Execution records require exact source,
decoder epoch, runtime owner, renderer generation, ticket and target identities. Presentation
requires the exact output and a matching PRESENTED feedback identity; visual evidence requires
an explicit observation reference and method. Missing evidence stays NOT_ESTABLISHED. Current
source-path notes and operator-reported playback observations are not promoted into pixel or
presentation qualification. See docs/fq/FQ_E_F_COMPLETION.md for the catalog meaning and known
Profile 20 / Vulkan field gaps.
