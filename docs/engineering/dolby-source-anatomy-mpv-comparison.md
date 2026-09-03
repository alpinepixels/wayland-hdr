# Qualified Dolby source anatomy and mpv comparison

This document records the source facts Kodi can qualify today and the facts
that remain intentionally unknown. It is an engineering qualification aid,
not a user-facing Media Info contract. Real playback rows must remain
`UNOBSERVED` until the current build emits and an operator reviews the
corresponding exact-current evidence.

Status terms are independent: `MODEL_AVAILABLE` means a value-owned
authority exists, `PRESENTATION_AVAILABLE` means it is projected through
exact-current presentation data, `DIAGNOSTIC_AVAILABLE` means a compact
runtime diagnostic emits it, `AUTOMATED_QUALIFIED` means focused tests prove
the path, `REALMEDIA_OBSERVED` requires a reviewed current-build capture, and
`DEFERRED` makes no qualification claim.

## Authority boundary

The exact current `VideoPresentationInfo.source.color` is the projection used
for source qualification. Its fields are copied by value from the validated
FFmpeg frame/stream inputs. `VideoSourceLayout` describes the decoded image;
it is never rewritten to Dolby VDR depth. `DolbyVisionLuminanceState` owns
source and level-1 PQ values, `DolbyVisionReshapeState` owns parsed mapping,
curve and NLQ structure, and `DolbyVisionSignalMetadata` owns raw
`AVDOVIColorMetadata` signal codes. The libplacebo source-frame builder
consumes these facts and may attach a qualified `pl_dovi_metadata`; that
attachment is execution evidence, not source metadata authority.

Kodi therefore keeps these domains distinct:

```text
decoded base image (actual AVFrame layout and depth)
        + raw Dolby signal metadata
        + parsed Dolby reshape/VDR metadata
        -> qualified renderer description/execution
        -> independent processing, surface and committed-output evidence
```

No field below infers physical HDMI/link format. No field turns an EL
configuration flag into an EL contributor, import, attachment or execution.

## Runtime execution observations

The standalone realization seam now emits compact, transition-only
diagnostics alongside the existing `FS8Q` record:

| Marker | Evidence |
|---|---|
| `DVBL` | exact-current decoded source layout and immutable imported BL representation |
| `DVEL` | configuration EL state plus exact contributor/import state when a qualified EL exists |
| `DVRESHAPE` | reshape/NLQ structural summary without matrices or curve arrays |
| `DVEXEC` | qualified DOVI description, BL/EL resource attachment, NLQ state and render submission |

All records carry the current presentation identity, render handle and
renderer execution generation as provenance. Those values are not semantic
deduplication keys. A successful renderer observation is only consumed after
RenderManager has accepted the matching realization and exact current
presentation; stale identity, handle or renderer-generation results are
rejected before publication. An EL configuration flag is reported separately
from contributor association, decode, import, attachment and execution.

## mpv comparison ledger

