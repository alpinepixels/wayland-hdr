# FS7 format-substrate qualification ledger

## Scope and qualification semantics

This ledger records executable automated evidence for the current Kodi
format substrate. It is not a capability list inferred from FFmpeg, DRM,
libplacebo, or legacy renderer source.

The dimensions are independent:

| Dimension | Meaning |
|---|---|
| `MODEL_TESTED` | A typed source, packing, resource, or route model is exercised by a test. |
| `IMPORTER_TESTED` | A concrete importer or export/import boundary is exercised successfully or fails closed. |
| `LIFETIME_TESTED` | Ownership, retirement, completion, reuse, or stale-generation behavior is exercised. |
| `FALLBACK_TESTED` | A typed fallback/recovery disposition is exercised; it does not imply replacement presentation. |
| `PRESENTATION_CURRENTNESS_TESTED` | Exact identity, handle, generation, and currentness joins are exercised. |
| `PRODUCTION_ADMITTED` | The live production route explicitly admits the representation; model or test-fixture support alone is insufficient. |

`PROVEN` means the named evidence directly exercises that dimension.
`PARTIAL` means only part of the dimension is covered. `MISSING` means no
current automated evidence was found. `NOT_PRODUCTION_ADMITTED` is used when
the model may describe a representation but the live route deliberately does
not admit it. `NOT_APPLICABLE` means the dimension is not a property of that
row.

## Evidence matrix

| Model / route | Model | Importer | Lifetime | Fallback | Currentness | Production admitted |
|---|---|---|---|---|---|---|
| Software planar 8-bit (`YUV420P`) | `PROVEN` — `SoftwareFrameImporterTest.Planar420422444ImportMatchesQualifiedSourceTopology` | `PROVEN` — `SoftwareFrameImporterTest.Yuv420pNv12AndP010MapOneLeaseToCorrectPlaneCounts` | `PROVEN` — `SoftwareFrameImporterTest.ExactSlotAttachAndRetirementOwnTexturesWithoutSnapshotOwnership` | `PROVEN` — `TestRendererFallbackPolicy.SoftwarePermanentFailuresNeverRequestLowerDecodeResource` | `PROVEN` — `TestRenderManagerRealization.ExactImportedRepresentationAttachesToCurrentOnly` and stale-generation cases | `PARTIAL` — standalone construction installs the software importer, but no media/runtime admission claim is made here |
| Software planar wider storage (`YUV420P10LE`, representative) | `PROVEN` — `SoftwareFrameImporterTest.Planar420422444ImportMatchesQualifiedSourceTopology` | `PROVEN` — `SoftwareFrameImporterTest.PrimaryYuv420p10leUsesThree16BitLsbAlignedPlanes` | `PROVEN` — same exact-slot and importer-retirement evidence | `PROVEN` — typed software-route fallback policy | `PROVEN` — FS5 exact imported-representation currentness evidence | `PARTIAL` — production mapper admission is context-free; GPU allocation and runtime media admission remain separate |
| Software packed/semi-planar P0xx model (`P010`, `P012`, `P016`) | `PROVEN` — `TestSoftwareFrameImporterCapability.DescribesP0xxPackingExactly` | `PROVEN` for the software importer — `SoftwareFrameImporterTest.P0xxImportMatchesQualifiedSourceTopologyAndPacking` | `PARTIAL` — shared software texture/slot mechanics are proven, but each P0xx runtime path is not separately exercised | `PROVEN` — typed software-route policy | `PROVEN` at the generic exact-current join; no format-specific runtime claim | `NOT_PRODUCTION_ADMITTED` as an FS7 production claim; mapper qualification is not runtime/media qualification |
| VAAPI semi-planar 8-bit (`NV12`) | `PROVEN` — `VaapiDmaBufFrameImporterTest.AdapterSeparatesDecodedSemanticsFromPhysicalTransport` | `PROVEN` — `VaapiDmaBufFrameImporterTest.Nv12TwoObjectAndP010SharedObjectPublishExactTwoPlaneBundles` and `OpenGLLibplaceboDmaBufImporterTest.Nv12StagesTwoPlanesBeforePublishingOwnedTextures` | `PROVEN` — exact source lifetime, owned-plane retirement, and slot tests | `PROVEN` — `TestRendererFallbackPolicy.HardwareExternalPermanentFailureRequestsLowerDecodeResource` | `PROVEN` — FS5 realization/currentness and stale slot/context tests | `PROVEN` — `CVaapiDmaBufExportAdapter::CanExport()` explicitly admits `VA_FOURCC_NV12` with `AV_PIX_FMT_NV12` |
| VAAPI semi-planar 10-bit (`P010`) | `PROVEN` — exact sample/storage/shift assertions in `VaapiDmaBufFrameImporterTest.NativeP010SurfaceValidatesQualifiedSourceLayoutWithoutMutation` | `PROVEN` — `VaapiDmaBufFrameImporterTest.AdapterPreservesP010PackingAndImplicitModifier` and `OpenGLLibplaceboDmaBufImporterTest.P010StagesExactStorageAndShift` | `PROVEN` — exact external lifetime transfer and renderer-slot retirement tests | `PROVEN` — typed hardware-external fallback policy | `PROVEN` — exact imported representation and stale-generation evidence | `PROVEN` — `CVaapiDmaBufExportAdapter::CanExport()` explicitly admits `VA_FOURCC_P010` only with `AV_PIX_FMT_P010` |
| External/DMA-BUF object topology | `PROVEN` — qualified source topology assertions | `PROVEN` — `OpenGLLibplaceboDmaBufImporterTest` topology, object-index, modifier, and failure tests | `PROVEN` — owned staging, exact-context retirement, and stale-context tests | `PROVEN` — route failure policy | `PROVEN` — `LibplaceboRendererSlotsTest` generation and resource containment tests | `PROVEN` only for the explicitly admitted NV12/P010 VAAPI route |
| Standalone processing target | `PROVEN` — `TestVideoOutputContractBuilder.ProcessingAndSurfacePrecisionRemainIndependent` | `PROVEN` — `OpenGLLibplaceboRenderTargetTest.CandidatePublishesOneNeutralTextureWithProviderGeneration` | `PROVEN` — replacement, context mismatch, and target retirement tests | `NOT_APPLICABLE` | `PROVEN` — renderer-execution-generation tests | `PROVEN` for the standalone target substrate, not for any physical display/link signal |
| Typed fallback boundary | `PROVEN` — route/resource role model | `NOT_APPLICABLE` | `PROVEN` — fallback never mutates unrelated ownership in RenderManager tests | `PROVEN` — `TestRendererFallbackPolicy` suite, including `HardwareExternalPermanentFailureRequestsLowerDecodeResource` and `NoRouteRequestsLowerDecodeOnlyForImportUnavailability` | `PROVEN` — `TestRenderManagerRealization.ExactRouteFailureIsPublishedAsReadOnlyPolicyEvidence` | `PROVEN` as policy behavior only; a fallback request is not successful replacement presentation |

