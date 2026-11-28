# G5-T recorder event contract

G5-T keeps recorder schema 4 and appends GUI path reason IDs 67–76. Each record keeps the
existing twelve `uint64_t` facts. Reason IDs and existing event payloads are not redefined.
The `GUI_CAUSALITY` profile (profile ID 10) admits only the new GUI/application causal events,
owner wake boundaries, GUI target generation/completion, exact GUI composition admission, and
matching Wayland feedback outcomes.

## T1 GUI causality

All newly emitted GUI events use component `GUI_APPLICATION` (21), except composition admission
which uses the existing `COMPOSITION` component. Event result fields are listed separately from
facts.

| Reason | Event/result | Facts 0–11 |
|---|---|---|
| 16 `GUI_DIRTY_INVALIDATION` (existing) | `STATE`, 1 | diagnostic ID, application iteration, active window, input identity, explicit-invalidation marker, remaining facts zero |
| 67 `GUI_CONTROL_DIRTY_TRANSITION` | `STATE`, resulting dirty bits | diagnostic ID, parent window, control ID, control type, previous dirty bits, resulting dirty bits, requested bits, parent control ID, application iteration, then zeroes |
| 68 `GUI_CONTROL_PROCESS_CAUSE` | `STATE`, resulting dirty bits or 1 for window-manager propagation | Control processing: diagnostic ID, application iteration, parent window, control ID, control type, animated, culling changed, entry dirty bits, entry invalidated, render region changed, fact 10 packs integer width in the low 32 bits and height in the high 32 bits, fact 11 is process time ms. `MarkDirty()` propagation is manager-to-target: diagnostic ID, active-window context, destination dialog ID (zero when the active window is the target), dialog flag, integer rectangle x1/y1/x2/y2, application iteration, zeroes and marker `0x47554950524f50` in fact 11. It is not AfterRender dialog-to-window propagation. |
| 69 `GUI_WINDOW_DIRTY_CONTRIBUTION` | `STATE`, contributed region count (zero is an observed zero) | fact 0 diagnostic ID, fact 1 process time ms, fact 2 window ID, fact 3 dialog running, facts 4/5 dirty-region-list size before/after, facts 6–9 integer bounding box x1/y1/x2/y2, fact 10 reserved zero, fact 11 **application iteration**. |
| 70 `GUI_INVALIDATION_LATCH` | `STATE`, 1 for set or 0 for consume | diagnostic ID, application iteration, latch kind (1 unrendered GUI, 2 pending invalidation), transition (1 set, 0 consume), source (1 dialog registration, 2 dirty GUI process, 3 explicit `MarkDirty`, 4 render consumes pending invalidation, 5 reconstruction restore), window ID, dirty-region count, integer rectangle x1/y1/x2/y2 where applicable, then zeroes |
| 71 `GUI_WINDOW_LIFECYCLE` | `STATE`, 1 add or 0 remove | diagnostic ID, dialog ID, active window, active-dialog count, zero, application iteration, then zeroes |
| 72 `GUI_RECONSTRUCTION_DISPOSITION` | `STATE`, 1 rendered or 0 not rendered | diagnostic ID, application iteration, previously unrendered, rendered, unrendered restored, buffer age, dirty-region count, active window, video OSD visible, zeroes |
| 73 `GUI_RETENTION_ELIGIBILITY` | `STATE`, 1 retained or 0 rejected | diagnostic ID, application iteration, retention enabled, evaluated predicate mask, passed mask, first failed predicate ID (`0xff` means none), retained, fullscreen video, active window, GUI scheduled, forced reconstruction, native Vulkan retention |
| 77 `GUI_DIALOG_AFTER_RENDER_PROPAGATION` | `STATE`, 1 for the existing propagation | diagnostic ID, application iteration, source dialog ID, destination active-window ID, source dialog dirty-state bits, destination dirty-state bits after propagation, then zeroes |
| 78 `GUI_UNRENDERED_CHECK` | `STATE`, result is the unrendered authority ID (0 means clean) | diagnostic ID, application iteration, authority ID, rejecting window ID (zero when none), evaluated mask, pending-invalidation state, unrendered-latch state, dirty-region count, fullscreen state, standard OSD state, companion-dialog state, number of companion dialogs examined |
| 79 `GUI_INACTIVE_DIALOG_PROCESS_SUMMARY` | `STATE`, result is inactive dialog processing calls | diagnostic ID, application iteration, inactive-dialog processing calls, zero-contribution calls, calls contributing regions, dirty-region count, then zeroes |

