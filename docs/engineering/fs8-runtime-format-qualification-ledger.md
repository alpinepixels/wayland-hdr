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
