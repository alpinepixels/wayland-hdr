# Stage 5 integration record

**State:** working implementation consolidated; Stage 5 is not fully qualified.

This record describes the implementation integrated on `integration/vulkan-qualified-20261106`. It is not a claim that every decoder/backend combination, reconstructed pixel, or presentation path has passed final qualification.

## Integrated work

The integration includes the accumulated shared format/source/output contracts and their renderer handoff; BL/EL/RPU contributor association and decoder generation handling; seek/recovery and first-picture handling; shared libplacebo execution for standalone OpenGL and Vulkan; Vulkan producer, composition, output and Wayland presentation integration; VAAPI import and software-frame paths; HDR/Dolby Vision policy and signal-envelope qualification; ActiveAE/PipeWire startup work; bounded recorder, collector, provenance and analysis tools; one-shot FEL capture/PPI support; and the associated policy, ownership, lifecycle, recorder and renderer tests.

`docs/fq/FQ_ARCHITECTURE_AUDIT.md` records the architecture review. `tools/vulkan-flight/` contains the capture validation and analysis implementation. Output-transition diagnostics remain opt-in with `KODI_OUTPUT_TRANSITION_DIAGNOSTICS`; they are compiled out by default. The root-level `claude-probes-disabled.README` note was folded into this record and is not retained as a project file.

The 5e output-transition probes are emitted through `KODI_OUTPUT_TRANSITION_DIAG_LOG` when `KODI_OUTPUT_TRANSITION_DIAGNOSTICS` is defined. The guarded probe sites are in `RenderManager.cpp`, `ColorManager.cpp`, `WinSystemWaylandVulkan.cpp`, and `VulkanRuntimeGenerationController.cpp`; each source header comment describes its records. Normal builds leave them disabled. A diagnostic build can append `-DKODI_OUTPUT_TRANSITION_DIAGNOSTICS` to the existing C++ flags for one capture, then be reconfigured with the original flags.

## Dependency reproduction

The working build uses **FFmpeg 9.0.2 plus the repository patch** at [`tools/dependencies/ffmpeg/patches/0001-layered-video-recovery-ffmpeg-9.0.2.patch`](../tools/dependencies/ffmpeg/patches/0001-layered-video-recovery-ffmpeg-9.0.2.patch), and **libplacebo v7.387.0, API 387**. Reproduction and ABI cautions are in [`docs/STAGE5_DEPENDENCIES.md`](STAGE5_DEPENDENCIES.md).

The current build evidence showed Kodi's video objects compiling against the custom FFmpeg and libplacebo headers, and the linked runtime resolving `libavcodec.so.63`, `libavformat.so.63`, `libavutil.so.61` and `libplacebo.so.387` from the corresponding custom prefixes. This verifies that build instance only; every rebuilt candidate must be checked again.

## Physical observations reported by the operator

The operator reports successful physical playback demonstrations for these FEL combinations:

- Standalone-libplacebo OpenGL with VAAPI.
- Standalone-libplacebo OpenGL with software decode.
- Vulkan with Vulkan Video decode.
- Vulkan with VAAPI.
- Vulkan with software decode.

The operator also reports DV5 operation in additional tested backend configurations, a substantial colour improvement after the NLQ numeric correction, and working layered seek recovery on the previously failing test file.

These are recorded as operator-reported physical observations, not re-measured in this consolidation task. They establish playback observations only; they do not establish reference-correct reconstructed pixels, output equivalence, or complete lifecycle sign-off.

## Qualification still required

- Numerical FEL reconstruction validation against trusted reference output.
- Production pixel correctness and output-equivalence checks across the actual renderer targets.
- Remaining common format-contract qualification.
- Single-layer format qualification and integration checks.
- Full lifecycle, resource-retirement and presentation sign-off for supported backend combinations.
- The one-shot Player Process Information capture's final physical qualification. **This is the final Stage 5 qualification stage.** Its frozen per-frame lineage must be verified; decoded pixel contents, reconstructed VDR correctness and production pixel lineage remain `UNVERIFIED` until actually measured.
- The reported FEL-specific moving-image judder near 80 seconds in the All Layers sample. The report says it occurs in the moving BL+EL+RPU test image across all five Kodi backend combinations and is absent in mpv. This issue is deliberately deferred; this integration did not investigate or alter cadence behavior.

