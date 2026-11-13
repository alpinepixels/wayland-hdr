# FS8 runtime format-substrate qualification ledger

This ledger records real-media observations from the diagnostic-only `FS8Q`
publisher. It does not promote model, decoder, importer-unit-test, or source
metadata evidence into runtime qualification. Empty rows remain `UNOBSERVED`.

`session` is the diagnostic RenderManager owner-lifetime scope. Identity,
handle, and renderer-generation coordinates are owner-local and may repeat in
a different session after the previous manager has shut down. Contradictions
are compared within one session; `session` is not an ownership,
authorization, timeline, or renderer-generation value.

## Evidence record

Each row records: sample identifier, media description, route, FS7 automated
qualification state, runtime stage, lifecycle cases executed, exact decoded
representation, actual importer, exact imported representation, processing
target, EGL precision/config generation, committed Wayland semantics,
physical-link observability, result, log reference, and notes.

| Sample | Media / route | FS7 state | Runtime stage | Lifecycle cases | Decoded / importer / imported | Processing / EGL / Wayland | Physical link | Result | Evidence / notes |
|---|---|---|---|---|---|---|---|---|---|
| software-planar-8 | Software planar 8-bit | QUALIFIED | UNOBSERVED | — | — | — | UNKNOWN_NOT_OBSERVABLE | UNOBSERVED | — |
| software-wider-storage | Software wider-storage representative | QUALIFIED | UNOBSERVED | — | — | — | UNKNOWN_NOT_OBSERVABLE | UNOBSERVED | — |
| vaapi-nv12 | VAAPI NV12 | QUALIFIED | UNOBSERVED | — | — | — | UNKNOWN_NOT_OBSERVABLE | UNOBSERVED | — |
| vaapi-p010 | VAAPI P010 | QUALIFIED | UNOBSERVED | — | — | — | UNKNOWN_NOT_OBSERVABLE | UNOBSERVED | — |
| external-nv12-p010 | DMA-BUF/external admitted topology | QUALIFIED | UNOBSERVED | — | — | — | UNKNOWN_NOT_OBSERVABLE | UNOBSERVED | — |
| standalone-target | Standalone processing target | QUALIFIED | UNOBSERVED | — | — | — | UNKNOWN_NOT_OBSERVABLE | UNOBSERVED | — |

The deferred set `P012, P016, Y210, Y212, Y216, AYUV, XYUV, Y410, Y412, Y416`
is `NOT_PRODUCTION_ADMITTED`; no runtime claim may be entered for it.

## Supplemental physical NV12 observation (not an FS8Q row)

The following is a separately sourced physical observation from the
`VIDEO_QUALIFICATION` flight recorder, not an FS8Q publisher session. It does
not change the `UNOBSERVED` values in the FS8Q table above and is not accepted
by the FS8Q parser as a runtime qualification row. It is recorded here to keep
the exact format/backend result and its unresolved evidence boundary alongside
the runtime ledger without conflating the two capture contracts.