## Equivalence rationale

`YUV420P` and the wider-storage planar 4:2:0 cases use the same three-plane
software upload and slot ownership mechanism. The wider-storage tests add the
independent sample depth, storage depth, and shift assertions, so a blind
full-lifecycle Cartesian matrix is unnecessary.

`NV12` and `P010` use the same two-plane DMA-BUF object/lifetime machinery.
They are both retained as representatives because P010 additionally proves
the nontrivial `sampleDepth = 10`, `storageDepth = 16`, `bitShift = 6`
packing contract.

The OpenGL/libplacebo importer tests qualify plane/object topology and
resource lifetime mechanics. They do not widen VAAPI production admission.

Generic exact-currentness tests qualify the identity and generation join for
imported resources. FS7 does not duplicate FS5-T's queued, past, stale-handle,
renderer-execution, retirement, flush, and failed-publication scenarios.

## Deferred and unqualified formats

The software mapper can describe several formats that are not thereby
production/media-qualified. In particular:

| Format | Narrow evidence | FS7 production status |
|---|---|---|
| `P012` | Model and software-import packing tests exist | `NOT_PRODUCTION_ADMITTED` as a runtime qualification claim |
| `P016` | Model and software-import packing tests exist | `NOT_PRODUCTION_ADMITTED` as a runtime qualification claim |
| `Y210`, `Y212`, `Y216` | No complete standalone importer/lifetime evidence found | `NOT_PRODUCTION_ADMITTED` |
| `AYUV`, `XYUV`, `Y410`, `Y412`, `Y416` | No complete standalone importer/lifetime evidence found | `NOT_PRODUCTION_ADMITTED` |

The bounded VAAPI production switch admits only NV12 and P010. A generic
format-table addition, legacy renderer path, FFmpeg descriptor, DRM format,
or libplacebo capability must not be treated as admission evidence.

## Legacy separation

`LinuxRendererGL` and `RendererVAAPIGLES` are not authorities for the
standalone qualification rows. Their format or shader paths may be retained
as compatibility/comparison evidence only. The standalone model is sourced
from the standalone libplacebo importer/target providers, VAAPI export
adapter, renderer slots, and current output authorities.

## FS8 boundary

Automated qualification does not equal runtime qualification. A row can be
`PROVEN` across all applicable FS7 dimensions and still remain `UNOBSERVED`
or below `RUNTIME_QUALIFIED` in FS8 until real media exercises the route and
its current presentation behavior.

## FS7 audit result

No missing FS7 invariant required a production change or duplicate test in
the live tree. The existing tests above provide representative coverage for
the distinct software upload, external DMA-BUF import, renderer-slot
lifetime, typed fallback, and exact-currentness mechanisms.
