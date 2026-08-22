# FFmpeg layered-video access-unit association API proposal

## Purpose

This proposal defines an upstream-compatible FFmpeg packet contract for a demuxer that can prove two packets contribute to one layered-video access unit. It is generic: Dolby Vision, LCEVC, scalable codecs, and future formats share this contract.

It never derives a relationship from PTS, DTS, duration, packet order, file position, stream index, or static topology. The side data is optional. Absence, malformed data, unsupported values, or a role conflict means no association and consumers fail closed.

## Proposed public API

Append AV_PKT_DATA_LAYERED_VIDEO_ASSOCIATION before AV_PKT_DATA_NB. Publish a versioned fixed-layout payload and generic public enums:

    AVLayeredVideoFormat:
      UNSPECIFIED, DOLBY_VISION, LCEVC, SCALABLE_VIDEO, OTHER

    AVLayeredVideoRole:
      UNSPECIFIED, PRIMARY, ENHANCEMENT

    AVLayeredVideoAssociationScope:
      UNSPECIFIED, ACCESS_UNIT

    AVLayeredVideoAssociation:
      uint32_t version;
      uint32_t size;
      uint64_t authority_generation;
      uint64_t association_id;
      int64_t stream_group_id;
      AVLayeredVideoFormat format;
      AVLayeredVideoRole role;
      AVLayeredVideoAssociationScope scope;
      uint32_t flags;

association_id is opaque. Equality is meaningful only with identical non-zero authority_generation, stream_group_id, format, and ACCESS_UNIT scope in one demux authority domain. The fields are never timestamps, sample positions, pointers, or application identities. size and reserved flags permit compatible extension.

The initial API has one scope: ACCESS_UNIT. Consumers reject unknown version, undersized payload, unknown scope/role/format/flags, and zero ID or authority generation.

## ABI and lifetime

This is an additive FFmpeg API: appending an AVPacketSideDataType and publishing its payload does not change AVPacket or AVPacketSideData layout. It remains subject to normal FFmpeg upstream review and library versioning.

| Operation | Required contract |
| --- | --- |
| av_packet_ref and av_packet_clone | Preserve an independent payload copy, as av_packet_copy_props already copies packet side data. |
| av_packet_move_ref | Transfer payload ownership with the packet. |
| One-input / one-output BSF | Preserve the record unchanged only if output represents the same access unit. |
| Component-extracting BSF | Preserve ID, generation, format, and scope only when exact lineage is proven; set role only when the BSF proves the emitted component. |
| Split, merge, synthetic, or ambiguous BSF | Remove the record unless it can document exact contribution lineage. |
| Decoder frame output | Packet side data does not automatically become frame side data. A decoder needs a companion AV_FRAME_DATA_LAYERED_VIDEO_ASSOCIATION contract or an explicit application packet-to-frame path such as AV_CODEC_FLAG_COPY_OPAQUE. |

dovi_split is an appropriate preservation test because it calls av_packet_copy_props. It must change role only when its operating mode proves which component it emitted. This property cannot be assumed of arbitrary BSFs.

A complete generic FFmpeg series should propose AV_FRAME_DATA_LAYERED_VIDEO_ASSOCIATION with equivalent value semantics. Until it exists, a decoder must not claim frame association merely because it returned a frame.

## Relationship to stream groups

AVStreamGroupLayeredVideo remains topology only: related AVStreams, el_index, dimensions, group type, and group ID. It supplies no access-unit sequence. The proposed packet side data references the group only to scope an authority-issued token; the group is never a pairing key.

## Demux producer rules

| Demuxer | Current evidence | Association producer decision |
| --- | --- | --- |
| MOV | vdep, P7 configuration, and internal per-track sample tables. | Do not emit today. A MOV patch is possible only after Dolby/ISO rules prove a cross-track sample/access-unit relation. It must create a validated token while reading that relation, never expose or compare current_index opportunistically. |
| Matroska | FFmpeg states there is no cross-track DV reference; topology is inferred from configuration. Block groups and BlockAdditional are track-local. | Do not emit. A standards-defined cross-track block/access-unit relation or container extension is required first. |
| MPEG-TS | dependency_pid, BDMV PID recognition, program membership. | Do not emit. PID dependency is not PES/access-unit identity; require a standards-backed elementary-stream/PES relation. |
| Blu-ray playlist | MPLS primary/subpath topology and synchronization facts. | Do not emit from sync_pts, PID convention, ordering, or timestamps. It may only pass through a future verified source token. |
| Packed layered elementary stream | Related components are contained in one source packet. | A demuxer or component-extracting BSF may issue/preserve an access-unit token because that packet is the authority, with proven role assignment. |

## Consumer contract

A consumer associates only when all of these match:

1. Supported version and exact payload validation.
2. Non-zero association ID and authority generation.
3. Same provider domain, group, format, and ACCESS_UNIT scope.
4. Exactly one PRIMARY and one ENHANCEMENT role.
5. Current consumer timeline/seek generation.

Duplicates, missing counterparts, unknown values, stale authority, source invalidation, and capacity failure reject enhancement and retain primary-only fallback. Timing never repairs a missing fact.

Kodi would translate a valid record at its demux boundary into LayeredContributionAssociation, add Kodi timeline generation and its exact SourceContributorIdentity values, then preserve it through owned packets, FFmpegVideoPacketProvenance, SecondaryVideoContributor, QualifiedVideoExecution, and PresentationTransaction. That transport does not create a renderer or slot authority.

## Upstream tests

- Malformed size/version, zero values, unknown flags/role/format/scope, and duplicate roles reject.
- Packet alloc/ref/clone/move/unref preserve or release payload correctly.
- One-to-one BSFs preserve it; extractors preserve it only with documented role conversion; ambiguous filters drop it.
- Packed layered fixture proves exact lineage without timestamp matching.
- MOV producer tests are added only after a standards-backed relation is proven.
- Matroska and MPEG-TS/Blu-ray tests assert no association under current topology-only signalling.
- Decoder-frame tests require the companion frame API or explicit COPY_OPAQUE provenance.

## Recommendation

Submit a small generic upstream API patch first: side-data definition, lifecycle rules, and packet/BSF tests. Container producers must be separate patches and require specification-backed access-unit evidence. This keeps the API broadly useful and makes unavailable evidence fail closed.
