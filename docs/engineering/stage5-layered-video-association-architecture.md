# Stage 5: Layered-video association architecture

## Scope

This records the completed Kodi-side Option A boundary for generic layered
video. It supports future Dolby Vision, LCEVC, scalable codecs, and other
enhancement standards without making the core source-association model
format-specific. It does not authorize independent BL/EL pairing, renderer
changes, or a second ownership system.

**Implementation status:** Phase A generic values and Stage 5D ingress
preparation are complete and validated by the FFmpeg-9 focused
contributor/ownership suite. The current supported enhanced path is packed
Profile 7: `dovi_split` derives the EL from a clone of the same compressed
packet, so both branches retain one exact `SourceContributorIdentity`.

Independently demuxed BL/EL tracks remain intentionally unpaired. FFmpeg 9
supplies topology but no public, authoritative per-access-unit association;
Kodi therefore retains primary-only fallback rather than guessing from
timestamps, order, position, or caching.

| Item | Status | Contract |
| --- | --- | --- |
| Generic association values and validation | Complete | Identity, authority generation, timeline, roles, and format are immutable and fail closed. |
| Generic ingress/provenance transport | Complete | A future validated fact can enter owned packet provenance, `VideoPicture`, `QualifiedVideoExecution`, and `PresentationTransaction`. |
| Packed single-track contributor | Complete | Exact shared source identity permits the existing packed `dovi_split` secondary path. |
| FFmpeg packet side-data producer | Future dependency | Requires the proposed upstream `AV_PKT_DATA_LAYERED_VIDEO_ASSOCIATION` contract. |
| Independent container BL/EL contribution | Unavailable | No authoritative producer exists, so Kodi does not stage, pair, or decode an external EL. |
| Atomic renderer enhancement execution | Not started | A separate renderer-owned resource slice; out of Option A scope. |

## Existing integration boundary

| Component | Current role | Future boundary |
| --- | --- | --- |
| `SourceContributorIdentity` | Exact one-packet source identity in a timeline. | Identity for each BL or EL packet; never a cross-stream pairing guess. |
| `FFmpegVideoPacketProvenance` | Source identity and decoder epoch in `AVPacket::opaque_ref`. | Carries a previously validated association value by value. |
| `SecondaryVideoContributorFrame` | Owns secondary `AVFrame`, identity, timestamps, optional colour. | Current packed path only; it retains no guessed external-stream relationship and never owns renderer state. |
| `CDemuxStreamVideo` / `CDVDStreamInfo` | Stream configuration and static container facts. | Carry layered topology only. Topology is eligibility, not an access-unit join. |
| `CDVDDemuxFFmpeg` | Converts FFmpeg packets to `DemuxPacket`. | Narrowest ingress for validated FFmpeg packet association side data. |
| `CDVDVideoCodecFFmpeg` | Primary decode and packed-source EL decode. | Routes contributions only after typed demux association validation. |
| `RenderManager` | Creates `QualifiedVideoExecution`. | Copies immutable facts only; never joins or looks up enhancement state. |
| `PresentationTransaction` | Binds qualified execution to slot, issue, completion, retirement. | Retains the immutable value; remains unchanged and is not a source authority. |

## Required association authority

PTS, DTS, duration, packet order, decode order, stream position, pointers,
container membership, and wall-clock time are not contribution identity. They
can change during interleaving, B-frame reordering, seeking, buffering, or
backpressure. MPLS `sync_pts` is topology metadata, not a packet or picture
identity. None may create, repair, or choose an association.

The future source fact is provisionally:

```cpp
enum class LayeredContributionFormat : uint8_t
{
  DOLBY_VISION, LCEVC, SCALABLE_VIDEO, OTHER
};

enum class LayeredContributionAuthority : uint8_t
{
  PACKED_ACCESS_UNIT, CONTAINER_DEMUX
};

struct LayeredContributionAssociationId
{
  uint64_t authorityGeneration{};
  uint64_t sequence{};
};

struct LayeredContributionAssociation
{
  LayeredContributionAssociationId id;
  uint64_t timelineGeneration{};
  LayeredContributionFormat format;
  LayeredContributionAuthority authority;
  SourceContributorIdentity primary;
  SourceContributorIdentity enhancement;
};
```

