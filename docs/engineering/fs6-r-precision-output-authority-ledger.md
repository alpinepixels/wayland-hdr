# FS6-R precision/output authority ledger

## Scope

This ledger records the authority audit at the FS6-R starting point and the
small reconciliation completed on 2026-09-03. It deliberately does not claim
compositor, DRM scanout, HDMI-link, or display-received observations that Kodi
does not obtain from a current authoritative producer.

The existing model is retained. `VideoOutputContractBuilder` composes typed
producer snapshots; it does not create a second global output state or promote
requested policy into physical output truth.

## Authority map

| Fact | Production authority | Certainty | Generation/currentness | Automated evidence | Limitation / FS6 status |
|---|---|---|---|---|---|
| Decoded sample/storage depth and bit shift | `VideoPicture` / decoded-image description and codec-specific source metadata | qualified decoded fact when present; otherwise unknown | decoded picture identity and decoder/timeline lifetime | `TestVideoPresentationInfo`; importer topology tests | Not an output precision claim. **COMPLETE** |
| Imported sample/storage depth, bit shift, plane topology | FS5 importer result and `VideoImportedRepresentationObservation` | successful imported representation | picture identity, render handle, renderer execution generation | `TestVideoPresentationInfo.ImportedRepresentationPreservesExactNeutralFacts`; `TestRenderManagerRealization.ExactImportedRepresentationAttachesToCurrentOnly`; importer suites | **COMPLETE** under FS5; no reopening here |
| Processing numeric representation / internal target | standalone `COpenGLLibplaceboRenderTargetProvider` selects a renderable/sampleable `PL_FMT_FLOAT` format with 16-bit minimum component depth; its `LibplaceboRenderTargetDescriptor` is projected into `VideoRenderTargetPreparationProducerFacts` | standalone renderer-produced `RGBA16_FLOAT_OR_BETTER`; exact selected backend format is intentionally not invented | render-target publication generation and execution-context generation | `OpenGLLibplaceboRenderTargetTest.CandidatePublishesOneNeutralTextureWithProviderGeneration`; `TestVideoOutputContractBuilder.ProcessingAndSurfacePrecisionRemainIndependent`; `RendererLibplaceboTest` | LinuxRendererGL's exact `RGBA16_FLOAT` is compatibility-only comparison evidence, not standalone authority. **COMPLETE** |
| Processing target dimensions | renderer target descriptor via `VideoRenderTargetPreparationProducerFacts` | platform/renderer-produced fact | render-target publication and execution-context generations | `TestVideoOutputContractBuilder.BuildsPqContractsFromIndependentAuthorities` | Dimensions describe the target, not the physical surface. **COMPLETE** |
| Presentation/window RGB channel depth | selected EGL config queried by `CWinSystemWaylandEGLContext::ResolveOutputPreparationSurfaceChannelDepth()` and published by the surface producer | platform-observed | EGL/display surface lifetime and surface publication generation | `TestWaylandEglSurfaceCapabilities.QualifyingSdrAndPqReportQueriedDepths`; query-failure and stale-lifetime tests | Alpha is not promoted into RGB semantics. **COMPLETE** |
| Presentation/window component type | EGL inventory capability where queried | platform-observed when query succeeds; otherwise unknown | EGL display/surface lifetime | `TestWaylandEglSurfaceCapabilities.ProductionQueryCopiesExactAttributesAndMasks`; failure tests | Not inferred from HDR mode. **COMPLETE** |
| Presentation surface encoding | output surface producer plus qualified surface transition | committed/prepared according to the specific producer state | surface publication and qualified output generations | `TestQualifiedOutputSurfaceTransition`; `TestWaylandEglSurfaceCapabilities.SuccessfulReplacementPublishesOnlyTheCurrentNewSurface` | Encoding is not a wire-format claim. **COMPLETE** |
| Requested transfer/primaries/matrix/range | `VideoOutputColorState` and policy contract | requested/desired policy only | renderer/display/settings policy generations | `TestVideoOutputContractBuilder.QualifiedSurfaceEncodingComesOnlyFromOutputContract`; coordinator tests | Never reported as active physical output solely from request. **COMPLETE** |
| Committed transfer/primaries/range | active `VideoOutputCoordinator` contract after exact transition/commit | committed Kodi output semantics | authorization, renderer/display/settings, transition and resource generations | `TestVideoOutputCoordinator`; `TestVideoOutputShadow`; active-output tests | Commitment is not compositor or link observation. **COMPLETE** |
| Prepared image-description/resource state | image-description preparation collector/platform | prepared, not committed | collector, transition, request and prepared-resource generations | `TestVideoOutputPreparationCollector`; `TestImageDescriptionPreparation`; `TestActivationMailboxAuthorityTarget` | Preparation alone cannot qualify active output. **COMPLETE** |
| Compositor-observed / accepted active image description | Wayland activation/active-output authority target when its exact promotion protocol reports it | compositor/activation-observed only at the promotion boundary | surface, output, binding, prepared-resource, mailbox and authorization generations | `TestActivationMailboxAuthorityTarget`; `TestQualifiedOutputSurfaceTransition` | No promotion means no compositor-observed fact. **COMPLETE** |
| DRM connector/mode/scanout facts | no trustworthy current producer in this Wayland EGL path | `UNKNOWN_NOT_OBSERVABLE` | n/a; no claim is emitted | negative scope audit; no production DRM probe added | Deliberately unknown. **COMPLETE** |
| Physical-link bit depth | no Kodi authority observing the wire signal | `UNKNOWN_NOT_OBSERVABLE` | n/a | absence is documented and tested by scope, not inferred | No HDMI probing, debugfs parsing, or vendor API. **COMPLETE** |
| Physical-link chroma | no Kodi authority observing the wire signal | `UNKNOWN_NOT_OBSERVABLE` | n/a | absence is documented and tested by scope, not inferred | EGL, Wayland, DRM mode, EDID, and HDR policy do not establish it. **COMPLETE** |
| Physical-link RGB/YCbCr and wire encoding | no Kodi authority observing the wire signal | `UNKNOWN_NOT_OBSERVABLE` | n/a | absence is documented and tested by scope, not inferred | **UNKNOWN_NOT_OBSERVABLE** by design. **COMPLETE** |
| Display-received signal | no Kodi authority | `UNKNOWN_NOT_OBSERVABLE` | n/a | scope audit | Outside Kodi's observed authority. **COMPLETE** |