| Sample / flight | Exact media and route | Source / build provenance | Decoder representation | Import / source envelope | libplacebo / completed target | WSI submission / feedback | Visual result | Cadence and seek | Overall |
|---|---|---|---|---|---|---|---|---|---|
| `vulkan-video-av1-main-nv12-8k` / `65dNA6` | AV1 Main, 7680×4320, 30000/1001, 8-bit 4:2:0, limited BT.709; Vulkan Video → Vulkan/libplacebo → Wayland; Fedora 45 / RADV | `PASS` — source HEAD `3bb719f8ea83a4c875e75c4d8ed0933e52677218`; executable SHA-256 `93620b5c40f9053697f584f7add1d13e319035c4128e9a903dbe4bb62191f299`, Build ID `ca329b5c9fabce7b2ff12e6cb04ba09e8538e2e5`; archive source/build identities match | `PASS` — `AV_PIX_FMT_VULKAN`, `swFormat=nv12`, 7680×4320, progressive; 8-bit sample/storage, shift 0, two planes | `PASS` — 1,390 successful NV12 imports; Y `r8` 7680×4320 and UV `rg8` 3840×2160; `YUV_IMPORTED_PACKING_EXACT_SOFTWARE_LSB_HARDWARE_NV12_P010_V3`; source-envelope admission succeeds; no `HARDWARE_PACKING_NOT_SUPPORTED_FOR_SDR` | `PASS` — 1,363 successful graph results and exact completed-target/composition observations are present; 1,355 composition starts | `INCOMPLETE` — no source-correlated `WSI_SUBMISSION` reason 112 was recorded; 5,543 PRESENTED and 2 DISCARDED callbacks exist but include GUI work and cannot be joined to video sources. `INCOMPLETE` is not converted to PASS from the operator's visual observation. | `PASS` — operator confirmed visible 8K video and continued playback; this observation is not encoded in the archive | `INCOMPLETE` — six seeks recovered; 0.18, 1.83, 0.40, 0.23, 1.14, and 1.17 s to first accepted post-seek source, with 12, 143, 30, 16, 87, and 75 stale-frame rejects. Accepted-source output publication followed 7–18 ms later. Operator also observed seek delays and a couple of stumbles; their exact wall-clock positions are unavailable, and no causal attribution is made. | `INCOMPLETE` — physical display was observed, but the strict source→submission→feedback join is absent in this archive |
| `vulkan-video-av1-main-nv12-8k` / `YPnBcU` | Same AV1 Main 7680×4320 8-bit 4:2:0 limited-BT.709 sample; forced Vulkan Video → Vulkan/libplacebo → Wayland | `PASS` — HEAD `3bb719f8ea83a4c875e75c4d8ed0933e52677218`; executable SHA-256 `854946b242e256bcc7dedcf7b60b9f9ef2aa00f5afadf42910d32e4666c629d0`; Build ID `71665cf0705a828a9af88ac0edcbf1c87c20a6bb`; embedded build identity `20261112-3bb719f8ea-dirty` | `PASS` — forced `--decode=vulkan`; 503 successful Vulkan-frame imports and two-plane `pl_map_avframe_ex` mappings; `swFormat=nv12`, 7680×4320 | `PASS` — 494 known source envelopes and successful producer target commits; no qualified-execution rejection, `SOURCE_INTERVAL_INVALID`, or `HARDWARE_PACKING_NOT_SUPPORTED_FOR_SDR` | `PASS` — 494 graph results `SUCCESS` with completed target commits; 9 graph-level `RETRY_LATER` deferrals; 470 exact-video composition publications | `PASS` — 3,139 exact output-handle/source joins; 3,135 source-correlated WSI submissions each joined by feedback ID to `PRESENTED` | `PASS` — operator reports 8K video played well until deliberately extreme seeking; no pixel readback was performed | Normal playback confirmed. Extreme-seek stress is recorded separately and is not used to judge format admission; shutdown is outside this qualification. | `PASS` for the AV1 Main / 8-bit hardware NV12 / Vulkan Video / Vulkan-libplacebo format path; strict archive-package validation is separately `INVALID` (see below) |

Flight archive: `~/Desktop/kodi-vulkan-flight-20261112T094203Z-65dNA6.tar.zst`
(SHA-256 `dea0d092135ce754078884302a89d80109687f6486af3a3448c58196ebc9976e`).
Recorder integrity itself passed: 23,928,499 attempted, 3,205,386 selected and
recorded, 20,723,113 intentionally filtered, zero overwritten, zero dropped,
zero writer failures, capacity 4,000,000, peak occupancy 3,205,386. Strict
revalidation remains `CAPTURE_NOT_QUALIFIED` because the summary does not report
`VALID_FOR_QUALIFICATION` and `trace_complete` is false; the missing source-
correlated WSI submission event cannot be reconstructed from feedback alone.
The diagnostic-only correction now emits reason 112 for a generic SDR video
present only when the exact current published output is held by its matching
read lease and the native WSI operation was enqueued with valid surface,
swapchain, image, and feedback identities. Generic SDR publications do not
carry a work ticket, so those ticket fields remain explicitly zero.

