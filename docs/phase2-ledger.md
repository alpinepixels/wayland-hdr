# Phase 2 Ledger

- Current HEAD: `8db7055097`
- Active slice: P2-06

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

- Status: COMPLETE
- Commit: `b2d78abf7f`
- Goal: Prove or correct VAAPI imported-texture unmap ordering relative to GL/GPU completion and produce generation-qualified release disposition.
- Tests: Release focused passed; ASan focused passed; TSan focused passed; complete Release build passed.
- Result: VAAPI now performs GPU completion before fence deletion, import unmap, EGL/GL teardown, picture release, and generation clearing. VAAPI declines timeline-invalidation reuse because its existing import and backend generation cannot safely transfer to a newer logical lifetime.
- Remaining risks: Hardware-backed VAAPI/EGL smoke validation and terminal destructor behavior remain deferred.

## P2-05 DRM PRIME/GLES completion contracts

- Status: COMPLETE
- Commit: `8db7055097`
- Goal: Define generation-qualified physical-completion contracts for DRM PRIME and DRM PRIME GLES, replacing legacy boolean completion assumptions where needed.
- Tests: Release focused 16/16; ASan focused 16/16; TSan focused 16/16; complete Release build passed; GBM/GLES production targets `videorenderers_hwdec` and `windowing_gbm` compiled.
- Result: Direct DRM PRIME scanout now tracks generation-qualified bridge ownership; active scanout remains incomplete until advance or blocking disable; DRM PRIME GLES requires exact-generation fence completion; terminal release destroys fences, EGL images, GL textures, descriptors, retained buffers, identities, and generations; all DRM PRIME dispositions decline allocation reuse.
- Remaining risks: Terminal destruction with outstanding scanout or fences remains deferred to P2-07.

## P2-06 Windows completion contract

- Status: ACTIVE
- Commit: —
- Goal: Replace Windows renderer-wrapper boolean completion assumptions with generation-qualified physical dispositions.
- Tests: Pending.
- Remaining risks: D3D resource lifetime, decoder-surface ownership, GPU query/fence semantics, and Windows build availability.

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
