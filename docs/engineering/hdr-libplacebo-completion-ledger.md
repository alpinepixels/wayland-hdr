# HDR Metadata and Standalone libplacebo Completion Ledger

## Document control

This is the guide-specific evidence ledger required by Phase 0 of
`docs/Kodi_HDR_Metadata_and_Standalone_libplacebo_Completion_Guide.docx`.
It does not replace the ownership-modernization ledgers in `docs/phase2-ledger.md`
or `docs/phase3-ledger.md`, whose phase numbering and scope are different.

| Field | Record |
|---|---|
| Ledger captured | 2026-07-31T06:25:12+10:00 |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Phase covered | Completion guide Phases 0-1 |
| Phase 0 status | `VERIFIED_COMPLETE` |
| Earliest incomplete gate | Phase 1 |
| Approval | `APPROVED_PHASE_0` |
| Next permitted action | Phase 1 baseline evidence collection only |

The ledger records observed evidence separately from missing evidence. The
existence of code, a binary, a test name, or an unqualified log is not evidence
that a completion gate passed.

## 1. Repository identity

| Item | Exact value |
|---|---|
| Absolute path | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| HEAD | `1197367b309cc2d015c359bf8a7eb6db70c1d8e3` |
| Subject | `Wayland: qualify asynchronous image description readiness` |
| Remote | `origin https://github.com/mckida/kodi-wayland-hdr.git` for fetch and push |
| Branch upstream | None configured for `kodi-hdr06-o01-submission-ownership` |
| Guide starting ownership commit | `ed3847da17b62bc938423f48c455b0f97bef817b` |
| Historical HDR reference | `cd6c1a5967b820ba9297196eee08cea464b88f9f` |
| Merge base with historical reference | `5a954c39e803428c58edfe925a602be4d9129982` |

Exact status captured before ledger creation:

```text
## kodi-hdr06-o01-submission-ownership
?? docs/Kodi_HDR_Metadata_and_Standalone_libplacebo_Completion_Guide.docx
?? dotnet-install.sh
?? launch-c
?? launch-cxx
?? test_data/
```

Final status after ledger creation:

```text
## kodi-hdr06-o01-submission-ownership
?? docs/Kodi_HDR_Metadata_and_Standalone_libplacebo_Completion_Guide.docx
?? docs/engineering/hdr-libplacebo-completion-ledger.md
?? dotnet-install.sh
?? launch-c
?? launch-cxx
?? test_data/
```

The branch is not configured to track an upstream branch. Remote availability
was not tested because Phase 0 forbids fetching and the local checkout is
authoritative.

The reviewer accepts the untracked completion guide as the authoritative source
for this work, qualified by exact SHA-256
`0f04c7931526d27489a556170e25479673266a3a7c8e01b0a0cb6f549ac4f95f`.

## 2. Source identities

| Source | SHA-256 or identity |
|---|---|
| `docs/Kodi_HDR_Metadata_and_Standalone_libplacebo_Completion_Guide.docx` | `0f04c7931526d27489a556170e25479673266a3a7c8e01b0a0cb6f549ac4f95f` |
| `docs/engineering/00-engineering-charter.md` | `8df4d96697cbba34927a0529790cd7270a191ba78d122cae5778f42301d2b3b7` |
| `docs/engineering/02-architectural-principles.md` | `f043e4460532173ecc311036372d0210907cd6217acbb2da163608c49e8c2fb4` |
| `docs/engineering/03-coding-standards.md` | `b7fc2860b7c8723292e16e45e161720b1ef6b48381276c028f73d0f0cde8c31c` |
| `docs/engineering/06-f01-f12-workstream-summary.md` | `07c51f88199b7dc31d8e4353b190bb2bf90f4579f0e147368166d5c4d3c32f43` |
| `docs/engineering/01-project-schedule.md` | `ef6e72bb634ff14e1a65fd392804df6448b6de95c3718fb83b11c8f0499007e4` |
| `docs/engineering/05-engineering-handoff.md` | `6846f67418a2a2c8380960a4cbe3ee6699262164a1ba5db56d40b1922d97f1da` |
| `docs/engineering/04-engineering-review-2026-07-19.md` | `589e011e0b2529246e9728f6c42b3950a2d957201a1d3b226ea264bc1146f649` |
| `/tmp/kodi-hdr-phase6-resource-audit.md` | `635752527f01ee45928159e659188da34249ff23718773a3e3391d0fbd894346` |

Relevant checkpoints after the guide starting commit:

| Commit | Subject | Ledger classification |
|---|---|---|
| `7e5dadaa432556f8399d108e2498156cebc3f1da` | VideoPlayer: define explicit color execution transport | Retained independent groundwork |
| `88ef1c00b417f25c5e22e9a5ca0db262b6639b4e` | VideoPlayer: route color submission by explicit disposition | Production-integrated; evidence incomplete |
| `e475076eb19e2c41f2dd9250eb8add36e7bfccd3` | VideoPlayer: validate qualified color execution defensively | Retained independent groundwork |
| `bd454069362f50cbef7c4f6c748584b06cb1065a` | VideoPlayer: separate source and output metadata semantics | Production-integrated; evidence incomplete |
| `cd5cf472ec10789df5cd8fcd0aea0a3148338c78` | Wayland: signal HDR metadata from output contracts | Production-integrated compatibility path; requires later revision |
| `718151708fafe6dff2f38afcd1e28f15ee997dbd` | VideoPlayer: clarify scoped HDR metadata diagnostics | Retained independent groundwork |
| `a52da16aaa1d4256ff9d05e811c018b0e4fde021` | VideoPlayer: qualify backend ownership test fixtures | Test-only groundwork |
| `e966306e4206c4ee37387c878a39768748fd9bd1` | VideoPlayer: define scoped authority revocation transactions | Model plus production vocabulary; requires later revision |
| `9602a6b101a06acd8a3aab18d4361ab6b8727eb4` | VideoPlayer: revoke output authority through transactions | Production-integrated but incomplete fan-out |
| `443ef4b2a1538fc89b9f69799028376b59acc02c` | VideoPlayer: centralize frame authority revocation | Production-integrated retained groundwork |
| `2f58362aba47950548d25082f2b3adb30c375f73` | Wayland: fan out output authority invalidation | Production signal path; incomplete downstream fan-out |
| `fc8f37f432599239d7ec090bb5ab330a5144d25c` | VideoPlayer: complete qualified color submission policy | Production-integrated; evidence incomplete |
| `5e74a12baf949761cbc0ea713980798436c9e032` | VideoPlayer: separate prepared metadata resource generation | Model/data-contract groundwork |
| `28aad6c7a7e711e1214d81241cc30bf3293d6a06` | Wayland: model owned image description preparation | Model-only production-ready interface with fake tests |
| `1197367b309cc2d015c359bf8a7eb6db70c1d8e3` | Wayland: qualify asynchronous image description readiness | Test-only handoff integration; no production authority/committer |

These classifications do not approve or rewrite any commit.

## 3. Protected paths

The following unrelated untracked paths are excluded from all completion-guide
changes:

```text
docs/Kodi_HDR_Metadata_and_Standalone_libplacebo_Completion_Guide.docx
dotnet-install.sh
launch-c
launch-cxx
test_data/
```

The guide itself is read-only source material despite being untracked. No
protected path was staged, formatted, generated, deleted, renamed, or modified
during this Phase 0 task.

## 4. Toolchain and build environment

| Item | Observed value |
|---|---|
| Operating system | Fedora Linux 44, KDE Plasma Desktop Edition |
| Kernel | `7.2.0-rc1danas-magical-kernel #2 SMP PREEMPT_DYNAMIC` |
| Architecture | x86_64 |
| C compiler | GCC 16.1.1 20260515, `/usr/lib64/ccache/cc` |
| C++ compiler | GCC 16.1.1 20260515, `/usr/lib64/ccache/c++` |
| CMake | 4.3.0 |
| Ninja | 1.13.2; installed, but current builds use Unix Makefiles |
| Python | 3.14.6 |
| pkg-config | 2.5.1 |
| ccache | 4.12.3; 5 GiB local cache, approximately 99.92% full at capture |
| Primary build directory | `/home/dana/kodi-wayland-hdr-build` |
| CMake home | `/home/dana/kodi-wayland-hdr` |
| Generator | Unix Makefiles |
| Build type | Release |
| Platform | Wayland |
| Render system | OpenGL |
| Internal FFmpeg | Enabled |
| VAAPI | AUTO in Release; ON in ASan/TSan |
| VDPAU | OFF |
| ccache option | AUTO |

Sanitizer build directories exist:

| Directory | Type | Configuration observed | Current-HEAD validity |
|---|---|---|---|
| `/home/dana/kodi-wayland-hdr-asan` | ASan | RelWithDebInfo, `-fsanitize=address`, Wayland/OpenGL, VAAPI ON | Not established |
| `/home/dana/kodi-wayland-hdr-ubsan` | UBSan | RelWithDebInfo, `-fsanitize=undefined`, Wayland/OpenGL, VAAPI AUTO | Not established |
| `/home/dana/kodi-wayland-hdr-tsan` | TSan | RelWithDebInfo, `-fsanitize=thread`, Wayland/OpenGL, VAAPI ON | Not established |

Reproducibly discovered dependency versions:

| Dependency | Version/evidence |
|---|---|
| Wayland client | 1.24.0 |
| Wayland EGL pkg-config | 18.1.0 |
| EGL API | 1.5 |
| Mesa EGL/OpenGL | Mesa 26.1.4 from installed package/runtime log |
| libva / libva-drm | 1.23.0 pkg-config; Fedora package 2.23.0 |
| libplacebo | 7.360.1 |
| FFmpeg | Built internally; system pkg-config modules unavailable, exact internal source revision not recorded here |

Missing environment evidence:

- exact internal FFmpeg source/version used by each existing binary;
- complete enabled/disabled feature manifest for every required build variant;
- a clean configure command reproducible from an empty build directory;
- Windows/MSVC and non-Linux toolchains.

## 5. Hardware and runtime environment

| Item | Observed value |
|---|---|
| CPU | AMD Ryzen 5 9600X 6-Core Processor, 12 logical CPUs |
| Discrete GPU | AMD Navi 32, Radeon RX 7700 XT / 7800 XT, PCI ID `1002:747e` |
| Integrated GPU | AMD Granite Ridge Radeon Graphics, PCI ID `1002:13c0` |
| Session | Wayland, `WAYLAND_DISPLAY=wayland-0`, KDE desktop |
| Compositor | KDE session implies KWin, but the process was not reproducibly visible from the sandbox; record as unverified |
| Runtime executable | `/home/dana/kodi-wayland-hdr-build/kodi-wayland` |
| Unit-test executable | `/home/dana/kodi-wayland-hdr-build/kodi-test` |
| Default profile | `/home/dana/.kodi` |
| Default log | `/home/dana/.kodi/temp/kodi.log` |

The current runtime log identifies
`20260730-2f58362aba-dirty`, not current HEAD. It records Wayland/OpenGL,
Mesa 26.1.4, a 3840x2160 144 Hz display, and an SDR EGL surface. The display
name is not reproduced here because it is not needed for the gate. No connected
AVR identity was reproducibly available.

## 6. Build, test, sanitizer, and runtime evidence register

`AVAILABLE` means the local environment or an artifact exists. It does not mean
the guide requirement passed. Evidence is valid for current HEAD only when the
artifact records the full current hash and applicable dirty state.

| Required target/scenario | Local availability | Last known evidence | Current HEAD valid? | Missing evidence |
|---|---|---|---|---|
| Wayland/OpenGL Release | AVAILABLE | Build tree and binaries under `/home/dana/kodi-wayland-hdr-build`; Phase 6 build logs under `/tmp` dated 2026-07-31 | No: logs omit full Git hash | Clean configure/build command, full hash, dirty state, complete target result |
| Wayland/OpenGL debug/assert | AVAILABLE IN PRINCIPLE | No qualifying guide artifact located | No | Configure/build/test evidence |
| Wayland/GLES | UNAVAILABLE AS CONFIGURED | Primary cache is OpenGL | No | Separate configure/build and relevant tests |
| VAAPI | AVAILABLE | Release AUTO; ASan/TSan ON; stale runtime/build artifacts exist | No | Current-hash build, import/release tests, hardware runtime |
| DRM PRIME | AVAILABLE IN SOURCE, UNPROVEN BUILD | No qualifying current artifact located | No | Compile, flush/release tests, runtime where available |
| VDPAU | UNAVAILABLE AS CONFIGURED | Explicitly OFF in inspected caches | No | Enabled compile and release tests |
| Software/default | AVAILABLE IN SOURCE | No qualifying current artifact located | No | Compile and Legacy-isolation runtime |
| Windows x64/D3D | UNAVAILABLE LOCALLY | Preserved branch `p2-windows-completion-pending-build`; no MSVC result | No | MSVC compile/link/runtime evidence |
| ASan | AVAILABLE | ASan build tree and binaries; latest inspected binary predates current HEAD | No | Current-hash focused tests and runtime with unsuppressed result |
| UBSan | AVAILABLE | UBSan build tree and binary dated 2026-07-27 | No | Current-hash build/tests/runtime |
| TSan | AVAILABLE | TSan build tree; binaries predate current HEAD | No | Current-hash focused tests/runtime and known-limitation record |
| `kodi-test` target | AVAILABLE | `/tmp/kodi-phase6-slice3-validation-final-tests.log`: 205 tests passed; build log present | No: logs omit Git hash and dirty state | Re-run with qualified evidence |
| SDR runtime | AVAILABLE | `/home/dana/.kodi/temp/kodi.log`, commit `2f58362aba`, dirty, SDR EGL | No | Current-hash playback/control/shutdown scenario |
| HDR10 runtime | AVAILABLE IN HARDWARE, NO CURRENT EVIDENCE | Older logs may contain HDR activity but are not guide-qualified | No | Current-hash HDR10 playback and signaling trace |
| HLG runtime | NO QUALIFYING EVIDENCE | None located | No | HLG playback and preservation/conversion trace |
| Dolby Vision runtime | NO QUALIFYING CURRENT EVIDENCE | Historical Phase 3 ledger mentions bounded runs on older commits | No | Current-hash supported-profile and fallback evidence |
| Seek/flush/pause/frame advance/shutdown | PARTIAL OLD EVIDENCE | Ownership/Phase 3 artifacts on older commits | No | Current-hash scenario matrix |
| Surface recreation/reconnect | NO QUALIFYING EVIDENCE | Unit models only | No | Production Wayland runtime/backend evidence |

No broad build, test, sanitizer, or runtime command was run while creating this
ledger.

Missing build, platform, sanitizer, and runtime evidence is carried forward
into Phase 1 and later gates. This acceptance completes only the Phase 0
baseline and does not imply that Phase 1 or any later gate is approved.

## 7. Completion-guide phase gate register

