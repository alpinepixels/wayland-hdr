# Stage 5 Dolby Vision FEL execution audit

## Scope and current result

This document records the qualified packed-Profile-7 libplacebo execution
path. It does not add independent-track pairing, a container-specific
association heuristic, or a second presentation/ownership model.

Kodi now permits residual reconstruction only when the packed source has
qualified an exact enhancement contributor, complete RPU/reshape/NLQ facts,
both imported resources, a current transaction, and a libplacebo build with
the upstream FEL API. A residual-required source that does not meet every
condition remains an authorized HDR10-compatible base-layer fallback or a
rejection; it never partially reconstructs.

## Current data flow

```text
AVCodecParameters / AVFrame side data
  -> BuildVideoSourceColorState
  -> VideoPicture source colour state and source contributor identity
  -> VideoColorPolicy
  -> QualifiedVideoExecution
  -> PresentationTransaction
  -> imported PRIMARY + exact ENHANCEMENT_LAYER resources / stable libplacebo frames
  -> exact work + completion ownership
```

For a packed Profile-7 source, `CDVDVideoCodecFFmpeg` additionally clones the
owned input packet into `FFmpegSecondaryContributorDecoder`. `dovi_split`
produces the EL packet and the secondary HEVC decoder emits an owned
`SecondaryVideoContributorFrame`. `SecondaryVideoContributorMailbox::TakeExact`
uses only `SourceContributorIdentity`; the contributor is retained in the
resulting `VideoPicture` only when it has the exact same packed-source identity.

For the qualified packed FEL case, `CLibplaceboSourceFrameBuilder::BuildPrimary`
builds one call-scoped primary `pl_frame` and one call-scoped EL `pl_frame`.
The owned `LibplaceboPreparedPresentation` keeps their addresses stable for
the render call; only after complete validation it assigns
`primary.enhancement_layer = &enhancement`. `CLibplaceboRenderExecutor`
reserves both leases in one work/completion operation and still makes exactly
one top-level `pl_render_image(primary, target, ...)` call. libplacebo consumes
the EL internally through its native NLQ path.

## FFmpeg boundary audit

| Available in Kodi today | Source | Kodi mapping | FEL sufficiency |
|---|---|---|---|
| DV profile, level, compatibility, BL/EL flags and RPU-present flag | `AVDOVIDecoderConfigurationRecord` in `DVDStreamInfo` | `DolbyVisionSourceDescription` | Stream/frame facts only; not an independent-track association |
| Raw RPU bytes | `AV_FRAME_DATA_DOVI_RPU_BUFFER` or metadata-derived copy | `dynamicMetadata.dolbyVisionRpu` | Preserved source metadata |
| Parsed mapping, luminance and residual requirement | `AV_FRAME_DATA_DOVI_METADATA`, `AVDOVIRpuDataHeader::disable_residual_flag` | `DolbyVisionReshapeState`, `DolbyVisionLuminanceState`, `DolbyVisionResidualRequirement` | Enough to reject or describe a supported reshape; not FEL execution by itself |
| Packed EL decoded image | FFmpeg 9 `dovi_split(mode=el)` plus secondary HEVC decoder | `SecondaryVideoContributorFrame` | Exact only for the packed access-unit path |
| Independent BL/EL topology | FFmpeg stream-group/container topology | Not promoted to a pair | Insufficient: no public packet/access-unit association key |

The missing transport for independently demuxed BL/EL is an authoritative
per-access-unit association fact, such as the proposed FFmpeg packet side
data contract. Stream topology, PTS, DTS, packet order, stream position and
caches must never be used to fabricate that fact.

## Ownership model FEL must retain

FEL must consume the existing independent domains; it must not create a new
slot authority.

| Domain | Existing authority | FEL rule |
|---|---|---|
| Compressed contributor provenance | `SourceContributorIdentity` | Primary and EL must be exactly associated by packed identity or validated external association |
| External association lifetime | `LayeredContributionAssociationId` | Validate authority generation and timeline before materialization |
| Decoded presentation | `VideoPictureIdentity` | Remains distinct from packet contributors |
| Slot lifetime | `RenderFrameHandle` | Remains RenderManager's sole logical slot authority |
| Auxiliary imported resource lifetime | `PresentationResourceLeaseIdentity` | EL receives a distinct auxiliary lease; never a substitute primary handle |
| Native work/completion | `RendererWorkIdentity` and `RendererCompletionToken` | Completion validates the original work/resource generation before release |
| Diagnostic attempt | `PresentationTransactionIdentity` | Binds, but does not replace, any of the above authorities |

`QualifiedLayeredSourceInputs` already retains the primary `CVideoBuffer` and
secondary owned AVFrame through private lifetime tokens. Its destruction order
releases enhancement before primary. `QualifiedLayeredPresentationResources`
can represent an opaque `ENHANCEMENT_LAYER` lease in `auxiliaryResources`.
Neither object imports images, queues work, presents, or exposes an AVFrame to
renderer state.

No new identity primitive is required before FEL execution. A future FEL
composition authorization must bind the existing identities and generation
facts into one immutable value; it must not use timestamps as an identity.

## Fallback and rejection rules

The following remain mandatory:

- Presence of DV metadata, an EL flag, an EL frame, or a layered lease never
  authorizes residual execution.
- `SAFE_FALLBACK` uses `NONE` or `OPTIONAL_SKIP` reshape. It must not attach
  `pl_frame.repr.dovi`, attach an enhancement image, or request residual work.
- Profile-7 residual-required input may use only the already-authorized,
  proven HDR10-compatible base fallback; otherwise it rejects.
- A malformed, stale, mismatched, or unleased enhancement contributor must
  fail before resource import, work reservation, native issue, or completion
  reservation.
- A cancelled/aborted `PresentationTransaction` may not issue native work.
  A completion may never release a reused slot generation.

## Minimum future implementation sequence

1. **Upstream boundary:** obtain an optional public FFmpeg per-access-unit
   association API for independently demuxed layers. Keep it absent/fail-closed
   until then.
2. **Ingress:** materialize only validated external facts into
   `LayeredContributionAssociation` at the FFmpeg packet-provenance boundary.
   Preserve it through packet refs, BSF, decode and `VideoPicture`.
3. **Import:** add a separate enhancement importer and lease only after
   `QualifiedLayeredSourceInputs` and
   `QualifiedLayeredPresentationResources` prove the exact pair.
4. **Execution authorization (complete for packed P7):** the immutable
   contract requires API capability, parsed metadata, exact layered input,
   current transaction authorization, and both imported resources.
5. **libplacebo integration (complete for packed P7):** Kodi constructs the
   upstream enhancement input and issues it through the same
   `PresentationTransaction`, render-work, completion, and retirement protocol
   as primary work.
6. **Validation:** fake-backend coverage includes mismatched/missing/stale EL,
   incomplete NLQ, pre-issue cancellation, import rollback, and exact
   completion. A real packed-P7 runtime qualification remains required.

`LibplaceboDolbyVisionCapability()` advertises `RESIDUAL_FEL` only when both
upstream feature requirements are compiled (`PL_API_VER >= 367` and
`PL_HAVE_DOVI`). Older/system builds remain `RESHAPE_ONLY` (or `NONE`).
