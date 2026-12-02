# Stage 5 runtime qualification playback validation plan

## Purpose and boundary

This plan validates that real, operator-selected Dolby Vision Profile 7 samples
reach the existing Stage 5 *source qualification* boundaries. It does not
validate FEL reconstruction quality, issue an enhancement resource to a
renderer, or claim Dolby Vision output. Playback, if performed, is attended by
an operator; this document does not authorize unattended Kodi GUI execution.

The only authority for a packed contribution remains the shared
`SourceContributorIdentity` copied from one owned source packet through the
primary decoder and `dovi_split(mode=el)` secondary decoder. PTS, DTS, packet
order, stream position, and visual comparison are not qualification evidence.

## Preconditions

- Use a build linked to patched FFmpeg 9.1 with the layered recovery API and `dovi_split` available.
- Enable Kodi debug logging and preserve the resulting log with the sample
  identifiers redacted or represented by local aliases.
- Record the build revision, FFmpeg library path, selected video stream facts,
  and whether the sample is known independently to be MEL or residual-active
  FEL. Kodi must not infer MEL/FEL classification from this validation.
- Start each case at a new playback session. Exercise one attended seek and
  one stop/reopen where the sample and operator permit it.

## Diagnostic contract

At codec open, a P7 HEVC stream emits one source-fact record:

```text
ENHANCED-CONTRIBUTOR qualification source=profile-7
  baseLayer=<bool> enhancementLayer=<bool> rpu=<bool>
  topology=<container-associated|not-container-associated>
```

The following outcomes are authoritative only for their stated local boundary:

| Log outcome | Meaning | It does not prove |
| --- | --- | --- |
| `source=packed-profile-7 ... outcome=disabled reason=...` | The packed secondary branch was eligible but cannot initialize in this runtime. | EL decode, association, FEL execution, or presentation. |
| `detected packed Profile-7 source; secondary contributor decoding enabled` | `dovi_split(mode=el)` and the secondary decoder initialized. | A frame was admitted or paired. |
| `outcome=associated timeline=... decoderEpoch=...` | The first exact packed contributor frame was admitted to the primary `VideoPicture` after a lifecycle boundary. | Reconstruction quality or renderer use. |
| `outcome=rejected reason=...` | The non-presenting secondary branch rejected a packet/frame at its typed boundary. | A primary playback failure. |
| `source=profile-7 outcome=primary-only reason=container-topology-without-access-unit-association` | Static container relationship exists but lacks authoritative access-unit association. Kodi intentionally retains primary-only fallback. | A BL/EL pair, even when timestamps appear aligned. |

Repeated ready packets and the same consecutive rejection are intentionally not
logged. Seek, reset, reopen, and a changed source timeline re-arm the first
association signal. The log contains no frame-pairing timestamps.

### Transition-cause diagnostics

Every source-timeline increment logs `VIDEOTIMELINE transition` with old and
new generations. Every decoder-epoch increment logs `DECODERGEN transition`
with old/new epoch and the current timeline. The Stage 5 contributor branch
also logs its exact mailbox invalidation, including pending ownership, and
every mailbox rejection with current/contributor timeline and epoch.

The typed reason vocabulary is `OPEN`, `FLUSH`, `SEEK`, `DECODER_RESET`,
`FORMAT_CHANGE`, `STREAM_RECONFIGURE`, `OUTPUT_RECONFIGURE`, `SHUTDOWN`, and
`UNKNOWN`. It is diagnostic context only; it never participates in source
association, mailbox admission, or renderer ownership.

## Sample matrix

| Case | Required evidence | Expected Stage 5 outcome | Pass criterion |
| --- | --- | --- | --- |
| P7 packed single-track, known MEL | P7 source facts; FFmpeg 9 `dovi_split`; attended start/seek/reopen. | Secondary branch enabled and, when FFmpeg supplies EL output, first exact association. | Primary playback remains stable; association only appears after contributor admission. |
| P7 packed single-track, known residual-active FEL | Same as MEL case, with independently established residual-active sample label. | Same source qualification as MEL. | No claim that contributor admission reconstructs FEL; primary behavior remains stable. |
| P7 with container-associated BL/EL topology | Source facts with `topology=container-associated`. | Explicit primary-only fallback. | No secondary contributor association appears; no PTS/DTS/order based pairing is attempted. |
| P7 packed source with unavailable/failed secondary capability | Source facts and disabled reason. | Primary-only decode path. | Primary playback is unaffected; no enhancement resource/presentation occurs. |
| Primary-only HDR/SDR control | Existing playback qualification. | No Stage 5 contributor signals required. | No regression in primary video behavior. |

## Procedure

1. Capture the source-fact line at codec open and classify the case by the
   sample's independently known packaging, not by timestamps or rendered
   output.
2. For a packed P7 sample, confirm either the disabled reason or successful
   secondary-decoder initialization. If initialization succeeds, confirm the
   first `outcome=associated` line before and after one attended seek/reopen.
3. For a container-associated sample, confirm the explicit primary-only line
   and absence of contributor association logs. This is the correct result
   until FFmpeg provides access-unit association side data.
4. Record any `outcome=rejected` reason with its lifecycle action. Treat a
   stale-timeline rejection around seek/reset as fail-closed evidence; diagnose
   persistent decoder or mailbox rejection before proceeding.
5. Check that no log asserts a render handle, renderer slot, transaction
   authorization, compositor submission, or FEL reconstruction for the
   enhancement contributor.

## Acceptance and stop conditions

Pass runtime qualification only when the observed diagnostics match the matrix,
primary playback has no new regression, and no source association is inferred.
The maximum claim is that a packed source produced an exact, non-presenting
secondary contributor.

Stop and preserve logs if a contributor is associated after a timeline change
without a new source identity, a container-associated sample reaches the packed
path, a stale contributor becomes active, or any diagnostic implies renderer
execution. Independent BL/EL routing and all FEL rendering remain blocked on
the future FFmpeg per-access-unit association contract and a separate atomic
renderer staging design.