It is valid only when the authority ID and all identities are valid, every
fact is in the same non-zero timeline generation, and the provider generation
is current. For packed input, equal primary/enhancement identities are valid.
For independent tracks, the identities normally differ and need one exact
provider-issued association. This authority generation is separate from source
timeline, decoder epoch, `VideoPictureIdentity`, `RenderFrameHandle`, renderer
generations, metadata generations, and transaction diagnostic identity.

An absent, stale, duplicate, unsupported, or malformed association must yield
the established primary-only fallback. It never authorizes a guessed EL.

## FFmpeg boundary

FFmpeg should expose two separate public facts:

1. Existing `AVStreamGroup` topology: base stream, enhancement stream, role,
   and final dimensions. This is static eligibility only.
2. A versioned `AVPacket` side-data payload carrying a validated,
   provider-issued access-unit association ID, authority generation, role, and
   layered format. It must have a documented validity/lifetime contract, copy
   through packet ref/clone and compatible BSFs, and reach decoded frames.

The side-data provider must assign the token while it still has a
container-native association. It must omit the token when no such fact exists;
it must never define it as same timestamp or next related packet. Kodi converts
only validated side data to `LayeredContributionAssociation` at the demux
boundary. Raw FFmpeg bytes do not escape above that boundary.

### Stage 5D — Kodi ingress preparation

The future FFmpeg adapter enters at `CDVDDemuxFFmpeg`, immediately after it
has validated the public packet-side-data payload and before the packet is
converted to Kodi-owned decode input. It converts the external record to a
`LayeredContributionExternalFact`: contributor identity, opaque association
ID, authority generation, generic format, authority type, contribution role,
and `ACCESS_UNIT` scope. `MaterializeLayeredContributionAssociation()` accepts
only one matching `PRIMARY` fact and one matching `ENHANCEMENT` fact in the
active Kodi timeline; it does not inspect time, order, positions, topology, or
decoder output.

`MakeOwnedFFmpegVideoPacket()` accepts an already materialized optional value
and stores it by value in `FFmpegVideoPacketProvenance`. An ingress adapter
with a current provider lifetime uses the active-authority-generation overload
to reject stale facts before provenance is made. Provenance then revalidates
the immutable structural value and the packet's participant role before it can
be recovered through `AVPacket::opaque_ref` / `AVFrame::opaque_ref`.

`VideoPicture` copies and resets the association with its source identity.
`RenderManager` copies it into `QualifiedVideoExecution`, and
`PresentationTransaction` retains that qualified execution by value from
prepared through authorized native issue. Completion and retirement retain only
their existing transaction/slot identities and never rediscover or mutate the
source value. An association without a decoded enhancement remains primary-only;
it grants no execution or resource authority. Existing callers pass no
association, so primary-only playback remains unchanged.

This is transport preparation, not independent-contributor routing: no code
reads FFmpeg side data today, `DemuxPacket` has no association field, and no
decoder receives an externally demuxed enhancement packet. The next authorized
step is a dedicated FFmpeg adapter only after the upstream side-data API exists
and a producer can prove the fact for a container.

### Phase B audit — FFmpeg association contract

**Status: no existing FFmpeg packet-level association contract was found. An
upstream FFmpeg patch is required before Kodi may admit independently demuxed
layered contributions.**

