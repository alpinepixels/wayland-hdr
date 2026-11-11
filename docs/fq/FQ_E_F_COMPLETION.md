# FQ-E / FQ-F completion and Stage 11 handover

## Scope and status

This source change completes a shared **field-requirement transport contract** and adds
versioned offline qualification-evidence tooling. It does not add deinterlacing, change
colour policy, alter frame ownership, or qualify a physical format/backend combination.
Profile 7 playback reports remain operator observations. Pixel-correct FEL reconstruction
and its exact output/presentation lineage remain unverified.

VideoFieldProcessingRequirement carries existing source facts (source scan/order,
execution scan/order, nominal cadence and decoder repeat_pict) plus the selected
deinterlace intent and output cadence through the canonical direct and processed request.
It has explicit PROVIDED, NOT_PROVIDED and NOT_APPLICABLE states for exact field-pair
and per-field timestamp facts. These are not fabricated from frame PTS or cadence.
IsStructurallyValidFor means the transport is coherent; HasCompleteRequiredFieldFacts
is the separate completeness check. Neither means a renderer executed a field operation.

## FEL contributor flow

~~~mermaid
flowchart LR
  A[Decoded BL picture identity<br/>epoch + timeline + sequence] --> B[Central VideoColorPolicy]
  B -->|mandatory FEL operation| C[QualifiedVideoResourceSet<br/>BL + EL + RPU; residual REQUIRED]
  C --> D[QualifiedLayeredSourceInputs<br/>exact association + decoder epoch]
  D --> E[QualifiedLayeredPresentationResources<br/>exact leases]
  E --> F[RenderManager canonical request<br/>same primary picture identity]
  F --> G[Libplacebo source builder<br/>exact RPU on primary + EL contributor]
  G --> H[Existing renderer work / GPU completion owner]
  H --> I[Existing output and presentation authority]
~~~

The immutable operation and residual requirement come from the central colour policy. The
existing layered input/resource contracts bind BL and EL to the exact source picture and
decoder epoch. The exact RPU bytes/status/role remain part of that primary picture's colour
metadata and are transported with the same VideoPictureIdentity; there is no separate RPU
identity object, but the existing primary identity is the binding authority. A required FEL
operation cannot be converted to MEL or BL-only processing by the downstream builder:
resource qualification and the existing libplacebo builder checks reject absent or mismatched
required contributors. Compatible-base fallback remains a distinct authorized execution
disposition, not a successful FEL reconstruction.

GPU submission, completion, target reuse and retirement continue to use the existing
renderer work, resource leases and generation contracts. This change adds no completion or
retirement mechanism.

## Field-requirement flow

~~~mermaid
flowchart LR
  A[VideoPicture source scan/order] --> C[RenderManager AddVideoPicture]
  B[VideoPicture execution scan/order<br/>source temporal rate + repeat_pict] --> C
  C --> D[Map selected EINTERLACEMETHOD<br/>to deinterlace intent and output cadence]
  D --> E[VideoFieldProcessingRequirement]
  E --> F[VideoColorRenderRequest]
  E --> G[DirectVideoExecutionAuthorization]
  F --> H[Processed renderer transport]
  G --> I[Direct renderer transport]
~~~

For an interlaced BOB request, the current producer supplies scan/order and source cadence,
but not exact paired-field sequence IDs or a pair of field PTS values. The request preserves
that gap as NOT_PROVIDED and reports incomplete required field facts. A provided pair must
refer to the exact presentation picture, contain both ordinals and opposite field order; a
provided timestamp pair must use one timebase and be strictly ordered. Seek/flush isolation
uses the exact picture epoch and timeline. RenderManager validates its canonical processing
handoff with `ValidateVideoColorRenderRequestTransportFieldAware`, so this requirement reaches
backend admission; the progressive-only validator remains available to paths that explicitly
require progressive execution. This transport change does not grant field execution capability.

The standalone libplacebo path has field-pass identities and bob parameter construction in
RendererFieldRealizationIdentity / PrepareLibplaceboDeinterlaceParams; this is source
capability evidence only. Exact physical interlaced SDR qualification remains outstanding.
The Vulkan R1 preparation path rejects nonzero fieldFlags with FIELD_ROUTE_NOT_R1
(VulkanVideoRenderer::PublishOutputPreparationTarget). Vulkan interlaced execution is
therefore explicitly blocked at that stage; no progressive substitution is claimed.

## Versioned operation signature

tools/vulkan-flight/operation_signature.py defines schema fqop-v1. Its SHA-256 input is
canonical JSON with these allowlisted sections:

