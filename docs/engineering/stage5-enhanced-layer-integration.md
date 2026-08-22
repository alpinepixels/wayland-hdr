# Stage 5: Enhanced-layer integration foundation

## Scope

Stage 5 adds immutable, source-qualified enhancement-contributor facts to the
existing presentation pipeline. For a fully-qualified packed Profile-7 FEL
source it also imports an exact `ENHANCEMENT_LAYER` resource and supplies it
to libplacebo's native NLQ path through the existing primary presentation.
It does not add independent-track pairing, a second presentation, or a new
slot ownership authority.

## Exact association boundary

`SourceContributorIdentity` (`packetSequence`, `timelineGeneration`) is the
only association key. Timestamps, stream order, and container association are
not association authority.

For packed, single-track Profile 7 input, FFmpeg packet provenance survives the
owned packet clone, `dovi_split(mode=el)`, secondary decoder, and AVFrame
handoff. The secondary contributor can therefore be attached only when its
identity exactly equals the primary `VideoPicture` contributor in the same
timeline. A mismatch remains queued for its exact primary; an absent
contributor leaves the primary path unchanged.

`SecondaryVideoContributorFrame` retains its decoded AVFrame and records its
identity, decoder epoch, timestamps, and optional source colour state.
`VideoPicture` owns an optional immutable shared contributor frame. The
contributor is copied into `QualifiedVideoExecutionContributors` as immutable
facts before the existing `PresentationTransaction` is created. Stage 4 then
retains those facts through prepared, authorized, executing, completed, and
retiring states without a new transaction or slot transition.

## FFmpeg and container limitations

The current FFmpeg boundary can prove the packed-source relationship above only
where `dovi_split(mode=el)` is available. The normal build remains closed when
that capability is unavailable.

`ContainerVideoStreamAssociation` and `BlurayVideoStreamAssociation` describe
static tracks. They do not provide a generation-qualified per-access-unit
mapping between independently demuxed BL and EL tracks. Stage 5 deliberately
does not manufacture one from PTS/DTS or stream position. Such inputs cannot
form an enhancement association yet. Likewise, this stage transports existing
per-frame metadata facts only; it does not claim an independently qualified RPU
association when FFmpeg does not expose one.

## Invariants

- An enhancement fact is valid only with a valid primary contributor and exact
  identity equality.
- Timeline changes invalidate the mailbox; old contributors cannot be taken.
- A reused renderer slot receives only the new execution's immutable facts.
- A missing, unavailable, or mismatched enhancement contributor is not an
  authorization for FEL work and falls back to the existing primary path.
- `VideoPictureIdentity`, `RenderFrameHandle`, renderer generations, and
  metadata/image-description generations remain separate authorities.

## Runtime qualification diagnostics

The packed contributor path records only state-changing ownership boundaries:

- Profile 7 source facts (`bl_present_flag`, `el_present_flag`,
  `rpu_present_flag`, and whether static container topology is present) when
  its codec opens;
- explicit primary-only fallback when container topology exists without a
  packet-level access-unit association authority;
- capability/initialization outcome when a packed Profile 7 source is opened;
- changes in packet rejection reason while the non-presenting secondary branch
  is active; and
- the first exact contributor attachment after open, seek, reset, or timeline
  invalidation.

Diagnostic reasons are typed `FFmpegSecondaryContributorDecoderStatus` values
with stable textual names. They report decoder and mailbox qualification only;
they do not imply BL/EL reconstruction, presentation, or renderer ownership.
Repeated ready packets and repeated identical failures are intentionally not
logged. A successful packet clears the remembered failure so a later distinct
failure is visible. These logs contain no timestamp-based association claim.

## Remaining boundary

Packed P7 has the dual-resource renderer path. Independently demuxed tracks
still need an FFmpeg/container boundary that can prove per-access-unit
association and any separately exposed RPU. That work must retain the same
exact identity and timeline rules; it must not use timestamp pairing.
