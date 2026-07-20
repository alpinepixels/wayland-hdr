# Phase 2 Ledger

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

- Status: ACTIVE
- Commit: —
- Goal: Define a generation-safe transaction for renderer configuration changes without admitting stale work or conflating logical retirement with physical completion.
- Tests: Pending deterministic configure-overlap, rejection, cancellation, and generation tests.
- Remaining risks: Current `Configure()` call chains may overlap producer admission and backend replacement.

## P2-04 VAAPI release/GPU completion ordering

- Status: PENDING
- Commit: —
- Goal: Make VAAPI release request and GPU completion ordering explicit and generation-qualified.
- Tests: Pending VAAPI release/completion and stale-callback coverage.
- Remaining risks: Logical retirement may precede demonstrable GPU completion.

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