Flight `YPnBcU` archive: `~/Desktop/kodi-vulkan-flight-20261112T110732Z-YPnBcU.tar.zst`
(archive SHA-256 `be871268d33b63abfbb91dc211befdad5970fff0a3b148fbd2ab547a575b9160`).
Its schema-v4 binary sidecar was recovered byte-for-byte and analyzed with the
authoritative reader: 6,091,186 attempted = 1,829,092 selected + 4,262,094
intentionally filtered; capacity 4,000,000; peak occupancy 1,829,092; zero
overwrites, drops, or writer failures; `trace_complete=true`. The original
archive has no JSONL trace member, so the unchanged strict validator returns
`CAPTURE_NOT_QUALIFIED` for that missing required member. The collector's
zero-event JSONL summary is stale and was not used as evidence. The sidecar
supports the source-to-PRESENTED joins above, but this does not change the
strict archive-package result. The recorder-integrity file also records a
nonzero Kodi exit after the stress workload; its cause is outside this format
qualification and was not investigated. No format-specific rejection was
observed in the recovered trace.

## Supplemental 1080i observations (not FS8Q rows)

| Sample / backend | Decoded admission | Field execution evidence | Physical qualification |
|---|---|---|---|
| `1080i50-h264-stress.mkv` / forced Vulkan Video → Vulkan/libplacebo | `FAILED_SUBMISSION` — `AV_PIX_FMT_VULKAN` selected; 2,249 renderer submissions rejected, each reported as `BACKEND_ERROR` (5) and RenderManager `BACKEND_REJECTED` (14). No valid current video frame was recorded. | `UNRESOLVED` — the file's first decoded frames are interlaced/top-first. Vulkan submits `FULL/FRAME`, while the shared libplacebo executor requires `TOP` or `BOTTOM` with `FIELD0` or `FIELD1` for interlaced input. The flight did not record the inner graph/executor status, so the first runtime rejection predicate remains unproven. `FIELD_ROUTE_NOT_R1` is a later output-preparation diagnostic and was not observed. | `NOT_QUALIFIED` — no source-correlated video presentation or visual result established. |
| `MPEG2_1080i_sample.mkv` / forced software → Vulkan/libplacebo | `ADMITTED` — current frames advance from `2:2` to `2:947`/`2:948` without the H.264 submission-rejection flood. | `PROGRESSIVE_FRAME_ROUTE_OBSERVED` — the logged current frame has `sourceScan=1` (PROGRESSIVE) and `executionScan=1`; the stream's `field_order=tt` does not prove that decoded frames were interlaced. Bob expansion is not established. | `PENDING` — decoded/admitted frame progression is observed; exact WSI presentation and visual field quality were not captured. |

Both local sessions exited normally. These observations do not modify the FS8Q
runtime qualification table. The first H.264 backend failure needs an exact
graph/executor result before changing field realization or importer behavior.

## Lifecycle runbook

Record each case only when exercised by the named sample: initial playback,
pause/resume, seek, flush, stop/start another item, stream switch, decoder
reopen, hardware-to-software fallback, renderer replacement, HDR-mode and
metadata-only transitions, resolution change, format/bit-depth change, slot
reuse across generations, retirement with outstanding GPU work, and shutdown.

For fallback, retain the failed VAAPI/external attempt and the successful
software replacement as separate FS8Q lifetimes. The failed importer is never
the final imported truth. Run the parser against the complete log; a non-zero
exit status is a qualification blocker.

## Local capture

Enable the existing debug logging, play one representative sample through the
listed lifecycle cases, and save the complete Kodi log. Then run:

```bash
python3 tools/fs8/parse_runtime_qualification.py /path/to/kodi.log > fs8-report.json
```

The report groups observations by session/sample, preserves transitions and
typed facts, and fails closed on stale-generation, incompatible-layout,
failed-import, skipped-stage, or known-physical-link contradictions.

## Dolby Vision source metadata boundary

Conventional VUI encoding and Dolby Vision RPU/color metadata are independent
source authorities. Missing Profile 5 primaries, transfer, or matrix remain
explicitly unresolved; they are not filled from the processed PQ/BT.2020
representation. Dolby signal and reshape facts are copied by value from
structurally validated per-frame `AVDOVIMetadata`, together with the stream DV
configuration, and remain attached to the identity-qualified exact-current
presentation. No physical HDMI/link property is inferred from these facts.