| Phase | Entry condition | Status | Exact evidence | Exact missing evidence | Approval | Next permitted action |
|---|---|---|---|---|---|---|
| 0 Baseline and ledger | None | `VERIFIED_COMPLETE` | This ledger, exact hashes, topology, environment and missing-evidence register; reviewer accepts the untracked guide by exact SHA-256 | Build, sanitizer, platform and runtime evidence is explicitly carried into Phase 1 and later gates | `APPROVED_PHASE_0` | Phase 1 baseline evidence collection only |
| 1 Fresh ownership baseline | Phase 0 complete | `VERIFIED_COMPLETE` | Historical qualified baselines at `f121cbf5f6`, `9dceef4c`, and `cda60d5d`; runtime precursor `74451660a939d4d6d3ea9624cac9e974505b4bd1`; baseline candidate `adfc50d4f87622157ae4e76b9ee34ab709a49300`; final committed source candidate `e79c0bc0e453159a73f027715a35d48ed66c1b10`; Release, ASan, UBSan, and TSan complete suites pass at the qualified baseline; the final committed source builds successfully and passes all 4,011 Release tests from 321 suites; available Linux renderer builds pass; HDR10, Dolby Vision, complete-file HLG fallback, H.264 1080i50, MPEG-2 1080i50, seek, pause/resume, exact-generation shutdown release, GUI compositor activation/deactivation, SDR restoration, and clean exit have runtime evidence; all nine former sanitizer skips have exact Release/ASan/UBSan/TSan execution; supported Debug Wayland/OpenGL builds pass and 230/230 focused normal-path ownership tests pass at `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca`, with evidence in `/home/dana/kodi-hdr-evidence/phase1-debug-assert-20260803/` | No missing mandatory evidence on available platforms. Windows/MSVC is explicitly unavailable and accepted as unavailable under the guide's conditional action, not counted as passed. Native end-to-end Wayland HLG signalling is unavailable on the tested compositor, is not a Phase 1 requirement, and is not claimed. The nine deliberate-corruption debug/assert cases are excluded rather than counted as passes; their containment paths remain qualified under Release, ASan, UBSan, and TSan. | `APPROVED_PHASE_1` | Phase 2 evidence reconciliation only; no Phase 2 approval is implied |
| 2 Explicit policy transport | Phase 1 green | `VERIFIED_COMPLETE` | Production code/tests in `7e5dadaa`, `88ef1c00`, `e475076e`, and `fc8f37f4`; current dirty validation candidate at committed HEAD `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca`; cross-platform registration and reset/submission ordering corrections; all available affected renderer builds; 86/86 focused, 7/7 backend-boundary, deterministic 100/100 reset race, 106/106 surrounding, 195/195 ownership, 64/64 lifecycle, 47/47 windowing and 357/357 broader tests; direct, qualified and authorised-fallback production traces; `/home/dana/kodi-hdr-evidence/phase2-final-closure-20260803/` | Windows/MSVC unavailable and not counted as passed. Earlier GBM/X11 build failures and nondeterministic reset race are retained as superseded findings corrected by the current candidate. | `APPROVED_PHASE_2` | Phase 3 evidence reconciliation only; no Phase 3 approval is implied |
| 3 Metadata semantic separation | Phase 2 complete | `VERIFIED_COMPLETE` | Production separation/tests in `bd454069`, `cd5cf472`, and `71815170`; qualified-candidate observation and HDR10+ ingestion correction on dirty validation candidate at committed HEAD `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca`; genuine ISS application-version-0 production trace reaches `HDR10_PLUS`, qualified processing and `OMITTED_BY_POLICY`; version-1 remains unsupported; Release GL/GLES/GBM/X11 builds; 38/38 FFmpeg-state, 86/86 Phase 2, deterministic 100/100 reset race, 195/195 ownership, 357/357 broader, 47/47 windowing, 64/64 lifecycle, and 38/38 Debug/assert; `/home/dana/kodi-hdr-evidence/phase3-hdr10plus-ingestion-correction-20260803/` | Windows/MSVC unavailable and not counted as passed; interrupted ASan rebuild retained and not counted, with supported Debug/assert lifetime evidence passing | `APPROVED_PHASE_3` | Phase 4 prior gate is now satisfied; no preparation, activation or later-phase claim is implied |
| 4 Output-control model port | Phases 2-3 complete | `VERIFIED_COMPLETE` | Output model and tests from `c6966079`; production collector ownership and exact current-presentation integration in `3ef8a7b7`; Release Wayland/OpenGL builds; 75/75 pure-model, 33/33 output integration, 195/195 current ownership, 357/357 broader affected, and 4,047/4,047 complete configured tests at `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca`; `/home/dana/Desktop/Kodi-Phase-4-Completion-Evidence.md`; current Phase 3 correction reran the unchanged 195/195 and 357/357 regressions | Production component producers, physical Wayland resources, activation mailboxes and independent renderer execution-context publication remain later-phase work, not Phase 4 requirements | `APPROVED_PHASE_4` | Phase 5 remains independently contradicted; this approval does not authorize Phase 6 |
| 5 Central revocation fan-out | Phase 4 approved | `VERIFIED_COMPLETE` | Typed target/result model and target-local Slices 5A-5D; deferred-target interfaces and exact registration domains in Slice 5E; Slice 5F manager-owned production registry, exact rule-ordered current/deferred fan-out, typed admission/current-presentation results, callbacks outside manager locks, fail-independent aggregation, validation/summary diagnostics, all eleven production event paths, narrow collector-origin `OUTPUT_ADAPTER_CHANGE` `NO_OBLIGATION`, Release 53/53 focused plus 251/251 regressions plus 4,117/4,117 complete-suite tests, ASan 296/296, TSan 296/296, and relinked runtime target/aggregate diagnostics with five observed production events and zero failed targets | No missing mandatory Phase 5 evidence. Real Phase 6-8 resources, activation mailboxes and active-output owners remain intentionally unbound and report `TARGET_UNAVAILABLE`; they are not Phase 5 requirements. | `APPROVED_PHASE_5` | Phase 6 generation-owned Wayland resource implementation and evidence only; no Phase 6 approval is implied |
| 6 Generation-owned Wayland resources | Phase 5 complete | `VERIFIED_COMPLETE` | Slices 6A-6C qualified: admission-aware owner-task submission and exact cleanup; real retained Wayland `image_description_v1_t` preparation backend; production `CColorManager` ownership with nonzero surface and binding lifetimes; `PREPARING_RESOURCE_OWNER` registration/teardown; immutable S/T/G producer snapshots and post-render orchestration; exact collector publication/semantic/prepared-resource generation separation; equivalent-frame physical resource reuse; reconnect, surface recreation and metadata-only replacement retirement/completion; current physical-output capability re-query with exact output/query generations and stale-callback rejection; Amendment 2 deterministic A-to-same-A-to-B proof plus real-compositor query READY runtime. Final qualified gates: Release full production link, 7/7 current-output tests, 148/148 Phase-6 broad tests, ASan 91/91, TSan 91/91; runtime recorded 1,321 preparation events, 16 output transitions, 17 nonzero physical resource generations versus 786 request generations, zero qualified-path `RoundtripQueue`, and zero fatal diagnostics | No missing mandatory Phase 6 evidence on the available Wayland/OpenGL platform. Live physical HDMI disconnect/reconnect is waived only for the current AMDGPU HDMI FRL environment; deterministic A-to-B current-output re-query proof is not waived and is qualified. Legacy synchronous `CColorManager::SetHDR()` remains outside the qualified Phase-6 preparation path and is later cleanup; surface attachment, activation mailbox ownership, last-known-good restoration and authoritative `SetHDR` replacement remain Phase 7+ work | `APPROVED_PHASE_6` | Phase 7 activation-mailbox implementation/evidence only, beginning from the pinned Phase-6 candidate; do not fold in failure-atomic restoration or later cleanup work |
| 7 Activation mailboxes | Phase 6 complete | `COMPLETE` | Production surface/image activation mailboxes, exact receiver revalidation, retained image-description resource lifetime, owner-thread mutation tickets, central revocation, and qualified transition diagnostics | None | Granted | Final Release/ASAN/TSAN qualification; Phase 7G transition traces and Amendment 3 live traces |
| 8 Failure-atomic transitions | Phase 7 complete | `COMPLETE` | Committed anchor `edc7e5e1fb3422bbe1ec96121c95405e1fc60e44` (`Wayland: complete HDR image description ownership`). Production failure-atomic path: preparation owner -> `ReservePromotion` -> exact `TransferReadyForPromotion` -> `PublishProvisional` -> fresh final logical qualification plus coordinator-provisional physical qualification -> `CommitPromotion` -> coordinator `m_activePhysical`/`m_current`. Captured preparation snapshots are immutable identity/boundary evidence; the authoritative owner independently proves current `READY` with exact resource, generation, binding, surface and revocation facts. After transfer, physical `preparedResourceGeneration` comes only from coordinator provisional ownership, and failed provisional/commit paths retain exact coordinator-owned retirement obligations. Promoted active handles retain immutable canonical preparation facts; `HasSameOutputImageDescriptionPhysicalPreparation()` is the sole F-01 predicate. Equivalent successors advance logical identity only, retain the same resource generation, and perform no preparation/native attach/transfer/replacement/retirement; genuine physical differences take the complete replacement path. `DIRECT_OUTPUT_SIGNAL` requires neither `VideoColorRenderRequest` nor a manufactured render-target execution generation, still constructs the immutable modern Wayland contract, while processed output retains exact target qualification; output shadow retains exact command authority across one-shot mailbox consumption. Phase-7 atomic surface/image activation and receiver-time native-edge revalidation remain intact. Live runtime: `AUTHORITATIVE_SUCCESS`, native invoked/succeeded, reserve `RESERVED`, transfer `TRANSFERRED`, provisional `PUBLISHED`, final qualification valid/identity-exact with the promoted resource, and commit `COMMITTED`; coordinator and registered active target matched the same resource, and shutdown reported `ACTIVE_OUTPUT_RESOURCE_AUTHORITY` `CLEANUP_COMPLETE` for it, with exact predecessor retirement observed. F-01 runtime after fix: `PREPARING=8`, `ACTIVE_REQUALIFIED=3512`, `ACTIVATION_TICKET=4`; requests about 3257..3516 all reused resource 4 at about 41.7 ms/24 Hz. This closes pre-fix per-frame churn (resources advanced through about 2094 because only preparation-owner reuse could reach the promoted resource). Post-cleanup validation: preparation/active-output/activation 202/202; RenderManager output/revocation/flush 163/163; `TestWayland*:*RenderManager*:*VideoOutput*` 610/610; `kodi-test` build, `kodi` build and `git diff --check` PASS. Independent final review: PASS, no correctness defect found. | None. Non-gating sanitizer evidence/build-infrastructure caveat: the ASAN tree was damaged by prior `--clean-first` and references missing `libcrossguid.a`; older sanitizer binaries predate this candidate and are not candidate evidence. | Granted / closed | Phase-3 Amendment 1 — canonical cross-platform `DisplayCapabilityQuery` abstraction only |
| 9 Liveness monitoring | Exact lifecycles in place | `COMPLETE` | Committed anchor `9b7b853a82cf6c0708faae7a9011d2cd5b299b67` (`VideoPlayer: track asynchronous operation liveness`). Introduced generation-qualified preparation and retirement liveness snapshots, explicit operation state/escalation, exact last-progress accounting, and read-only health observation without manufacturing progress. Subsequent `b93a8185b5638d7494200eef90a53e1f72e0332e` and `fd569f50cb31c92ea9ea54be7112d5d6bad82e00` integrated those liveness contracts into bounded asynchronous shutdown and exact terminal reconciliation. Focused tests cover stalled external waits, predecessor/successor independence, terminal backend faults, exact physical completion and platform preparation health forwarding. | None for the qualified liveness gate. | Granted / closed | Phase 10/11/12 integration; historical table maintenance after this point was later reconstructed from committed history |
| 10 GUI contract authority | Phase 8 complete | `IN_PROGRESS` | Linux/Wayland closed. Anchor `953b806cc7a15b8c7b7ea3024a672274b3a62c39` (`Wayland: complete generation-owned HDR output and GUI lifecycle`) established the generation-owned GUI/output lifecycle. Phase 10A-10C common/GL/coordinator authority plus R1-R4 runtime remediation are qualified: `OutputEnvironmentSnapshot` supplies one capability result plus once-resolved range/reference-white to immutable `GuiCompositeContract`; backend resource generation is genuine; PREPARING/READY/ACTIVE/retirement are exact; the sole Phase-8 coordinator commits/requalifies GUI with the output tuple. R1 preserves logical per-frame requalification without physical churn; R2 keeps GUI-only identity out of adapter replacement; R3 blocks modern GUI until an exactly compatible ACTIVE resource; R4 preserves cold-start binding authority through native activation. Final Linux/Wayland closure: 230/230 focused tests, `TestWayland*:*RenderManager*:*VideoOutput*` 628/628, `kodi-test` and `kodi` builds, and `git diff --check` PASS. Runtime: cold ticket 1 native `AUTHORITATIVE_SUCCESS`; GUI PREPARING -> READY -> ACTIVE remained stable; available media/file types showed no observed regression. | Windows/D3D11 Phase-10 GUI physical backend implementation, Windows build qualification and Windows runtime qualification remain open. Windows Phase-10 GUI compositing is net-new D3D11 work, not a port of the OpenGL resource implementation. This conditional platform gate did not block subsequent qualified Linux/Wayland phases. | Linux/Wayland granted / closed; global cross-platform completion withheld | Windows/D3D11 Phase-10 work remains deferred while the qualified Linux/Wayland path proceeds through Phase 14 |
| 11 Renderer-mode isolation | Explicit policy transport | `COMPLETE` | Committed anchor `fea02b7868e4ab3589a080c2437811ae5d580872` (`VideoRenderers: enforce qualified execution isolation`). Renderer execution authority is explicit and generation-qualified rather than inferred from legacy render-method state. The later pre-extraction control-plane qualification `21687933545f749519066c555c878a001369f15b` preserved that boundary, and Phase-14 deterministic standalone selection (`22d96ca7c4`) subsequently proves that explicit standalone opt-in is independent of legacy render-method identity, uses only the standalone factory without fallback, and cannot alter default renderer selection. | None for the qualified renderer-isolation gate. | Granted / closed | Phase 12 exact asynchronous quiescence and Phase 13 pre-extraction qualification |
| 12 Async quiescence | Revocation/activation/resource/liveness complete | `COMPLETE` | `b93a8185b5638d7494200eef90a53e1f72e0332e` (`Wayland: enforce asynchronous shutdown quiescence`) established shutdown admission closure and drain requirements; final anchor `fd569f50cb31c92ea9ea54be7112d5d6bad82e00` (`Wayland: complete exact shutdown quiescence`) completed generation-qualified terminal reconciliation. Production and tests cover bounded polling before renderer deletion, exact retirement notification/completion ordering, stale completion rejection, timeout/interruption retention of explicit ownership, shutdown admission closure, output-shadow drain and exact physical ownership reconciliation. The earlier `6ceb1fa109` staged validation candidate is not an ancestor of the Phase-14 line and is retained only as historical validation, not as the qualified anchor. | None for the qualified Linux/Wayland asynchronous-quiescence gate. | Granted / closed | Phase 13 pre-extraction qualification |
| 13 Pre-extraction matrix | Phases 1-12 qualified for the extraction path | `COMPLETE` | Pre-extraction qualification sequence: `4bf1bbea6bfd6cf85047fb5731440c854ebcf857` (`HDR: complete qualified output activation and stable DV5 presentation`), `21687933545f749519066c555c878a001369f15b` (`HDR: qualify shared control plane for renderer extraction`), and `12f6b8604b793214e2cebb2e370656f0a53bc545` (`HDR: harden repeated output transitions and runtime recovery`). This established the shared qualified control plane, stable output activation/presentation and repeated-transition/runtime-recovery baseline required before renderer extraction. The following PipeWire commits are unrelated chronology and are not Phase-13 HDR evidence. The first standalone-extraction commit follows on 2026-08-14. | No remaining pre-extraction gate on the qualified Linux/Wayland path. | Granted / closed | Phase 14 standalone libplacebo renderer extraction |
| 14 Standalone extraction | Phase 13 approved | `IN_PROGRESS` | Extraction began at `85624d3790` (`VideoRenderers: add libplacebo render core lifetime boundary`) and now spans the standalone render-core/backend shell, backend-neutral renderer seams, generation-qualified slots and software import, transient source construction, render-target and presenter ownership, qualified static/HDR10+/HLG/Dolby Vision execution, external DMA-BUF ownership/import/export, VAAPI DMA-BUF matrix, exact completion registry/provider and GPU fences, deterministic standalone selection, OpenGL/execution lifetimes, standalone lifecycle composition, submission and qualified direct execution. Current integration checkpoint `fd1281b199f9553a5d9ff9691d3d7d1805cbf6bb` (`VideoPlayer: integrate qualified scan and standalone libplacebo execution`) adds qualified source/execution scan authority, explicit scan presentation policy, renderer-owned field realization, field-aware VAAPI native Render Bob handoff, retained FIELD0/FIELD1 execution over one immutable imported resource, exact replacement/completion ownership and terminal context-affine ownership transfer. Q1/Q2/Q2C are Phase-14 work packages, not project Phases 1/2. Current checkpoint qualification: `kodi-test` build PASS; `kodi-wayland` build PASS; focused Q1/Q2/Q2C regression 411/411 PASS; staged tree unchanged; temporary Q2/P2.2/standalone instrumentation absent; final diff check PASS. Runtime Q2C proof: native VAAPI Render Bob selected, native surface preserved, 2-plane NV12 DMA-BUF import succeeds, FIELD0 and retained FIELD1 execute from the same immutable imported resource using distinct nonzero work generations, typed interlaced/TFF authority survives cleared legacy DVP flags, and initial/retained-field render failures are zero. | Phase 14 remains open: complete the remaining standalone-renderer extraction, qualification and cleanup work before granting the phase. | Not yet granted | Continue Phase 14; do not advance Phase 15 until standalone extraction is fully validated |
| 15 Authoritative pipeline cleanup | Standalone pipeline validated | `NOT_STARTED` | None | Entire phase | Not granted | None |
| 16 Final release gate | All previous gates green | `NOT_STARTED` | None | Entire phase | Not granted | None |

### Phase-14 Dolby Vision Profile 7 boundary

An authorised `SAFE_FALLBACK` / `DIRECT_PRESENTATION` request may describe an
immutable Dolby Vision source as its proven HDR10-compatible PQ/BT.2020 base
only. The source classification remains Dolby Vision, no `pl_dovi_metadata` is
attached, and static HDR metadata remains source-scoped where valid. This is
explicitly a base-layer fallback, including for residual-required Profile 7;
it is not FEL reconstruction.

Profile 7 with a complete, usable, no-NLQ mapping and
`disable_residual_flag=1` is eligible for the existing qualified
single-layer-no-residual libplacebo reshape path. This is MEL-only execution:
the normal exact work/completion path retains the one consumed base resource.
Residual-required Profile 7 remains outside that path. The current demuxer
discards UHD Blu-ray's secondary enhancement stream, so no exact EL resource
exists yet for a FEL presentation; Phase 14 remains `IN_PROGRESS`.

**Ledger reconciliation, 2026-08-20:** rows 9-14 had not been kept in step with the committed development sequence. They were reconstructed from the ancestral commit history between the Phase-8 anchor and the first standalone extraction commit. This reconciliation does not renumber work: Q1/Q2/Q2C are sub-work packages within project Phase 14. Phase 14 is the current active phase.

This register deliberately does not claim that later phases are complete.

## 8. Evidence integrity requirements

Every future build, unit test, sanitizer run, runtime scenario, hardware test,
or platform report must record:

- full Git hash;
- exact `git status --short --branch`, including whether the tree is dirty;
- complete command;
- build directory and configuration;
- relevant compiler, dependency, hardware and session environment;
- ISO-8601 timestamp with timezone;
- result and exact totals;
- log or artifact location;
- every skipped, unavailable, failed or untested part;
- whether the artifact is retained and immutable enough for later review.

An artifact without an embedded or adjacent full Git hash and dirty state is
unqualified. File timestamps, binary existence, commit subjects, and test names
must not be used to infer completion.

## 9. Phase 1 evidence record

| Field | Record |
|---|---|
| Phase / invariant | Phase 1 — Fresh ownership baseline qualified to one exact Git state |
| Starting and ending commit | `f121cbf5f6289b308046a097a047aca0e035ddee` (`Docs: establish HDR completion evidence ledger`) |
| Evidence directory | `/home/dana/kodi-hdr-evidence/phase1/f121cbf5f6` |
| Entry status | Branch `kodi-hdr06-o01-submission-ownership`; tracked tree clean; only the five protected untracked paths present. Exact status is in `entry-status.txt`. |
| Build audit | `build-directory-audit.txt`: seven valid source-matching out-of-tree configurations; malformed in-source cache excluded; no distinct software/default or Windows/MSVC build. |
| Primary build | PASS, exit 0: `CCACHE_DISABLE=1 cmake --build /home/dana/kodi-wayland-hdr-build --target kodi-test kodi-wayland -- -j4`; `primary-build-20260731T0648+1000.log`. Unix Makefiles, Release, Wayland/OpenGL, VAAPI AUTO, VDPAU OFF, GCC 16.1.1. |
| Original complete-suite invocation | INVALID AS BASELINE, retained as historical diagnostic evidence. `KODI_HOME` was omitted, so `special://xbmc` resolved to `/usr/local/share/kodi`; missing fixtures left `TestStacks` empty and exposed a pre-existing unsafe test dereference at line 162. This was not a production HDR regression. Original logs remain `primary-kodi-test-complete-20260731T0648+1000.log`, `asan-kodi-test-complete-20260731T0649+1000.log`, `ubsan-kodi-test-complete-20260731T0656+1000.log`, and `tsan-kodi-test-complete-20260731T0656+1000.log`. Diagnosis: `teststacks-diagnosis/diagnosis.md`. |
| Qualified Release complete suite | FAILED, exit 1, 14.52 seconds. With `KODI_HOME=/home/dana/kodi-wayland-hdr-build`, 4,000 tests from 320 suites ran: 3,999 passed, 1 failed (`TestZipFile.BigRead64`), 0 skipped, 750 disabled. All 10 TestStacks tests passed. `qualified-rerun/release-complete.log`. |
| ASan | Build PASS. Qualified complete suite FAILED, exit 1, 18.22 seconds. With matching `KODI_HOME`, 4,000 tests from 320 suites ran: 3,990 passed, 1 failed (`TestZipFile.BigRead64`), 9 skipped, 750 disabled. LeakSanitizer reported 805,091 bytes leaked in 4,161 allocations; no other ASan error was reported. `qualified-rerun/asan-complete.log`. |
| UBSan | Build PASS. Qualified complete suite FAILED, exit 1, 15.21 seconds. With matching `KODI_HOME`, 4,000 tests from 320 suites ran: 3,990 passed, 1 failed (`TestZipFile.BigRead64`), 9 skipped, 750 disabled. No UBSan runtime diagnostic was emitted. `qualified-rerun/ubsan-complete.log`. |
| TSan | Build PASS. Qualified complete suite FAILED, exit 66, 16.02 seconds. With matching `KODI_HOME`, 4,000 tests from 320 suites ran: 3,990 passed, 1 failed (`TestZipFile.BigRead64`), 9 skipped, 750 disabled. TSan reported six real data races: one in the `CThread`/`CAlarmClock` destruction path and five in shared-section/event test synchronization; this was not an unsupported runtime/tool failure. `qualified-rerun/tsan-complete.log`. |
| Qualified rerun summary | `/home/dana/kodi-hdr-evidence/phase1/f121cbf5f6/qualified-rerun/summary.md`; sanitizer option environment was inherited unset and no suppressions were added. These runs supersede the invalid unset-`KODI_HOME` invocations for baseline status. |
| Other available targets | Wayland/GLES `kodi-wayland` PASS; GBM/GLES DRM PRIME `kodi-gbm` PASS; X11/OpenGL VDPAU `kodi-x11` PASS. Logs: `gles-build-20260731T0657+1000.log`, `drmprime-build-20260731T0657+1000.log`, `vdpau-build-20260731T0657+1000.log`. |
| Unavailable targets | Software/default: `NOT_CONFIGURED`; Windows/MSVC: `UNAVAILABLE`. No configuration was created. |
| Runtime | Pending. The primary binary exists, is executable, and was not started. Startup, SDR playback, seek, pause/resume, stop, shutdown, HDR10, HLG, Dolby Vision, surface recreation, and reconnect remain unverified. Checklist: `runtime-readiness.md`. |
| Files/subsystems changed | This ledger only; no production code or tests changed. |
| Failure-path accounting | Every invoked command reached a recorded exit status. The invalid TestStacks invocation was corrected without discarding its logs. The newly exposed Zip64 failure, ASan leaks, TSan races, skipped/disabled tests, unavailable configurations, and unexecuted runtime scenarios remain explicit and prevent a passing claim. |
| Phase 1 status | `FAILED` |
| Completion gate approved by | Not approved. Phase 2 remains unauthorized. |