| Fact | mpv public property | Kodi internal authority | Kodi `VideoPresentationInfo` | Kodi diagnostic | Qualification status | Notes |
|---|---|---|---|---|---|---|
| decoded dimensions | `video-params/w/h` | validated decoded frame layout | `source.color.layout` | `FS8Q` source facts | available | semantic image dimensions |
| pixel format/layout | `video-params/pixelformat` | FFmpeg descriptor and source layout | layout kind, pixel structure | `FS8Q` decoded/imported fields | available | not a renderer texture format |
| sample/storage depth | format properties | decoded frame layout | `sampleDepth`, `storageDepth`, packing | `FS8Q` | available | decoded depth is not VDR depth |
| range/chroma location | video params | frame encoding | source encoding | source diagnostic | available when supplied | no default promotion to Dolby facts |
| matrix/transfer/primaries | video params | conventional frame VUI | source encoding | DVSOURCE VUI summary | available when supplied | may remain unspecified |
| mastering min/max | HDR metadata | owned mastering metadata | static metadata | FS8Q/static projection | available when supplied | independent of Dolby source PQ |
| MaxCLL/MaxFALL | HDR metadata | owned content-light metadata | static metadata | FS8Q/static projection | available when supplied | not reconstructed from RPU |
| max/average PQ Y | `video-params/max-pq-y`, `avg-pq-y` | `DolbyVisionLuminanceState` level 1 | Dolby luminance | DVSOURCE summary | MODEL_AVAILABLE; PRESENTATION_AVAILABLE; DIAGNOSTIC_AVAILABLE when present | normalized to Kodi's documented representation |
| DV profile/level | codec configuration | `DolbyVisionSourceDescription` | Dolby source description | DVSOURCE | available | configuration evidence |
| RPU / BL / EL config | codec configuration | same source description plus frame metadata | Dolby source description | DVSOURCE | available | config EL is not an associated contributor |
| BL compatibility | no equivalent single authority | encoding + DV source validation | source description | DVSOURCE | qualified when proven | never inferred from profile alone |
| signal depth/EOTF/codes | flattened color properties | `DolbyVisionSignalMetadata` | Dolby signal metadata | DVSOURCE | available from valid color metadata | raw Dolby codes are not VUI enums |
| source min/max PQ/diagonal | Dolby metadata | `DolbyVisionLuminanceState` and signal metadata | source color | DVSOURCE | available when present | no duplicate luminance model |
| BL/EL/VDR depth | format and Dolby metadata | decoded layout plus reshape state | both domains | DVSOURCE | available when parsed | BL decoded depth and VDR output depth differ |
| residual state | no reliable flattened equivalent | reshape state + source residual requirement | source/reshape | DVRESHAPE | MODEL_AVAILABLE; PRESENTATION_AVAILABLE; DIAGNOSTIC_AVAILABLE | residual requirement is not FEL proof |
| NLQ state | renderer diagnostic | reshape NLQ fields | source reshape | DVRESHAPE and DVEXEC | MODEL_AVAILABLE; PRESENTATION_AVAILABLE; DIAGNOSTIC_AVAILABLE | arrays remain value-owned and compactly summarized |
| reshape structure | renderer diagnostic | reshape components, pivots, pieces, matrices | source reshape | DVRESHAPE | MODEL_AVAILABLE; PRESENTATION_AVAILABLE; DIAGNOSTIC_AVAILABLE | raw arrays are not ordinary INFO output |
| actual EL association | no claim from filename | layered contributor/resource authority | exact result observation | DVEL | MODEL_AVAILABLE; DIAGNOSTIC_AVAILABLE when exact contributor is imported | configuration, association and import are separate stages |
| actual EL imported layout | renderer/resource facts | imported resource bundle | exact result observation | DVEL | MODEL_AVAILABLE; DIAGNOSTIC_AVAILABLE when imported | no pointer or timestamp association |
| DOVI renderer attachment | renderer diagnostic | libplacebo prepared frame | execution result, not source | DVEXEC | DIAGNOSTIC_AVAILABLE; AUTOMATED_QUALIFIED | requires qualified execution path |
| EL renderer attachment | renderer execution | prepared presentation contributor | execution result | DVEXEC/DVEL | DIAGNOSTIC_AVAILABLE when exact EL is attached; REALMEDIA_OBSERVED deferred | no EL claim without exact contributor |
| processing precision | target/render authority | qualified target contract | processing authority | FS6/FS8 evidence | qualified contract | `RGBA16_FLOAT_OR_BETTER` is not a concrete HDMI format |
| EGL precision | surface/config producer | independent EGL authority | output facts if published | FS6 evidence | may be unknown | never substituted with processing precision |
| Wayland output characterization | committed color manager state | committed output authority | output facts if published | FS6 evidence | may be unknown | requested state is not committed state |
| physical link depth/chroma | not observable here | no Kodi authority | explicit unknown | FS8 evidence | `UNKNOWN_NOT_OBSERVABLE` | never inferred from EDID, HDR or Dolby depth |

Kodi's stronger provenance is the exact current picture identity, handle and
generation-qualified resource association carried alongside these values.
That provenance prevents slot reuse or a failed attempted route from becoming
the final source truth.

## Local FFmpeg RPU header audit

