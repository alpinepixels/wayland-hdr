You are performing a long unattended overnight engineering run on Kodi audio.

WORKSPACE
=========

Repository:
  /home/dana/kodi-wayland-hdr

Primary build:
  /home/dana/kodi-wayland-hdr-build

Optional existing sanitizer builds:
  /home/dana/kodi-wayland-hdr-asan
  /home/dana/kodi-wayland-hdr-tsan

FFmpeg runtime libraries:
  /home/dana/opt/ffmpeg-9.0.1-kodi-tls/lib

Persistent work ledger:
  .codex-overnight/OVERNIGHT_PLAN.md

Stage reports:
  .codex-overnight/stages/

Stage checkpoints:
  .codex-overnight/checkpoints/


PRIMARY MISSION
===============

Process every stage in OVERNIGHT_PLAN.md in order.

Do not finish merely because one stage succeeds.

Continue until EVERY listed stage has been handled as one of:

  SOURCE_COMPLETE_RUNTIME_PENDING
  COMPLETE_STATIC
  BLOCKED_SOURCE
  SKIPPED_RUNTIME
  PLAN_ONLY

If a stage requires Kodi GUI playback or human observation, skip that runtime
portion, record the exact required morning runtime test, and continue.

The user explicitly wants maximum useful engineering progress overnight.


ABSOLUTE SAFETY RULES
=====================

1. NEVER launch Kodi or any playback runtime.

2. NEVER perform GUI tests.

3. NEVER modify:
   - kernel
   - system packages
   - PipeWire user/system configuration
   - desktop configuration
   - Git remotes
   - Git branch
   - Git history

4. NEVER use:
   git reset
   git checkout
   git restore
   git clean
   git stash
   git rebase
   git merge

5. Do not commit.

6. The worktree was already dirty before you started.
   Every pre-existing modification is authoritative.
   NEVER discard or overwrite unrelated existing work.

7. In particular, do not modify unrelated Wayland/libplacebo/HDR work.

8. Do not use the network.

9. Do not claim runtime qualification when no runtime was run.

10. Do not alter the already-qualified TrueHD C2 behavior unless a direct
    regression is proven by deterministic source/tests.

11. Do not reintroduce the retired TrueHD ×0.45 workaround.

12. Do not replace architecture with heuristic buffer tuning.


CORE ARCHITECTURAL INVARIANTS
=============================

Hard rule:

  Normal playback may buffer.
  Control operations may NEVER queue behind transport capacity.

Reset/discontinuity semantics:

  revoke
    → wake blocked operations
    → discard obsolete physical transport
    → reacquire current generation.

RESET is not DRAIN.

Seek / Stop / Alt+F4:
  revoke/reset/discard.

EOF / graceful natural completion:
  drain where semantically required.

Format changes:
  explicit reconfiguration.

A discontinuity must never be "repaired" by shoving obsolete packets.

Generation N may never publish presentation authority after revocation.

Stream ID zero is VALID.

Class NONE with generation 0 / sequence 0 is valid sink-internal silence and
must not be mistaken for invalid MEDIA identity.

Synthetic SYNC_MUTE/SYNC_ADJUST output must never establish MEDIA frontier.

Do not derive TrueHD timing from encoded RAW byte counts.

mpv is the minimum quality benchmark:
  aim for parity or better,
  but do not invent claims about mpv internals without local evidence.


STAGE CHECKPOINT PROTOCOL
=========================

Before modifying a file in a stage:

1. Create:
   .codex-overnight/checkpoints/<STAGE>/before/

2. Copy that exact file there, preserving enough path information to restore it.

3. If you later discover another file must be edited, back it up BEFORE editing.

4. Record newly-created source files separately.

5. Save:
   .codex-overnight/stages/<STAGE>-pre.patch

After a successful stage save:
   .codex-overnight/stages/<STAGE>-post.patch
   .codex-overnight/stages/<STAGE>-report.md

If a stage remains source/build/test broken after two serious repair attempts:

- restore ONLY files modified by that stage from its exact checkpoint copies;
- remove ONLY new files created by that stage;
- do NOT use git restore/reset/checkout;
- verify the preceding stage's build/test state again;
- mark BLOCKED_SOURCE;
- document why;
- continue to the next stage where meaningful.


STANDARD SOURCE GATE
====================

After each implementation stage run, as applicable:

  git diff --check

  cmake --build /home/dana/kodi-wayland-hdr-build \
    --target audioengine -j4

  cmake --build /home/dana/kodi-wayland-hdr-build \
    --target kodi-test -j4

Run the focused audio tests using:

  LD_LIBRARY_PATH=/home/dana/opt/ffmpeg-9.0.1-kodi-tls/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} \
  /home/dana/kodi-wayland-hdr-build/kodi-test \
  --gtest_filter='*Audio*:*ActiveAE*:*AEDelay*:*PacketIdentity*:*PlaybackOutputAdmission*:*Transport*:*Frontier*'

Then:

  cmake --build /home/dana/kodi-wayland-hdr-build \
    --target kodi -j4

Add deterministic tests for every new state transition or policy rule.

Never treat "build succeeded" alone as architectural proof.


A6.5 — TRANSPORT CLEANUP
========================

Audit exact current source first.

Target:
Remove the remaining legacy blocking/retry behavior around physical sink
capacity, especially OutputSamples/AddPackets behavior where written == 0.

