# Phase 2 Operating Brief

## Workspace

- Source: `/home/dana/kodi-wayland-hdr`
- Release: `/home/dana/kodi-wayland-hdr-build`
- ASan: `/home/dana/kodi-wayland-hdr-asan`
- TSan: `/home/dana/kodi-wayland-hdr-tsan`
- Branch: `kodi-atc-control-plane`

## Standing restrictions

- Do not use sudo, install, push, or commit unless explicitly requested.
- Do not perform destructive Git operations.
- Do not begin unrelated Vulkan, libplacebo, tone-mapping, scaler, or UI work.
- Preserve the completed Phase 1 audio-provenance baseline.

## Ownership contract

- RenderManager owns the logical slot lifecycle; the renderer/backend owns physical resources.
- Logical retirement, backend release request, and backend release completion are distinct events.
- `RETIRING` becomes `FREE` only after generation-qualified completion.
- A stale completion cannot affect a newer generation.
- Reusing a physical allocation never preserves logical ownership.
- Shutdown closes output admission before joining producer threads and destroying the renderer.

## Typed flush requests

- `TIMELINE_INVALIDATION` permits physical allocation reuse.
- `RECONFIGURE` does not permit reuse.
- `SHUTDOWN` closes admission and does not permit reuse.
- Every request retires queued, current, and past logical owners.

## Slot states

`UNAVAILABLE`, `FREE`, `SUBMITTING`, `QUEUED`, `PRESENT_CURRENT`, `PRESENT_PAST`, `RETIRING`.

## Per-slice workflow

1. Confirm branch, HEAD, and a clean working tree.
2. Inspect only the direct call chain.
3. Add deterministic tests.
4. Implement the smallest correction.
5. Run focused Release, ASan, and TSan validation.
6. Build the full Release target when runtime or interface code changes.
7. Report deltas only.
8. Do not commit unless explicitly requested.

## Final report

Report only the baseline, defect, implementation, files, tests, Release, ASan, TSan,
remaining risks, Git status, and diff stat. Do not repeat unchanged architecture. Target
fewer than 700 words.