### Candidate baseline at `9dceef4c2036d01846a62f61b859df486a72fa8a`

The prior `f121cbf5f6` record and its diagnoses remain historical evidence. The
candidate evidence root is
`/home/dana/kodi-hdr-evidence/phase1/9dceef4c2036d01846a62f61b859df486a72fa8a`.
The committed `9dceef4c` change only quiesces the Wayland preparation fake
executor during test teardown; it does not alter production ownership.

| Field | Candidate result |
|---|---|
| Builds | PASS with `CCACHE_DISABLE=1`: Release Wayland/OpenGL `kodi-test` and `kodi-wayland`; ASan, UBSan and TSan `kodi-test`; Wayland/GLES `kodi-wayland`; GBM/GLES DRM PRIME `kodi-gbm`; X11/OpenGL VDPAU `kodi-x11`. All seven caches identify this source checkout. |
| Wayland leak-fix proof | ASan preparation 16/16 and handoff 14/14 PASS with `detect_leaks=1`; former 3,720-byte/70-allocation group is zero. |
| Zip64 | Sequential Release `TestZipFile.*` 9/9, ASan BigRead64 1/1, and UBSan BigRead64 1/1 PASS. `/tmp` had approximately 16 GB available before and after each run. The historical concurrent-capacity failure remains diagnostic history only. |
| Release complete | PASS, exit 0: 4,000/4,000 tests from 320 suites; no skips. GoogleTest runs the binary's tests sequentially by default; the historical contention came from four separately launched suite processes. |
| UBSan complete | Tests PASS, exit 0: 4,000 run, 3,991 passed, nine skipped. UBSan reports signed integer overflow converting `milliseconds::max()` in `TestAlarmClock.General`; sanitizer baseline is not clean. |
| ASan complete | FAIL, exit 1: 4,000 run, 3,991 passed, nine skipped. LeakSanitizer reports 801,371 bytes/4,091 allocations: JSON-RPC/WebServer 798,872/3,853; `CThread` 1,888/236; media-source 611/2; Wayland preparation 0/0. The three remaining groups are pre-existing findings awaiting explicit baseline-debt review. |
| TSan complete | FAIL, exit 66: 4,000 run, 3,991 passed, nine skipped. Five historical test-synchronization races reproduce (two shared-section, three event); the historical `CThread`/`CAlarmClock` destruction report did not reproduce; no new race appeared. |
| Nine sanitizer skips | All are `TestRenderManagerOwnershipValidation`: `ActiveSlotWithoutPresentationClosesContainment`, `InactiveSlotWithPresentationClosesContainment`, `DuplicateCurrentOwnersCloseContainment`, `DuplicatePastOwnersCloseContainment`, `DuplicateQueueReferenceClosesContainment`, `QueuedSlotWithoutReferenceClosesContainment`, `CurrentRoleStateMismatchClosesContainment`, `RetiringWithoutReasonClosesContainment`, and `NonRetiringWithReasonClosesContainment`. Source/runtime reason: debug/assert builds assert immediately on deliberate ownership corruption. All pass in Release; exact sanitizer execution remains absent. |
| Platforms | Available and built: Wayland/OpenGL, Wayland/GLES, VAAPI configurations, GBM/GLES DRM PRIME, X11/OpenGL VDPAU, ASan, UBSan, TSan. Software/default is `NOT_CONFIGURED`; Windows/MSVC is `UNAVAILABLE`. |
| Runtime | Pending; no Kodi process launched. Candidate command/checklist is in `summaries/runtime-readiness.md`. |
| Phase 1 status | `FAILED`: remaining blockers are UBSan overflow, ASan pre-existing leak-debt decision, five TSan races, nine exact sanitizer skips requiring coverage/acceptance review, manual runtime matrix, software/default configuration, and Windows/MSVC evidence. |
| Authorization | Phase 2 remains unauthorized; no later-phase status changed. |

### Candidate baseline at `cda60d5d4fd43e3940a8d831bdfbfc78263ada5d`

The `f121cbf5f6` and `9dceef4c` evidence remains historical. This candidate is
qualified at the committed CThread repair (`cda60d5d`, `Thread: separate
unbounded and timed joins`), with evidence under
`/home/dana/kodi-hdr-evidence/phase1/cda60d5d4fd43e3940a8d831bdfbfc78263ada5d`.
The repair makes unbounded joins use `future::wait()` while finite joins retain
`future::wait_for()`.

| Field | Candidate result |
|---|---|
| Builds | PASS with `CCACHE_DISABLE=1`: Release Wayland/OpenGL `kodi-test` and `kodi-wayland`; ASan, UBSan, and TSan `kodi-test`; Wayland/GLES `kodi-wayland`; GBM/GLES DRM PRIME `kodi-gbm`; X11/OpenGL VDPAU `kodi-x11`. All seven existing caches identify this source checkout; none was reconfigured. |
| CThread focused proof | Release and UBSan each PASS 5/5: `TestThreadJoin.*`, `TestAlarmClock.*`, and `TestMassEvent.General`. UBSan used `print_stacktrace=1:halt_on_error=1`; no signed-overflow or other UBSan diagnostic appeared. The unbounded and finite paths are both covered. |
| Wayland leak proof | ASan with `detect_leaks=1`: preparation 16/16 and handoff 14/14 PASS with no leak output. The former 3,720-byte/70-allocation group remains 0/0. |
| Zip64 | Sequential Release `TestZipFile.*` 9/9, ASan BigRead64 1/1, and UBSan BigRead64 1/1 PASS, with `/tmp` capacity recorded before/after. |
| Release complete | PASS, exit 0: 4,003/4,003 tests from 321 suites; no skips. |
| UBSan complete | PASS, exit 0: 4,003 run, 3,994 passed, nine skipped. No UBSan diagnostic; the prior maximum-duration chrono overflow is absent. |
| ASan complete | FAIL, exit 1 after 4,003 run, 3,994 passed and nine skipped. LeakSanitizer reports 801,395 bytes/4,094 allocations: JSON-RPC/WebServer 798,896/3,856; `CThread` 1,888/236 (unchanged after the Join repair); media-source 611/2; Wayland preparation 0/0. Remaining groups require repair or explicit baseline-debt acceptance. |
| TSan complete | FAIL, exit 66 after 4,003 run, 3,994 passed and nine skipped. The same five historical test-synchronization groups reproduce: two shared-section races and three event-test races. None disappeared or materially changed; no new group appeared. |
| Nine sanitizer skips | `TestRenderManagerOwnershipValidation.ActiveSlotWithoutPresentationClosesContainment`, `InactiveSlotWithPresentationClosesContainment`, `DuplicateCurrentOwnersCloseContainment`, `DuplicatePastOwnersCloseContainment`, `DuplicateQueueReferenceClosesContainment`, `QueuedSlotWithoutReferenceClosesContainment`, `CurrentRoleStateMismatchClosesContainment`, `RetiringWithoutReasonClosesContainment`, and `NonRetiringWithReasonClosesContainment`. Runtime/source reason: debug builds assert immediately on deliberate ownership corruption. They pass in Release; exact sanitizer coverage remains absent and requires explicit acceptance. |
| Platforms | Built: Wayland/OpenGL, Wayland/GLES, VAAPI-configured targets, GBM/GLES DRM PRIME, X11/OpenGL VDPAU, ASan, UBSan, and TSan. Software/default is `NOT_CONFIGURED`; Windows/MSVC is `UNAVAILABLE`. Neither unavailable platform is treated as passed. |
| Runtime | Pending; Kodi was not launched. GUI startup, SDR playback, seek, pause/resume, stop, clean shutdown, HDR10, HLG, Dolby Vision, surface recreation, and reconnect remain required. Checklist: `summaries/runtime-readiness.md`. |
| Files changed by baseline | This ledger only. No production code or tests changed. |
| Phase 1 status | `FAILED`: blockers are three unsuppressed ASan leak classes pending repair/acceptance, five TSan races, nine exact sanitizer skips pending coverage/acceptance, manual runtime, software/default configuration, and Windows/MSVC evidence. |
| Authorization | Phase 2 remains unauthorized; no later-phase status changed. |

### Candidate runtime correction at `74451660a939d4d6d3ea9624cac9e974505b4bd1`

This candidate follows the previously recorded Phase 1 build and sanitizer
baselines. It corrects paused-output producer back-pressure without changing
presentation ownership, renderer ownership, scheduler authority, or any Phase 2
architecture. Evidence is stored under
`/home/dana/kodi-hdr-evidence/phase1/74451660a939d4d6d3ea9624cac9e974505b4bd1`.

| Field | Candidate result |
|---|---|
| Commit | `74451660a939d4d6d3ea9624cac9e974505b4bd1` — `VideoPlayer: retain paused output candidate` |
| Defect | While playback was paused, `BufferWaitResult::ALREADY_SATISFIED` was treated as successful consumption. Newly decoded pictures could therefore advance without reservation, renderer submission, queue ownership, or presentation. Resume could begin several seconds ahead of the held frame. |
| Correction | Only `BufferWaitResult::AVAILABLE` permits overlays and renderer submission. `ALREADY_SATISFIED` and all other non-available outcomes return `OUTPUT_AGAIN`, retaining the exact decoded presentation candidate for retry after resume. |
| Ownership impact | No ownership state, generation, reservation, retirement, scheduler, renderer-release, or authority model changed. The correction restores producer back-pressure at the existing caller boundary. |
| Source-media diagnosis | The inspected Dolby Vision source had continuous approximately 41–42 ms frame spacing. The prior multi-second gap was introduced within Kodi rather than present in the media timeline. |
| Focused test coverage | `TestVideoPlayerVideoRecovery.o` compiled successfully. Added policy tests prove `AVAILABLE` permits submission, `ALREADY_SATISFIED` retains the picture, and timeout/interruption/stop/admission-close outcomes retain it. |
| Normal build | PASS: `kodi` target built successfully at this commit. |
| Full `videoplayer_test` target | BLOCKED by an unrelated OpenGL test-build configuration failure in `TestVideoPicture.cpp`: GL types and constants such as `GLenum`, `GLuint`, and `GL_UNSIGNED_BYTE` were unavailable while compiling renderer headers. This failure was not introduced by the paused-output correction. |
| Dolby Vision runtime | PASS on 2026-08-02: ordinary pause/resume, repeated pause/resume, forward seek, and backward seek completed without the prior 2–3 second resume delay or another visible playback issue. |
| Runtime diagnostics | No serious runtime error matched the captured segmentation-fault, assertion, sanitizer, fatal, deadlock, use-after-free, or double-free scan. Runtime log: `dv-paused-backpressure-runtime/kodi-runtime-pass.log`. |
| Runtime evidence summary | `dv-paused-backpressure-runtime/validation-summary.txt`; exact branch, full commit, timestamp, build result, focused-object result, and runtime observations recorded. |
| Interlaced H.264 runtime | PASS on 2026-08-02 using `/home/dana/Downloads/1080i50-h264-stress.mkv`: playback and deinterlacing were visually correct; repeated forward/backward seeks recovered; pause/resume completed without the prior delay; instrumented shutdown reported exact `RELEASED` completion for active generations and exited with status 0. Evidence: `shutdown-retirement-diagnostic/`. |
| Interlaced MPEG-2 runtime | PASS on 2026-08-02 using `/home/dana/Videos/kodi-tests/1080i50-test.ts`: playback and deinterlacing were visually correct; forward/backward seeks recovered; pause/resume completed; instrumented shutdown reported exact `RELEASED` completion for active generations and exited with status 0. Evidence: `mpeg2-shutdown-retirement-diagnostic/`. |
| Shutdown anomaly disposition | One earlier terminal-policy abort was observed when one retiring generation did not complete within the shutdown reconciliation window. Two controlled instrumented reruns, one H.264 and one MPEG-2, completed exact-generation physical release on the first shutdown reconciliation attempt and exited normally. No reproducible production defect was established; the original observation remains retained as historical evidence. |
| Final normal build | PASS on 2026-08-02: `cmake --build /home/dana/kodi-wayland-hdr-build --target kodi --parallel $(nproc)` completed with `[100%] Built target kodi`, exit 0. Evidence: `final-closeout/final-build.txt`. |
| Remaining runtime evidence | Complete-file HLG runtime is validated through the compositor's non-native-HLG fallback path. Native end-to-end Wayland HLG signalling remains unavailable on the tested compositor and is not claimed. Any surface-recreation or reconnect scenario not already represented by retained evidence remains unclaimed. |
| Linux default/software renderer runtime | PASS on 2026-08-02 at `adfc50d4f87622157ae4e76b9ee34ab709a49300`: `videoplayer.rendermethod=2` selected the `default` `CLinuxRendererGL` renderer for a software-decoded `CVideoBufferFFmpeg`; the legacy YUV-to-RGB GL shader was selected; pause/resume, seeks, stop, and normal exit completed without ownership invariant, slot-registry, or fatal shutdown errors. The setting was restored to libplacebo value `5`. No separate Linux software renderer target exists. Evidence: `software-render-method-runtime/`. |
| Unavailable platform evidence | The Linux default GL renderer and explicit Software render method are runtime validated. No separate Linux software renderer target exists. Windows/MSVC remains unavailable locally and is not treated as passed. |
| Current-head ASan complete suite | PASS on 2026-08-02 at `74451660a939d4d6d3ea9624cac9e974505b4bd1`: build exit 0, test exit 0, 4,007 tests from 321 suites, 3,998 passed, nine skipped, zero failed, and no LeakSanitizer report. The previously recorded JSON-RPC/WebServer, `CThread`, media-source, and Wayland-preparation leak groups do not reproduce. Evidence: `asan-current-head/asan-complete.log`. |
| Current-head TSan complete suite | PASS on 2026-08-02 at `74451660a939d4d6d3ea9624cac9e974505b4bd1`: build exit 0, test exit 0, 4,007 tests from 321 suites, 3,998 passed, nine skipped, zero failed, and no ThreadSanitizer race report. The five historical shared-section/event synchronization race groups do not reproduce. Evidence: `tsan-current-head/tsan-complete.log`. |
| Exact-head complete-suite qualification | PASS on 2026-08-02 at committed candidate `adfc50d4f87622157ae4e76b9ee34ab709a49300`: Release, ASan, UBSan, and TSan each build successfully and pass all 4,007 tests from 321 suites with zero skips and zero failures. ASan reports no memory error or leak, UBSan reports no undefined behaviour, and TSan reports no race. Evidence: `final-complete-suites/`. |
| Ownership-corruption containment coverage | COMPLETE: all nine deliberate-corruption cases execute the production registry/view validation and containment functions through narrow friend-test access while leaving the production debug assertion unchanged. All nine pass under Release, ASan, UBSan, and TSan. |
| Remaining test and validation debt | No sanitizer, skipped-test, or standalone `videoplayer_test` build debt remains at the qualified baseline. Complete-file HLG fallback runtime is available. Windows/MSVC evidence remains unavailable. Native end-to-end Wayland HLG output is not supported by the tested compositor and is not treated as passed. The Linux default GL renderer and explicit Software render method are validated. |
| Phase 1 status | `INCOMPLETE`: implementation, complete Release/ASan/UBSan/TSan baseline testing, available Linux builds, and available Linux runtime validation are complete. The final committed source candidate is `e79c0bc0e453159a73f027715a35d48ed66c1b10`. Complete-file HLG fallback playback is validated; remaining closure concerns Windows/MSVC availability and any decision requiring native end-to-end Wayland HLG signalling. |
| Authorization | Phase 2 remains unauthorized. |

### Final committed Phase 1 source candidate at `e79c0bc0e453159a73f027715a35d48ed66c1b10`

This candidate records the source corrections developed and validated against
the committed baseline `adfc50d4f87622157ae4e76b9ee34ab709a49300`.
The three source commits are intentionally separated by responsibility:

1. `17ac78b5ee68d6aa412e8000a4310e5cd24a4620` —
   `VideoPlayer: support Dolby Vision profile 8.4`
2. `abf922f7d6ed6f348b38112300cfed943e2122a2` —
   `VideoPlayer: drain retirement notifications before shutdown flush`
3. `e79c0bc0e453159a73f027715a35d48ed66c1b10` —
   `Wayland GL: serialize GUI compositor lifecycle`

