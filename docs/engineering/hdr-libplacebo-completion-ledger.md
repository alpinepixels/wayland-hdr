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
| 1 Fresh ownership baseline | Phase 0 complete | `INCOMPLETE` | Historical qualified baselines at `f121cbf5f6`, `9dceef4c`, and `cda60d5d`; runtime precursor `74451660a939d4d6d3ea9624cac9e974505b4bd1`; baseline candidate `adfc50d4f87622157ae4e76b9ee34ab709a49300`; final committed source candidate `e79c0bc0e453159a73f027715a35d48ed66c1b10`; Release, ASan, UBSan, and TSan complete suites pass at the qualified baseline; the final committed source builds successfully and passes all 4,011 Release tests from 321 suites; available Linux renderer builds pass; HDR10, Dolby Vision, complete-file HLG fallback, H.264 1080i50, MPEG-2 1080i50, seek, pause/resume, exact-generation shutdown release, GUI compositor activation/deactivation, SDR restoration, and clean exit have runtime evidence | Windows/MSVC unavailable; native end-to-end Wayland HLG signalling is unavailable on the tested compositor and is not claimed | Not granted | Complete remaining Phase 1 platform availability review; Phase 2 is not authorized |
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
