# Phase 2 Ledger

- Current HEAD: `6b343810d1`
- Active work: Phase 3 deterministic presentation scheduler / ATC architecture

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

- Status: DEFERRED TO P2-08
- Commit: —
- Implementation branch: `p2-windows-completion-pending-build`
- Goal: Generation-qualified Windows completion contract implemented, pending the authoritative MSVC/Windows SDK build and runtime validation.
- Tests: Linux-side focused Release/ASan/TSan 17/17 passed.
- Build evidence: Fedora MinGW invoked `WinRenderer.cpp` and `windows/RendererBase.cpp` but stopped in unsupported Windows dependencies before the modified implementation: missing FXC, Kodi Windows dependency bundle, Effects11 `d3dx11effect.h`, and compatible Windows SDK environment.
- Remaining risks: MSVC compile, full Windows link, D3D runtime behavior, and integration of the holding branch.

## P2-07 Terminal retirement and renderer destruction

- Status: COMPLETE
- Commit: `6b343810d1`
- Goal: Ensure terminal shutdown waits for producer quiescence and every physical owner to reach terminal disposition before renderer/backend destruction.
- Tests: Focused shutdown tests: Release 10/10; ASan 10/10; TSan 10/10. The complete Release `kodi`/`kodi-wayland` build passed before the final focused correction.
- Remaining risks: VAAPI/EGL and DRM/KMS hardware-backed terminal-completion smoke validation.

## P2-08 Stress, sanitizer and platform validation

- Status: PENDING
- Commit: —
- Goal: Validate the completed lifecycle contract under stress, sanitizers, and supported platforms.
- Tests: Pending repeated seek/reconfigure/shutdown stress, ASan, TSan, LeakSanitizer, and platform smoke tests.
- Validation plan: Expensive foreign-platform validation is deferred until after Phase 3 and interface freeze. Cheap Linux-native compile, runtime, and sanitizer validation continues during Phase 3.
- Remaining risks: Unavailable hardware and platform paths require external validation. The P2-06 Windows implementation remains preserved on branch `p2-windows-completion-pending-build`.
