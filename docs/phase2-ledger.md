# Phase 2 Ledger

- Current HEAD: `858c6bbdc9`
- Active slice: P2-04

## P2-01 Typed renderer flush requests

- Status: COMPLETE
- Commit: `ce25e7e155`
- Goal: Replace ambiguous RenderManager-facing boolean flush meaning with typed timeline-invalidation, reconfiguration, and shutdown requests.
- Tests: Typed flush-disposition and RenderManager logical-retirement coverage.
- Remaining risks: Backend release completion is still synchronous or assumed where no explicit completion mechanism exists.

## P2-02 Shutdown producer admission and late-output rejection

- Status: COMPLETE
- Commit: `7f3d27bd00`
- Goal: Close shared audio/video output admission before thread join and reject late, partial, delayed, or reserved output.
- Tests: Shutdown reservation, late video cancellation, audio full/partial/drain rejection, reopen, and sanitizer-focused coverage.
- Remaining risks: Backend callbacks and physical completion remain backend-specific work.

## P2-03 Configure reconfiguration transaction

- Status: COMPLETE
- Commit: `858c6bbdc9`
- Goal: Define a generation-safe transaction for renderer configuration changes without admitting stale work or conflating logical retirement with physical completion.
- Tests: Release 13/13; ASan 13/13; TSan 13/13; complete Release build passed.
- Remaining risks: Legacy backends may defer renderer replacement when they cannot provide generation-qualified physical completion.

## P2-04 VAAPI release/GPU completion ordering

- Status: ACTIVE
- Commit: —
- Goal: Prove or correct VAAPI imported-texture unmap ordering relative to GL/GPU completion and produce generation-qualified release disposition.
- Tests: Pending.
- Remaining risks: Backend-specific completion semantics and asynchronous GPU ownership.

## P2-05 DRM PRIME/GLES completion contracts

- Status: PENDING
- Commit: —
- Goal: Define explicit DRM PRIME and GLES resource-release and completion contracts.
- Tests: Pending platform-focused ownership and completion tests.
- Remaining risks: Imported buffers, mappings, textures, and callbacks may have different completion boundaries.

## P2-06 Windows completion contract

- Status: PENDING
- Commit: —
- Goal: Define the Windows renderer's synchronous or asynchronous release-completion contract.
- Tests: Pending Windows build and renderer lifecycle coverage.
- Remaining risks: Platform behavior is unavailable in the current Linux build trees.

## P2-07 Terminal retirement and renderer destruction

- Status: PENDING
- Commit: —
- Goal: Reconcile all retiring ownership before terminal renderer/backend destruction.
- Tests: Pending shutdown-state matrix and stale-completion-after-destruction tests.
- Remaining risks: Late backend completion and callback lifetime remain unresolved.

## P2-08 Stress, sanitizer and platform validation

- Status: PENDING
- Commit: —
- Goal: Validate the completed lifecycle contract under stress, sanitizers, and supported platforms.
- Tests: Pending repeated seek/reconfigure/shutdown stress, ASan, TSan, LeakSanitizer, and platform smoke tests.
- Remaining risks: Unavailable hardware and platform paths require external validation.