`AVPacket` side data is the correct extension mechanism. A new appended
`AVPacketSideDataType` and a versioned fixed-layout payload do not change the
layout or ownership rules of `AVPacket`; it is an ABI-compatible library API
extension in the same sense as other appended side-data types, subject to
upstream FFmpeg review and versioning. `av_packet_copy_props()` copies every
side-data payload and refcounts/copies `opaque_ref`, so the fact survives
`av_packet_ref`, `av_packet_clone`, and compatible BSFs. Kodi would copy the
validated value into `FFmpegVideoPacketProvenance` and rely on the existing
`AV_CODEC_FLAG_COPY_OPAQUE` frame-provenance path.

The proposed upstream payload must contain only FFmpeg-owned source facts:

```text
version; association-provider generation; opaque association sequence;
layered stream-group identity; contribution role; layered format
```

Kodi, not FFmpeg, adds Kodi's timeline generation when it creates the typed
`LayeredContributionAssociation`. The payload must not contain pointers,
timestamps, packet positions, or a Kodi identity. A demuxer emits it only when
it can prove the same association sequence on exactly the corresponding BL and
EL access units.

| Area | Existing public/internals | Phase B conclusion |
| --- | --- | --- |
| `AVPacket` side data | `AVPacketSideData` is extensible, and `av_packet_copy_props()` copies it. Existing generic or container-specific side-data types do not define a layered association. | A new dedicated public side-data type is technically viable without an `AVPacket` ABI layout change. It is required rather than overloading metadata, `opaque`, or timestamp fields. |
| `AVStreamGroupLayeredVideo` | Publicly exposes related `AVStream*`, `el_index`, dimensions, group type, and group ID. | Kodi can eventually consume this topology for eligibility. It supplies no access-unit sequence and cannot validate a contribution. |
| MOV | `mov_parse_dovi_streams()` resolves `vdep` plus P7 configuration into a stream group. `mov_read_packet()` has a per-track internal `current_index`, but emits only ordinary packet properties. | `vdep` proves a track relation, not a public cross-track sample key. An upstream MOV implementation is possible only after the Dolby/ISO carriage rules prove a specific cross-track sample relation; it must emit the resulting validated token, not expose or compare `current_index` opportunistically. |
| Matroska | `matroska_parse_dovi_streams()` explicitly states that there is no cross-track Dolby Vision reference and infers topology from one EL candidate plus one BL candidate. Block groups and BlockAdditional values stay within a track. | FFmpeg cannot safely mint a packet association from current Matroska information. It needs a standards-defined block/access-unit relation or a new container extension before an upstream association implementation is possible. |
| MPEG-TS / Blu-ray | The DOVI descriptor `dependency_pid`, BDMV PID recognition, and MPLS facts resolve stream topology. FFmpeg publishes an `AVStreamGroup`. | PID and playlist topology are not PES/access-unit association. No safe FFmpeg packet side-data implementation exists unless a standards-backed TS/BDMV access-unit relation is identified and parsed. |

The `AV_CODEC_EXPORT_DATA_ENHANCEMENTS` flag is not this contract: in current
FFmpeg it controls generic decoder enhancement export behaviour and does not
provide a matched HEVC Dolby Vision EL frame or a cross-track association ID.

### Phase B recommendation

1. Propose the generic public packet side-data contract upstream, with tests
   proving copy/ref/BSF preservation and rejecting unsupported containers.
2. Implement a container producer only where its specification proves an
   access-unit relationship. MOV is the only current candidate for further
   standards review; it is not authorized to use sample index until that review
   proves the mapping.
3. Leave Matroska and MPEG-TS/Blu-ray without packet association side data
   unless new authoritative container evidence is available.
4. Kodi Phase C remains blocked for independent tracks. It may read topology,
   but must continue primary-only fallback until this contract exists.

## Container constraints

| Container | Existing authoritative source fact | Why it cannot join frames today |
| --- | --- | --- |
| MOV | `vdep`, P7 sample entry, and DOVI config identify related tracks. | FFmpeg emits independent packets and no public cross-track sample/access-unit key. |
| Matroska | DOVI stream group and `dvcC`/`dvvC`/`hvcE` configuration identify layered topology. | Group construction and BlockAdditional configuration do not expose a block-level cross-track identity. |
| MPEG-TS / Blu-ray | `dependency_pid`, BDMV PID topology, and MPLS primary/subpath topology identify related streams. | None is a PES/access-unit key; MPLS synchronization must not be used for frame pairing. |

