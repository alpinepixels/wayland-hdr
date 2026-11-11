# Kodi FQ — Consolidated Architectural Audit


**Compiled:** 10 November 2026
**Scope:** A1–A6, decision register, source evidence index and audit status.
**Provenance:** Text consolidated from the existing Markdown audit records without changing their findings or completion states. Source references reflect an archived November 10 snapshot, not necessarily the latest working tree.


## Contents


1. [Project index and status](#part-1)

2. [A1 — Central policy](#part-2)

3. [A2 — Shared libplacebo](#part-3)

4. [A3 — Representation and signal envelopes](#part-4)

5. [A4 — FEL contributor manifold](#part-5)

6. [A5 — Decoder/backend paths](#part-6)

7. [A6 — Implementation plan](#part-7)

8. [Decision register](#part-8)

9. [Source evidence index](#part-9)


---


<a id="part-1"></a>

## Part 1 — Project index and status


*Source document: `00_README.md`*


# Kodi FQ — Consolidated architecture audit

**Roadmap:** FQ after the hardware probe and before Stage 11. Existing Stage 10 numbering is unchanged.
**Authority:** We design/audit; Codex implements only approved bounded specifications.
**Snapshot provenance:** `/mnt/data/kodi-dv81-source-audit-20261110-054455.tar.gz` extracted at `/mnt/data/fq_audit_source/xbmc`. Code is a November 10 **snapshot**, not the user's current local dirty tree.
**Audit timestamp:** 10 November 2026.

## Two different definitions of complete

**Archived-source audit complete** means we inspected relevant source, mapped architectural responsibilities and recorded KEEP/MOVE/CONSOLIDATE decisions. **Current-tree sign-off complete** requires the user's live working tree, later fixes and test results to be reconciled. No completed source audit implies physical playback qualification.

## Audit status

| Section | Archived-source design audit | Current-tree reconciliation | Implementation approval |
|---|---|---|---|
| [A1 Central policy](A1_Central_Policy.md) | ☑ Complete | ☐ Pending | ☐ |
| [A2 Shared libplacebo](A2_Shared_Libplacebo.md) | ☑ Complete | ☐ Pending | ☐ |
| [A3 Representation/envelopes](A3_Representation_Envelopes.md) | ☑ Complete | ☐ Pending | ☐ |
| [A4 FEL manifold](A4_FEL_Contributor_Manifold.md) | ☑ Complete (architecture) | ☐ Pending | ☐ |
| [A5 Five execution paths](A5_Decoder_Backend_Paths.md) | ☑ Complete (topology) | ☐ Pending | ☐ |
| [A6 Implementation design](A6_Implementation_Plan.md) | ☑ Draft produced | ☐ Pending | ☐ |
| [Decision register](DECISION_REGISTER.md) | ☑ Consolidated | ☐ Pending | ☐ |

**Current gate:** Archive A1–A5 architecture audit is documented. Full **live-source audit and implementation sign-off are NOT complete**. In particular, the post-capture ticket fix and subsequent geometry correction status cannot be established solely from this snapshot. Vulkan FEL and field-aware execution are not claimed to be qualified.

## Core architectural principles

- **Coin sorter:** common qualification path; diverge only for operation requirements and rejoin downstream output once safe.
- Central `VideoColorPolicy` chooses authorised operations and permitted fallbacks; backend importers validate actual physical resources.
- Inclusive compatibility with proven layout/signal/contributor semantics, never arbitrary tolerances.
- FEL is the strongest contract case: exact BL/EL/RPU association, required-vs-optional reconstruction and lifetime proof.
- No new manager, runtime registry, source-format whitelist or extra per-frame identity.
- One format-to-operation mapping, reusable across GL software/VAAPI and Vulkan software/VAAPI/Vulkan Video.
- Operation signatures are offline audit evidence only, **not runtime admission**.

## Implementation gate

Before directing any production changes: reconcile each predicate and field against source HEAD + dirty diff; confirm proven no-regression/negative tests; approve precise code changes by file. Use A6 as a bounded implementation work-order draft, not blanket authorisation.


---


<a id="part-2"></a>

## Part 2 — A1 — Central policy


*Source document: `A1_Central_Policy.md`*


> **Audit evidence baseline:** extracted Kodi source snapshot under `fq_audit_source/xbmc/` (November 10, 2026 source archive). These are audit records, **not** proof that later local edits have been captured. Reconcile each relevant predicate against the latest working tree before an implementation instruction.
> **Rules:** We own the architecture and approval. Codex implements bounded approved changes only. Keep confirmed code observations distinct from proposed design and open questions.

# A1 — Central format policy and request contract

**Status:** initial source audit completed; full field-by-field contract map and current-tree reconciliation outstanding.

## Existing system

- `xbmc/cores/VideoPlayer/VideoColorPolicy.cpp`: central format-aware processing decision and fallback policy.
- `xbmc/cores/VideoPlayer/VideoColorRenderRequest.h`: source facts, import representation and qualified processing request structures/helpers.
- Policy correctly **may** inspect source classifications; determining format semantics is its responsibility. The goal is to prevent subsequent independent admission decisions from reclassifying the same source.
- The existing request is the first choice for authoritative data transport. **No new manager or parallel request object is approved.**

## Processing families to trace

SDR, HDR10, HDR10+, HLG, Dolby Vision 5, 7 MEL/FEL, 8.x (including 8.1 and 8.4), Profile 20, plus orthogonal interlaced and HFR requirements. Establish actual case behaviour from source; do not assume all are fully implemented simply because a classification exists.

## Confirmed archived-source observation

`VideoColorRenderRequest.h:73–116` defines `IsExactHardwareTenInSixteenP010Representation` independently of the wrapper `IsExactHardwareTenInSixteenP010Import`; the latter adds a source-classification condition. **Physical representation and source classification must not be conflated in downstream execution.**

## Design disposition

**KEEP** source classification and authorisation in central policy; **KEEP/EXTEND ONLY IF NEEDED** the existing processing request; **MOVE/CONSOLIDATE** any duplicate source eligibility decisions later found downstream.

## Work still required

- [ ] Map each `VideoColorPolicy` branch to `processing.path`, reshape, dynamic metadata, colour mapping, desired output, mandatory contributors and permitted fallback.
- [ ] Verify all exact current request field names and semantics; previous discussion is not a replacement for code inspection.
- [ ] Identify whether an ordered alternative operation mechanism is already expressible with existing fallback fields.
- [ ] Identify missing orthogonal field/scan and contributor-topology signals.
- [ ] Establish which validation is policy-time and which is frame-resource-time.
- [ ] Reconcile with current tree, record HEAD and dirty diff.

## Acceptance gate

Every implemented source category maps to a fully described authorised operation or explicit unsupported result; physical executors need no source-profile whitelist to interpret that operation.

## 10 November 2026 — extended source review

**Archived-source review:** ☑ COMPLETE. **Current-tree reconciliation:** ☐ PENDING. **Implementation approval:** ☐ NOT GIVEN.

### Verified source/contract map

- `VideoColorPolicy.cpp:779–1222`: `ResolveVideoColorPolicy` handles the source classification and distinguishes SDR, HDR10, HDR10+, HLG, DV5, DV10, DV7, DV8.1, DV8.4 and unsupported DV. No downstream component needs to repeat this switch to authorise a source profile.
- `VideoColorPolicy.cpp:431–508`: `IsSafeFallbackDirectValid` verifies the separately presentable direct fallback for unknown/SDR-compatible sources, HDR10+, DV7/unsupported DV, DV8.1, DV8.4 and DV10. DV5 is deliberately **not** implicitly authorised as direct fallback.
- `VideoColorPolicy.cpp:1013–1068`: DV7 MEL requires residual-disabled source proof and usable RPU for single-layer reconstruction; residual-required FEL selects processing only with explicit residual support. Independently proven HDR10 BL fallback is a **different outcome**, not completed FEL.
- `VideoColorPolicy.cpp:1069–1111`: DV8.1 selects optional RPU processing based on RPU usability, reshape completeness, renderer capability and preference, otherwise chooses a proved direct base when the preference allows skipping. `APPLY` does not silently downgrade.
- `VideoColorRenderRequest.h:119–154`: `VideoColorRenderRequest` already carries identity/handle, source, processing, desiredOutput, disposition/execution/fallback/reason, renderer/execution/display/settings generations, scan mode, visibleCrop, importedLayout, displayPeak and output environment/intent.
- `VideoColorRenderRequest.h:73–116`: representation-only hardware P010 predicate exists alongside an HDR10-only wrapper: a source-label-dependent gate is not a universal representation validator.

### Contract sufficiency decision

**Retain this existing request and policy.** Do not introduce a manager, new runtime registry or second authorisation object. Fields for an operation, fallback and scan mode already exist. A *complete* contributor-topology carrier for FEL and explicit per-output field realization are not proven by the source fields above alone; these must be transported using the existing `QualifiedLayeredSourceInputs` and execution resource structures, with a small extension only if an actual missing handoff is demonstrated.

### Inclusion and safety

Eligibility is determined by **any authorised operation whose substantive requirements are met**. The source label informs initial semantics, but must not be retested as an arbitrary downstream admission gate. Missing mandatory metadata, unknown PQ bounds, stale identity, unsupported physical imports and incompatible source/target semantics remain hard failures. An authorised direct compatible-base presentation is not equivalent to completed Dolby Vision reconstruction.

### Archive audit checklist

- [x] Trace source-classification arms and major operation dispositions.
- [x] Trace DV7 MEL/FEL and DV8.1 preferred/fallback outcomes.
- [x] Read actual request field definitions and generation qualification.
- [x] Identify central policy versus exact resource boundary.
- [x] Identify that existing fallback fields are present (not evidence of ordered arbitrary alternatives).
- [ ] Reconcile post-archive local changes and decide whether any actual missing contract fields need extension.

**Design conclusion:** A1 archived-source architecture reviewed. Current-tree sign-off remains blocked, not assumed.


---


<a id="part-3"></a>

## Part 3 — A2 — Shared libplacebo


*Source document: `A2_Shared_Libplacebo.md`*


> **Audit basis:** `kodi-dv81-source-audit-20261110-054455.tar.gz`, extracted at `fq_audit_source/xbmc/`. Source line references below are relative to that **archived snapshot**. Reconcile against the current dirty tree and later November 10 changes before instructing Codex to edit. This is a **read-only architectural audit**, not physical qualification.
>
> **Decision ownership:** Our review defines architecture and gates; Codex implements only the subsequently approved bounded changes.

# A2 — Shared libplacebo: predicate-level decision audit

**Status:** Archived-source predicate trace complete; current-tree reconciliation, standalone-GL full execution tracing, and test-contract approval pending.

## Executive finding

The S08 admission family is a **nested second format/operation admission authority**, not four independent processing backends:

```text
IsS06SdrProcessingAdmitted(request)
                ↓ included by
IsS081StaticProcessingAdmitted(request)
                ↓ included by
IsS082Hdr10PlusOrHlgProcessingAdmitted(request)
                ↓ included by
IsS083DolbyVisionProcessingAdmitted(request)

IsS084DolbyVisionFelProcessingAdmitted(request)  [separate residual-FEL gate]
```

At executor entry (`LibplaceboRenderExecutor.cpp:217–225`), a process request is accepted if **S083 OR S084** returns true. S083 therefore admits S081, S082, and S083 operation families; its name does **not** mean 'Dolby Vision only'. The executor evaluates the gate **again** later (`:551–557`). Source construction also re-evaluates S083/S084 (`LibplaceboSourceFrameDescription.cpp:454–457,586–607`), and the source builder (`LibplaceboSourceFrameBuilder.cpp:176`) re-evaluates S084 to decide whether an EL attachment is mandatory.

This chain reproduces format-policy decisions downstream of `VideoColorPolicy`. Yet several constituent predicates validate actual execution facts and **must survive**, expressed against authorised operations rather than profile labels.

## 1. S06 — baseline SDR admission

**Source:** `LibplaceboTargetFrameBuilder.cpp:91–107`.

**Current conjuncts:** classification `SDR`; SDR_BT709 target and SDR mode; disposition SUPPORTED; execution QUALIFIED; no safe fallback; `COLOR_PROCESSOR`; reshape NONE; tone-map NONE; metadata NONE; `LIBPLACEBO_DEFAULTS`; peak detection DISABLED; supported scan mode; no display peak supplied.

**Ownership split:**

| Predicate group | Disposition | Reason |
|---|---|---|
| `classification == SDR` as an independent downstream gate | MOVE / consolidate | Source policy has already authorised direct/default SDR processing. Distinguish source data used to construct pl_frame from an additional rejection. |
| Processing path, requested transform and target contract | KEEP AS OPERATION REQUIREMENT | Validate requested execution semantics, not source label. |
| Disposition/execution/fallback authorisation | KEEP AS AUTHORITY CHECK, DO NOT RE-DERIVE | Consume the policy-produced authorisation and verify it is current. |
| Scan mode and no invalid display peak | KEEP AS VALIDATION | Real operation and target invariants. |

**Risk to test:** legitimate SDR `COLOR_PROCESSOR` requests must continue working exactly as before; do not confuse this route with `DIRECT` SDR.

## 2. S081 — static operations

**Source:** `LibplaceboTargetFrameBuilder.cpp:109–143`.

**Current global guards:** generation qualified; valid processing state and output state; qualified or authorised safe-fallback process; COLOR_PROCESSOR; dynamic metadata NONE; supported scan mode.

**Route arms:**

1. `IsSdrToPqReferenceWhiteProcessingQualified(request)`.
2. The entire S06 SDR route.
3. Explicit `source.classification == HDR10`, reshape NONE, then either HDR-to-SDR explicit tone mapping or HDR PQ display-peak adaptation with peak-detection qualification.
4. An HDR10-compatible **Dolby Vision** base, safe fallback, reshape not REQUIRED/OPTIONAL_APPLY, and HDR-to-SDR explicit tone-map only.

**Key finding:** The HDR10 branch and compatible-base fallback are downstream **source-classification route selectors** even though the request already carries processing and fallback authority. This is a direct FQ target. The HDR10-compatible-base arm's restriction to SDR tone mapping must **not** be removed until we verify what the central policy authorises for PQ output; equivalence is not a license to widen unsupported operations.

**KEEP:** generation, valid request, actual output/tone-map pairing, peak-detection capability and metadata-application consistency. **MOVE/CONSOLIDATE:** repeated source-label and compatible-base eligibility selection.

## 3. S082 — HDR10+ and HLG operations

**Source:** `LibplaceboTargetFrameBuilder.cpp:145–182`.

**Behaviour:** first accepts everything S081 accepts. Otherwise repeats generation, structural state, execution authority, COLOR_PROCESSOR and scan guards. Then admits:

- `HDR10_PLUS` with dynamic metadata PROCESS into SDR/HDR target with compatible tone-map/colour-map pairs.
- `HLG` with dynamic metadata NONE, or an HLG-compatible DV base with authorised SAFE_FALLBACK + OPTIONAL_SKIP + RETAIN_ONLY; with HLG_TO_SDR or HLG_TO_PQ paired to target/mapping mode.

**MOVE/CONSOLIDATE:** independent HDR10+/HLG/profile-compatible admission and fallback selection.

**KEEP AS OPERATION VALIDATION:** actual selected metadata mode, HLG transfer operation, tone-map/output pairing, request freshness, backend support and metadata usability when executed.

**Safety concern:** `RETAIN_ONLY` metadata is *not* dynamic-metadata application. Preserve that distinction when unifying operations; do not accidentally process retained metadata.

## 4. S083 — single-layer Dolby Vision and all earlier families

**Source:** `LibplaceboTargetFrameBuilder.cpp:184–221`.

**Behaviour:** returns true for **all S082 accepted requests** before checking its own Dolby Vision reshape case. Requires: generation/source/output validity, authorised COLOR_PROCESSOR, metadata PROCESS, supported scan, reshape REQUIRED or OPTIONAL_APPLY; usable RPU (conditional on classification); DV description present; residual requirement NONE; complete reshape; NLQ disabled/residual-disabled except a specific Profile 7 neutral-NLQ allowance; luminance present and structurally valid; compatible SDR tone-map or PQ display-peak output.

**MOVE/CONSOLIDATE:** decisions that a particular DV profile is eligible for single-layer reshape, which RPU requirements apply to that source, and Profile 7 MEL eligibility. Those are central-source/policy semantics.

**KEEP AS OPERATION VALIDATION:** complete actual reshape structure, usable RPU for operations requiring it, no residual reconstruction under single-layer operation, luminance integrity, valid desired output and transformation.

**Special case to preserve:** `profile7NeutralNlq` describes an operation-specific FEL/MEL boundary; replacing it with a broad 'DV allowed' gate would be unsafe. FQ needs a *resolved operation / contributor requirement* representing whether residual reconstruction is actually required.

## 5. S084 — residual FEL

**Source:** `LibplaceboTargetFrameBuilder.cpp:223–262`.

**Independent gate:** compiled only when `PL_API_VER >= 367 && defined(PL_HAVE_DOVI)`; tests source Profile 7, required reshape and dynamic metadata, complete RPU and reshape data, BL+EL announced, residual REQUIRED and actual reconstruction required, valid luminance; compatible SDR or HDR target processing.

**Critical distinction:** S084 proves source *claims and request semantics*, **not** by itself that a current exact EL resource/lease exists. The latter is independently checked by `LibplaceboSourceFrameBuilder.cpp:181–205` and OpenGL `RendererLibplacebo.cpp:333–353,1733–1746`, including concrete contributor identity and epoch. Those downstream identity checks stay.

**MOVE/CONSOLIDATE:** Profile-7-specific eligibility in the shared executor once central policy has established the mandatory residual reconstruction operation.

**KEEP:** compile-time libplacebo capability; actual RPU/reshape/NLQ completeness and residual requirements; matched BL/EL resource and decoder epoch; exact presentation identity; target compatibility; lease and completion safety.

**No safe weakening:** Do not let S083's single-layer path admit an S084 residual-required request, nor treat missing EL as implicit BL-only fallback. Fallback needs its own independently authorised contract.

## 6. Call-site ownership inventory

| Source call site | Observed use | Disposition |
|---|---|---|
| `LibplaceboRenderExecutor.cpp:217–225` | S083 OR S084 admission gate at execution entry | REPLACE duplicate authorisation with current contract/operation validation; retain resource/capability checks |
| `LibplaceboRenderExecutor.cpp:551–557` | Re-evaluates S083/S084 after preparing source/target params | REVIEW timing/freshness; same immutable request likely makes reclassification redundant. Preserve checks that reflect mutable resource state |
| `LibplaceboSourceFrameBuilder.cpp:176–205` | S084 derives whether enhancement image must be attached; validates exact primary identity | MOVE FEL requirement to qualified operation; KEEP presence and exact identity checks |
| `LibplaceboSourceFrameDescription.cpp:454–462` | S083/S084 gate permits unspecified transfer when DV reshape will establish DOVI representation | KEEP DOVI metadata translation; consume authorised reshape operation rather than rerunning profile admission |
| `LibplaceboSourceFrameDescription.cpp:586–607` | S083/S084 plus more generation, disposition, metadata and profile rechecks | SPLIT: central authorisation / operation prerequisites / real metadata integrity |
| `LibplaceboSourceFrameDescription.cpp:631–649` | Copies reshape into libplacebo `PL_COLOR_SYSTEM_DOLBYVISION`, PQ/BT2020, luminance | KEEP genuine translation |
| `RendererLibplacebo.cpp:333–353` | Profile7+S084 gate plus exact EL ID and epoch matching | MOVE policy gating; KEEP exact contributor/decoder-epoch checks |
| `RendererLibplacebo.cpp:1733–1746` | S084 to choose residual path, then actual auxiliary resource/identity checks | MOVE route decision to existing operation; KEEP physical proof |
| `VulkanVideoRenderer.cpp:505` | Vulkan's named DV8.1 branch invokes S083 | REMOVE secondary renderer classification whitelist after common operation/capability gate is proven |
| `LibplaceboRenderExecutor.cpp:480–492` | HDR10-classified containment **diagnostic** (not direct admission in cited lines) | KEEP observability; audit real containment selection separately before modifying |

## 7. Proposed canonical operation checks (design, NOT code approval)

| Operation requirement | Production authority | Consumer checks |
|---|---|---|
| Static SDR/SDR→PQ and HDR→SDR/PQ | `VideoColorPolicy` | Valid target, processing params, peak data where needed, imported source |
| HLG and HDR10+ metadata processing | Central policy | Actual metadata usability, target/transform pairing, capability |
| Single-layer DV reshape | Central policy + existing source facts | Complete actual RPU/reshape/luminance; no residual-required input; hardware import |
| Residual FEL | Central policy + existing layered contributor contract | Exact BL/EL/RPU identity, EL resource, residual/NLQ preparation, capability/retirement |
| Compatible-base direct | Central fallback policy | Actual imported signal/visible region; no missing mandatory processing; physical output bounds |

**Design rule:** It is not sufficient to check `processing.path == COLOR_PROCESSOR` and allow everything. The complete authorised processing tuple (operation, contributor requirements, metadata mode, colour map and output target) must be internally consistent and executable.

## 8. Test obligations before changes

- [ ] Existing S06/S081/S082/S083/S084 positive fixtures continue to pass or receive semantically equivalent operation-level assertions.
- [ ] An HDR10 and DV8.1 *policy-authorised equivalent direct-PQ base* take the same representation/operation validation without profile-specific conditions.
- [ ] DV5 and eligible DV8.x single-layer reshape share the same execution capability proof with correct RPU/luminance.
- [ ] Missing RPU, incomplete reshape, invalid luminance, inconsistent target transform and stale generation fail.
- [ ] FEL residual-required frame missing EL fails despite other fields appearing valid.
- [ ] FEL stale/mismatched EL identity or decoder epoch fails; valid matched contributor passes.
- [ ] A Profile7 MEL request cannot silently impersonate residual FEL; residual FEL cannot silently downgrade to single-layer.
- [ ] OpenGL software and VAAPI tests continue to exercise existing shared executor without new policy whitelist.
- [ ] Vulkan physical importer validity remains separately enforced.

## 9. Outstanding work / gate status

- [x] Extract S06 and S081–S084 conjuncts from archived source.
- [x] Map their nested acceptance relationship.
- [x] Map principal shared, Vulkan and standalone-OpenGL call sites.
- [x] Separate repeated policy decisions from actual execution/resource checks **at design level**.
- [ ] Reconcile exact predicates against latest working tree (post-P010, ticket and geometry edits).
- [ ] Examine standalone GL end-to-end caller paths and relevant failed/working regressions in depth.
- [ ] Approve complete test fixture mapping and per-check ownership before production changes.

**A2 archived-source analysis complete; implementation approval NOT granted.**

## 10 November 2026 — completion checkpoint

**Archived-source predicate/caller audit:** ☑ COMPLETE. The prior section enumerates S06 through S084, the cumulative S081→S082→S083 relationship, S084 FEL exception, real per-frame metadata/resource checks, and each major caller including standalone GL and the Vulkan whitelist.

**Still unverified:** latest working tree; actual regression results across both backend paths; final per-predicate replacement specification. Those are implementation gates, not reasons to discard this completed archived-source audit.

- [x] Archived predicate and call-site architecture audited.
- [ ] Current-tree comparison and sign-off.
- [ ] Approved replacement test cases and final code edits.


---


<a id="part-4"></a>

## Part 4 — A3 — Representation and signal envelopes


*Source document: `A3_Representation_Envelopes.md`*


> **Audit evidence baseline:** extracted Kodi source snapshot under `fq_audit_source/xbmc/` (November 10, 2026 source archive). These are audit records, **not** proof that later local edits have been captured. Reconcile each relevant predicate against the latest working tree before an implementation instruction.
> **Rules:** We own the architecture and approval. Codex implements bounded approved changes only. Keep confirmed code observations distinct from proposed design and open questions.

# A3 — Representation and signal-envelope qualification

**Status:** confirmed duplicated checks; shared proof design and live-source reconciliation outstanding.

## Confirmed representation issue

`VideoColorRenderRequest.h:73–116`: representation-only P010 predicate and HDR10-classification wrapper are distinct. A DV8.1 HDR10-compatible base was rejected by the classification wrapper despite usable ten-in-sixteen P010 facts. A later corrected build used the representation-only predicate for the authorised direct-base route.

`LibplaceboSourceFrameDescription.cpp:328` and `:530` contain strict source/import decoded-height comparisons in the archived implementation. Another processed branch at `:428` has explicit geometry comparison logic. Review all surrounding conditions before replacing anything.

## Physical flight reference (reported)

Repeated direct-PQ playback rejected a visible **3840×2014** source backed by **3840×2016** coded/imported luma allocation (chroma **1920×1008**) with `SOURCE_DECODED_HEIGHT_MISMATCH`. The evidence indicates a representation boundary failure, not an excuse to ignore crop, plane geometry or sampling bounds.

## Signal-envelope issue

`VideoSignalEnvelopePolicy.h` carries source-classification-dependent branches; the reported P8.1 direct-base route ultimately produced known PQ envelope after representation correction. A mathematically justified envelope must describe the **actual libplacebo intermediate/output**, not assume source PQ encoded range automatically equals post-processing linear bounds.

## Design disposition

**CONSOLIDATE** representation qualification for direct and colour-processed routes; validate visible-region containment, chroma geometry, packing and sampling coordinates where permitted. **CONSOLIDATE** envelope selection by authorised operation + physical signal facts; **KEEP** actual numerical safety proofs, gain/containment and unknown-envelope rejection.

## Work still required

- [ ] Trace exact coded/decoded/visible region projections for software, VAAPI and Vulkan Video paths.
- [ ] Identify exact meaning of `decodedWidth/Height` in each source and imported struct.
- [ ] Distinguish allocation padding from explicit cropping and sample-address transformations.
- [ ] Enumerate legitimate alignments and invalid samples; preserve out-of-bounds rejection.
- [ ] Map envelope predicates to operation, representation and target-domain requirements.
- [ ] Audit direct-PQ, SDR transforms, RPU reshape and FEL bounds independently.
- [ ] Reconcile P010 and ticket-related later changes against current working tree.

## Proposed test cases

- [ ] 3840×2014 visible in 3840×2016 allocation with correct subsampled chroma (positive only where importer proof supports it).
- [ ] Exact-size allocation positive.
- [ ] Visible region larger than allocation negative.
- [ ] Wrong plane/chroma extent negative.
- [ ] Wrong ten-in-sixteen shift and component mapping negative.
- [ ] Incorrect crop origin and sampling extent negative.
- [ ] HDR10 vs DV8.1 compatible-base same direct-PQ envelope for equal actual operation/representation.
- [ ] Unknown bounds remain rejected for genuinely different reshape/FEL transforms.

## Acceptance gate

Equivalent authorised operations with equivalent physical representations yield equivalent qualification, irrespective of the source label; all physical and numerical safety invariants remain enforced.

## 10 November 2026 — extended source review

**Archived-source review:** ☑ COMPLETE. **Current-tree reconciliation:** ☐ PENDING. **Physical regression:** ☐ PENDING.

### Confirmed code-path asymmetry

- `LibplaceboSourceFrameDescription.cpp:416–442` computes `exactDecodedExtent` and also allows `qualifiedHardwarePadding` when source layout is `HARDWARE_PLANES`, imported width/height cover decoded **and** coded extents, with exact source/import kind and bit-packing. It does **not** grant this allowance to software paths.
- `LibplaceboSourceFrameDescription.cpp:525–542` (`PopulateLibplaceboDirectSourceFrameDescription`) instead requires exact `source.layout.decodedWidth/Height == importedLayout.decodedWidth/Height` and exact crop offsets. This is the direct path used by the reported fallback.
- `LibplaceboSourceFrameDescription.cpp:310–395` (`IsAuthorizedCompatibleDolbyVisionBaseLayerDirectPresentation`) independently requires exact geometry *and* repeats eligibility for selected DV profiles; it therefore defeats a corrected generic direct-frame allowance unless changed consistently.
- `LibplaceboSourceFrameDescription.cpp:567–570` constructs the direct libplacebo sampling crop from `source.layout.decodedWidth/Height` and `authorization.visibleCrop`. A valid padded-allocation fix must maintain correct crop coordinates; independently verify imported-plane dimensions and chroma alignment.
- `VideoColorRenderRequest.h:73–116` proves P010 plane/component packing independently of source classification; the HDR10-only wrapper is intentionally narrower.
- `VideoSignalEnvelopePolicy.h:614 onward` selects branch by source/operation facts; direct DV8.1 and HDR10 pathways are not yet a unified operation-level proof in the archived source.

### Physical failure to reproduce, not over-generalise

Flight `kodi-vulkan-flight-20261109T234848Z-ZiIDd9.tar.zst` reported decoded/visible `3840×2014`, coded/imported `3840×2016`, chroma `1920×1008`, with `SOURCE_DECODED_HEIGHT_MISMATCH`. This data supports testing a contained coded allocation, **not** assuming all padding orientations/crops are legal. The source snapshot predates any later geometry correction.

### Proposed shared proof boundary (design, not approved code)

1. Establish operation authorisation upstream: direct PQ, processed PQ/SDR or reconstruction. Do not re-prove DV profile eligibility inside the mapper.
2. Establish source/import agreement on actual plane topology, sample depth/packing, component semantics, and imported resource kind.
3. Establish visible-region containment and crop mapping relative to actual imported plane extents; require coded/physical allocation evidence when dimensions differ.
4. Establish relevant chroma subsampling and that every sampled coordinate is available; preserve exact software-path rules unless independent valid padding evidence supports relaxing them.
5. Resolve numerical signal bounds from authorised **operation + measured source representation + output domain**, including libplacebo gains and intermediate scaling. An encoded PQ range by itself is not a proof of bounded output intermediate.

### Regression gate

- [x] Identified separate exact-size direct and padded-hardware processed branches.
- [x] Identified second profile-specific geometry/eligibility gate in compatible-base helper.
- [x] Identified representation-only P010 predicate vs HDR10-classified wrapper.
- [x] Documented 3840×2014-in-3840×2016 positive requirement.
- [ ] Implement and run positive/negative cases for contained crop, out-of-bounds source, malformed chroma, wrong packing, unsafe metadata and operation equivalence.
- [ ] Compare later current working tree and physically retest corrected path.

**Design conclusion:** Consolidate geometry/packing evidence where its semantics are demonstrably equivalent. Do not blanket-accept any larger allocation; preserve importer-specific proof and actual numeric envelope safety.


---


<a id="part-5"></a>

## Part 5 — A4 — FEL contributor manifold


*Source document: `A4_FEL_Contributor_Manifold.md`*


> **Audit evidence baseline:** extracted Kodi source snapshot under `fq_audit_source/xbmc/` (November 10, 2026 source archive). These are audit records, **not** proof that later local edits have been captured. Reconcile each relevant predicate against the latest working tree before an implementation instruction.
> **Rules:** We own the architecture and approval. Codex implements bounded approved changes only. Keep confirmed code observations distinct from proposed design and open questions.

# A4 — FEL and the contributor manifold

**Status:** initial architecture audit; full Vulkan producer/retirement trace outstanding.

## Existing source foundation

- `xbmc/cores/VideoPlayer/QualifiedLayeredSourceInputs.cpp:29–129` retains primary and optional enhancement identities/resources, and rejects stale timeline, mismatched enhancement and invalid contributor association.
- `xbmc/cores/VideoPlayer/test/TestQualifiedLayeredSourceInputs.cpp:91–173` contains existing positive and negative contributor/retirement cases.
- `xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/QualifiedLayeredPresentationResources.*` packages layered input and output resources.
- Shared libplacebo S084 handles FEL processing admission; its source/profile rechecks need ownership analysis, while real BL/EL/RPU input validation must remain.

## Design principle

FEL is **not an afterthought**: it is the demanding requirement that proves the contract supports multiple independently owned contributors to one authorised operation. The same request should support single-layer inputs without imposing a separate dynamic registry on every frame.

The sorter follows shared intake and source proof until a mandatory reconstruction requirement selects a specialised operation; after reconstruction it rejoins a standard qualified output contract.

## Non-negotiable invariants

- Exact BL/EL association and presentation epoch.
- RPU associated with the correct source frame.
- Explicit mandatory vs optional contributors and residual requirements.
- Proper resource readiness and completion/retirement.
- No implicit FEL-to-direct-base downgrade; a base-only path requires independent central-policy authorisation.
- Independent check that execution resources actually satisfy what policy promised.

## Work still required

- [ ] Trace policy's FEL vs MEL distinction and fallback selection.
- [ ] Trace layered input construction and slots through GL and Vulkan.
- [ ] Trace each contributor's import mechanism across relevant decoder combinations.
- [ ] Confirm how RPU and EL readiness are correlated, not merely nominally tagged.
- [ ] Map exact output identity and retirement on both backends.
- [ ] Identify missing operation fields (if any), avoiding a new registry.
- [ ] Separate existing source-code coverage from physical Vulkan FEL qualification.

## Acceptance gate

The canonical request represents FEL operation and contributor requirements without an additional Vulkan Profile 7 whitelist, and existing exact identity/lifetime safeguards remain intact.

## 10 November 2026 — extended source review

**Archived-source review:** ☑ COMPLETE. **Vulkan FEL physical/contract integration:** ☐ NOT PROVEN. **Current-tree reconciliation:** ☐ PENDING.

### Verified layered flow

1. `VideoColorPolicy.cpp:1013–1068` distinguishes residual-disabled MEL reshape, residual-required FEL processing and independently proven direct BL fallback. This is the *authoritative* semantic decision.
2. `QualifiedLayeredSourceInputs.cpp:62–129` creates a primary/optional enhancement input group and returns explicit `MISSING_PRIMARY_CONTRIBUTOR`, `STALE_TIMELINE`, `MISSING_PRIMARY_RESOURCE`, `INVALID_ENHANCEMENT`, `INVALID_ASSOCIATION`, `MISMATCHED_ENHANCEMENT` and success statuses. This is a real per-frame association validator; KEEP.
3. `RendererLibplacebo.cpp:2513–2552` uses `QualifiedLayeredSourceInputs::Create`, verifies enhancement ID and decoder epoch, creates `QualifiedLayeredPresentationResources` and chooses layered slot reservation. KEEP exact identity/lease semantics.
4. `LibplaceboSourceFrameBuilder.cpp:176–205` uses `IsS084DolbyVisionFelProcessingAdmitted` to determine `residualFel` and whether `request.enhancement` must exist, then verifies exact primary request. **MOVE** the S084-derived *route choice* to the authorised processing/contributor requirement; **KEEP** the actual enhancement-presence/association checks.
5. `LibplaceboTargetFrameBuilder.cpp:223–262` enforces libplacebo feature availability, residual-required input, RPU/reshape and luminance integrity. Separate profile semantics (central) from actual executor/metadata invariants (shared execution).

### Significant gap identified

A repository-wide search of this archived `xbmc/rendering/vulkan` subtree shows tests and producer/graph code but does not show the same layered-input construction/EL resource staging path found in standalone GL. That supports an **integration gap requiring explicit design**, not a conclusion that Vulkan FEL is impossible or that it is qualified. The field-aware Vulkan path similarly has `FIELD_ROUTE_NOT_R1` rejection in `VulkanVideoRenderer.cpp:774–782`. These are downstream execution gaps, distinct from source-format policy duplication.

### FEL contract, non-negotiable

- Mandatory reconstruction and optional fallback are distinct *authorised operations*.
- BL/EL/RPU must match exact presentation identity and correct decoder epoch and lifetime.
- EL or residual requirements cannot disappear merely because an HDR-compatible BL exists.
- Actual imported EL resource capability is backend-specific; keep it outside central source classification.
- On completion, the processed result rejoins the common output contract and existing generation/retirement machinery; no parallel FEL state machine.

### Archive audit checklist

- [x] Trace central DV7 MEL/FEL selection and direct BL fallback.
- [x] Trace layered-resource identity creation, failure reasons and GL slot reservation.
- [x] Trace source-builder downstream S084 re-admission.
- [x] Identify missing demonstrated Vulkan-side equivalent from this snapshot.
- [ ] Trace live Vulkan BL/EL frame import/cadence/retirement end to end after source refresh.
- [ ] Physically qualify FEL where supported (Stage 11, separate from FQ design sign-off).

**Design conclusion:** FEL is the strongest contract acceptance case; FQ can specify the common semantics today but must not tick complete Vulkan FEL execution until implementation and physical evidence exist.


---


<a id="part-6"></a>

## Part 6 — A5 — Decoder/backend paths


*Source document: `A5_Decoder_Backend_Paths.md`*


> **Audit evidence baseline:** extracted Kodi source snapshot under `fq_audit_source/xbmc/` (November 10, 2026 source archive). These are audit records, **not** proof that later local edits have been captured. Reconcile each relevant predicate against the latest working tree before an implementation instruction.
> **Rules:** We own the architecture and approval. Codex implements bounded approved changes only. Keep confirmed code observations distinct from proposed design and open questions.

# A5 — Five decoding/rendering paths

**Status:** preliminary matrix; importer-by-importer source proof outstanding.

## The five target combinations

| Backend | Decoder | Physical contract to audit |
|---|---|---|
| Standalone-libplacebo OpenGL | Software | Software plane upload, format semantics, GL image lifetime |
| Standalone-libplacebo OpenGL | VAAPI | VAAPI→GL interop, synchronization, image lifetime |
| Vulkan | Software | Software upload, Vulkan texture layout, synchronization |
| Vulkan | VAAPI | DMA-BUF/import modifiers, plane topology, sync and retirement |
| Vulkan | Vulkan Video | Decode image and Vulkan graph handoff, layout/sync/retirement |

Do **not** include legacy `CLinuxRendererGL` as a current qualification backend. GL reference means the standalone-libplacebo renderer with OpenGL backend.

## Design principle

A format's semantics are qualified once. Each import path proves it presents a physically valid representation to the same processing-operation contract. Each backend proves it can execute the operation. Separate physical evidence may still be needed for combinations and temporal interactions; this is **not** a proposal to eliminate integration tests.

## Initial duplication observation

`VulkanVideoRenderer.cpp:489–506` admits qualified processing through named cases `hdr10ToPq`, `sdrToPqReferenceWhite`, and `dv81RpuToOutput`. The code is a source-profile gate after central policy and is an FQ consolidation target.

`VulkanVideoRenderer.cpp:781` rejects a nonzero field-realization route in the archived snapshot (`FIELD_ROUTE_NOT_R1`); physical field-aware integration is a separate implementation gap, not merely source-profile duplication.

## Work still required

- [ ] Trace current importers and their common projection into source/imported layout contracts.
- [ ] Verify plane extents, crop/padding, packing and synchronization per path.
- [ ] Check how HDR/DV metadata survives each decoder path.
- [ ] Trace exact output target and presentation ownership for each backend.
- [ ] Inventory genuine backend capability gaps (not format-label omissions).
- [ ] Determine which operation families require combined end-to-end tests.
- [ ] Reconcile the current Vulkan renderer admission code against latest changes.

## Acceptance gate

The five combinations consume equivalent central operations and justify differences with physical representation, synchronization or hardware capability—not duplicated source-profile rules.

## 10 November 2026 — extended importer/source review

**Archived-source topology inventory:** ☑ COMPLETE. **Actual current-tree completeness and per-path physical correctness:** ☐ UNVERIFIED.

### Concrete backend factory evidence

- `OpenGLLibplaceboBackendFactory.cpp:54–109`: standalone-libplacebo OpenGL constructs `CSoftwareFrameImporter`, `CVaapiDmaBufFrameImporter` and a GL-specific DMA-BUF realizer. It also checks backend context readiness, render-target provider and completion capability. This is **not** `CLinuxRendererGL`.
- `VulkanRuntimeVideoGraph.cpp:650–695`: Vulkan constructs the same `CSoftwareFrameImporter`, `CVaapiDmaBufFrameImporter` wrapping `CVulkanLibplaceboDmaBufImporter` when `HAVE_LIBVA`, and `CVulkanLibplaceboFrameImporter` for Vulkan Video. If libva is absent, VAAPI importer is explicitly unavailable.
- Both feed shared libplacebo frame/output preparation: this is strong evidence for common format/operation policy with only three imported-resource classes, not five duplicate policy engines.

### Physical validators per transport

| Combination | Verified source validation | Independent uncertainty |
|---|---|---|
| GL + software | `SoftwareFrameImporter.cpp:~100–140` verifies software layout and FFmpeg pixel format; GL factory supplies software importer | Complete plane upload/crop/resource-retire tests and live GL evidence must be checked |
| GL + VAAPI | `VaapiDmaBufFrameImporter.cpp:506–555` checks structural request, videoBuffer, exportability; GL DMA-BUF realizer is injected by GL factory | FourCC/modifier/device compatibility, sync and crop integration on GL hardware |
| Vulkan + software | Vulkan graph installs `CSoftwareFrameImporter`; same software-plane source representation machinery | Vulkan GPU upload and target ownership physical proof |
| Vulkan + VAAPI | VAAPI exporter and `VulkanLibplaceboDmaBufImporter.cpp:58–95` validate execution context/domain, external-import support, plane count, producer readiness, topology, FourCC, explicit modifiers and sampleability | Real DMA-BUF modifier and synchronization interactions vary with hardware/driver |
| Vulkan + Vulkan Video | `VulkanLibplaceboFrameImporter.cpp:311–350` requires `vulkanDecodedPicture`, valid request and expected execution lease/context, then maps underlying Vulkan resources | Codec/device capability, decoded region/padding, image layout and retire correctness |

### Architecture-level conclusion

The five output combinations are **two GPU execution backends and three principal decoder/import representations**, not five independent source-format semantics. This is why FQ is valuable: central mapping of source to authorised processing operations; each import validates actual representation and synchronization; each libplacebo backend executes supported operations; output ownership remains exact.

### Hard boundary

Do not infer that an importer working for HDR10 supports every sample shape, codec, or FEL contributor combination. Importer code presence proves a potential path, not physical support. Preserve unsupported modifier/context/device-domain rejection. Do not turn the source-format audit into a broad hardware-import rewrite.

### Archive audit checklist

- [x] Locate the software, VAAPI and Vulkan Video importers used by both backend factories.
- [x] Verify the five combinations map to factory-created import paths.
- [x] Identify concrete VAAPI/Vulkan modifier, plane, context and readiness checks.
- [x] Identify physical representation as independent from source-format operation choice.
- [ ] Complete test-by-test review of per-path crop, metadata propagation, sync, lifetime and output presentation on current tree.
- [ ] Cross-check actual hardware capability and physical flights for each operation/import interaction (Stage 11).

**Design conclusion:** A5 archived-source topology is mapped. No production widening is authorised without actual physical path compatibility proof.


---


<a id="part-7"></a>

## Part 7 — A6 — Implementation plan


*Source document: `A6_Implementation_Plan.md`*


> **Audit evidence baseline:** extracted Kodi source snapshot under `fq_audit_source/xbmc/` (November 10, 2026 source archive). These are audit records, **not** proof that later local edits have been captured. Reconcile each relevant predicate against the latest working tree before an implementation instruction.
> **Rules:** We own the architecture and approval. Codex implements bounded approved changes only. Keep confirmed code observations distinct from proposed design and open questions.

# A6 — FQ implementation specification (pending final architecture approval)

**Status:** DRAFT — NO PRODUCTION WORK AUTHORISED BY THIS FILE.

## Prerequisite gates

- [ ] A1 current-tree policy and request map approved.
- [ ] A2 S081–S084 predicate-level disposition register approved.
- [ ] A3 shared geometry and signal-envelope proofs specified and negative-tested.
- [ ] A4 FEL contributor and fallback invariants signed off.
- [ ] A5 all five import/backend paths documented.
- [ ] Current source HEAD, dirty diff and prior executable provenance archived.

## Intended implementation slices (subject to audit changes)

1. **Authoritative operation contract:** reuse existing request types; add only proven missing fields.
2. **Common executor admission:** consume authorised operation and validate capability/resources; remove only proven duplicate format-name re-admission.
3. **Common representation proof:** establish valid visible-region/allocation relationship without weakening crop, chroma or packing checks.
4. **Signal envelopes:** select numerical proof by operation and physical facts; preserve containment and unknown-bound rejection.
5. **FEL/field contracts:** ensure required contributor and field information is propagated without creating new ownership machinery.
6. **Offline audit keys:** attach contract descriptors to existing frame/output/presentation records for Stage 11; never use signatures as runtime whitelist.

## Change control

- No broad combined refactor or changes to scheduler/runtime generation control.
- Every removed predicate must have an owner, surviving invariant, positive test and negative test.
- Preserve source/binary checkpoints and unchanged working SDR/HDR/GL behaviour.
- Codex receives bounded implementation tasks only after we author and approve them.
- Physical playback and an actual end-to-end output trace are separate qualification gates from unit tests.

## FQ exit gate

A new source format mapping to an already-supported operation does not require a profile-specific admission change in any of the five backend/decoder paths. Mandatory FEL/metadata/field and physical safety checks remain independently enforced. Stage 11 receives explicit operation/import coverage and remaining capability gaps.

## 10 November 2026 — reviewed design outline and implementation gates

**Architecture plan draft:** ☑ COMPLETE for archived source. **Approved implementation specification:** ☐ BLOCKED pending current-tree reconciliation. **Code implementation:** ☐ NOT STARTED.

### Recommended dependency order

| Slice | Authority/contract change | Proof required before next slice |
|---|---|---|
| FQ-0 | Reconcile archived predicates with latest HEAD, dirty diff and post-archive DV8.1 patches | Review signs off exact current predicates and affected tests |
| FQ-1 | Preserve `VideoColorPolicy` and existing request; define authoritative operation/metadata/contributor requirements using already-available fields | A1 + A4 operation/fallback matrix, FEL residual-vs-base negative controls |
| FQ-2 | Separate shared libplacebo S06/S081/S082/S083/S084 source admission from execution-input checks; remove downstream reclassification only after each predicate has surviving owner | All existing source-policy fixtures and negative RPU/FEL tests; standalone GL regressions |
| FQ-3 | Replace Vulkan's three named colour-processor arms with operation and backend capability validation | HDR10/SDR existing tests unchanged, DV5/DV8.1 operation-equivalent tests, unsupported operation rejected |
| FQ-4 | Reuse correct visible-vs-coded allocation validation between direct and processed source paths and compatible-base mapper | 2014/2016 case positive, malformed chroma/crop/packing/oversize negatives |
| FQ-5 | Consolidate signal envelopes by actual authorised operation, source representation and libplacebo result bounds | Existing HDR10 and SDR bounds, equivalent DV8.1 base, unknown RPU/FEL bounds negative |
| FQ-6 | Verify FEL and field requirements survive existing qualified execution and resource handoffs | Exact contributor/epoch/generation tests, no implicit FEL fallback, field identity tests |
| FQ-7 | Derive offline execution-path signature from existing trace and provenance; no new runtime admission | Reproducible source/binary/env operation provenance, presented-frame lineage |

### Essential design constraints

1. Retain exact frame/owner/ticket authority; active-PQ ticket correction is an execution fix, **not** format policy.
2. Do not turn `COLOR_PROCESSOR` into blanket admission. Validate actual metadata mode, reshape, gain/containment, contributor requirement, output target and capability.
3. A zero crop does not by itself prove safe sampling of a padded hardware plane.
4. Preserve standalone-libplacebo GL software/VAAPI functionality; never use legacy `CLinuxRendererGL` as qualification baseline.
5. FQ cannot be signed off by three files; validate semantics across the full format inventory and preserve selected end-to-end backend evidence.
6. Keep FQ separate from Stage 11 physical hardware/format campaign. FQ establishes consistent **contract mapping**; Stage 11 establishes executions and observable presentation.
7. Each code change must include a source predicate ownership before/after table, negative tests, source/executable provenance and rollback point.

### Remaining approval gate

- [x] Produce archived-source central-policy, shared-libplacebo, geometry, FEL and importer architecture inventories.
- [x] Draft bounded work slices with positive/negative regression criteria.
- [ ] Verify **exact** post-archive changes in current working tree (P010 predicate, direct PQ binding, 2014/2016 geometry).
- [ ] Verify ownership of every S081–S084 conjunct against the live source and decide final accept/reject semantics.
- [ ] Obtain implementation design approval after source reconciliation.

**No Codex production assignment is authorised by this design audit alone.**


---


<a id="part-8"></a>

## Part 8 — Decision register


*Source document: `DECISION_REGISTER.md`*


> **Audit evidence baseline:** extracted Kodi source snapshot under `fq_audit_source/xbmc/` (November 10, 2026 source archive). These are audit records, **not** proof that later local edits have been captured. Reconcile each relevant predicate against the latest working tree before an implementation instruction.
> **Rules:** We own the architecture and approval. Codex implements bounded approved changes only. Keep confirmed code observations distinct from proposed design and open questions.

# FQ — Decision and duplication register

**Status:** living audit register. `CONFIRMED` means present in archived source, not necessarily the latest local working tree. Design actions are proposals until review sign-off.

| ID | Boundary | Finding | Proposed disposition | Evidence/status |
|---|---|---|---|---|
| FQ-001 | `VideoColorPolicy.cpp` | Format semantics and processing authorisation reside centrally | KEEP | Initial source audit |
| FQ-002 | `VideoColorRenderRequest.h` | Existing request and P010 representation predicate | KEEP/EXTEND IF NEEDED | Archived source lines 73–116 |
| FQ-003 | `VulkanVideoRenderer.cpp` | `hdr10ToPq / sdrToPqReferenceWhite / dv81RpuToOutput` whitelist | CONSOLIDATE | Archived source lines 489–506 |
| FQ-004 | `LibplaceboTargetFrameBuilder.cpp` | S06→S081→S082→S083 cumulative gate; S084 independent FEL gate; exact predicates mapped in A2 | SPLIT authorisation / operation checks / physical checks | Archived source lines 91–262; detailed A2 analysis completed; current-tree reconciliation pending |
| FQ-005 | Shared libplacebo builders/executor | S083/S084 re-evaluated at source preparation, executor entry and after parameter construction; DOVI translation itself valid | KEEP translation, CONSOLIDATE duplicate admission | Archived source A2 caller inventory; current-tree reconciliation pending |
| FQ-006 | `LibplaceboSourceFrameDescription.cpp` | Repeats compatible-base eligibility and physical validation | MOVE policy; KEEP physical | Archived lines 310–395; verify exact functions |
| FQ-007 | P010 wrapper | HDR10 classification bound to exact hardware P010 predicate | USE REPRESENTATION PROOF downstream | Archived request header 73–116; later correction reported |
| FQ-008 | Direct/processed layout | Inconsistent visible vs allocated geometry handling | CONSOLIDATE | Archived source lines 328,428,530; physical 2014/2016 mismatch |
| FQ-009 | `VideoSignalEnvelopePolicy.h` | Branches by format where operations can be equivalent | CONSOLIDATE by operation | Archived source; math requirements remain |
| FQ-010 | `QualifiedLayeredSourceInputs.cpp` | Exact BL/EL resource and timeline association | KEEP | Archived source lines 29–129 |
| FQ-011 | Layered resource retirement | FEL lifetime must remain exact | KEEP | Tests around `TestQualifiedLayeredSourceInputs` |
| FQ-012 | Vulkan field route | `FIELD_ROUTE_NOT_R1` incomplete realization | DOCUMENT INTEGRATION GAP | Archived renderer line 781 |
| FQ-013 | Runtime output authority and tickets | Exact binding/ticket requirements | KEEP OUTSIDE FQ policy | Later physical ticket repair reported |

## Decisions required before implementation

- [ ] Approve exact contract fields and which are authoritative.
- [ ] Approve S081–S084 per-predicate KEEP/MOVE/CONSOLIDATE breakdown.
- [ ] Approve bounded-geometry containment proof including crop semantics.
- [ ] Approve envelope operation equivalence classes and bounds.
- [ ] Approve FEL mandatory contributor and fallback invariants.
- [ ] Approve minimum regression suite and baseline source checkpoint.

## Change log

- **2026-11-10:** Initial consolidated Markdown audit generated from conversation findings, cross-checked against archived source for core named predicates. Remaining source-dependent questions explicitly open.

- **2026-11-10 (A2 continuation):** Extracted S06/S081/S082/S083/S084 predicates and mapped executor, source builder, OpenGL and Vulkan call sites. No code modified; implementation approval withheld until current-tree reconciliation.


## Archived-source review checkpoint — 10 November 2026

- [x] **FQ-001–FQ-002** A1 central classification and existing request fields mapped (`VideoColorPolicy.cpp:431–508,779–1222`; `VideoColorRenderRequest.h:119–154`).
- [x] **FQ-003–FQ-005** A2 shared cumulative S06/S081/S082/S083 plus S084 and Vulkan whitelist traced; per-caller disposition recorded.
- [x] **FQ-006–FQ-009** A3 direct-source `decodedHeight` equality, compatible DV base duplicate gate, colour-processed padded-hardware allowance, P010 helper split, envelope distinction located.
- [x] **FQ-010–FQ-011** A4 GL FEL layered identity, lease/slot association and downstream executor secondary-resource requirements traced; Vulkan physical completion unproven.
- [x] **FQ-012** Interlaced field flags rejected by archived Vulkan `FIELD_ROUTE_NOT_R1`; separate integration task, not license to weaken colour policy.
- [x] **FQ-013** Runtime generation and ticket authority identified as **KEEP**, not an FQ routing decision.
- [x] **FQ-014 NEW** A5 five execution combinations mapped to backend factories and software/VAAPI/Vulkan importers; VAAPI→Vulkan modifier/domain/readiness predicates retained.
- [ ] **FQ-015 REQUIRED** Reconcile all predicates against latest user working-tree HEAD/dirty changes, especially current geometry fix status. No current-tree source is present in this archive.
- [ ] **FQ-016 REQUIRED** Approve actual implementation predicate ownership and regression matrix after live reconciliation.

Archived-source architecture reviewed ≠ code implemented or physically qualified. No unverified current-tree item is marked completed.


---


<a id="part-9"></a>

## Part 9 — Source evidence index


*Source document: `SOURCE_EVIDENCE_INDEX.md`*


# Source evidence index — FQ audit

**Snapshot:** `kodi-dv81-source-audit-20261110-054455.tar.gz`, extracted `fq_audit_source/xbmc/`. Lines reflect this snapshot only.

| Audit | Source location(s) | Confirmed observation |
|---|---|---|
| A1 | `cores/VideoPlayer/VideoColorPolicy.cpp:431–508` | Explicit compatible-base fallback validation |
| A1 | `cores/VideoPlayer/VideoColorPolicy.cpp:779–1222` | Central classified processing selection |
| A1 | `cores/VideoPlayer/VideoColorRenderRequest.h:119–154` | Existing processing request, import/scan/output/fallback/generation fields |
| A2 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.cpp:91–262` | Cumulative S06/S081/S082/S083, independent FEL S084 |
| A2 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderExecutor.cpp:217–225,551–557` | Repeated shared execution admission |
| A2 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameBuilder.cpp:176–205` | S084 branch derives EL requirement; exact primary validation |
| A3 | `cores/VideoPlayer/VideoColorRenderRequest.h:73–116` | Exact P010 representation vs HDR10-only wrapper |
| A3 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameDescription.cpp:310–395,416–442,525–570` | Compatible-base repeated check, padded processed hardware, strict direct extent/crop |
| A3 | `cores/VideoPlayer/VideoSignalEnvelopePolicy.h:614–824` | Format-dependent envelope arms |
| A4 | `cores/VideoPlayer/QualifiedLayeredSourceInputs.cpp:62–129` | BL/EL exact association and lifecycle checks |
| A4 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererLibplacebo.cpp:2513–2552` | GL creates layered resources and reserves layered slots |
| A5 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboBackendFactory.cpp:54–109` | GL software + VAAPI importer creation |
| A5 | `rendering/vulkan/VulkanRuntimeVideoGraph.cpp:650–695` | Vulkan software + VAAPI + Vulkan importer creation |
| A5 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboDmaBufImporter.cpp:58–95` | External image/plane/modifier/sync/capability validation |
| A5 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboFrameImporter.cpp:311–350` | Vulkan decoded picture and execution-context gate |
| A5 | `cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.cpp:506–555` | VAAPI exporter path and exact resource transfer |
| A5 | `rendering/vulkan/VulkanVideoRenderer.cpp:489–510,774–782` | Profile-named processing whitelist; field route rejection |

**Physical evidence:** See `kodi-vulkan-flight-20261109T234848Z-ZiIDd9.tar.zst` for visible-vs-coded geometry failure and earlier flight reports for PQ ticket issues. These flights are runtime evidence for the captured binaries, not the current working tree.


---
