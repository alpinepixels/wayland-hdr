# Vulkan VIDEO_GUI HDR→SDR Live Switching — Phase B/C

Date: 8 November 2026
Status: Design approved in principle; implementation and physical qualification incomplete.

## 0. Objective

Implement seamless HDR PQ → SDR live file switching using the existing correlated VIDEO_GUI lifecycle.

Do not introduce an independent SDR activation mechanism or fall back to REPLACEMENT_TRANSACTION_QUIESCE.

### Physical acceptance

- HDR playback → SDR live switch: continuous SDR frames, without first-frame freeze or buffer-capacity timeout loops.
- Correct SDR BT.709 output and surface image-description unset.
- Exact SDR successor receives accepted PRESENTED feedback.
- PQ predecessor retires through existing ownership obligations.
- Normal stop, SDR GUI colours and clean shutdown (exit 0).

Preserve:
- HDR playback from menu.
- SDR playback from menu.
- HDR→HDR live switching.
- SDR→HDR live switching.
- Seek and ordinary stop.
- Existing SDR_IN_PQ GUI operation.

All physical claims require the executable SHA256/build ID and operator observation.

## 1. Confirmed source findings

The current VIDEO_GUI preparation model is PQ-specific.

HDR→SDR cannot currently prepare an SDR successor through the same chain.

Existing PQ-only restrictions occur in:

1. RenderManager preparation request creation.
2. VideoOutputPreparationRequest::IsValid().
3. VideoOutputPreparationCandidateScope::IsValid().
4. Candidate S/I/T/G collection and preparation.
5. pqVideoCandidateOutput admission.
6. CanPrepareSuccessorWhileActive().
7. VulkanVideoOutputCandidatePreparation::IsValid().
8. VulkanVideoOutputActivationAuthority::IsValid().
9. PrepareOutputActivation().
10. CommitPresentedOutputActivation().

The intended correction is to generalise the existing model using one output-domain contract.

## 2. Preflight findings

### Preparation versus execution

An SDR source can request preparation while the active PQ runtime rejects SDR frame execution.

The qualifiedExecution facts come from the picture's colour policy, independently of the active runtime.

Preparation occurs before SubmitColorOutputSignal(), where execution can be rejected.

Keep preparation eligibility separate from exact frame execution permission.

### Application output intent

The picture's SDR colour policy alone does not establish that SDR physical output is desired.

Only create an SDR VIDEO_GUI preparation request when the application's current output request requires native SDR.

If HDR GUI is selected, retain the existing SDR_IN_PQ bridge and PQ output preparation.

### Same-domain reuse

An SDR request while an appropriate SDR runtime is already active must not create an unnecessary successor.

### Colour transaction conflict

VIDEO_GUI SDR commands also reach ColorManager::ScheduleQualifiedSdrTransition().

The existing direct Vulkan SDR unset path and ColorManager's qualified SDR path must not both mutate the Wayland surface description.

This is an authoritative single-writer requirement.

## 3. Architectural decision — SDR colour authority

CWaylandActiveOutputTransactionCoordinator remains the sole transaction authority for active Wayland output colour-description mutations.

Use the existing ColorManager SDR transaction, including its reservation and native mutation hook.

CWaylandColorManagementSurfaceRestorationTarget::Unset() marshals the native unset_image_description() request.

Vulkan retains:
- Runtime preparation.
- GPU and frame-execution authority.
- Candidate admission.
- Native presentation.
- Physical runtime promotion.

The Wayland surface commit owner retains wl_surface.commit responsibility.

Required milestones:

1. Exact SDR transition reserved.
2. Single native unset_image_description() marshalled.
3. Corresponding wl_surface.commit issued against the correct surface generation and transition ticket.
4. Colour transaction settled against that commit witness.
5. Matching PRESENTED feedback authorises physical runtime promotion.

Unset marshalling alone is not a commit witness.
A surface commit is not proof of physical PRESENTED feedback.

Do not create another native writer or bypass ColorManager.

Before C1, identify the exact Vulkan Wayland commit hook and the means of correlating its commit with the qualified SDR transaction.

The previous audit found no verified Vulkan registration for SetActiveOutputCommitHandler().

If the existing interface lacks the required witness, stop at that boundary and report the minimum safe interface change.

## 4. Shared VIDEO_GUI domain contract

Implement a single ExpectedVideoGuiDomainContract() adjacent to VideoOutputPreparationCandidateScope.

It describes expected output properties; it does not grant ownership or execution authority.

| Facet | PQ domain | SDR domain |
|---|---|---|
| Output target | PQ_BT2020 | SDR_BT709 |
| Desired mode | HDR_PQ | Native SDR mode |
| Surface | PQ / 10-bit | SDR / 8-bit |
| Image description | PREPARED_RESOURCE, generation != 0 | NATIVE_SDR, generation 0 |
| Render target T | PQ_BT2020 | SDR_BT709 |
| GUI G | SDR_IN_PQ | SDR_DIRECT |
| Transfer | PQ | SDR |
| Primaries | BT.2020 | BT.709 |

Confirm the exact SDR output-mode enum and contract before implementation.

Reject unsupported or mismatched domains.

Do not generalise HLG or Dolby Vision as part of this task.

## 5. Mandatory implementation sequence

Execute strictly in order:

B1 → B2 → B3 → B4 → B5 → C1 → C2.

Each stage requires both positive progression and negative authority tests.

Do not start a subsequent stage without evidence for its predecessor.

### B1 — Domain contract

Add ExpectedVideoGuiDomainContract().

Test PQ and SDR output mapping and rejection of unsupported domains.