Retention predicate bit positions are stable and ordered: 0 GUI scheduled; 1 no forced
reconstruction; 2 fullscreen video; 3 retention enabled; 4 video rendering; 5 not player menu;
6 no player GUI work; 7 no previous player GUI work; 8 output not blocked; 9 no unrendered GUI
changes; 10 stable OSD; 11 stereo off; 12 dirty visualization off; 13 smart redraw off; 14 video
layer; 15 backend retained composite. A clear evaluated bit means **not evaluated**, not false.
The first failed predicate is the existing short-circuit decision; telemetry does not re-run it.

The profile also includes existing reason 25 GUI content-generation events, reason 28 GUI target
completion events, and exact reason 310 composition admission/rejection records. Composition
reason 310 facts 0 and 7–10 provide application iteration and GUI pool/slot/slot-generation/target
identity for matching GUI generation events. A reuse count is reported only when that exact
identity occurs across multiple application iterations; missing joins remain uncorrelated.

## T2 application scheduling and output waits

Predicate bits for reason 74 are in `FlightProducerWaitPredicate` in `FlightRecorder.h`. The
mask is the existing short-circuit runtime qualification followed by the scheduler's wait
eligibility check; a clear evaluated bit means **not evaluated**. Scheduler failure is bit 9;
bits 0–8 identify runtime-side failure. Producer detail is emitted only when the production
observation has already been acquired, so absent detail is not an empty producer state.

| Reason | Event/result | Facts 0–11 |
|---|---|---|
| 74 `APPLICATION_SCHEDULER_ELIGIBILITY` | `ADMIT` or `REJECT`; result 1/0 | diagnostic ID, application iteration, runtime owner identity, runtime generation, evaluated predicate mask, passed predicate mask, first failed predicate (255 if none), presentation feedback identity, progression calls this opportunity, producer observation status (0 if not obtained), producer work generation (0 if not observed), source sequence (0 if not observed) |
| 74 producer detail | `STATE`; result is producer observation status | application iteration, runtime owner identity, runtime generation, source epoch, source sequence, timeline generation, pending ticket authority generation, pending ticket value, work generation, producer state flags (bits 0–7: producer transaction, preparation resource, submission, bob, prepared read, read ownership, pending work ticket, prepared candidate ticket), execution-context generation, target generation |
| 75 `APPLICATION_WAKE_ATTRIBUTION` | `STATE`; result 1 if signalled | application iteration, wake generation snapshot, generation at return, notified, closed at return, elapsed ns, requested wait ns, wait flags (VIDEO_ADMISSION, OUTPUT, PRESENTATION_RELEASE, FRAME_CALLBACK, idle pass in bits 0–4; selection in bit 5; qualified queue-replenishment deferral in bit 6; execution-notification continuation in bit 7), pending frame callback identity, wake-port instance identity, zero, zero |
| 76 `APPLICATION_OUTPUT_WAIT` | `SPAN_BEGIN`; result 0 | span identity, application iteration, requested bound ns, wait flags (OUTPUT, PRESENTATION_FEEDBACK, VIDEO_ADMISSION, PRESENTATION_RELEASE, FRAME_CALLBACK in bits 0–4; bounded downstream SDR continuation in bit 5), pending frame callback identity, then zeroes |
| 76 `APPLICATION_OUTPUT_WAIT` | `SPAN_END`; result is `IdlePresentProgressWait` (0 unavailable, 1 progressed, 2 timed out) | span identity, application iteration, requested bound ns, actual elapsed ns, backend wait duration ns, runtime owner identity, runtime generation, execution-context generation, packed queue family/index, completion counter at entry (zero if not observed), awaited counter, wait-issued flag |

| 81 `APPLICATION_OWNER_CONTINUATION` | `STATE` application result: 1 no initial budget, 2 current budget/authority denied, 3 backend advanced but downstream wait no longer allowed, 4 downstream wait returned; `REJECT` backend result: 10 runtime/callback guard, 11 target lifecycle, 12 geometry/surface/reservation, 13 runtime/graph identity, 14 exact completion, 15 latch source mismatch, 16 accepted composition/output guard or progression; `ADMIT` backend result: 17 no unsubmitted latch, 18 exact unsubmitted latch; `STATE` backend result: 19 ordinary exact reconciliation attempted without downstream wait authority | application iteration, runtime owner identity, runtime generation, awaited completion counter, then zeroes |