Kodi may preserve these as topology. It must not promote them to an
association unless a demux/FFmpeg provider supplies the packet-level fact.

## Ownership mapping

```text
Current packed path
  owned source AVPacket / exact SourceContributorIdentity
    -> primary AVFrame and dovi_split secondary AVFrame
    -> VideoPicture + packed SecondaryVideoContributorFrame
    -> QualifiedVideoExecution
    -> PresentationTransaction

Future authoritative external fact
  FFmpeg AVPacket side data -> CDVDDemuxFFmpeg adapter (not implemented)
    -> LayeredContributionExternalFact -> validated association
    -> owned FFmpeg packet / opaque provenance -> VideoPicture
    -> QualifiedVideoExecution -> PresentationTransaction
```

The generic value follows the second path by value, so decoder output order
cannot alter it. A future source staging boundary may retain contributors only
by the **same authoritative ID**, with explicit generation invalidation and
bounded capacity; it must not use PTS/DTS. That boundary does not exist today.

The packed `SecondaryVideoContributorFrame` owns its exact decoded AVFrame and
immutable facts, but does not claim an independently demuxed association.
`VideoPicture` is the first current owner that can retain packed primary and
secondary facts together. `RenderManager` and `PresentationTransaction` only
copy immutable values. O-01 remains the sole slot/resource authority; no slot,
handle, renderer generation, or transaction transition becomes an association
key.

## Implementation phases

### Phase A — Generic Kodi values — complete

Typed association, role, format, authority generation, timeline validation,
and primary-only fallback are implemented. No source-staging queue was added.

### Stage 5D — Kodi ingress preparation — complete

Externally supplied facts materialize only after exact role/format/authority,
timeline, and optional active-authority-generation validation. The immutable
value survives owned packet provenance, `VideoPicture`, qualified execution,
and transaction lifetime. No FFmpeg byte parsing is implemented.

### Phase B — FFmpeg association API

Obtain and test the documented public packet-level contract for each supported
container. Do not assign application-specific meaning to undocumented fields.

### Phase C — Demux ingestion — blocked on Phase B

Read FFmpeg stream-group topology in `CDVDDemuxFFmpeg`, preserve it through
`CDemuxStreamVideo`/`CDVDStreamInfo`, and admit only validated packet facts
into typed source ingress. Cover seek and stream-change invalidation.

### Phase D — Codec routing — blocked for independent tracks

Route exact contributions into primary/secondary decoders, retaining distinct
source identities and their shared association. Build secondary colour and
metadata from its exact `AVFrame`; join only by association value.

### Phase E — Renderer consumption — not started

Design a separate atomic dual-resource staging slice: both exact resources are
published together or neither is. It must use the existing Stage 4 issue,
completion, cancellation, and retirement model. This phase is out of scope.

## Required future tests

- Exact association accepted; same timestamps with different IDs rejected.
- Packed equal-identity contribution remains valid; independent identities
  require one exact provider association.
- Duplicate role, missing association, invalid format, stale timeline, and
  stale authority generation reject fail-closed.
- Seek, flush, reset, reopen, stream change, shutdown, and capacity failure
  release retained source references and preserve primary-only fallback.
- Secondary AVFrame, RPU, and colour facts survive exactly through qualified
  source lifetime; no mutable global lookup is possible.
- `QualifiedVideoExecution` and every `PresentationTransaction` state retain
  exact immutable facts.
- Slot reuse, stale completion, cancellation, failed issue, and renderer
  replacement cannot attach or release a newer generation's contribution.
- Primary-only renderer execution never requires or caches an enhancement.

Tests must use deterministic fake demux/decoder/renderer seams: no timing
sleeps and no GPU dependency.