| Field | Final committed candidate result |
|---|---|
| Exact source candidate | `e79c0bc0e453159a73f027715a35d48ed66c1b10` on branch `kodi-hdr06-o01-submission-ownership` |
| Dolby Vision Profile 8.4 | Adds explicit Profile 8.4 classification and HLG-compatible base-layer proof, structural validation, qualified reshape processing, native-HLG direct fallback where available, HLG-to-PQ processing, and HLG-to-SDR processing. Concrete FFmpeg, color-state, policy, and Linux GL translation tests are included. |
| Shutdown retirement ordering | Pre-existing renderer retirement notifications are drained before the first shutdown backend flush, preventing exact physical completion from remaining blocked behind an undelivered retirement acknowledgement. A focused shutdown test verifies notification delivery before the first flush. |
| Wayland GUI compositor ownership | `SetGuiCompositing` publishes only an atomic requested contract. GL-backed shader and FBO creation, retirement, and applied state are owned by the process/render thread. Shader failure is latched until disable/re-enable or context recreation. |
| Context lifecycle | GUI compositor resources and applied state are reset during context destruction and recreation while preserving the cross-thread requested contract. The lifecycle callbacks are defined independently of `HAVE_LIBPLACEBO`; only libplacebo object creation and destruction remain guarded. |
| Committed build | PASS, exit 0: active Wayland/OpenGL `kodi-wayland` and `kodi-test` targets built from the final committed source. Evidence: `/home/dana/kodi-hdr-evidence/phase1/e79c0bc0e453159a73f027715a35d48ed66c1b10/final-committed-source-validation/`. |
| Committed complete suite | PASS, exit 0: 4,011 tests from 321 suites, 4,011 passed, zero failed, clean `TestGlobalPattern1` shutdown. `KODI_HOME` was set process-locally to the matching build tree. |
| HLG runtime | PASS for the complete approximately 18.8-second test file `/home/dana/Downloads/HLG iPhone11_4K-recorder_59.940DV+HLG.mov`. Playback opened, ran through the full file, terminated audio and video threads normally, closed the player, disabled GUI compositing, restored 8-bit SDR output, and exited Kodi normally. |
| HLG output qualification | The tested Wayland compositor reported that native HLG transfer signalling is unsupported. This run therefore validates Kodi's non-native-HLG fallback/rendering route, not native end-to-end Wayland HLG output. |
| Runtime anomaly accounting | One isolated `WaitForBuffer` timeout occurred during early playback startup and recovered immediately. It did not recur or cause an ownership, shutdown, drain, retirement, playback-completion, or application-exit failure. |
| Shader/FBO accounting | The earlier broad shader/FBO count was a false positive caused by matching capability names in the OpenGL extension dump. Exact error matching found no shader compilation, invalid-size, FBO creation, texture binding, or FBO begin-render failure. |
| Runtime evidence | `/home/dana/kodi-hdr-evidence/phase1/adfc50d4f87622157ae4e76b9ee34ab709a49300/hlg-first-frame-freeze/dv84-gui-compositor-thread-fix/runtime-sustained-hlg-60s/` and its `post-run-inspection/`; subsequent build, suite, and manually observed playback validation followed the unconditional lifecycle correction. |
| Source state after commits | The index was empty. Only this ledger remained modified. The protected untracked guide, launch helpers, installer script, and `test_data/` remained untouched. Nothing was installed or pushed. |
| Remaining unavailable evidence | Windows/MSVC remains unavailable locally and is not treated as passed. Native end-to-end Wayland HLG signalling remains unavailable on the tested compositor and is not claimed. |
| Phase status | `INCOMPLETE` pending the explicit Phase 1 gate decision for unavailable Windows/MSVC and native-HLG platform evidence. Phase 2 remains unauthorized. |

## 10. Per-phase evidence record template

| Field | Record |
|---|---|
| Phase / invariant | |
| Starting commit | |
| Ending commit(s) | |
| Files/subsystems changed | |
| Verified source findings | |
| Design inference used | |
| Missing evidence remaining | |
| Unit/integration tests | |
| Builds | |
| Runtime scenarios | |
| Sanitizers | |
| Lock/thread review | |
| Diagnostics captured | |
| Completion gate approved by | |

## 11. Gate approval

| Field | Value |
|---|---|
| Reviewer | ChatGPT architectural review |
| Review date | 2026-07-31 |
| Approved entry hash | `1197367b309cc2d015c359bf8a7eb6db70c1d8e3` |
| Accepted missing evidence | Build, sanitizer, platform, and runtime evidence explicitly assigned to Phase 1 and later gates; no later gate accepted. |
| Decision | `APPROVED_PHASE_0` |
| Next phase authorization | Phase 1 baseline evidence collection only |

This approval establishes the reproducible Phase 0 baseline only. It does not
approve any implementation phase, validate any old unqualified artifact, or
authorize work beyond Phase 1 evidence collection.


<!-- PHASE-2-TECHNICAL-VALIDATION-2026-08-03 -->
## 12. Phase 2 technical validation — explicit policy transport

| Field | Record |
|---|---|
| Validation status | `TECHNICALLY_COMPLETE` |
| Formal gate status | Pending the existing Phase 1 gate decision |
| Validation date | 2026-08-03 |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| Source HEAD | `14d474e5ef315ee446cae68bf7665e3cdd320ce4` |
| Production diagnostic | `COLOR-POLICY` |

### Evidence

- Wayland/OpenGL Release build passed.
- VAAPI and libplacebo were enabled.
- 323 focused tests passed with zero failures.
- 285 accepted runtime policy events were captured.
- Every event reported `direct=true`.
- Every event reported `qualified=false`.
- Every event reported `requestConstructed=false`.
- Every event carried nonzero renderer, display and settings generations.
- Renderer submission succeeded through the direct safe-fallback route.
- No fatal error or ownership violation was observed.

The earlier nonzero qualified-request and qualified-execution counters were
counting-script false positives. The expressions matched negative fields
inside each policy event rather than actual qualified execution events.

### Technical conclusion

The available Linux build, focused tests and runtime evidence satisfy the
Phase 2 explicit policy-transport requirements.

Formal `APPROVED_PHASE_2` status is not granted by this record because the
existing phase register still records Phase 1 as incomplete. This record
preserves the completed technical evidence for the later gate decision.


<!-- PHASE-3-TECHNICAL-VALIDATION-2026-08-03 -->
## 13. Phase 3 technical validation — metadata semantic separation and Linux GL output authority

| Field | Record |
|---|---|
| Validation status | `TECHNICALLY_COMPLETE` |
| Formal gate status | Pending the existing Phase 1 and Phase 2 gate decisions |
| Validation date | 2026-08-03 |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| Source HEAD | `14d474e5ef315ee446cae68bf7665e3cdd320ce4` |
| Primary production files | `LinuxRendererGL.cpp`, `RenderManager.cpp` |
| Runtime platform | Fedora Wayland/OpenGL with VAAPI and libplacebo |

### Implemented authority correction

- Linux OpenGL retains `SetVideoOutput(const VideoPicture*)` only for surface
  format and output-role preparation.
- Linux OpenGL no longer derives authoritative HDR signalling from raw
  `VideoPicture` through `SetHDR(const VideoPicture*)` or
  `SetColorimetry(const VideoPicture*)`.
- Renderer configuration and teardown establish a neutral explicit
  `SDR_BT709` output state through `SubmitColorOutputSignal`.
- Qualified `VideoOutputColorState` remains the authoritative output-control
  input for subsequent SDR, PQ and processing transitions.
- Source mastering, content-light and dynamic metadata remain distinct from
  qualified output signalling and are not promoted into output metadata by
  renderer configuration.

### Build and automated-test evidence

- The Wayland/OpenGL production tree built successfully through the
  `kodi-wayland` target.
- The focused Phase 3 policy, output-contract, Linux GL, Wayland, metadata,
  RenderManager and ownership selection passed 224 tests from 17 suites with
  zero failures.
- The reset, reconfigure, flush, colour-state, shutdown and lifecycle selection
  passed 57 tests from 5 suites with zero failures after the production fix.
- Regression test
  `TestRenderManagerLifecycle.PresentationResetImmediatelyDeliversExactRetirement`
  was added, explicitly rebuilt into `kodi-test`, registered and passed.
- The surrounding regression selection passed 52 tests from 4 suites with zero
  failures.
- `git diff --check` passed after the production and test changes.

### Runtime evidence

The runtime sequence exercised:

1. progressive SDR/HDR playback;
2. normal playback stop and GUI restoration;
3. transition to `/home/dana/Downloads/1080i50-h264-stress.mkv`;
4. sustained responsive 1080i50 playback;
5. normal stop;
6. subsequent playback;
7. clean application exit.

The initial run exposed an existing RenderManager presentation-reset defect:
`ResetPresentation()` created an exact renderer-retirement notification but
called authority fan-out without a lifetime-protected renderer pointer. The
affected frame remained `RETIRING`, and renderer replacement was repeatedly
deferred until shutdown drained the pending notification.

The production correction now:

1. holds `m_rendererLifecycleMutex`;
2. observes `m_pRenderer` under `m_statelock`;
3. prepares the exact reset snapshot under `m_presentlock`;
4. releases all RenderManager state locks;
5. delivers `RetireFrame(handle, PRESENTATION_RESET)` through the protected
   renderer;
6. acknowledges the exact notification under the normal generation-qualified
   retirement path.

The successful retest recorded the exact presentation-reset handle being
notified immediately, terminally released and transitioned from `RETIRING` to
`FREE`. The prior repeated messages:

- `awaiting renderer retirement notification`;
- `renderer replacement deferred: physical release is incomplete`;
- `CRenderManager::Configure - timeout waiting for configure`;
- `OutputPicture - failed to configure renderer`;

did not recur. Interlaced playback remained responsive and completed normally.

### Scope and gate qualification

This record establishes technical completion of the inspected Phase 3 Linux
OpenGL authority and semantic-separation work only. It does not modify the
completion-guide phase gate register, approve Phase 1 or Phase 2, waive missing
cross-platform or sanitizer evidence, or authorize a later formal phase.


<!-- STAGE-4A-TECHNICAL-VALIDATION-2026-08-03 -->
## 14. Stage 4A technical validation — production preparation collector ownership

| Field | Record |
|---|---|
| Validation status | `TECHNICALLY_COMPLETE` |
| Formal gate status | Pending the existing earlier phase-gate decisions |
| Validation date | 2026-08-03 |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| Entry HEAD | `14d474e5ef315ee446cae68bf7665e3cdd320ce4` |
| Production owner | `CRenderManager` |

### Implemented authority boundary

- `CRenderManager` owns the production `VideoOutputPreparationCollector`.
- Four typed component-publication APIs serialize collector mutation with
  current presentation authority under `m_presentlock`.
- Promotion reuses `BuildCurrentOutputAuthorizationCommandLocked`, the exact
  current timeline generation and the execution-context value stored in the
  collector's render-target publication.
- Promotion publishes only a newly assembled `VALID` immutable preparation.
  The previously accepted adapter preparation is not used as collector input.
- Stale, invalid, incomplete, unsupported and generation-exhausted component
  states cannot replace the accepted valid preparation.
- Exact duplicate aggregate preparations do not revoke output authority. A
  newer equal-semantic metadata preparation retains its new concrete prepared
  resource generation and causes the exact accepted aggregate to be replaced.
- Publication after shutdown/admission closure or outside the running
  presentation lifecycle returns `LIFECYCLE_CLOSED` without mutating collector
  truth. A late high producer generation therefore cannot poison a restarted
  producer whose ordering restarts from one.
- Any revocation snapshot is captured while locked and fan-out is executed only
  after `m_presentlock` is released.

Stage 4A does not independently prove that a render-target publication belongs
to the active renderer execution context. No such current execution-context
authority exists in `CRenderManager` or the active renderer interface. Passing
the collector's stored target value back to `Prepare()` preserves the exact
published value but is not an independent qualification. That authority and a
genuine mismatch test remain part of Stage 4B producer wiring.

### Build and automated-test evidence

- `kodi-test` built successfully in
  `/home/dana/kodi-wayland-hdr-build` with
  `cmake --build /home/dana/kodi-wayland-hdr-build --target kodi-test -- -j4`.
- The new `TestRenderManagerOutputPreparation.*` selection passed 9/9 tests,
  including all 24 component arrival permutations.
- The required collector, contract-builder, coordinator, shadow,
  RenderManager output-shadow and lifecycle selection passed 109/109 tests.
- The broader affected RenderManager, color-policy, color-render,
  reconfiguration and Linux GL selection passed 286/286 tests. This is the
  prior 285-test selection plus the new Stage 4A lifecycle-poisoning test.
- `git diff --check` passed.

### Remaining Stage 4B boundary

This slice does not wire Wayland producers or handoff, does not attach or
activate physical resources, does not transfer Wayland resource ownership into
RenderManager, and does not change renderer interfaces. Stage 4B remains the
producer wiring and exact publication handoff into these typed APIs, subject to
the later phase gates and the existing Wayland physical-ownership boundary.
It must also establish and expose the real render-target execution-context
authority before claiming independent execution-context mismatch rejection.

## 15. Phase 4 completion evidence closure

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Approval status | `APPROVAL_PENDING_PRIOR_GATE_RECONCILIATION` |
| Validation date | 2026-08-03 AEST |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| Validated HEAD | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Immutable evidence report | `/home/dana/Desktop/Kodi-Phase-4-Completion-Evidence.md` |
| Raw evidence directory | `/home/dana/kodi-hdr-evidence/phase4-20260803/` |

### Exact Phase 4 gate decision

The official Phase 4 output-control model builds and tests on the current
ownership HEAD without changing the authoritative presentation lifecycle,
frame-state names, slot-generation rules, or renderer ownership contract.
The five overlapping files, non-overlapping model files, and historical HDR
commit representation/omission/deferment map are recorded in the immutable
evidence report.

`CRenderManager` owns the production `VideoOutputPreparationCollector` and
provides the minimum four typed component-publication hooks. Promotion uses an
exact current `PresentationFrame`, current timeline generation, and
`BuildCurrentOutputAuthorizationCommandLocked`. Lifecycle-closed publication
is rejected before collector mutation. Revocation is snapshotted under
ownership lock and external fan-out occurs after unlock. Output-shadow work
performed outside ownership locks is revalidated against exact current
authority before commit. RenderManager owns no physical Wayland resource.

Real component producers, physical Wayland image-description resources,
activation mailboxes, attachment/activation, production callback cleanup, and
independent renderer execution-context authority for future producer wiring
are intentionally excluded from this Phase 4 decision. They remain later-phase
work and are not recorded as missing Phase 4 evidence.

### Fresh qualified validation

- Release `kodi-test` built successfully in
  `/home/dana/kodi-wayland-hdr-build`.
- Release `kodi-wayland` built successfully in the same configured
  Wayland/OpenGL build tree.
- Enabled affected targets `VideoPlayer`, `videorenderers`,
  `videorenderers_hwdec`, `videoshaders`, `rendering_gl`, and
  `windowing_WAYLAND` built successfully.
- Ported pure-model tests passed 75/75 from 4 suites.
- RenderManager output-shadow/preparation integration passed 33/33 from 2
  suites.
- The complete current `TestRenderManager*` ownership selection passed 195/195
  from 23 suites.
- The broader affected selection passed 357/357 from 35 suites.
- The qualified complete configured `kodi-test` binary passed 4,047/4,047
  tests from 324 suites; 750 disabled tests were reported.
- `git diff --check` passed before validation and after this ledger update.
- Windows/MSVC was unavailable in the Linux environment. VDPAU was disabled in
  the configured tree. Neither unavailable target is counted as passed.

An initial complete-suite invocation without the required `KODI_HOME` test
environment failed in unrelated test-data discovery and exited 139. The raw
log is retained. The corrected, qualified invocation using
`KODI_HOME=/home/dana/kodi-wayland-hdr-build` passed all 4,047 registered tests.

### Entry and approval boundary

Ledger sections 12 and 13 record technical Phase 2 and Phase 3 validation, but
the phase register still withholds their formal approvals because earlier gate
decisions remain unresolved. This evidence therefore proves Phase 4 technical
completion but does not silently waive its entry condition and does not grant
`APPROVED_PHASE_4`. Phase 5's substantive status remains unchanged.

## 16. Phases 1–4 approval-chain reconciliation

| Field | Record |
|---|---|
| Reconciliation date | 2026-08-03 AEST |
| Committed HEAD inspected | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Report | `/home/dana/Desktop/Kodi-Phases-1-4-Approval-Reconciliation.md` |
| Phase 1 | `VERIFIED_COMPLETE`; `APPROVED_PHASE_1` |
| Phase 2 | `TECHNICALLY_COMPLETE — EVIDENCE_RECONCILIATION_PENDING`; approval not granted |
| Phase 3 | `TECHNICALLY_COMPLETE — EVIDENCE_RECONCILIATION_PENDING`; approval not granted |
| Phase 4 | `VERIFIED_COMPLETE — APPROVAL_PENDING_PRIOR_GATE_RECONCILIATION`; approval not granted |

### Phase 1 unavailable and sanitizer decisions

The guide requires a Windows compile only when the environment is available
and otherwise requires the missing platform to be recorded. Windows/MSVC is
unavailable locally, is not counted as passed, and does not by itself block the
Phase 1 completion gate. Native end-to-end Wayland HLG signalling is not an
official Phase 1 runtime requirement. It is unavailable on the tested
compositor and remains explicitly unclaimed; the retained complete-file HLG
fallback run does not manufacture native-HLG evidence.

The nine former ownership-corruption sanitizer skips do not require an
acceptance waiver. Later retained evidence executes all nine production
validation/containment paths through narrow test access under Release, ASan,
UBSan and TSan while preserving the production debug assertion. Those results
supersede the earlier skip record.

The supported Wayland/OpenGL Debug configuration is now qualified at full HEAD
`2f0e20ca6d7ea9fce94a933545eb50ce8f463fca`. The dedicated build used
`CMAKE_BUILD_TYPE=Debug`, retained `-g -D_DEBUG`, contained no `NDEBUG` in the
generated Ninja rules, built `kodi-test`, `kodi-wayland`, and all enabled
ownership-related targets, and passed 230/230 focused normal-path ownership
tests from 26 suites. The full configure, environment, cache, build, test and
exclusion records are retained under
`/home/dana/kodi-hdr-evidence/phase1-debug-assert-20260803/`; the closure report
is `/home/dana/Desktop/Kodi-Phase-1-Debug-Assert-Closure.md`.

The nine deliberate-corruption cases remain excluded from the ordinary Debug
passing count because their production debug assertions terminate by design.
They are named in the retained exclusion record, and their production
containment paths remain qualified by the previously recorded Release, ASan,
UBSan and TSan executions. No exclusion is converted into a pass or waiver.

With this sole missing supported configuration supplied, every mandatory
Phase 1 gate item is qualified on available platforms. Phase 1 is
`VERIFIED_COMPLETE` and `APPROVED_PHASE_1`. This approval does not approve
Phase 2; its phase-specific evidence reconciliation remains pending.

### Phase 2 and Phase 3 evidence boundary