The local FFmpeg `AVDOVIRpuDataHeader` exposes the fields below. Kodi retains
the fields that materially describe its currently qualified source/reshape
contract. The remaining fields are deliberately not invented in the public
presentation projection.

| Field | Local FFmpeg exposes? | Kodi currently owns? | Used by execution? | Exposed in presentation info? | Decision |
|---|---:|---:|---:|---:|---|
| `bl_bit_depth` | yes | yes | yes | yes, via reshape | retain |
| `el_bit_depth` | yes | yes | only for an admitted contributor path | yes, via reshape | retain; not EL playback proof |
| `vdr_bit_depth` | yes | yes | yes | yes, via reshape | retain as VDR/output-domain fact |
| `coef_log2_denom` | yes | yes | yes | yes, via reshape | retain |
| `disable_residual_flag` | yes | yes | yes | yes, via residual state | retain; not FEL proof |
| mapping color/chroma and partitions | yes | yes | yes | yes, via reshape | retain |
| curve, matrix and NLQ values | yes | yes | yes | yes, value-owned structure | compact diagnostics only |
| `rpu_type`, `rpu_format` | yes | no | no | no | no current qualified consumer; defer |
| `vdr_rpu_profile`, `vdr_rpu_level` | yes | no | no | no | do not duplicate DV config without a consumer |
| chroma resampling/filter flags | yes | no | no | no | defer until exact execution authority uses them |
| `coef_data_type`, `vdr_rpu_normalized_idc` | yes | no | no | no | defer; no speculative interpretation |
| `bl_video_full_range_flag` | yes | no | no | no | conventional frame range remains separate |
| spatial-resampling flags | yes | no | no | no | defer |
| extension mapping IDs | yes | no | no | no | defer |

The decoder configuration audit is complete for the currently modeled facts:
profile, level, RPU-present, BL-present, EL-present and compatibility are
owned by `DolbyVisionSourceDescription`. Version/compression fields are
available in the local FFmpeg structure but are not used by the current
qualification or execution contract and therefore remain outside this
presentation model.

## Profile 5 evidence currently available

The existing Profile 5 capture and automated source/renderer tests establish
the following topology when the exact source metadata is complete:

| Domain | Qualified fact |
|---|---|
| decoded base | 10-bit samples in 16-bit storage; semantic decoded geometry remains unchanged |
| Dolby signal | signal depth 12; raw signal codes remain raw |
| reshape/VDR | VDR/output depth 12; residual disabled for the single-layer path |
| conventional VUI | may remain unspecified; it is not fabricated from Dolby metadata |
| libplacebo source | Dolby Vision color system and non-null DOVI description; one BL frame and no EL |
| internal target | existing qualified processing contract is at least `RGBA16_FLOAT_OR_BETTER` |

This does not claim native P012/12-bit VAAPI input, HDMI 12-bit output, or
real-media qualification of a future build. Those require their own exact
runtime evidence.

## Project Hail Mary reference checklist

The supplied mpv snapshot is a behavioural reference only. It proves that
mpv displayed a 3840x2160 limited-range `yuv420p10` Dolby/PQ/BT.2020 source,
an `rgba16` full-range PQ/BT.2020 target, and a GPU pass containing color
decoding, reshaping, tone mapping, gamut mapping and color encoding. It does
not prove Kodi playback, Profile 7, EL/MEL/FEL, or residual execution.

The next Kodi run should capture, without inference:

```text
PHM decoded BL; imported BL; profile/level; RPU; BL/EL configuration;
signal depth; BL/EL/VDR depth; residual; NLQ; max/average PQ Y;
actual EL contributor state; actual execution state; processing precision.
```

Until then every item is `UNOBSERVED` in the runtime ledger.

## DV-FEL-REALMEDIA-AMENDMENT — deferred

The future local *The Fifth Element* source is reserved for a separate
amendment. It must prove Profile 7, EL configuration, residual/NLQ state,
exact BL/EL contributor association, secondary decode, decoded/imported EL
layouts, libplacebo BL+EL attachment and execution, seek/flush/reopen, and
stale-generation rejection. No FEL qualification is made here, and no
filename or `el_present` flag can establish it.