## Legacy-removal readiness

| Legacy dependency | Classification | Reason |
|---|---|---|
| `LinuxRendererGL` exact target publication | `COMPATIBILITY_ONLY` | It publishes its own exact `RGBA16_FLOAT` target fact for that path; standalone publication no longer depends on it. |
| `RendererVAAPIGLES` or other legacy renderer-local precision/HDR state | `NONE` for the FS6 qualified substrate | No shared FS6 fact is sourced from those renderer classes. |
| Shared processing/presentation target model | `NONE` | `VideoOutputCoordinator`, producer snapshots, and standalone libplacebo target descriptors are renderer-independent at the shared boundary. |

The standalone provider's actual creation request uses libplacebo's finalized
format selection (`PL_FMT_FLOAT`, four components, 16-bit minimum sample depth,
32-bit maximum depth) and only publishes after texture creation succeeds. The
shared model preserves the proven precision class as
`RGBA16_FLOAT_OR_BETTER`; it does not claim that a dynamically selected format
was exactly RGBA16F. The renderer execution/context generations qualify the
publication, so replacement of the standalone renderer invalidates the old
target snapshot.

## Cross-domain invariants

1. `VideoRenderTargetFormat::RGBA16_FLOAT` is processing/render-target
   evidence only. It does not rewrite the selected EGL surface channel depth.
2. EGL RGB channel depth comes from the selected config query. Query failure
   remains unavailable; HDR/SDR policy is not a fallback precision source.
3. Requested policy, prepared image-description resources, committed output
   semantics, compositor promotion, and physical-link realization are separate
   states with separate generations.
4. Replacement, invalidation, and stale-generation checks make old surface or
   output observations ineligible for current truth without manufacturing a
   newer observation.
5. No internal render target, EGL config, Wayland contract, DRM mode, EDID
   capability, or HDR policy is used to infer HDMI wire depth, chroma, or
   RGB/YCbCr encoding.

## FS6 validation

The new cross-domain assertion is:

```text
TestVideoOutputContractBuilder.ProcessingAndSurfacePrecisionRemainIndependent
```

It proves that independently supplied 10-bit/8-bit EGL surface facts do not
change the independently supplied processing target, and that the standalone
precision class is retained without narrowing it to exact RGBA16F. Existing
EGL, output-transition, preparation, activation, coordinator, libplacebo, and
importer tests provide the remaining authority and lifetime evidence listed
above.