Source and commit-diff inspection verifies that explicit policy transport and
metadata semantic separation are production implemented and tested. Sections
12 and 13 retain aggregate technical validation results at full source HEAD
`14d474e5ef315ee446cae68bf7665e3cdd320ce4`. They do not, however, identify
the exact commands, dirty state, build configuration and retained raw artifact
paths needed to qualify the claimed phase-specific runs under this ledger's
evidence rule. Current Phase 4 evidence confirms continued regression health
but is not substituted for the required Phase 2 runtime transport trace or
Phase 3 before/after semantic trace.

No approval is therefore inferred from implementation or from a later broader
suite. Phase 4 remains technically verified but cannot receive
`APPROVED_PHASE_4` until the Phase 2 and Phase 3 approvals exist in dependency
order. Phase 5 remains `CONTRADICTED`, approval not granted, and Phase 6 entry
is not permitted.

## 17. Phase 1 Wayland/OpenGL debug/assert evidence closure

| Field | Record |
|---|---|
| Validation date | 2026-08-03 AEST |
| Validated HEAD | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Dirty state | Existing authorized ledger modification plus protected unrelated AudioEngine changes and untracked guide/helpers/test data; exact entry and final states retained in the evidence directory |
| Build tree | `/home/dana/kodi-wayland-hdr-build-debug-assert` |
| Configuration | Ninja, `CMAKE_BUILD_TYPE=Debug`, Wayland, OpenGL, testing enabled, internal FFmpeg, VAAPI auto/enabled, VDPAU explicitly disabled in this configured tree; generated rules retain `-g -D_DEBUG` and contain no `NDEBUG` |
| Build result | `kodi-test` PASS (2,065/2,065 Ninja steps); `kodi-wayland` PASS (13/13); enabled ownership targets `VideoPlayer`, `videorenderers`, `videorenderers_hwdec`, `videoshaders`, `rendering_gl`, and `windowing_WAYLAND` PASS/already current |
| Focused tests | PASS: 230/230 tests from 26 suites, zero failures and zero skips in the selected normal-path set; `KODI_HOME=/home/dana/kodi-wayland-hdr-build-debug-assert` |
| Debug/assert exclusions | Nine exact deliberate ownership-corruption cases excluded, not counted as passes, because the preserved production debug assertion terminates by design; prior qualified Release/ASan/UBSan/TSan containment-path executions remain the applicable evidence |
| Evidence directory | `/home/dana/kodi-hdr-evidence/phase1-debug-assert-20260803/` |
| Closure report | `/home/dana/Desktop/Kodi-Phase-1-Debug-Assert-Closure.md` |
| Gate result | `VERIFIED_COMPLETE`; `APPROVED_PHASE_1` |

No production source or test was changed for this closure. Windows/MSVC
remains explicitly unavailable and is not counted as passed. Native
end-to-end Wayland HLG signalling remains unavailable, is not an official
Phase 1 requirement, and is not claimed. Phase 2 is approved only by the
separate qualified closure below.

## 18. Phase 2 explicit policy transport final evidence closure

| Field | Record |
|---|---|
| Validation date | 2026-08-03 AEST |
| Entry condition | Phase 1 `VERIFIED_COMPLETE`; `APPROVED_PHASE_1` |
| Committed baseline | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Candidate | Baseline plus the authorized cross-platform output-invalidation registration correction and ResetPresentation/in-flight submission ordering correction; protected unrelated changes retained |
| Evidence directory | `/home/dana/kodi-hdr-evidence/phase2-final-closure-20260803/` |
| Closure report | `/home/dana/Desktop/Kodi-Phase-2-Final-Closure.md` |
| Gate result | `VERIFIED_COMPLETE`; `APPROVED_PHASE_2` |

### Static transport decision

`ValidateColorPolicyTransport` assigns one transport status from the explicit
`ColorExecutionDisposition`. `CRenderManager::AddVideoPicture` constructs no
qualified request for direct execution, constructs and validates exactly one
immutable request for qualified execution, requires an explicit
`SafeFallbackExecution` for fallback, and returns before renderer observation
for rejection or inconsistent transport. Renderer, display and settings
generations remain independently qualified. `PolicyReason::UNKNOWN_SOURCE`
remains diagnostic only; no reason/string branch controls backend routing.
Renderer-side validation is defensive and does not resolve policy.

### Validation corrections retained

The first retained validation attempt exposed a generic VideoPlayer include of
`WinSystemWayland.h`, which transitively required generated Wayland protocol
headers in GBM and X11 builds. The correction places the notification behind a
narrow `CWinSystemBase` registration boundary; Wayland remains its producer and
unsupported window systems return an empty registration.

The surrounding test run also exposed that `ResetPresentation` waited for
renderer lifecycle serialization before revoking an in-flight exact
presentation. The correction performs logical retirement first under
`m_presentlock`, then performs lifecycle-protected renderer fanout outside
ownership locks. The corrected test waits deterministically for the exact
handle to reach `RETIRING` before releasing the backend and passes 100/100
iterations. Earlier failed builds and 13/20 race results remain retained as
superseded findings rather than being erased.

### Builds and tests

- Wayland/OpenGL `kodi-test` and `kodi-wayland`: PASS.
- Wayland/GLES affected targets: PASS.
- DRM PRIME/GBM complete `kodi`: PASS.
- VDPAU/X11 complete `kodi`: PASS.
- Phase 2 focused: 86/86 from 9 suites.
- Backend boundary: 7/7.
- Exact reset race: single PASS and deterministic 100/100 PASS.
- Surrounding regression: 106/106 from 9 suites.
- Complete RenderManager ownership: 195/195 from 23 suites.
- Flush/reset/reconfigure/shutdown/lifecycle: 64/64 from 7 suites.
- Cross-platform/windowing boundary: 47/47 from 2 suites.
- Broader affected regression: 357/357 from 35 suites.

Windows/MSVC was unavailable and is not counted as passed.

### Production traces

- Direct HDR10: `execution=DIRECT`, `direct=true`, `qualified=false`,
  `requestConstructed=false`, independent generations `1/1/1`, backend
  submission accepted, clean stop and exit.
- Qualified Dolby Vision profile 5: `execution=QUALIFIED`, `direct=false`,
  `qualified=true`, exactly one request constructed, independent generations
  `1/1/1`, backend submission accepted, clean stop and exit.
- Authorised unknown-source SDR fallback: `execution=SAFE_FALLBACK`, explicit
  `DIRECT_PRESENTATION`, reason `UNKNOWN_SOURCE`, no qualified request,
  request-free backend submission accepted, clean stop and exit.

Full logs, media checksums, commands, candidate provenance, source matrix,
reason-routing proof and checksum manifest are retained in the evidence
directory. Phase 3 remains `TECHNICALLY_COMPLETE —
EVIDENCE_RECONCILIATION_PENDING`; Phase 4 remains `VERIFIED_COMPLETE —
APPROVAL_PENDING_PRIOR_GATE_RECONCILIATION`; Phase 5 remains `CONTRADICTED`,
approval not granted; Phase 6 entry is not permitted.

## 19. Phase 3 guide-ordering and runtime-gate correction

| Field | Record |
|---|---|
| Correction date | 2026-08-03 AEST |
| Committed baseline | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Entry ledger SHA-256 | `a7e8e1134e47f61e984bfcaa56a19ec2f99455281e0a293734e9c189b0f2e2ed` |
| Corrected guide SHA-256 | `6ac3e7f5b8348206606dff21390ff004d7075b2e0660e6eff8a923164364d23e` |
| Report | `/home/dana/Desktop/Kodi-Phase-3-Ordering-and-Gate-Correction.md` |
| Phase 3 status | `TECHNICALLY_COMPLETE — CANDIDATE_RUNTIME_EVIDENCE_REQUIRED`; approval not granted |
| Phase 4 status | `VERIFIED_COMPLETE — APPROVAL_PENDING_PRIOR_GATE_RECONCILIATION`; approval not granted |
| Phase 5 status | `CONTRADICTED`; approval not granted |
| Phase 6 entry | Unauthorized |

### Ordering contradiction and superseded interpretation

The Phase 3 runtime instruction previously required logs comparing source
mastering facts, display capability, render target and output signal without
naming the lifecycle state represented by that comparison. The retained
closure attempts interpreted this as requiring an accepted preparation/output
snapshot. Source inspection then proved that no typed preparation-publication
API has a non-test production producer. Requiring accepted preparation would
therefore create a circular dependency: Phase 3 approval would require later
production preparation wiring even though Phase 4 itself requires Phases 2–3
complete and the physical producer/resource work is assigned to later phases.

That accepted-snapshot interpretation is superseded. The stopped reports remain
valid audit history and correctly demonstrate why the clarification was
necessary:

- `/home/dana/Desktop/audits and approvals/Kodi-Phase-3-Final-Closure.md`;
- `/home/dana/Desktop/audits and approvals/Kodi-Phase-3-Semantic-Diagnostics-Correction.md`;
- `/home/dana/Desktop/Kodi-Phase-3-Semantic-Model-Completion.md`.

### Correct Phase 3 evidence state

Phase 3 runtime evidence ends at `QUALIFIED_CANDIDATE`: an immutable copied
semantic tuple containing exact source facts, the published display snapshot,
resolved policy, intended render-target state and intended output-signal
metadata. It must be qualified by the current picture identity and independent
renderer, display, settings and policy generations. It owns no native resource
and makes no claim that preparation, publication acceptance, native activation,
active output or restoration occurred.

The candidate diagnostic must prove policy-owned preserve/derive/omit behavior,
no unconditional source-to-output metadata copy, invalidating HDR10+ processing
removes output dynamic signalling, Dolby Vision reshape remains source/rendering
state, and stale generations cannot create a current candidate.

The lifecycle terms are not interchangeable:

- `QUALIFIED_CANDIDATE`: qualified immutable semantic intent only;
- `PREPARED`: later platform/renderer resource state exists under an exact
  resource generation;
- `ACCEPTED`: a preparation publication passed exact current collector/shadow
  qualification;
- `ACTIVE`: native output mutation completed and became presentation authority;
- `RESTORED`: a known-good state was re-established after failure/revocation.

### Preserved later-phase ownership

- Phase 4 owns the shared output-control model and production owner boundaries.
- Phase 5 owns the central revocation transaction interfaces and fan-out.
- Phase 6 owns genuine generation-owned platform preparation resources.
- Phase 7 owns production activation mailboxes and receiver-side revalidation.
- Phase 8 owns failure-atomic active-state replacement and restoration.

Phase 3 candidate diagnostics satisfy none of those later prepared, accepted,
active or restored gates. “Stage 4B” in retained reports is non-authoritative
shorthand only; the neutral description is **deferred production
preparation-producer wiring**. No new official phase is created.

### Next bounded Phase 3 closure task

1. Add a copied, non-authoritative `QUALIFIED_CANDIDATE` semantic snapshot at
   the existing policy/output-contract candidate boundary, independent of all
   preparation-publication producers.
2. Emit transition-bounded structured diagnostics after ownership locks are
   released; do not log unchanged frames repeatedly.
3. Test direct equivalent HDR10, processed HDR, HDR10+ invalidation, Dolby
   Vision profile 5, SDR/unknown and stale-candidate rejection using structured
   values.
4. Collect production candidate traces for those scenarios.
5. Approve Phase 3 only if the unchanged semantic gate, builds, tests and
   candidate runtime evidence all pass.
6. Reconcile Phase 4 approval afterward using its retained evidence.

This documentation correction grants no phase approval and authorizes no native
producer, preparation, activation, revocation or restoration work.

## 20. Phase 3 qualified-candidate and HDR10+ ingestion closure

### Approval decision

| Gate | Result |
|---|---|
| Phase 2 entry | `APPROVED_PHASE_2` |
| Phase 3 technical status | `VERIFIED_COMPLETE` |
| Phase 3 approval | `APPROVED_PHASE_3` |
| Phase 4 technical status | `VERIFIED_COMPLETE` |
| Phase 4 approval | `APPROVED_PHASE_4` |
| Phase 5 | `CONTRADICTED`; approval not granted |
| Phase 6 | Unauthorized |

The section 19 closure plan is complete on the dirty validation candidate at
committed HEAD `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca`. The copied
`VideoColorSemanticCandidate` observes exact source, display, policy,
render-target and output-signal values at the qualified policy/output-contract
boundary without becoming policy, execution, preparation or activation
authority.

The final runtime blocker was classified
`PRODUCTION_INGESTION_CONTRACT_MISMATCH`. FFmpeg validates and consumes the
outer ITU-T T.35 identifiers before `av_dynamic_hdr_plus_from_t35()` parses
from application version onward; its decoded `AVDynamicHDRPlus` therefore
retains a zero country-code member. Kodi's former second-layer `0xb5`
requirement incorrectly marked every decoded frame unsupported.

`CopyHdr10PlusMetadata()` now accepts zero for FFmpeg-decoded structures,
continues to accept an explicitly populated `0xb5`, rejects other nonzero
country codes, and retains application-version-0-only support. Structural
validation and serialization into Kodi-owned storage remain unchanged.

### Qualified evidence

- Evidence:
  `/home/dana/kodi-hdr-evidence/phase3-hdr10plus-ingestion-correction-20260803/`.
- Report:
  `/home/dana/Desktop/Kodi-Phase-3-HDR10Plus-Ingestion-Correction.md`.
- ISS media SHA-256:
  `c7401560146d3eb9abcba0ded381c05d1e8ddab91e21ac0d036990e4408ce0d2`.
- Production ISS result: `HDR10_PLUS`, `hdr10Plus=VALID`, qualified dynamic
  processing, current `1/1/1` renderer/display/settings generations,
  `state=QUALIFIED_CANDIDATE`, and `OUTPUT_SIGNAL=OMITTED_BY_POLICY`; clean
  stop and exit 0.
- Version-1 PA/DTSX SHA-256:
  `9fc54031b47dde7f5231dfb60652535ed788e5b6027c1905762f46e96d23f8aa`.
- Production version-1 result: `hdr10Plus=UNSUPPORTED`, ordinary HDR10 route,
  clean stop and exit 0.
- Builds: Release Wayland/OpenGL `kodi-test`, `kodi`, `kodi-wayland`;
  Wayland/GLES; complete DRM PRIME/GBM; complete VDPAU/X11; and supported
  Wayland/OpenGL Debug/assert all passed.
- Tests: 38/38 FFmpeg source-state Release, 38/38 Debug/assert, 86/86 Phase 2,
  deterministic 100/100 reset race, 195/195 RenderManager ownership, 357/357
  broader affected, 47/47 windowing, and 64/64 lifecycle.
- The ASan tree required a broad rebuild and the retained attempt was
  interrupted at 80%; it is not counted as passed. Debug/assert provides the
  requested focused copied-metadata lifetime evidence.
- Windows/MSVC remains unavailable and is not counted as passed.

The ISS trace also proves the processed-HDR static-metadata rule: source
mastering/content-light facts remain under SOURCE while qualified processing
omits them from OUTPUT_SIGNAL rather than copying them blindly. Retained direct
HDR10, Dolby Vision profile 5 and SDR/unknown candidate traces remain
applicable because this correction changes only HDR10+ source ingestion.

Phase 4's retained evidence remains qualified, its 195/195 ownership and
357/357 broader regressions were rerun unchanged, and its only approval blocker
was the prior Phase 3 gate. This approval does not claim deferred production
preparation-producer wiring, native preparation, activation, Phase 5 fan-out,
or Phase 6 entry.

## 21. Phase 5/6/7/8 ordering and completion-gate correction

### Decision and preserved history

| Field | Record |
|---|---|
| Correction date | 2026-08-03 AEST |
| Committed baseline | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Entry guide SHA-256 | `6ac3e7f5b8348206606dff21390ff004d7075b2e0660e6eff8a923164364d23e` |
| Entry ledger SHA-256 | `03d86e83f2dc4adeaeaa124d3f7b38345dbd1a57922aacd4c77ba7013b6d690e` |
| Report | `/home/dana/Desktop/Kodi-Phase-5-Ordering-and-Gate-Correction.md` |
| Phase 5 status | `PARTIAL — CENTRAL FAN-OUT AND DEFERRED-TARGET INTERFACES REQUIRED` |
| Phase 5 approval | Not granted |
| Phase 6 entry | Unauthorized |

The controlling Phase 5 audit remains valid historical evidence. It correctly
found that the literal guide required Phase 5 fan-out into PREPARING resources
and both activation mailboxes even though Phase 6 constructs genuine PREPARING
owners, Phase 7 constructs those mailboxes, Phase 8 establishes active-output
replacement/restoration authority, and the global ordering rule prohibited
starting those phases before Phase 5 completion. The contradiction is recorded,
not erased.

### Corrected responsibility boundary

Phase 5 owns one production central typed logical-authority revocation
transaction, complete invalidating-event vocabulary and event-to-target
mapping, bounded locked mutation/snapshotting, revocation of every logical
authority already production-bound at Phase 5, unlocked target invocation,
target-by-target outcomes/diagnostics, and strict separation of logical
revocation from physical cleanup.

For target categories constructed later, Phase 5 owns typed registration,
invocation, outcome and cleanup-reporting interfaces only. It does not own or
construct native Wayland objects, PREPARING resources, activation mailboxes or
active native output.

Guide-level outcome semantics are:

- `REVOCATION_INTERFACE_AVAILABLE`: category and contract exist; no owner need
  be bound yet;
- `TARGET_BOUND`: a real production owner is registered;
- `TARGET_UNAVAILABLE`: the responsible later-phase owner does not yet exist;
  visible, not an error before that phase, not successful revocation;
- `NO_OBLIGATION`: a bound target has no applicable obligation;
- `LOGICAL_AUTHORITY_REVOKED`: logical authority ended without claiming
  physical completion;
- `CLEANUP_PENDING`: exact physical work remains;
- `CLEANUP_COMPLETE`: the owner reports exact generation-qualified physical
  completion.

Deterministic fake deferred-target adapters validate only the Phase 5 interface
contract. They are not production bindings and cannot satisfy Phase 6-8 gates.

### Mandatory later-phase binding gates

- Phase 6 cannot complete until every production PREPARING owner is bound to
  the Phase 5 transaction for every applicable event, separates logical
  revocation from cleanup, rejects stale callbacks, proves exact
  resource-generation cleanup and in-flight runtime revocation, and no longer
  reports `TARGET_UNAVAILABLE`.
- Phase 7 cannot complete until both distinct production activation mailboxes
  are bound for every applicable event, perform receiver-side exact
  revalidation, reject stale activation, report cleanup independently, and no
  mailbox reports `TARGET_UNAVAILABLE`.
- Phase 8 cannot complete until active output-resource authority participates
  in the transaction, preserves last-known-good state through replacement,
  distinguishes revocation/cleanup/restoration/active state, proves
  failure-atomic replacement/restoration, and does not report
  `TARGET_UNAVAILABLE`.
