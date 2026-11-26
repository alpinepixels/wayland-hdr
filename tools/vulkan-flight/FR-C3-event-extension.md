# FR-C3 recorder and collector additions

## Typed command-stage event

Schema remains 4. Existing component, event, reason, and payload meanings are unchanged.

`VULKAN_SUBMISSION` (component 17), reason 14 (`COMMAND_STAGE_ASSOCIATION`) is emitted at
the common `VulkanCommandPool::Submit()` boundary after the native queue submission result is
known. Event `SUBMIT` with result `VK_SUCCESS` means the command was accepted by the native
queue. Event `REJECT` means queue submission failed. An aborted recording emits no stage
association. The event does not claim GPU completion, output publication, native presentation,
or PRESENTED feedback.

The twelve numerical facts, in order, are:

| Index | Meaning |
|---:|---|
| 0 | Exact command recording instance |
| 1 | `FlightVulkanCommandStage` ID |
| 2 | Runtime owner identity |
| 3 | Runtime generation |
| 4 | Graphics execution-context generation |
| 5 | Queue submission sequence |
| 6 | Command-pool slot |
| 7 | Queue family |
| 8 | Queue index |
| 9 | Native queue handle |
| 10 | Completion timeline value, zero if unavailable |
| 11 | Completion marker sequence, zero if unavailable |

Stage IDs: 0 unclassified, 1 composition, 2 GUI frame target, 3 GUI offscreen draw,
4 GUI texture upload, 5 GUI pixel probe, 6 SDR output, 7 PQ output,
8 native presentation, 9 offscreen target, 10 offscreen draw.

Every identity is diagnostic evidence only. It does not grant execution, ownership, promotion,
or retirement authority. Offline joins require one successful event for that command instance;
duplicate, conflicting, failed, or absent evidence remains ambiguous, rejected, or missing.

## FULL profile correction

The `FULL` profile already accepted every event in recorder filtering. A helper used by
watermark-bounded GUI-navigation snapshot submission instrumentation incorrectly enabled those
calls only for the focused `GUI_NAVIGATION` profile. It now enables both profiles. The per-stage,
per-watermark eight-sample cap remains in force. Tests cover inclusion by FULL and
GUI_NAVIGATION and exclusion by unrelated focused profiles.

## Hardware telemetry archive

The collector starts the pre-existing `sample-gpu.py` provider and stores line-delimited JSON as
`system/gpu-telemetry.jsonl`. It records monotonic and realtime sample timestamps, exact PCI BDF,
vendor/device IDs, DRM engine and memory busy percentages, clocks, power/temperature sensors,
VRAM and GTT counters, raw GPU metrics, Kodi/KWin/Gamescope process and thread stat, and DRM
fdinfo counters where exposed by the kernel. Device-wide busy percentages and Kodi-specific
fdinfo engine counters remain distinct evidence from Vulkan command timestamp intervals.

Device sampling defaults to 250 ms; process and fdinfo snapshots occur once per second. CPU
ticks are retained with the raw process stat, and `cpu_percent_one_core` is derived from
successive `(pid, starttime)` samples using the monotonic interval. The first sample for a
process has no CPU percentage. Missing kernel fields remain absent; PCI BDF is not inferred from
array ordering. Telemetry status and stderr are archived alongside the JSONL.

## Incremental volume / overhead estimate

The new command stage association adds at most one fixed-size recorder event per successful or
failed Kodi-owned Vulkan queue submission. Relative to the accepted reference flight, the
observed 8,783 timestamped command intervals imply an estimated 0.53% event-count increase if
one event is retained per interval; this is a workload-based estimate, not a hard upper bound.
The event uses the existing bounded recorder and fixed numerical payload, with no allocation,
lock, GPU wait, or string formatting in event emission.

On the qualification host, the existing hardware sampler completed 20 records in 5.00 seconds,
46,511 bytes total (about 2.33 KiB/sample), with 0.04 s user CPU, 0.02 s system CPU, and 15,072
KiB maximum RSS. This sampled two DRM devices. The collector's process/fdinfo cadence is four
times lower than device sampling.