Automated tests and successful builds establish source/build checks only. They do not replace the remaining physical and pixel-level qualification above.

## Consolidation verification snapshot

Against the final pre-commit source tree on 2026-11-11, the Release `kodi` and `kodi-test` targets built successfully. The normal Vulkan filter ran 1,087 tests from 82 suites (excluding the six VIDEO_ONLY-only cases and the known output-resolver failure): 1,085 passed, two composition-provenance tests were explicitly skipped, and the process exited 0. The six VIDEO_ONLY-only runtime-builder tests ran separately with `KODI_VULKAN_VIDEO_MODE=VIDEO_ONLY` and passed 6/6. The shared format/policy/libplacebo/audio/recovery/recorder filter ran 908 tests: 907 passed, one GUI_NAVIGATION-only recorder test was skipped, exit 0. The flight-recorder Python suite passed 183/183.

Two `TestVideoCodecPictureFormat` tests remain failing: AV1 and H.264 both reach the helper's `picture.decoded == false` assertion. Their MKV fixtures exist and both decode with the host `ffmpeg` CLI; this run did not establish which Kodi input, demux, codec creation, or first-picture step returns false. They remain unresolved and are not counted as passes. `VulkanNativeRuntimeBuilderTest.WaylandOutputResolverUsesAuthoritySequenceWithDeferredPresentationSuccessor` also remains a known failure: after activation, `system.RuntimeBundle()` is null where the test expects `runtime2Bundle`, then the test process segfaults (exit 139). The test body is unchanged from the starting HEAD and the same assertion failure is present in the earlier Stage 5 test log. It was excluded from the normal Vulkan batch; it was not repaired in this consolidation. These failures prevent a full-qualification claim and an annotated integration tag.

## Consolidation inventory

The pre-commit snapshot and complete original tracked/untracked state are preserved in the external evidence bundle. The orphaned root recorder output files `0` and `0.flightbin` were copied there with SHA-256 values and a manifest before removal; no build binary or physical flight archive was added to this commit. The active ignored in-source build outputs, historical `.codex-overnight` material, and ignored `claude-*.patch`/backup files were left untouched and remain local, outside the committed source inventory.

## FQ-E / FQ-F implementation update

The FQ-E/FQ-F follow-on adds a field-aware requirement value to the canonical direct and
processed RenderManager requests. It carries source and execution scan facts, field order,
source cadence and repeat-picture facts, deinterlace intent, and output cadence. Exact
field-pair identity and per-field timestamps are represented explicitly when supplied; the
current decoded-picture path reports NOT_PROVIDED where unavailable. This is contract
transport, not a claim that every backend can realize the operation.

The existing FEL contributor contract remains authoritative: central policy specifies
mandatory residual reconstruction, qualified resources associate exact BL/EL contributors
and decoder epoch, and exact-primary picture metadata binds the RPU. An authorized
compatible-base fallback remains separate from mandatory FEL success. No second contributor
owner or GPU-retirement path was added.

The offline FQ-F tooling defines versioned operation signatures and produces the Stage 11
operation-by-backend matrix at docs/fq/STAGE11_OPERATION_MATRIX.md and its JSON companion.
The signature excludes source labels and runtime identities; those remain associated evidence.
Evidence levels are independent, and no physical execution, presentation, or visual result is
created by this source catalog.

Known limits remain: Profile 20 is not represented in the current source classification;
Vulkan R1 rejects field-qualified output preparation; exact field-pair and per-field timing
facts are not emitted by the decoded-picture producer; the Profile 8.1 outlier is unresolved;
and FEL pixel correctness and production target lineage remain unverified. The reported
moving-image judder remains deferred. See docs/fq/FQ_E_F_COMPLETION.md for source paths,
contracts, evidence schema and the Stage 11 handover. These changes do not replace any
physical or pixel-level qualification listed above.