- Phase 12 retains admission closure, drain, joined shutdown and exact terminal
  reconciliation of all asynchronous cleanup obligations. Phase 5 does not
  claim terminal physical quiescence.

The strict global ordering rule remains: Phase 5 approves the mechanism and
interfaces; Phases 6, 7 and 8 bind their owners sequentially through that same
transaction. Later binding does not reopen Phase 5 unless it exposes an
interface defect.

### Corrected Phase 5 completion boundary

Phase 5 can complete only when the transaction is production-owned, every
official invalidating event enters it, event-to-target validation is complete,
every currently production-bound authority is proactively revoked, deferred
categories have typed interfaces, unbound categories report
`TARGET_UNAVAILABLE`, bound targets are invoked outside ownership locks,
logical revocation remains separate from cleanup, late callbacks cannot restore
authority, deterministic current/deferred-interface tests pass, and affected
build/runtime diagnostics pass.

Completion does not claim that PREPARING resources, either activation mailbox,
native active state or completed native cleanup exists.

### Next permitted implementation sequence

1. **Slice 5A — target and result contract:** typed target categories and
   outcomes, event-to-target validation and cleanup-obligation snapshot; no
   native objects.
2. **Corrected Slice 5B — policy-input snapshot authority revocation:** exact
   target-local invalidation of the independently owned input snapshot tuple
   and stale-computation rejection; resolved policy values remain bound to
   their owning frame lifetime.
3. **Corrected Slice 5C — output mailbox/shadow target-local consolidation:**
   one exact typed result for the already-owned mailbox/shadow qualification
   boundary, preserving post-construction stale-commit rejection.
4. **Slice 5D — collector revocation:** typed collector eligibility/record
   invalidation and late-publication rejection; no producer wiring.
5. **Slice 5E — deferred target interfaces:** PREPARING owner, two distinct
   mailbox, active-output and cleanup-reporter contracts with explicit
   `TARGET_UNAVAILABLE`/`NO_OBLIGATION`.
6. **Slice 5F — complete event wiring and diagnostics:** every official event,
   one central entry, unlocked target calls, target-by-target results,
   remaining cleanup obligations and current-head build/test/runtime evidence.

No implementation or phase approval is granted by this documentation
correction. Phase 6 remains unauthorized.

### Slice 5A — typed target/result contract and event-to-target validation

| Field | Record |
|---|---|
| Verification date | 2026-08-04 AEST |
| Classification | Pure logical value-model and validation slice |
| Original status | `SUPERSEDED — NON-AUTHORITATIVE TARGET CATEGORIES IDENTIFIED` |
| Corrected status | `VERIFIED_COMPLETE` |
| Files changed | `xbmc/cores/VideoPlayer/VideoAuthorityRevocation.{h,cpp}`; `xbmc/cores/VideoPlayer/test/TestVideoAuthorityRevocation.cpp`; this ledger |
| Existing model reused | Existing 11-value `VideoAuthorityRevocationEvent`, seven-value `VideoAuthorityRevocationScope`, request validation and production users retained; no parallel event/scope framework |
| Target vocabulary | Current: `ADMISSION_SUBMISSION`, `CURRENT_PRESENTATION`, `POLICY_INPUT_SNAPSHOT_AUTHORITY`, `OUTPUT_SHADOW_AUTHORIZATION`, `OUTPUT_PREPARATION_COLLECTOR`. Deferred: `PREPARING_RESOURCE_OWNER`, `SURFACE_ACTIVATION_MAILBOX`, `IMAGE_DESCRIPTION_ACTIVATION_MAILBOX`, `ACTIVE_OUTPUT_RESOURCE_AUTHORITY`, `CLEANUP_OBLIGATION_REPORTER` |
| Ownership correction | Resolved policy results are immutable values inside exact `PresentationFrame` lifetimes; output contracts are values governed by output-mailbox/shadow qualification; `m_lastColorSemanticCandidate` is observation-only. None is an independent transaction target. |
| Outcome vocabulary | `TARGET_UNAVAILABLE`, `NO_OBLIGATION`, `LOGICAL_AUTHORITY_REVOKED`, `CLEANUP_PENDING`, `CLEANUP_COMPLETE`, `FAILED` with typed obligation and bounded failure-reason values |
| Event-to-target matrix | One deterministic mapping in `VideoAuthorityRevocation.cpp`; all 11 authoritative grouped event values validate; every applicable category is ordered and exact |
| Availability metadata | `CURRENTLY_REQUIRED`, `DEFERRED_UNTIL_PHASE_6`, `DEFERRED_UNTIL_PHASE_7`, `DEFERRED_UNTIL_PHASE_8`; validation profiles only, with no runtime development-phase conditional |
| Validation rules | Unknown/unmapped event, unknown/duplicate/omitted/unexpected target, contradictory rule, wrong binding, unavailable mandatory target, inconsistent obligation/outcome/failure, and fabricated cleanup fail closed |
| Cleanup representation | Copyable value-only `VideoAuthorityCleanupObligationSnapshot` with typed target/state/diagnostic and optional copied owner identity/resource generation; owns no pointer, resource, renderer, frame, callback or generation allocator |
| Aggregate contract | Value-only transaction result plus derived summary retaining per-target outcomes, required logical completeness, failures, deferred unavailable categories and exact pending cleanup independently |
| Focused tests | Corrected Release 32/32 (`12` retained model + `20` corrected target-contract), Debug/assert 32/32 and ASan 32/32; prior superseded model evidence remains historical |
| Regression tests | RenderManager 195/195; broader affected 357/357; Phase 2 86/86; windowing 47/47; lifecycle/reset/flush/reconfigure/shutdown 64/64; Phase 3 state/candidate 67/67 |
| Build matrix | Release Wayland/OpenGL `kodi-test` + `kodi-wayland`; Release Wayland/GLES `kodi-test` + `kodi-wayland`; Release GBM/DRM PRIME `kodi-gbm`; Release X11/VDPAU `kodi-x11`; Debug/assert Wayland/OpenGL `kodi-test`; ASan Wayland/OpenGL `kodi-test` |
| Correction evidence | `/home/dana/kodi-hdr-evidence/phase5-slice5a-authority-taxonomy-correction-20260804/` (original evidence retained as historical) |
| Correction report | `/home/dana/Desktop/Kodi-Phase-5-Slice-5A-Authority-Taxonomy-Correction.md` (original report retained as historical) |
| Checksum manifest | Correction evidence `SHA256SUMS` and `checksum-verification.txt` |

Slice 5A adds no production fan-out, target registration, callback, native
resource, PREPARING owner, activation mailbox, active-output authority or
cleanup machinery. It changes no colour policy, output contract, renderer
execution, frame ownership, presentation state, generation domain, ordering or
lock.

Phase 5 remains
`PARTIAL — CENTRAL FAN-OUT AND DEFERRED-TARGET INTERFACES REQUIRED`; approval is
not granted. Phase 6 remains unauthorized. The next permitted task is
**Corrected Slice 5B — policy-input snapshot authority revocation**.

### Slice 5A authority-taxonomy correction

Source inspection proved that the original Slice 5A classified two values as
independent authorities when neither has an independent production owner.
`POLICY_RESULT_PUBLICATION` and
`CANDIDATE_OUTPUT_CONTRACT_PUBLICATION` are therefore removed from the target
vocabulary. The original Slice 5A record is
`SUPERSEDED — NON-AUTHORITATIVE TARGET CATEGORIES IDENTIFIED`; the corrected
Slice 5A is `VERIFIED_COMPLETE`.

`VideoColorPolicySnapshotOwner` is an independently owned input-snapshot
authority and is represented as `POLICY_INPUT_SNAPSHOT_AUTHORITY`. A resolved
policy result is an immutable value owned by its exact `PresentationFrame` and
is revoked with admission/presentation authority. Output-contract values are
accepted only through exact output-authorization mailbox/output-shadow
qualification. The semantic-candidate cache is observation-only and excluded
from transaction completeness.

Slice 5B is `STOPPED_WITHOUT_IMPLEMENTATION — PROPOSED TARGETS WERE NOT
INDEPENDENT AUTHORITIES`; it changed no repository file. The smallest next
implementation slice is **Corrected Slice 5B — policy-input snapshot authority
revocation**. Phase 5 remains
`PARTIAL — CENTRAL FAN-OUT AND DEFERRED-TARGET INTERFACES REQUIRED`, approval is
not granted, and Phase 6 remains unauthorized.

### Corrected Slice 5B — policy-input snapshot authority revocation

| Field | Record |
|---|---|
| Verification date | 2026-08-04 AEST |
| Status | `VERIFIED_COMPLETE` |
| Authoritative owner | `VideoColorPolicySnapshotOwner`, stored once in `CRenderManager` and synchronized by `m_presentlock` |
| Exact tuple | Independent renderer, display and settings generations plus explicit `NEVER_PUBLISHED`, `CURRENT` and `REVOKED` validity state |
| Applicable events | `RENDERER_RECONFIGURE`, `COLOR_POLICY_CHANGE`, `SHUTDOWN`, `OWNERSHIP_CONTAINMENT` only |
| Target-local operation | `CRenderManager::RevokePolicyInputSnapshotAuthority` delegates exact mutation to `VideoColorPolicySnapshotOwner::Revoke` and returns one Slice 5A `VideoAuthorityTargetResult` |
| Outcomes | Exact current tuple: `LOGICAL_AUTHORITY_REVOKED`; absent, already revoked, non-applicable or superseded tuple: `NO_OBLIGATION`; malformed request/state: `FAILED`; no cleanup outcome is produced |
| Supersession | A newer tuple is preserved. Non-authoritative last-publication history keeps component generations monotonic; even semantically equal publication after revocation receives a fresh three-generation tuple. No global generation was added. |
| Admission race | Deterministic revocation-during-computation 100/100 and supersession-during-computation 100/100; final `AddVideoPicture` generation revalidation rejects stale resolved values |
| Frame preservation | Queued, current and retiring `PresentationFrame` policy values remain immutable and their ownership states do not transition; shadow and collector observations are unchanged |
| Locking | Capture/mutation under `m_presentlock`; copied result and tuple diagnostics formatted after unlock; no backend, callback, output-shadow lock, collector lock or new lock order |
| Diagnostics | Transition-bounded event/target/requested tuple/observed tuple/outcome/validity/no-cleanup record |
| Build matrix | Release Wayland/OpenGL, Wayland/GLES, GBM/DRM PRIME and X11/VDPAU; Debug/assert Wayland/OpenGL; ASan Wayland/OpenGL — all pass |
| Focused tests | New target selection 12/12; Slice 5A 32/32; Phase 3 67/67; policy 48/48; FFmpeg state 38/38; output integration 108/108; Phase 2 93/93; ResetPresentation 100/100; ownership 199/199; broader 368/368; windowing 47/47; lifecycle 64/64; Debug 11/11; ASan 11/11 |
| Runtime | Wayland playback/shutdown: exact `1/1/1` current tuple returned `LOGICAL_AUTHORITY_REVOKED`, validity `CURRENT` to `REVOKED`, cleanup `none`; repeated shutdown returned `NO_OBLIGATION`; `Application stopped` and clean teardown recorded |
| Evidence | `/home/dana/kodi-hdr-evidence/phase5-corrected-slice5b-policy-input-revocation-20260804/` |
| Report | `/home/dana/Desktop/Kodi-Phase-5-Corrected-Slice-5B-Policy-Input-Revocation.md` |

No resolved frame policy, semantic-candidate diagnostic, output-shadow state,
collector state, deferred target, native resource or physical cleanup is owned
or mutated by this operation. No central production fan-out or new authority
was added.

Phase 5 remains
`PARTIAL — CENTRAL FAN-OUT AND DEFERRED-TARGET INTERFACES REQUIRED`; approval is
not granted. Phase 6 remains unauthorized. The next permitted task is
**Corrected Slice 5D — output preparation collector target-local revocation**.

<!-- PHASE-5-CORRECTED-SLICE-5C-COMPLETION-2026-08-04 -->
## Corrected Phase 5 Slice 5C technical completion — output-shadow authorization

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 5 status | `PARTIAL — CENTRAL FAN-OUT AND DEFERRED-TARGET INTERFACES REQUIRED` |
| Formal Phase 5 approval | Not granted |
| Phase 6 authorization | Not granted |
| Validation date | 2026-08-04 |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| Source HEAD | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Validated pre-ledger candidate diff | `0706a704207a3245e447f95d5cbc361ad71346abdac631d588132d7df3b4aa2a` |
| Guide SHA-256 | `984857eb6952fc179d25d485047d7ddd7cfbcaf49f8ea270251faf1c79e61e2c` |
| Ledger SHA-256 before closure | `2fee42df546a0f84e0158968ffffdc2df06746608adf516a61758da9c02e993d` |
| Stable final-gate SHA-256 | `24815461e2466b644387f8a837be3b0e1d759e758c013e35da6132435542b808` |
| Final isolated-delta SHA-256 | `eafa5d63b59e11e39a584194bf309b700bddaf3645655e1c6e9657160a8b4041` |
| Evidence directory | `/home/dana/kodi-hdr-evidence/phase5-corrected-slice5c-output-shadow-revocation-20260804` |
| Final gate | `kodi-phase5c-final-gate-20260804-094954.txt` |
| Stable evidence manifest | `kodi-phase5c-evidence-manifest-stable-20260804-100207.sha256` |
| Final isolated delta | `kodi-phase5c-final-isolated-delta-20260804-094954.patch` |
| Completion report | `/home/dana/Desktop/Kodi-Phase-5-Corrected-Slice-5C-Output-Shadow-Revocation.md` |
| Next permitted action | Corrected Slice 5D — `OUTPUT_PREPARATION_COLLECTOR` target-local revocation |

### Scope completed

Corrected Slice 5C consolidates the output command mailbox and committed output
shadow into one target-local `OUTPUT_SHADOW_AUTHORIZATION` revocation operation.

The operation returns:

- `LOGICAL_AUTHORITY_REVOKED` for exact logical-authority revocation;
- `NO_OBLIGATION` when no exact authority exists or the request is stale;
- `FAILED` when validation or logical mutation cannot complete.

It does not report physical-cleanup outcomes.

### Verified properties

- Exact qualification generations preserve newer output authority.
- Empty and repeated requests remain idempotent.
- Generation exhaustion fails atomically.
- Preparation, draining and diagnostics occur outside the target-local mutation.
- Copied work is rejected after invalidation or supersession.
- The legacy `InvalidateOutputShadowLocked()` path is absent.
- No collector, deferred-target, activation or native-resource ownership work
  was added by Slice 5C.

### Validation

The final gate passed:

- the full configured Wayland/OpenGL build;
- the `kodi-test` build;
- the corrected physical-reconciliation test 50 times;
- all 203 RenderManager tests;
- authority, output-shadow and output-preparation model tests;
- video-colour pipeline tests;
- VideoPlayer tests;
- both critical 5C races repeated five times.

The source candidate remained unchanged and nothing was staged.

The original evidence manifest captured the gate log while `tee` was still
writing it. That manifest was preserved, and a stable post-completion manifest
was generated and verified against the completed log.

### Gate conclusion

Corrected Slice 5C is technically complete.

Phase 5 remains partial. Phase 5 approval is not granted. Phase 6 remains
unauthorized. The next permitted work is corrected Slice 5D only.

<!-- PHASE-5-CORRECTED-SLICE-5D-COMPLETION-2026-08-04 -->
## Corrected Phase 5 Slice 5D technical completion — output-preparation collector revocation

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 5 status | `PARTIAL — CENTRAL FAN-OUT AND DEFERRED-TARGET INTERFACES REQUIRED` |
| Formal Phase 5 approval | Not granted |
| Phase 6 authorization | Not granted |
| Validation date | 2026-08-04 |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| HEAD | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Validated pre-ledger candidate diff | `bbb2047139adece98d8d4388d8e9833a42a3ab0943073848a16b60cf491aa44b` |
| Cumulative three-file diff | `9668076823e1318504132f2d1f521d497547981224caef31d954c2d81e92353b` |
| True incremental Slice 5D delta | `c59c5ac998a30381a9d3d97c2aa7d14c6091165743943a1d1cf7725dc30a3233` |
| Guide SHA-256 | `984857eb6952fc179d25d485047d7ddd7cfbcaf49f8ea270251faf1c79e61e2c` |
| Ledger SHA-256 before closure | `c56ef24a5e3b398e8d1fb362dbab06cf04c348bd8b7b43dd2b6bb334275117d0` |
| Qualified final-gate report SHA-256 | `4b0b133f9765c3e230dd5be31469267e597275484d8f47541f5041d9f75172bc` |
| Qualified core-manifest SHA-256 | `f310d56eeb25759152787cda6928f80049b8dfb416a5249571dd5e8b19570ef9` |
| Evidence directory | `/home/dana/kodi-hdr-evidence/phase5-corrected-slice5d-qualified-final-20260804-234623` |
| Qualified final-gate report | `/home/dana/Desktop/Kodi-Phase-5D-Qualified-Final-Gate-20260804-234623.md` |
| True incremental delta | `/home/dana/Desktop/Kodi-Phase-5D-True-Incremental-Delta-20260804-234623.patch` |
| Qualified core manifest | `/home/dana/Desktop/Kodi-Phase-5D-Qualified-Core-Manifest-20260804-234623.sha256` |
| Next permitted action | Corrected Slice 5E — deferred target interfaces |

### Scope completed

Corrected Slice 5D establishes an independently revocable logical eligibility
lifetime for the production `CRenderManager` output-preparation collector. Exact
mapped revocation advances the collector qualification generation even when no
component record is currently retained, preventing work copied under the old
lifetime from repopulating the collector after revocation.

The target-local operation clears the four retained preparation-component
records and the accepted `m_outputAdapterPreparation` aggregate. Exact stale
generation requests preserve the newer lifetime. Collector-generation
exhaustion fails atomically without clearing records, replacing the accepted
aggregate or wrapping through zero.

All four typed component-publication APIs require the exact collector
qualification generation. A publication copied before revocation returns
`STALE` without collector or accepted-aggregate mutation. Publications
qualified to the new exact lifetime remain admissible. The former unqualified
public adapter-preparation bypass is removed.

The target-local operation returns only logical Slice 5A outcomes:

- `LOGICAL_AUTHORITY_REVOKED` for exact lifetime closure;
- `NO_OBLIGATION` for a stale expected lifetime;
- `FAILED` for malformed requests, zero identity or failure-atomic exhaustion.

It does not return `TARGET_UNAVAILABLE`, `CLEANUP_PENDING` or
`CLEANUP_COMPLETE`, and it owns no physical cleanup obligation.

### Validation

The qualified final gate passed:

- the Wayland/OpenGL `kodi-test` and `kodi-wayland` build;
- seven focused Slice 5D proofs;
- all output-preparation tests;
- all output-shadow tests;
- the authority target/result model;
- all RenderManager tests;
- the fixture-qualified `TestStacks` group;
- the complete fixture-qualified configured `kodi-test` suite;
- true incremental patch reconstruction;
- `git diff --check`;
- final source-candidate and staged-index preservation.

The earlier complete-suite invocation without `KODI_HOME` is retained as invalid
diagnostic evidence. Its empty `TestStacks` inputs and subsequent unsafe test
dereference are not counted as a Slice 5D or product failure.

### Preserved boundary

Slice 5D adds no production component-producer wiring, no central Slice 5F
event invocation, no PREPARING-resource owner, no surface or image-description
activation mailbox, no active native-output authority, no cleanup reporter and
no physical Wayland resource creation, attachment, destruction or completion
claim.

Phase 5 remains
`PARTIAL — CENTRAL FAN-OUT AND DEFERRED-TARGET INTERFACES REQUIRED`; approval is
not granted. Phase 6 remains unauthorized. The next permitted task is
**Corrected Slice 5E — deferred target interfaces**. Complete production event
wiring and transaction diagnostics remain Slice 5F.

<!-- PHASE-5-CORRECTED-SLICE-5E-COMPLETION-2026-08-05 -->
## Corrected Phase 5 Slice 5E technical completion — deferred target interfaces

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 5 status | `PARTIAL — CENTRAL FAN-OUT REQUIRED` |
| Formal Phase 5 approval | Not granted |
| Phase 6 authorization | Not granted |
| Validation date | 2026-08-05 AEST |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| HEAD | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Validated pre-ledger candidate diff | `228da8c1fcedbf90ed7b37abf882b886aeb8c6f14d51028efcc563bb9038fb43` |
| Validated non-ledger candidate diff | `624ff3cd98e8878dd3b004aec6015e693a9cc566f9efbb669786f8baf7a52775` |
| Guide SHA-256 | `984857eb6952fc179d25d485047d7ddd7cfbcaf49f8ea270251faf1c79e61e2c` |
| Ledger SHA-256 before closure | `c2c69e44045bdc505385b242010a38f2a8bdb2359b40e2ae291758095a58e071` |
| Authority header SHA-256 | `5bafa47faea95fe393c690820bdbd6502d1d899b91144b5562fea2e4c0ff4940` |
| Authority implementation SHA-256 | `f130f1f7289aa05bd3ae8ec331c756723c5aed5af7fd68d24e6d93ee9a9fa42b` |
| Authority tests SHA-256 | `88fab7d89e4ef588c2f74cf3561e63d73fb3828661321a0db15f3cd6a1affa40` |
| Release final-gate report | `/home/dana/Desktop/Kodi-Slice-5E-Per-Registration-Domain-Corrected-20260805-071151.txt` |
| Release final-gate report SHA-256 | `37678102dada23343fbb0371742169823cf640704aa8cefb197d44a9d87a3564` |
| ASan/TSan gate report | `/home/dana/Desktop/Kodi-Slice-5E-ASAN-TSAN-Gate-20260805-073335.txt` |
| ASan/TSan gate report SHA-256 | `da15744a4a63777e588c20f22d4ae3189bacee5b96c110d06d1e13743e1daf0c` |
| Next permitted action | Corrected Slice 5F — central production event fan-out, aggregation and diagnostics |

### Scope completed

Corrected Slice 5E adds one reusable typed deferred-target interface and
registration mechanism for the five deferred target categories:

- `PREPARING_RESOURCE_OWNER`;
- `SURFACE_ACTIVATION_MAILBOX`;
- `IMAGE_DESCRIPTION_ACTIVATION_MAILBOX`;
- `ACTIVE_OUTPUT_RESOURCE_AUTHORITY`;
- `CLEANUP_OBLIGATION_REPORTER`.

The registry distinguishes interface availability from current binding and
distinguishes test-only bindings from production bindings. An available but
unbound deferred interface reports `TARGET_UNAVAILABLE`; it does not silently
report `NO_OBLIGATION`, logical revocation or cleanup completion. Test-only
fakes remain invocation bindings but cannot satisfy a production-binding gate.

Registration is exact and target-local. Each successful registration receives
a nonzero generation and a fresh opaque registration domain. Cross-registry,
wrong-target and prior-registration tokens cannot unregister the current owner.
A wrong generation within the current registration domain remains explicitly
`STALE_REGISTRATION`. Generation exhaustion fails without wrapping through
zero.

The registry captures a lifetime-safe shared owner under its private mutex and
releases that mutex before invoking the target adapter. Requests and results
cross the boundary as copied values. Concurrent exact unregistration cannot
destroy an owner already captured by an in-flight invocation, and no callback
executes under the registry lock.

The surface-activation mailbox and image-description-activation mailbox remain
separate identities, registry entries and bindings. Logical authority
revocation remains distinct from physical cleanup. Pending and complete cleanup
results retain the existing exact copied, generation-qualified cleanup
obligation contract; malformed, contradictory or fabricated adapter results
fail closed.

### Validation

The final qualified validation passed:

- the Release Wayland/OpenGL `kodi-test` and `kodi-wayland` build;
- 45/45 focused authority and deferred-target tests;
- 210/210 RenderManager regression tests;
- 4,109/4,109 configured Release tests from 329 suites;
- 291/291 focused ASan tests from 30 suites;
- 291/291 focused TSan tests from 30 suites;
- stale prior-registration token forgery rejection;
- current-domain stale-generation classification;
- cross-registry and wrong-target token rejection;
- independent activation-mailbox binding;
- callback-outside-lock behavior;
- in-flight owner lifetime across concurrent unregistration;
- exact source, guide, ledger-entry and report hashes;
- zero staged paths and `git diff --check`;
- final candidate, untracked-manifest and source preservation.

### Preserved boundary

Slice 5E adds no production `CRenderManager` registry ownership, no central
event fan-out, no production PREPARING-resource owner, no real surface or
image-description activation mailbox, no active-output replacement or
restoration authority and no physical Wayland resource creation, attachment,
destruction or completion claim.

It does not implement Slice 5F transaction orchestration, final target
iteration, production registration lifecycle, unlocked aggregate diagnostics
or event-path runtime wiring.

### Gate conclusion

Corrected Slice 5E is technically complete.

Phase 5 remains partial. Phase 5 approval is not granted. Phase 6 remains
unauthorized. The only next permitted work is **Corrected Slice 5F — central
production event fan-out, aggregation and diagnostics**.

<!-- PHASE-5-CORRECTED-SLICE-5F-COMPLETION-2026-08-05 -->
## Corrected Phase 5 Slice 5F technical completion — central production event fan-out, aggregation and diagnostics

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 5 status | `VERIFIED_COMPLETE` |
| Formal Phase 5 approval | `APPROVED_PHASE_5` |
| Phase 6 authorization | Granted for Phase 6 implementation and evidence only; Phase 6 is not approved |
| Validation date | 2026-08-05 AEST |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| HEAD | `2f0e20ca6d7ea9fce94a933545eb50ce8f463fca` |
| Validated pre-ledger candidate diff | `10a66c597891b2aa7d82699ab57eeb15c0d8b00f44d8657ea882450b070b9f84` |
| Validated non-ledger candidate diff | `8f72cf3156246d86cc155271cabda4e45fe8164b94ab11b168b2dfc83032e708` |
| Guide SHA-256 | `984857eb6952fc179d25d485047d7ddd7cfbcaf49f8ea270251faf1c79e61e2c` |
| Ledger SHA-256 before closure | `a0330f42dd620e422b3066a2e6e260a7b089ec4b1cfddea3ee9bf3f9e0264c6e` |
| `RenderManager.h` SHA-256 | `b71037c479c7e3d2732017625623aef247a6c7c2bd30824df855af0fd949d382` |
| `RenderManager.cpp` SHA-256 | `e7ebf2203b9a429716597627a7909106af599585931eb980ed1422473fa3e02a` |
| `TestRenderManagerFlush.cpp` SHA-256 | `c868ac04ee8680b120d325a89ce972fa27ea5eff451e908003a85e15e586562f` |
| Release final-gate artifact identity | `/home/dana/Desktop/Kodi-Slice-5F-Core-Fanout-CollectorFix-20260805-082951.txt`; SHA-256 `aae7da9742d6112279b90182e1725216cc91908253568e721c1ecf9b6d5973e4`; independently reviewed before its later local Desktop absence was detected |
| ASan/TSan gate artifact identity | `/home/dana/Desktop/Kodi-Slice-5F-ASAN-TSAN-Gate-20260805-083539.txt`; SHA-256 `11a75991dd72703b2ec244c37061394dececf1f8de1bc970d9688d81edd5928f`; independently reviewed |
| True-target relink report | `/home/dana/Desktop/Kodi-Slice-5F-True-Target-Relink-20260805-085613.txt`; SHA-256 `e372635a95d2a7ab1a4fdb54fffe290cff2969a64e9d26695f7fd17b45a0ac12` |
| Qualified runtime executable | `/home/dana/kodi-wayland-hdr-build/kodi-wayland`; SHA-256 `0e40c6be2c497832138011f6ca312e696e88eee17531f1c8fab3647cd6b1e6ab` |
| Runtime diagnostic report | `/home/dana/Desktop/Kodi-Slice-5F-Runtime-Diagnostics-Relinked-20260805-085904.txt`; SHA-256 `9fef6aec659b54df893ccfc4ce780f8134ce9dd0afdc1c9f5d5be75012ba247d` |
| Runtime Kodi log | `/home/dana/Desktop/Kodi-Slice-5F-Runtime-kodi-Relinked-20260805-085904.log`; SHA-256 `73d5e041a05d5c83341ea8052e734977c46c7d612d484ff620c008714f6b7823` |
| Runtime stdout | `/home/dana/Desktop/Kodi-Slice-5F-Runtime-stdout-Relinked-20260805-085904.txt`; SHA-256 `ea6e1b36b9536474811936a9fb4df48eba2e9c756a40942e0c708212d7a01cdb` |
| Ledger inspection report | `/home/dana/Desktop/Kodi-Slice-5F-Ledger-Inspection-20260805-090536.txt`; SHA-256 `ded0553c916b7f720a1a6f39ebcd0da90aa70f1350cb554f33385da5e5b349ad` |
| Next permitted action | Phase 6 generation-owned Wayland resource implementation and evidence only |

### Scope completed

Corrected Slice 5F makes `CRenderManager` the production owner of the deferred-target
registry and supplies exact registration and unregistration entry points for future
Phase 6-8 owners without constructing those owners early.

One central production revocation transaction now:

- obtains the applicable targets from the existing typed event rules in their exact
  order;
- consolidates the current admission/submission, current-presentation,
  policy-input-snapshot, output-shadow and output-preparation-collector results;
- invokes every applicable deferred target through copied requests and results after
  manager ownership locks are released;
- preserves later target invocation when one deferred adapter fails;
- validates exact target/result mapping and summarizes logical revocation, unavailable
  deferred targets, failed targets and generation-qualified physical cleanup;
- emits target-by-target `VIDEOAUTHORITY-TARGET` and transaction-level
  `VIDEOAUTHORITY-AGGREGATE` diagnostics.

Admission/submission and current presentation use typed results without introducing a
global generation. Logical authority revocation remains distinct from renderer-owned
physical completion. A retiring frame can therefore report `CLEANUP_PENDING` with its
exact owner and generation without being falsely reported free or complete.

All eleven production authority-event paths use the central transaction path. The
collector-originated `OUTPUT_ADAPTER_CHANGE` transition is the only bounded exception
to collector generation closure: it reports `NO_OBLIGATION` for the collector that
created the newly accepted preparation, preserving that exact source lifetime.
Every other mapped event continues to perform normal exact collector revocation.
Promotion remains failure-atomic if transaction construction fails.

Unbound future targets report `TARGET_UNAVAILABLE`. They do not masquerade as
`NO_OBLIGATION`, logical revocation or cleanup completion.

### Validation

The qualified Release validation passed:

- 53/53 focused Slice 5F and authority tests;
- 251/251 RenderManager, scheduler and DVDClock regression tests;
- 4,117/4,117 configured Release tests from 330 suites;
- explicit Release `kodi-wayland` creation after discovery that the actual CMake
  linker target is `kodi`.

The sanitizer gate passed:

- ASan 296/296;
- TSan 296/296;
- successful ASan and TSan `kodi-test` and `kodi-wayland` builds.

The stale runtime executable was independently detected because it lacked the new
diagnostic strings. The true `kodi` linker target recreated `kodi-wayland` with a new
exact SHA-256, both Slice 5F diagnostic formats present and the removed legacy format
absent.

The relinked runtime gate completed with exit status zero and recorded:

- 22,112 authority-diagnostic lines;
- 15,492 target-result lines;
- 2,213 aggregate transactions;
- 4,407 target-local diagnostic lines;
- observed `PRESENTATION_RESET`, `RENDERER_RECONFIGURE`,
  `SURFACE_REPLACEMENT`, `NEWER_OUTPUT_AUTHORIZATION` and `SHUTDOWN` events;
- `VALID` mapping, `mappingValid=true`, `logicalComplete=true` and zero failed
  targets for every observed aggregate;
- a shutdown transaction with two exact retiring-frame cleanup obligations followed
  by a later shutdown transaction with zero remaining presentation cleanup.

`OUTPUT_ADAPTER_CHANGE` was not observed in the manual runtime run. Its exact
collector-source `NO_OBLIGATION` behavior remains covered by the qualified Release,
ASan and TSan tests and is not claimed as runtime-observed.

The operator observed correct playback, seek recovery, stop, second playback and
normal exit. The earlier transient KDE taskbar ghosting did not recur with the
relinked executable; no separate compositor-fix claim is made.

### Preserved boundary

Slice 5F creates no Phase 6 generation-owned Wayland resource, production preparation
factory, surface token or owner executor. It creates no real Phase 7 surface or
image-description activation mailbox and no Phase 8 active-output replacement,
rollback or restoration authority.

Deferred targets remain explicitly unavailable until their owning phases bind real
production implementations. Slice 5F makes no physical Wayland resource creation,
attachment, activation, destruction or cleanup-completion claim for those future
owners.

No source file, guide, build configuration, staged path, commit, remote or repository
history is changed by this ledger-only closure.

### Gate conclusion

Corrected Slice 5F is technically complete.

Phase 5 is `VERIFIED_COMPLETE` and formally approved as `APPROVED_PHASE_5`.
Phase 6 is now authorized for generation-owned Wayland resource implementation and
evidence collection only. Phase 6 is not approved, and Phase 7 remains unauthorized.

<!-- PHASE-6-SLICE-6A-COMPLETION-2026-08-05 -->
## Phase 6 Slice 6A technical completion — admission-aware preparation ownership

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 6 status | `IN_PROGRESS` |
| Formal Phase 6 approval | Not granted |
| Phase 7 authorization | Not granted |
| Validation date | 2026-08-05 AEST |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| HEAD | `9df98f94a76804f8ed4aac60d6e7c20cdcf86b2b` |
| Validated pre-ledger candidate diff | `a18967bf7dec743ec6cf4b6cc05ff354713a9c89a02ac6bfe7ffd43ea3ef2804` |
| Guide SHA-256 | `984857eb6952fc179d25d485047d7ddd7cfbcaf49f8ea270251faf1c79e61e2c` |
| Ledger SHA-256 before closure | `6504b2d58b2c07c5e71791a4a1e8f5d054982266fceace61d2d96c7fd2e129c8` |
| Preparation header SHA-256 | `8b3ed9ef0d442d8a9eb35c1942b4e1a2270dafe6001c2cf92154f56df03c50cc` |
| Preparation implementation SHA-256 | `e9ef75a0194e4f3565edb422d6f3574ce760a19ba31663ad80cd992cfd7f8805` |
| Preparation tests SHA-256 | `997198fc941ecec84fad1b35f2fd24ca00c19a9eb71a449dacc49d2011aa2c40` |
| Release implementation gate | `/home/dana/Desktop/Kodi-Phase-6A-Admission-Aware-Preparation-20260805-101033.txt` — SHA-256 `61bf89fcd2acf44e18da1484c496d91b1312992f7f60272dd96a8368ca973b42`; 47/47 focused tests and 47/47 broader Wayland preparation regressions pass |
| Independent sanitizer gate | `/home/dana/Desktop/Kodi-Phase-6A-Independent-Review-ASAN-TSAN-20260805-101310.txt` — SHA-256 `dc442a12a5f18bd9b3ffd328d3284f6a918b68dfdad96c3b6204f3b8111029b6`; Release 47/47, ASan 47/47 and TSan 47/47 pass with no sanitizer diagnostics |
| Next permitted action | Phase 6 Slice 6B exact-source reinspection and bounded real Wayland preparation backend plus existing owner-executor adapter implementation; no production target binding, activation work or Phase 6 approval is implied |

### Scope completed

Slice 6A makes the image-description preparation ownership model admission-aware
before a real Wayland protocol resource is bound. Owner-thread work now has typed
`ACCEPTED`, `ADMISSION_CLOSED`, `OWNER_UNAVAILABLE` and `INVALID_TASK` outcomes,
and every accepted task carries both execution and mandatory reconciliation
work.

Initial callback arming is submitted through the owner executor. A rejected
initial submission does not commit `preparedResourceGeneration`. Physical
retirement distinguishes submission rejection, queued cleanup, execution
failure and exact completion. Rejected or failed cleanup remains visible and
retryable; it cannot be misreported as physical completion.

The existing terminal-failure and retirement race remains idempotent. Exact
resource generation, logical preparation state and the independent physical
completion record remain separate. Late callbacks may reconcile cleanup but
cannot restore logical authority.

### Verified tests and review

The Release implementation gate builds `kodi-test` and passes 47/47 focused
preparation, handoff and owner-executor tests plus the same 47/47 broader
Wayland preparation regression set.

The independent gate reviews the exact three-file diff and passes the focused
47/47 set under Release, ASan and TSan. No AddressSanitizer,
ThreadSanitizer, LeakSanitizer or undefined-behaviour diagnostic is reported.

### Preserved boundary

Slice 6A creates no real Wayland image-description object or production backend.
It does not integrate `CColorManager`, add a surface-lifetime token, adapt the
production `CWaylandOwnerTaskExecutor`, retain a production preparation owner,
register `PREPARING_RESOURCE_OWNER`, attach or activate a surface/image
description, remove the compatibility blocking `SetHDR` path, or perform
runtime validation.

It adds no Phase 7 surface or image-description activation mailbox and no Phase
8 active-output/restoration authority. Phase 7 remains unauthorized.

### Gate conclusion

Phase 6 Slice 6A is technically complete.

Phase 6 overall remains `IN_PROGRESS`; approval is not granted. The next
permitted work is Phase 6 Slice 6B exact-source reinspection and bounded real
Wayland preparation backend plus existing owner-executor adapter implementation
only. Production owner registration, activation and later-phase work remain
outside this closure.

