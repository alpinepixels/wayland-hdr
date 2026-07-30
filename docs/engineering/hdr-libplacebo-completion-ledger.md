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
| Phase covered | Completion guide Phase 0 only |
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
| 1 Fresh ownership baseline | Phase 0 complete | `NO_EVIDENCE` | Existing build trees and historical logs only | Complete required build, sanitizer, unit and runtime matrix tied to one exact hash | Not granted | Phase 1 baseline evidence collection only |
| 2 Explicit policy transport | Phase 1 green | `PARTIAL` | Production code and tests represented by commits `7e5dadaa` through `fc8f37f4` | Phase 1 entry; all-renderer builds and runtime transport traces | Not granted | Validate only after Phase 1 |
| 3 Metadata semantic separation | Phase 2 complete | `PARTIAL` | Production structures/tests in `bd454069` and related commits | Phase 2 approval, affected build matrix, representative runtime traces | Not granted | None |
| 4 Output-control model port | Phases 2-3 complete | `PARTIAL` | Coordinator/shadow models and production shadow owner | Production `VideoOutputPreparationCollector` owner and producer; authoritative adapter-preparation path | Not granted | Architecture review after Phases 1-3 |
| 5 Central revocation fan-out | Phase 4 model available | `CONTRADICTED` | Typed event/scope model and frame/shadow invalidation | Fan-out to policy, contract, PREPARING, collector, activation mailboxes, active resources and cleanup | Not granted | Correct only after Phase 4 owner boundary |
| 6 Generation-owned Wayland resources | Phase 5 complete | `MODEL_ONLY` | Independent generation contract, generic lifetime model and fake handoff tests | Real backend, production factory/owner, surface token, owner executor, authority/collector commit, runtime | Not granted | No Slice 4 implementation until Phase 5 is genuinely complete |
| 7 Activation mailboxes | Phase 6 complete | `MODEL_ONLY` | Coordinator activation concepts only | Production surface/image mailboxes and receiver revalidation | Not granted | None |
| 8 Failure-atomic transitions | Phase 7 complete | `MODEL_ONLY` | Pure coordinator active/restoration concepts | Production activation and last-known-good ownership | Not granted | None |
| 9 Liveness monitoring | Exact lifecycles in place | `NOT_STARTED` | None | Entire phase | Not granted | None |
| 10 GUI contract authority | Phase 8 complete | `NOT_STARTED` | None qualifying | Entire phase | Not granted | None |
| 11 Renderer-mode isolation | Explicit policy transport | `PARTIAL` | Explicit transport groundwork | Final mode-isolation build/runtime proof | Not granted | After earlier gates |
| 12 Async quiescence | Revocation/activation/resource/liveness complete | `NOT_STARTED` | Frame shutdown groundwork only | Output async admission, drain and shutdown reconciliation | Not granted | None |
| 13 Pre-extraction matrix | Phases 1-12 green | `NOT_STARTED` | None | Entire matrix | Not granted | None |
| 14 Standalone extraction | Phase 13 approved | `NOT_STARTED` | Historical renderer code only | Entire phase | Not granted | None |
| 15 Authoritative pipeline cleanup | Standalone pipeline validated | `NOT_STARTED` | None | Entire phase | Not granted | None |
| 16 Final release gate | All previous gates green | `NOT_STARTED` | None | Entire phase | Not granted | None |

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

## 9. Per-phase evidence record template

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

## 10. Gate approval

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