| Section | Signed fields |
|---|---|
| processing | colour operation, dynamic-metadata operation, reshape mode, authorized fallback, reconstruction operation |
| contributors | BL/EL/RPU topology and exact-primary RPU binding |
| representation | primary/secondary layout requirement and sample packing class |
| field | scan contract, deinterlace operation, exact pair/timestamp requirements and output cadence |
| output | output encoding and named numerical-envelope rule |
| required_capabilities | sorted renderer/executor capability requirements |

Unknown fields and incomplete descriptors fail closed. Source-format labels, decoded source
identities, decoder/importer names, runtime generations, output-target identities and
presentation IDs are associated evidence; they do not alter the operation signature. Thus
equivalent source labels can share an operation signature while materially different
contributors, representation, field work, output contract or capability requirements cannot.
The signature is descriptive only and is never consulted for runtime admission.

## Offline Stage 11 evidence matrix

~~~bash
python3 tools/vulkan-flight/stage11_operation_matrix.py \
  tools/vulkan-flight/stage11_operation_catalog.json \
  --json-out docs/fq/STAGE11_OPERATION_MATRIX.json \
  --markdown-out docs/fq/STAGE11_OPERATION_MATRIX.md
~~~

Optional exact evidence is supplied as JSONL with --evidence. Every record names one
operation, its exact `fqop-v1` signature, and backend; records for a changed descriptor are
rejected even if an operation ID was reused. REGRESSION requires a passing test ID. EXECUTION requires exact
source, decoder, owner, renderer, work-ticket and target identities. PRESENTATION requires
that same exact source, decoder epoch, runtime owner, renderer generation, work ticket, output
target, target and surface generations, output submission, feedback ID, and an actual PRESENTED
result. VISUAL requires that same lineage plus an explicit observation reference and method.
The analyzer does not infer or promote later levels from earlier ones; discarded feedback
cannot establish PRESENTATION or VISUAL. Missing data remains NOT_ESTABLISHED.

The checked-in catalog covers the five combinations (standalone libplacebo OpenGL with VAAPI
and software; Vulkan with Vulkan Video, VAAPI and software), source families and distinct
operation alternatives. Its backend implementation notes describe source-path presence or
known blocking gates, not qualification. No exact per-operation flight evidence is embedded
in the generated matrix, so execution, presentation and visual levels remain unestablished.
The operator's reported Profile 7 playback on all five combinations is retained only as a
separate playback observation.

Profile 20 is NOT_MODELED: VideoSourceClassification has no Profile 20 case. The catalog
does not invent an operation for it. Profile 8.1's reported playback outlier remains open.
The field-aware row exposes the Vulkan R1 block. The moving FEL image judder near 80 seconds
remains deferred and was not investigated here.

Stage 11 can consume the signature and matrix to identify reusable evidence only when the
operation descriptor and representation requirements match. It must still collect fresh
backend-specific execution, presentation and visual evidence where those levels are absent.
No Stage 11 physical flight was run for this task.

## Verification for this change

- The focused C++ format, field, contributor, libplacebo and Vulkan-contract filter ran
  209 tests from 13 suites: **209 passed**, exit status 0. It includes
  `TestVideoFieldProcessingRequirement.*`, layered source/presentation resource tests,
  renderer-qualified execution, video-colour transport, standalone-libplacebo and Vulkan
  admission/signal-envelope tests, plus the RenderManager interlaced transport regression.
- The `tools/vulkan-flight` Python suite ran **198 tests**, all passed, exit status 0.
- Operation-signature and Stage 11 matrix focused tests are included in that suite. The
  matrix generator reproducibly produced 23 operations, 13 source families and five
  backend/decoder combinations; the checked-in JSON and Markdown match regenerated output.
  It contains zero per-operation flight evidence, so execution, presentation and visual
  states remain `NOT_ESTABLISHED`.
- Release `kodi-test` and `kodi` targets built successfully. The executable was checked
  against the configured FFmpeg 9.0.2 and libplacebo 7.387.0 libraries. No Kodi process or
  physical playback flight was started.
- The two codec picture-format failures and the known Vulkan output-resolver failure
  documented in `docs/STAGE5_COMPLETION.md` were not rerun or changed here. They remain
  unresolved baseline items and are not counted as passing tests.

The previous protected Kodi executable was preserved byte-for-byte at the external
Stage 5 evidence path. The final rebuilt candidate's SHA-256, ELF Build ID and source
provenance are reported with the completion record; they are build-instance evidence,
not physical qualification.
