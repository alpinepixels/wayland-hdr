# Kodi S3 pre-Taiwan engineering checkpoint

Date: 2026-10-21
Source checkpoint base: `403c1a55e52e52534501c113870f81dc3902f2ba`
Purpose: preserve the accumulated Kodi Vulkan/Wayland/libplacebo development state and provide a resumable status, not to assert that every workstream is complete.

## State at checkpoint

The worktree contains a large accumulated source and test delta across Kodi application/input handling, VideoPlayer/RenderManager, Vulkan, Wayland, GUI resource ownership, tests, flight tooling, and documentation. The checkpoint branch includes this working-tree state on top of the source branch's existing history. The binary/build directories and physical-flight archives are not project source and are excluded.

## Implemented architecture and qualification status

The following areas have substantial source implementation and deterministic coverage. Qualification remains contract-specific; source presence or modeled tests do not imply universal hardware qualification.

- Native Wayland/Vulkan presentation ownership, exact presentation feedback matching, output/runtime generations, and explicit target/command/resource lifetime contracts.
- Vulkan hardware decode and VideoPlayer/RenderManager source/ticket work identities, including source-bound geometry and completion/reconciliation paths.
- libplacebo SDR/HDR processing and distinct SDR/PQ output and presentation authorities.
- GUI-only and VIDEO_GUI composition, immutable GUI snapshots/content generations, GUI texture upload dependencies, and leases that retain resources through GPU use.
- VIDEO_GUI snapshot-generation handling and queued/prepared work paths, with cancellation and stale-identity validation.
- HDR candidate activation/recovery and physical predecessor/successor ownership paths.
- CLOCK-1 Wayland presentation timestamp mapping and circular phase correction, with clock-domain limits retained in analysis.
- OBS-1 logging policy and selective flight recording/analyzers, including focused capture profiles.
- Exact pending-completion final-shutdown progression: transient pending exact Vulkan waits retain quiescence; the owning executor consumes completion before destruction. Deterministically qualified in focused shutdown tests; broader physical teardown scenarios remain to be checked.

## Known incomplete or open qualification

- HDR playback still has some frame-cadence irregularity; distinct-picture cadence and physical presentation evidence must be evaluated separately.
- Low-refresh playback stutter has also appeared in older OpenGL builds, so not every playback symptom is attributable to this Vulkan branch.
- Video delivery interruptions and source/PTS progression remain under investigation.
- Shutdown progression has a focused deterministic correction, but not every teardown mode/device-loss/runtime replacement scenario has physical qualification.
- Existing controller-suite and PQ timeline test failures have not all received final attribution; retain them as visible follow-up items rather than treating them as passed.
- OpenGL HDR is not currently functional in the newer custom build.

## Build and flight collection

Configured build tree: `/home/dana/kodi-wayland-hdr-build`.

Collector-supported full build targets are `rendering_vulkan_test`, `rendering_vulkan`, `kodi-test`, and `kodi`. The collector's default command uses `cmake --build "$BUILD" --target ... -j2`; recent final Kodi/test builds have also been run serially with `cmake --build /home/dana/kodi-wayland-hdr-build --target kodi-test kodi -j1` where resource constraints warranted it.

The flight collector is `tools/vulkan-flight/collect-fedora-wayland.sh`. Set `KODI_BUILD` to select the configured build tree, `KODI_VULKAN_FLIGHT_PROFILE` to select a supported profile, and `KODI_VULKAN_FLIGHT_BUILD_TARGETS` to override the build-target list. Supported profiles documented by the tool include `FULL`, `CLOCK_CADENCE`, `VULKAN_PRESENTATION`, and `SHUTDOWN_OWNERSHIP`. Review the collector's prompt and provenance before any launch; this checkpoint does not authorize an unattended runtime flight.

## Resume guidance

Start with the checkpoint commit and its documentation, inspect the current status and the known open qualification items above, then select one bounded workstream. Preserve exact source/ticket/runtime/output identities and independent SDR/PQ authorities. Do not infer physical qualification from tests alone.