No change to PQ runtime behaviour.

### B2 — Preparation requests

Generalise VideoOutputPreparationRequest::IsValid().

Extend RenderManager's request creation to native SDR VIDEO_GUI output.

Preserve SameIntent(), source-lifetime and generation authority.

Permit valid preparation even when the current PQ runtime cannot execute the SDR frame.

Preserve SDR_IN_PQ behaviour when the application requests HDR output.

Test advancing SDR pictures within one intent and mismatched/stale requests.

### B3 — Candidate scope, collector and admission

Generalise VideoOutputPreparationCandidateScope and existing S/I/T/G publication and preparation validators using the shared domain contract.

Include the PQ-only pqVideoCandidateOutput admission check.

SDR description is NATIVE_SDR with no fabricated PQ resource.

Exact frame admission at T remains exact.

Test legitimate advancement and foreign target, runtime-owner and colour-domain rejection.

### B4 — Intent consumption and target nomination

Generalise ConsumeVideoOutputPreparationRequest().

When PQ physical output is active and native SDR is desired, nominate the correlated SDR PREPARING target using the existing output authority mechanism.

Do not nominate a successor for legitimate same-domain SDR reuse.

Test cross-domain nomination and same-domain nonreplacement.

### B5 — Successor gate

Generalise CanPrepareSuccessorWhileActive() for a valid domain-changing preparation intent.

Preserve:
- Source epoch and timeline.
- Preparation intent generation.
- Runtime owner identity.
- Policy generations.
- Exact transition correlation.
- Surface and target generations.
- Native activation reservation requirements.

An earlier picture can initiate a shared preparation transaction without granting later pictures execution authority.

Never relax exact-frame admission to intent-level equivalence.

Test HDR→SDR staging, takeover, picture advancement and foreign-correlation rejection.

Stop and report stage evidence before C1.

### C1 — Activation qualification

Generalise VulkanVideoOutputCandidatePreparation and VulkanVideoOutputActivationAuthority for SDR VIDEO_GUI.

Preserve PQ behaviour.

Integrate the single-writer ColorManager SDR transaction.

Establish the exact unset-to-surface-commit witness before considering SDR colour state committed.

Do not claim physical promotion during native preparation.

Test successful preparation, invalid descriptions, stale generations and failure boundaries.

### C2 — Presentation promotion

Generalise CommitPresentedOutputActivation().

Determine HDR/SDR state from the exact presentation output identity rather than assuming every VIDEO_GUI activation is HDR.

Validate SDR_DIRECT and NATIVE_SDR.

Keep SDR_IN_PQ PQ validation unchanged.

Require accepted exact PRESENTED feedback before successor promotion.

Retire the PQ predecessor using existing GPU, WSI, Wayland and runtime lifecycle obligations.

Test successful promotion and prohibited early promotion.

## 6. Regression matrix

| Stage | Positive test | Negative test |
|---|---|---|
| B1 | PQ and SDR contract mappings | Unsupported domain |
| B2 | SDR request, advancing SameIntent pictures | Mismatched description or intent |
| B3 | SDR S/I/T/G preparation and exact T advancement | Foreign runtime or invalid target |
| B4 | PQ→SDR target nomination | Unnecessary same-domain successor |
| B5 | Correlated SDR successor takeover | Foreign correlation or reserved activation |
| C1 | Qualified SDR activation and one unset | Premature or duplicate colour mutation |
| C2 | Exact PRESENTED and predecessor retirement | Stale ticket or early promotion |
| End-to-end | PQ→SDR via existing VIDEO_GUI model | Revocation and incorrect source ownership |

Existing PQ tests must retain their original semantics.

All new blocking predicates require a positive asynchronous progression test as well as a negative rejection test.

## 7. Physical smoke-test handover

Use the built Kodi executable with verified SHA256 and source provenance.

Test:

1. HDR from menu — continuous playback.
2. HDR stop — original SDR GUI colours restored.
3. SDR from menu — continuous playback.
4. HDR→HDR live switch — continuous playback.
5. HDR→SDR live switch — continuous playback and correct colour.
6. SDR→HDR live switch — continuous playback.
7. Seek after switches — frames continue advancing.
8. Menu navigation over video — record whether known shake persists.
9. Normal stop and shutdown — exit 0 and complete retirement.

Capture owner correlation, SDR unset, surface commit and accepted PRESENTED evidence.

Record transition latency empirically; do not impose an arbitrary 5 ms correctness deadline.

Source tests do not establish physical playback qualification.

## 8. Risks and explicitly separate tasks

The following are not authorised for implementation in this task:

- GUI navigation shake.
- General failed-activation rollback.
- Activation-deferral release during player stop.
- Cadence or FEL optimisation.
- General ownership architecture redesign.

If an open dependency prevents safe HDR→SDR implementation, identify it explicitly and stop at the affected stage.

The VIDEO_GUI activation path has previously been PQ-only, so C1/C2 SDR operation must not be assumed hardware-safe from test success.

## 9. Completion and reporting

Reports begin with original objectives:

- HDR→SDR VIDEO_GUI: RESOLVED / UNRESOLVED / NOT TESTED.
- PQ/HDR behaviour preserved: VERIFIED / REGRESSED / NOT TESTED.
- Single-writer colour authority: VERIFIED / UNRESOLVED.
- Physical runtime qualification: VERIFIED / FAILED / NOT TESTED.

Include exact test filters, outcomes, source commits, executable identity, remaining blockers and operator smoke-test instructions.

No claim of COMPLETE until the original acceptance conditions are met.
