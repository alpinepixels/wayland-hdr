# Kodi Audio Bullet Train — Overnight Codex Plan

Persistent state file. Update this file as work proceeds.

## Existing qualified checkpoint

A6.4C TrueHD presentation control: COMPLETE.

Do not redesign or regress it.

Qualified architecture:

AudioPacketIdentity
→ generation-qualified AudioSubmissionHandle
→ post-IEC backend acceptance
→ valid physical sink delay
→ AudioPresentationFrontier
→ NO_FRONTIER
→ ACQUIRING
→ LOCKED
→ drift-only synchronization.

The pre-architecture TrueHD ×0.45 workaround is retired.

## Overnight schedule

- [BLOCKED_SOURCE] A6.5 — Remove remaining blocking transport retry behavior
- [ ] A6.6 — PCM presentation/frontier parity
- [ ] A6.7 — Other passthrough formats qualification/generalisation
- [ ] A6.8 — Pause/resume ownership and reacquisition
- [ ] A6.9 — Audio stream switching / format reconfiguration
- [ ] A6.10 — EOF / DRAIN / gapless distinction
- [ ] A6.11 — Stop / Alt+F4 / partial-cache teardown architecture
- [ ] A6.12 — Runtime torture: SKIP OVERNIGHT, document exact morning test
- [ ] A6.13 — ASan/TSan source/unit qualification where locally possible
- [ ] A6.14 — Buffer/latency tuning: SKIP, runtime evidence required
- [ ] A6.15 — mpv parity: produce remaining runtime comparison matrix only
- [ ] A6.16 — Production cleanup: PLAN ONLY until runtime matrix is qualified

## Status vocabulary

SOURCE_COMPLETE_RUNTIME_PENDING
COMPLETE_STATIC
BLOCKED_SOURCE
SKIPPED_RUNTIME
PLAN_ONLY

Do not write COMPLETE for any stage whose required runtime gate was not run.