<!-- PHASE-6-SLICE-6B-COMPLETION-2026-08-06 -->
## Phase 6 Slice 6B technical completion — real preparation backend and owner adapter

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 6 status | `IN_PROGRESS` |
| Formal Phase 6 approval | Not granted |
| Phase 7 authorization | Not granted |
| Validation date | 2026-08-06 AEST |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| HEAD | `9df98f94a76804f8ed4aac60d6e7c20cdcf86b2b` |
| Validated tracked pre-ledger candidate diff | `85fac7beed8ca5e5b39d94e07ba133944d749c81cf8bdad78b8ee7bca405e950` |
| Validated complete candidate manifest | `04e4acd6ee3b1cd3109a6ee348b09cf8e27a30355009ac8f09ebc01e5f5a5f03` |
| Guide SHA-256 | `984857eb6952fc179d25d485047d7ddd7cfbcaf49f8ea270251faf1c79e61e2c` |
| Ledger SHA-256 before closure | `6a831800ad275f84476d4ba3d896865b6a8e672765a526430d2377a02523d874` |
| Admission-aware preparation header SHA-256 | `8b3ed9ef0d442d8a9eb35c1942b4e1a2270dafe6001c2cf92154f56df03c50cc` |
| Admission-aware preparation implementation SHA-256 | `e9ef75a0194e4f3565edb422d6f3574ce760a19ba31663ad80cd992cfd7f8805` |
| Admission-aware preparation tests SHA-256 | `997198fc941ecec84fad1b35f2fd24ca00c19a9eb71a449dacc49d2011aa2c40` |
| Wayland production CMake SHA-256 | `76b5c9e662f2da74ca763341fe5a74ef0c38cc1abe9b29e8badb0032c5f47123` |
| Test CMake SHA-256 | `56cee2e7fa8f208ffb59060e5cc9ae45d8150ae6898eb5ed1a57ea63ee50479f` |
| Real backend header SHA-256 | `2edf4d0a860a85fede4c707f8219fecf2aa5627d0e9646471fcf128962192bc8` |
| Real backend implementation SHA-256 | `feacda0243956b05165006d7cdad3dbbe474d3e9a7ed51dc62636123a28f8f3e` |
| Real backend tests SHA-256 | `7c25fcf400f4edb84dd1ea22f9b10a6e039d278fd7e460088ebe760b7976f0e8` |
| Release implementation gate | `/home/dana/Desktop/Kodi-Phase-6B-Real-Preparation-Backend-20260806-052925.txt` — SHA-256 `2522dd0a46225097060de3b28d06dc46c2759d2a8429f1393696ff36f3b9aedb`; production/test compilation and both 54/54 Release test gates pass |
| Independent source/protocol/sanitizer gate | `/home/dana/Desktop/Kodi-Phase-6B-Independent-Review-ASAN-TSAN-20260806-054001.txt` — SHA-256 `e41281cd3f71ed95824e53e9d74b26725507e061bb4704aca17364abe0ed029e`; full Release `kodi-wayland` link SHA-256 `11b393d9890ac17829ab4cecf5dcbb46f697c0d0493c1e00a38dcb8a95b2f842`; Release test SHA-256 `4617e919aff4e2853d0b4b74fbd1d224250f6b642359a7027ad37bdef4039b6d`, ASan test SHA-256 `3305a376927cf07d21e33dca468176b9002d2133eed823196b35cf72f867e790`, TSan test SHA-256 `f28c96a205e4ecb97640297b1bc92215aab2fafc2ce383fa82240297bfc78b4f`; Release, ASan and TSan each pass 54/54 with no sanitizer diagnostics |
| Ledger-closure preflight | `/home/dana/Desktop/Kodi-Phase-6B-Ledger-Closure-Preflight-20260806-054423.txt` — SHA-256 `ee6945a7f94cb162f005cbe693552e2f7af90270f240f9eb457aefea4b0c04ac`; complete candidate and closure boundary qualified without mutation |
| Next permitted action | Phase 6 Slice 6C exact-source reinspection for production preparation ownership, nonzero surface-lifetime qualification, `PREPARING_RESOURCE_OWNER` binding and retirement-before-owner-admission-close teardown only; surface attachment, activation, Phase 7 work and Phase 6 approval remain unauthorized |

### Scope completed

Slice 6B adds a stateless production adapter from
`IWaylandImageDescriptionOwnerExecutor` to the existing
`CWinEventsWayland::EnqueueOwnerTask` admission, execution and reconciliation
path. It does not add another queue or event-owner thread.

The real preparation backend builds supported SDR/BT.709, PQ/BT.2020 and
HLG/BT.2020 parametric descriptions, translates mastering-display primaries,
mastering luminance, MaxCLL and MaxFALL, and verifies the compositor-advertised
feature, intent, transfer and primaries capabilities before protocol creation.

The exact `wayland::image_description_v1_t` proxy is retained by the
generation-qualified physical lifetime. Creation, callback installation and
destruction occur through accepted owner-thread tasks. `ready` publishes only
to the exact preparation callback; `failed` records a cleanup-required failure.
A failed callback or creation exception cannot be reported as physical
completion while the retained protocol proxy remains owned.

### Verified tests and review

The Release implementation gate compiles the production backend and test source
and passes 54/54 focused tests plus the same 54/54 broader Wayland
image-description and owner-task regression set.

The independent gate reviews the exact source, CMake integration and generated
Wayland protocol contract, links the complete Release `kodi-wayland`
executable, and passes the 54-test set under Release, ASan and TSan. No
AddressSanitizer, ThreadSanitizer, LeakSanitizer or undefined-behaviour
diagnostic is reported.

### Preserved boundary

Slice 6B does not instantiate the backend or factory in `CColorManager`, retain
a production preparation owner, publish or validate a nonzero surface-lifetime
token, register `PREPARING_RESOURCE_OWNER`, attach an image description to a
surface, activate a prepared resource, or alter the blocking compatibility
`SetHDR` path.

It does not correct teardown ordering. Retirement-before-owner-admission-close
remains a Slice 6C requirement. It adds no Phase 7 surface/image activation
mailbox and no Phase 8 active-output or restoration authority. Phase 7 remains
unauthorized.

### Gate conclusion

Phase 6 Slice 6B is technically complete.

Phase 6 overall remains `IN_PROGRESS`; approval is not granted. The next
permitted work is a separate Slice 6C exact-source reinspection for production
preparation ownership, nonzero surface-lifetime qualification,
`PREPARING_RESOURCE_OWNER` binding and retirement-before-owner-admission-close
teardown only. Surface attachment, activation and later-phase work remain
outside this closure.

<!-- PHASE-6-SLICE-6C1-COMPLETION-2026-08-06 -->
## Phase 6 Slice 6C-1 technical completion — production preparation ownership, authority binding and pre-close cleanup

| Field | Record |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 6 status | `IN_PROGRESS` |
| Formal Phase 6 approval | Not granted |
| Phase 7 authorization | Not granted |
| Validation date | 2026-08-06 AEST |
| Repository | `/home/dana/kodi-wayland-hdr` |
| Branch | `kodi-hdr06-o01-submission-ownership` |
| HEAD | `9df98f94a76804f8ed4aac60d6e7c20cdcf86b2b` |
| Validated tracked pre-ledger candidate diff | `3dcdbff77a865e0c8cf1a1ac00ca3493ca2d082142ecda70ace5e0f80cb052ac` |
| Validated complete pre-ledger candidate manifest | `64553de1d510d8209af166f3b7522e4313bfbee384e8eda397a3e1a2cc04317c` |
| Guide SHA-256 | `984857eb6952fc179d25d485047d7ddd7cfbcaf49f8ea270251faf1c79e61e2c` |
| Ledger SHA-256 before closure | `6d4397902fb42bdef78cae993b0770b1b20cb64e1960d0ad9f4501b1a39bbde6` |
| VideoPlayer bridge SHA-256 | `61a277a7d6acb0c6328c31e5210bf3b80ab5ea257fe303b9669ce3b1d630018f` |
| Generic WinSystem bridge SHA-256 | `d35286ba07600348eaf2ad511eea877417193b5bbcc7ca1f9748fac96d12fde7` |
| Wayland WinSystem header SHA-256 | `9192e14f6894dafa2d61fde365e4bc63379688bcfc1667db1f9c10b8218abbac` |
| Wayland WinSystem implementation SHA-256 | `83a52d7292222cdc23d01f2ae1b861d466d3a9ace0ac7be5601118ab3ead0d18` |
| ColorManager header SHA-256 | `a31f841abfe50bd78f100773d2aeb6d3722ce339975873a01c225fe1ea5d61d7` |
| ColorManager implementation SHA-256 | `005c429485038363db39d256454e6dd28ff072eb6349ff1d4fe1e19d0364ccb0` |
| Production owner header SHA-256 | `48e4948c259777115cb9b16654e096fac77de9e34128762a762ff47808af175d` |
| Production owner implementation SHA-256 | `dffcb1879f11a87bdc4342013a03a4bf61d12fb699fd691eeeeba104edba53dc` |
| Production owner tests SHA-256 | `7bbbc5d2647be8f8950074f01cffe1143002738df25b0be24aed35a84bd9073b` |
| Wayland production CMake SHA-256 | `6c0f2404b14c49c205037842e49aca65353359f108dfa7dc96218e38483da81f` |
| Test CMake SHA-256 | `6237c6dd18613142588136630f2a18f9184f2dae86fadb43db708828ed9c2ca2` |
| Initial implementation gate | `/home/dana/Desktop/Kodi-Phase-6C1-Ownership-Binding-Teardown-20260806-063654.txt` — SHA-256 `99e8483a75e6f82c8d7e7ddff855eb21651fe581cb6df65febe8e20093b3ddf6`; initial production ownership/binding/teardown implementation compiled and passed its selected 48/48 Release tests |
| Corrective Release gate | `/home/dana/Desktop/Kodi-Phase-6C1-Ownership-Binding-Teardown-Correction-20260806-065006.txt` — SHA-256 `933a0b5128e7959b70df4a9c45e2cb94fc0e9bf25889e89d369a9e15e930981a`; corrected surface reopening, retained retryable binding cleanup and unique owner identity; full Release `kodi-wayland` SHA-256 `c3e30de43226670db1a33a8ed1b6f71e9fcd67b92ff845b89feb2c4d6be53f9a`; complete focused set passed 71/71 |
| Independent source/sanitizer gate | `/home/dana/Desktop/Kodi-Phase-6C1-Independent-Review-ASAN-TSAN-20260806-070132.txt` — SHA-256 `a07d54e37f1a7cfdd34710206f613ff50f38b0b13c3acc45abb977d93b6f3dc7`; independent source/boundary review passed; Release test SHA-256 `7bbb8b7d6978179ed105faf83515d519fc892428fcf93057f4840fed87e681fb`, ASan test SHA-256 `d610c681b4e88ce5ccdcb32b4425d57b2fc46d82d841dd60c7cfb4cae1bb08a7`, TSan test SHA-256 `7f71d2fc5f2c68ad6a5570f05ccfc798ec44a69c0912a8edd9b0f5c1d5263003`; Release, ASan and TSan each passed 71/71 with no sanitizer diagnostics |
| Ledger-closure preflight | `/home/dana/Desktop/Kodi-Phase-6C1-Ledger-Closure-Preflight-20260806-071232.txt` — SHA-256 `3be6ec9e7d22c3f3961e5c4f0101200d5f72dbbf3bf602dbe246e0e8d6886c3e`; exact candidate, evidence set and closure boundary qualified without mutation |
| Next permitted action | Phase 6 Slice 6C-2 exact-source reinspection and bounded implementation of the immutable Wayland image-description preparation command plus READY/FAILED collector handoff only; surface attachment, activation, Phase 7 work and Phase 6 approval remain unauthorized |

### Scope completed

Slice 6C-1 instantiates the real Wayland image-description preparation runtime in
`CColorManager` and binds its production `PREPARING_RESOURCE_OWNER` target through
the existing `CVideoPlayer` to `CRenderManager` registration lifetime. The
windowing layer does not depend on RenderManager internals, and explicit
unregistration occurs before the bridge lifetime ends.

The Wayland preparation owner allocates a monotonically nonzero owner-local
surface-lifetime token and keeps binding, surface, revocation, transition,
renderer, display, settings and collector qualifications independent. Default
production owner identities are nonzero and unique.

Binding replacement or removal requests retirement without detaching unresolved
physical cleanup. Rejected owner admission and incomplete destruction remain
visible and retryable; neither is misreported as completion. Owner admission can
reopen for a newer surface lifetime only after the previous lifetime has exact
physical-completion proof.

`DestroyWindow()` now dispatches the central surface-replacement revocation,
retires the retained preparation and proves physical completion before clearing
the color-management surface and before `CWinEventsWayland::SetDisplay(nullptr)`
closes owner-task admission. Failure to prove cleanup is surfaced instead of
silently closing admission over a live preparation.

### Verified tests and review

The corrected Release gate links the complete `kodi-wayland` executable and runs
all seven intended owner, protocol-backend, handoff, owner-executor,
WinEvents-owner-task and RenderManager-authority suites. The focused set passes
71/71.

The independent gate reviews the exact source and phase boundary, links the full
Release executable, and passes the same 71-test set under Release, AddressSanitizer
and ThreadSanitizer. No AddressSanitizer, ThreadSanitizer, LeakSanitizer or
undefined-behaviour diagnostic is reported.

### Preserved boundary

Slice 6C-1 does not create or submit the immutable production preparation command
that starts a Wayland image-description preparation, and it does not connect
READY/FAILED callbacks to the RenderManager collector. Those remain Slice 6C-2.

It does not attach an image description to a surface, activate a prepared
resource, add a surface/image-description activation mailbox, register
`ACTIVE_OUTPUT_RESOURCE_OWNER`, add last-known-good restoration authority, or
replace the blocking compatibility `SetHDR` path. It performs no playback runtime
validation and grants no Phase 7 authorization.

### Gate conclusion

Phase 6 Slice 6C-1 is technically complete.

Phase 6 overall remains `IN_PROGRESS`; approval is not granted. Phase 7 remains
unauthorized. The next permitted work is the separately inspected and bounded
Slice 6C-2 preparation-command and READY/FAILED collector-handoff implementation
only.

<!-- PHASE-6-SLICE-6C2-COMPLETION-2026-08-06 -->

## Phase 6 Slice 6C-2 technical completion — immutable preparation command and READY/FAILED collector handoff

| Field | Status |
|---|---|
| Technical status | `VERIFIED_COMPLETE` |
| Formal Phase 6 status | `IN_PROGRESS` |
| Formal Phase 6 approval | Not granted |
| Phase 7 authorization | Not granted |
| Candidate HEAD | `9df98f94a76804f8ed4aac60d6e7c20cdcf86b2b` |
| Pre-closure tracked candidate SHA-256 | `c186d8ac684e36e44bb70d060702ba36eebea88914c1ddb2bf5373d9ec806656` |
| Pre-closure complete Slice 6C-2 manifest SHA-256 | `30a988969409d5ced9feaf5f1baa327038d7015ca6e25bd715e1399b02bd766e` |
| Pre-closure non-ledger candidate SHA-256 | `24a44e02d7c86498905c3ba0bb88528f61ef72cde1010ead6d18c7cc053f9edc` |
| Release `kodi-wayland` SHA-256 | `39b61a1ff6d7e307e940d15bc498ff7c23452f04365aa288bffab002ac34f13a` |
| Release `kodi-test` SHA-256 | `67174d18583a93428d1874aa2b61ab39ebc37b3c35efa0638285f99260ff8e0d` |
| ASAN `kodi-test` SHA-256 | `f6cf4f53017ae18118a95cb2c9b7a716bae16dd6fd7d3b7d3a4b5486eda8f513` |
| TSAN `kodi-test` SHA-256 | `bcfba552d869662849c64f2813c9c8c671d532ce1757511bfdf97be653103ce8` |

### Verified scope

- Added a separate immutable pre-result image-description preparation command. It carries exact current output authorization, desired output colour state, image-description contract, output-transition generation, collector qualification generation, renderer execution-context generation and an independent request generation.
- RenderManager snapshots and validates command prerequisites under `m_presentlock`, submits the immutable command to the platform outside that lock, and retains exact command identity for later result qualification.
- Added the production Wayland preparation platform. It captures current binding generation, surface-lifetime token and owner revocation generation at admission; validates through `PREPARING_RESOURCE_OWNER`; creates and retains the exact physical image-description preparation; and preserves owner-thread destruction and retryable cleanup obligations.
- READY and FAILED protocol outcomes are converted to copied handoff events. The event-loop drain forwards them through the generic committer bridge without transferring physical cleanup ownership.
- RenderManager performs final authorization, request, transition, collector and execution-context revalidation and the collector mutation atomically under the same `m_presentlock`.
- A current READY event publishes the exact resource-qualified image-description result and permits exact output-adapter preparation promotion. A current FAILED event publishes unsupported status without inventing resource authority.
- Revoked, stale, superseded or duplicate callbacks cannot repopulate the collector or restore obsolete presentation authority.
- Production lifetime wiring is present through `CVideoPlayer`, `CWinSystem`, `CWinSystemWayland` and `CColorManager`, including bounded Wayland event-loop draining.
- Exact regressions cover immutable command propagation, duplicate suppression, READY publication, FAILED publication, supersession retirement, central stale rejection, revocation immediately before READY commit and atomic collector promotion.

### Verification evidence

- Full Release `kodi-wayland` production link: PASS.
- Focused Release gate: 80/80 tests PASS.
- Independent exact-source and Phase 7 boundary review: PASS.
- Independent Release gate: 80/80 tests PASS.
- Independent ASAN gate: 80/80 tests PASS with no sanitizer diagnostics.
- Independent TSAN gate: 80/80 tests PASS with no sanitizer diagnostics.
- `git diff --check`: PASS.
- HEAD, source, CMake, guide, index, protected untracked files and source untracked files remained preserved throughout the independent gate.
- No staging, commit, push, checkout, reset, clean, amend, rebase, merge or history rewrite was performed.

### Explicit boundary

This closure does **not** implement or authorize image-description attachment to a surface, surface activation, an activation mailbox, `ACTIVE_OUTPUT_RESOURCE_OWNER`, last-known-good restoration, failure-atomic active-output restoration, blocking `SetHDR` replacement, Phase 7 or Phase 8 work.

Physical resource lifetime remains owned by the preparation owner. Copied READY/FAILED events provide result evidence only and do not own or complete physical cleanup.

Phase 6 remains `IN_PROGRESS / NOT APPROVED`. Phase 7 remains unauthorized.

### Next permitted task

No Phase 7 implementation is authorized by this ledger entry. The next action is an exact-source reinspection and explicit authorization decision for the next bounded Phase 6 slice, while preserving the attachment/activation/restoration boundary.