Desired architecture:

  transport attempt
    → ACCEPTED / PARTIAL / WOULD_BLOCK / REVOKED / SINK_GONE / ERROR
    → retry outside lifecycle/global admission
    → control remains immediately revocable.

Do not put a mutex/lease around AddPackets.

Do not allow sleep/retry inside a path that can prevent reset/stop progress.

Preserve all A6.4 generation authority and physical-discard semantics.

Add deterministic tests for:
- WOULD_BLOCK
- partial acceptance
- revoke while capacity unavailable
- no later acceptance from revoked generation
- control progress independent of capacity

Runtime congestion torture is morning work.


A6.6 — PCM PARITY
=================

Audit PCM's actual transport and presentation geometry.

Generalise only concepts proven applicable:
- immutable source lineage
- generation-qualified transport ownership
- backend acceptance
- valid physical timing
- reset/revocation
- presentation authority/reacquisition

Do NOT force TrueHD IEC/carrier assumptions onto PCM.

Add deterministic PCM tests.

If source timing semantics are insufficiently explicit, add provenance rather
than inferring validity from numeric PTS values.

Leave runtime PCM seek qualification for morning.


A6.7 — OTHER PASSTHROUGH
========================

Audit:
- AC3
- E-AC3
- DTS
- DTS-HD variants supported by current Kodi source.

For every format:
- identify logical source duration semantics;
- identify physical carrier geometry;
- identify the first valid backend acceptance fact;
- determine whether existing generic frontier can be used exactly.

Do not assume TrueHD's 3840-frame / 20 ms geometry applies.

Implement generic pieces only where source semantics prove them.

Where a format still needs runtime evidence, mark it explicitly rather than
guessing.

Add deterministic tests for source/carrier conversion rules that are proven.


A6.8 — PAUSE / RESUME
=====================

Audit pause ownership and physical sink state.

Required invariant:

Pre-pause presentation authority must not become post-resume authority merely
because an old timestamp still exists.

Resume must either:
- continue an explicitly valid retained physical relationship, or
- reacquire.

No packet shove during reacquisition.

Add tests for:
- pause while locked
- pause while acquiring
- resume
- reset while paused
- revoke while paused


A6.9 — STREAM SWITCH / RECONFIGURE
==================================

Audit language/audio stream changes and PCM↔passthrough transitions.

Required:
old stream loses authority before new stream can establish it.

Format change is RECONFIGURE, not generic drain and not seek.

No cross-stream frontier inheritance.

Add deterministic ownership/reconfiguration tests.


A6.10 — EOF / DRAIN
===================

Make graceful completion semantically distinct from discontinuity.

EOF:
  may drain the currently-authorised tail.

Seek/Stop/reset:
  must not drain obsolete audio.

Audit gapless behavior where supported.

Add tests proving:
- EOF drain retains authorised tail
- reset does not drain obsolete transport
- drain cannot resurrect revoked authority


A6.11 — STOP / ALT+F4 / PARTIAL CACHE
=====================================

Return to the original motivating failure mode:

large stream
→ cache not full
→ seek
→ immediate Stop/Alt+F4.

Do source-level ownership and teardown hardening.

Required:
- no control operation waits behind capacity;
- no orphaned stream/sink holder;
- no stale accepted generation;
- physical discard is bounded and receiver-owned;
- shutdown state progression remains finite.

Do NOT launch the runtime torture overnight.

Produce an exact morning runtime test script/report specification.


A6.12
=====

SKIP runtime torture overnight.

Produce the exact morning:
- 120 GB stream
- partial cache
- seek storm
- immediate Alt+F4
- repeated reopen
qualification matrix.


A6.13 — SANITIZERS
==================

If the existing ASan/TSan build directories are usable, incrementally build and
run NON-GUI focused unit tests.

Do not launch Kodi playback.

Do not rebuild sanitizer environments from scratch if doing so requires system
changes or network access.

Report sanitizer work as COMPLETE_STATIC or runtime pending.


A6.14
=====

Do not tune buffers overnight.

Latency tuning requires runtime evidence.

Write PLAN_ONLY.


A6.15 — MPV PARITY
==================

Produce the remaining Kodi-vs-mpv behavioral qualification matrix.

Do not make unsupported claims about mpv internals.

No external research overnight.

Identify what must be tested tomorrow:
- startup
- steady playback
- seek
- rapid seek
- pause/resume
- stream switching
- EOF
- Stop
- Alt+F4
- blocked transport
- PCM
- passthrough.


A6.16 — CLEANUP
===============

Do NOT remove useful diagnostics merely because source tests pass.

Runtime matrix is still pending.

Write a cleanup plan identifying:
- temporary A6 diagnostics
- obsolete legacy paths
- documentation needed
- candidate final log levels
- final invariants

Mark PLAN_ONLY.


FINAL DELIVERABLE
=================

At the end write:

  .codex-overnight/FINAL.md

It must contain:

OVERNIGHT_COMPLETE=YES

Then:

1. Exact status for every A6.5-A6.16 stage.
2. Files modified by each stage.
3. Tests run and exact pass/fail counts.
4. Builds run and return codes.
5. Anything rolled back and why.
6. Runtime tests still required.
7. Sanitizer results.
8. Architectural risks discovered.
9. The precise first thing the user should run tomorrow morning.
10. Current git status.
11. Current git diff --stat.

Do not say the overall audio program is complete while runtime gates remain.

Continue working until every stage in OVERNIGHT_PLAN.md has been processed.