Reason 81 records exact-completion decisions only. A backend `ADMIT` means the downstream
GPU dependency was established. Backend result 19 records an ordinary reconciliation attempt,
not proof of a new dependency or publication. No outcome grants native
presentation authority. Application result 4 records a returned downstream wait, not its success;
join reason 76 for the actual wait outcome. Independent execution notification continuation
uses reason 75 bit 7 for the subsequent work-signal wait rather than reason 76. The same
application iteration can contain multiple owner wait boundaries (reason 39); the analyzer
correlates them by iteration and the exact recorded wait-start timestamp.

Wake causes are joined against existing wake-notification records by wake-port instance and
generation range. Multiple matching causes are reported together; a single cause is not inferred.
Timeouts with no notification are explicit. For output spans, the backend captures the exact
runtime/timeline observation from the existing wait path; it performs no extra completion
query. `actual elapsed` includes owner-thread wrapper time; `backend wait duration` is separately
reported when the backend supplied it.

## Analyzer interpretation

Reason 78 authority IDs are: 0 clean; 1 unrendered latch; 2 dirty-region list; 3 pending
invalidation; 4 missing fullscreen window; 5 missing standard OSD window; 6 dirty fullscreen
window; 7 dirty standard OSD; 8 dirty companion dialog. Its evaluated mask bits 0–7 mean,
respectively: latch, dirty-region list, pending invalidation, fullscreen lookup, OSD lookup,
fullscreen dirty check, OSD dirty check, companion-dialog scan. A clear bit means the production
short circuit did not reach that observation. Pending invalidation is reported as its own reason
only when the existing dirty-region-list check is empty and the existing pending-invalidation
check causes the method to return true; earlier latch or dirty-region results remain authoritative.

For reason 78, facts 5 (pending invalidation) and 6 (unrendered latch) use 0/1 values; 2 means
not evaluated. Facts 8/9 encode window state as 0 missing, 1 clean, 2 dirty, 3 not evaluated.
Fact 10 encodes companion-dialog state as 1 rejecting dialog found, 2 scan completed without a
dirty dialog, 3 not evaluated. Fact 11 is the number of dialogs visited through the decision.

Reason 69 emits a per-window record for the active window and running dialogs, including zero
contributions. To avoid one zero record for every inactive dialog on every process pass, reason
79 emits one aggregate per pass with inactive-dialog processing, zero, contributing-call and
region counts. Inactive dialogs that actually contribute dirty regions still have a reason 69
per-window record. The analyzer reports that aggregate separately; it does not assign aggregate
zero calls to invented per-window identities.

Composition reason 310 `ADMIT` records alone contribute to GUI publication reuse. `REJECT`
records are reported separately in `gui_composition_rejections.csv`.

The analyzer writes a decoded latch lifecycle, per-window contribution totals (total calls,
zero calls, contributing calls, region count, and application-iteration IDs), inactive-dialog
aggregate, manager-to-target invalidation, and dialog-to-active-window propagation reports.
`gui_dialog_fullscreen_propagation.csv` is restricted to actual AfterRender propagation whose
destination is the fullscreen video window. Use `--gui-timeline-iteration N` (repeatable) or
`--gui-timeline-rejection-reason NAME_OR_ID` to select causal timeline iterations. Both selectors
may be combined. Without either option, the analyzer keeps its default first-20 relevant
iterations. Rejection-reason selection has no 20-iteration cap.

`gui_causality_coverage.json` distinguishes an archive with no G5-T instrumentation from an
instrumented archive with zero origins or rejections. Predicate tables count true, false and
unevaluated separately. Older schema 1–4 archives remain readable; absent G5-T event families
are reported as missing instrumentation rather than zero activity.

Wake notification reason 11 (`VIDEO_QUEUE_REPLENISHMENT`) identifies an ordinary SDR append
behind an existing successor with matching ticket lineage. The notification advances the
normal generation and is never discarded. Only a qualified presentation-release wait may
defer returning for this reason; bit 6 of reason 75 records that policy. A timeout can therefore
report a changed generation with notified=false. Other reasons still interrupt the wait.

Wake notification reason 13 (`SCRIPT_WORK`) identifies pending script cleanup or external guard access. It is work notification, not presentation permission.

Wake notification reason 12 (`GPU_COMPLETION`) identifies an exact timeline observer notification. It is not GUI invalidation or presentation evidence. Application output wait result 3 (`INTERRUPTED`) identifies unrelated owner work interrupting an exact completion wait.
