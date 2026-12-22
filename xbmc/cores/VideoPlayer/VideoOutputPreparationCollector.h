/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputContractBuilder.h"
#include "VideoColorRenderExecution.h"
#include "VideoRenderers/RendererQualifiedExecution.h"
#include "PresentationTargetIdentity.h"
#include "windowing/RuntimeOutputRequest.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

class CTestRenderManagerFlushAccess;
class CTestVulkanNativeTransportAccess;
class CRenderManager;

namespace KODI::VIDEO
{

class PresentationTargetAuthority;

class TestVideoOutputPreparationCollector_SemanticGenerationExhaustionIsFailureAtomic_Test;

enum class OutputPreparationAvailability
{
  AVAILABLE,
  INCOMPLETE,
  UNSUPPORTED,
};

struct OutputSurfacePreparationPublication
{
  // Producer-owned monotonic ordering used only to accept or reject publications.
  uint64_t publicationGeneration{0};
  OutputPreparationAvailability availability{OutputPreparationAvailability::INCOMPLETE};
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  uint8_t channelDepth{0};
  std::optional<OutputColorRange> range;
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
};

struct OutputImageDescriptionPreparationPublication
{
  // Producer-owned monotonic ordering used only to accept or reject publications.
  uint64_t publicationGeneration{0};
  OutputPreparationAvailability availability{OutputPreparationAvailability::INCOMPLETE};
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  std::optional<OutputColorRange> range;
  OutputPreparationSupport staticMetadata{OutputPreparationSupport::UNSUPPORTED};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
  // Producer-owned identity of one concrete physical prepared-resource lifetime.
  // This is neither publication ordering nor normalized semantic identity.
  uint64_t preparedResourceGeneration{0};
  OutputMetadataPreparationKind kind{OutputMetadataPreparationKind::PREPARED_RESOURCE};
  std::optional<RetainedRuntimeMetadataIdentity> retainedRuntimeMetadata{};
};

struct VideoRenderTargetPreparationPublication
{
  // Collector-facing logical monotonic ordering used only to accept or reject
  // publications. This is independent of the render-target producer's physical
  // publication generation.
  uint64_t publicationGeneration{0};
  OutputPreparationAvailability availability{OutputPreparationAvailability::INCOMPLETE};
  // Exact presentation qualification only; neither field is a semantic generation.
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  // Renderer-context qualification only; it is not a semantic generation.
  uint64_t executionContextGeneration{0};
  OutputEncoding encoding{OutputEncoding::INVALID};
  std::optional<OutputColorRange> range;
  uint32_t allocationWidth{0};
  uint32_t allocationHeight{0};
  VideoRenderTargetFormat format{VideoRenderTargetFormat::RGBA16_FLOAT};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
  // SYSTEM_NEUTRAL startup qualification has no frame identity by design.
  bool systemNeutral{false};
};

struct GuiCompositePreparationPublication
{
  // Producer-owned monotonic ordering used only to accept or reject publications.
  uint64_t publicationGeneration{0};
  OutputPreparationAvailability availability{OutputPreparationAvailability::INCOMPLETE};
  GuiCompositeEncoding encoding{GuiCompositeEncoding::SDR_DIRECT};
  float sdrReferenceWhiteNits{0.0F};
  std::optional<OutputColorRange> range;
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
  // Exact backend GUI resource identity for modern GUI preparation. Zero is
  // only the explicit legacy compatibility publication.
  uint64_t preparedResourceGeneration{0};
};

enum class OutputPreparationPublicationStatus
{
  PUBLISHED,
  UNCHANGED,
  STALE,
  INVALID,
  LIFECYCLE_CLOSED,
  GENERATION_EXHAUSTED,
};

struct OutputPreparationPublicationResult
{
  OutputPreparationPublicationStatus status{OutputPreparationPublicationStatus::INVALID};
  // Collector-owned normalized contract identity. This is the generation copied into the final
  // VideoOutputAdapterPreparation and advances only when semantic facts change.
  uint64_t semanticGeneration{0};
  // Exact producer ordering value considered by the collector.
  uint64_t publicationGeneration{0};
};

enum class VideoOutputPreparationStatus
{
  VALID,
  INVALID_AUTHORIZATION,
  INVALID_OUTPUT_STATE,
  MISSING_SURFACE,
  MISSING_OUTPUT_METADATA,
  MISSING_RENDER_TARGET,
  MISSING_GUI,
  INCOMPLETE_SURFACE,
  INCOMPLETE_OUTPUT_METADATA,
  INCOMPLETE_RENDER_TARGET,
  INCOMPLETE_GUI,
  UNSUPPORTED_SURFACE,
  UNSUPPORTED_OUTPUT_METADATA,
  UNSUPPORTED_RENDER_TARGET,
  UNSUPPORTED_GUI,
  STALE_RENDER_TARGET,
  INCOHERENT_FACTS,
  STATIC_METADATA_UNSUPPORTED,
  NATIVE_HLG_UNSUPPORTED,
  WAITING_CURRENT_RENDER_TARGET,
};

struct VideoOutputPreparationResult
{
  VideoOutputPreparationStatus status{VideoOutputPreparationStatus::INCOHERENT_FACTS};
  VideoOutputAdapterPreparation preparation;

  [[nodiscard]] bool IsValid() const { return status == VideoOutputPreparationStatus::VALID; }
};

enum class OutputPreparationComponentMask : uint8_t
{
  NONE = 0,
  SURFACE = 1 << 0,
  OUTPUT_METADATA = 1 << 1,
  RENDER_TARGET = 1 << 2,
  GUI = 1 << 3,
};

// Exact scope for the single in-flight candidate tuple. This is qualification
// provenance only: it neither changes the ACTIVE output tuple nor grants
// presentation authority. OutputTransitionCorrelation is attached only after
// the complete tuple has produced a coordinator request.
struct VideoOutputPreparationCandidateScope
{
  VideoPictureIdentity sourceIdentity;
  uint64_t intentGeneration{0};
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  PresentationTargetGeneration presentationGeneration;
  PresentationTargetIdentity presentationIdentity;
  OutputOwnerInstanceIdentity runtimeCandidateOwner;
  uint64_t runtimeGeneration{0};
  OutputPolicyGenerationIdentity outputPolicy;
  OutputEnvironmentIdentity outputEnvironment;
  uint64_t executionContextGeneration{0};
  uint64_t imageDescriptionResourceGeneration{0};
  VideoOutputColorState desiredOutputState;
  // VideoPlayer stores only the exact, immutable native transport witness.
  // The Vulkan/Wayland owner must validate the real Gamescope control report,
  // named HDR10 WSI format, surface and output metadata before issuing it.
  struct GamescopeWsiHdr10Witness
  {
    uint64_t connectionGeneration{};
    uint64_t outputGeneration{};
    uint64_t controlBindingGeneration{};
    uint64_t controlDisplayInfoGeneration{};
    uint64_t transportSurfaceGeneration{};
    uint64_t surfaceGeneration{};
    uint64_t drawableGeneration{};
    OutputOwnerInstanceIdentity runtimeOwner;
    uint64_t runtimeGeneration{};
    uint64_t executionContextGeneration{};
    OutputPolicyGenerationIdentity outputPolicy;
    OutputEnvironmentIdentity outputEnvironment;

    [[nodiscard]] bool Matches(const VideoOutputPreparationCandidateScope& scope) const noexcept
    {
      return connectionGeneration != 0 && outputGeneration != 0 &&
             controlBindingGeneration != 0 && controlDisplayInfoGeneration != 0 &&
             transportSurfaceGeneration != 0 &&
             surfaceGeneration == scope.presentationIdentity.surface.generation &&
             drawableGeneration == scope.presentationIdentity.drawable.value &&
             runtimeOwner == scope.runtimeCandidateOwner &&
             runtimeGeneration == scope.runtimeGeneration &&
             executionContextGeneration == scope.executionContextGeneration &&
             outputPolicy == scope.outputPolicy &&
             outputEnvironment == scope.outputEnvironment;
    }
    friend bool operator==(const GamescopeWsiHdr10Witness&,
                           const GamescopeWsiHdr10Witness&) = default;
  };
  std::optional<GamescopeWsiHdr10Witness> gamescopeWsiHdr10{};

  // Physical SDR transport evidence, not an HDR metadata preparation resource.
  // The native owner must validate this exact description against the enclosing
  // candidate identity. It does not authorize attachment or presentation.
  struct NativeLinearSdrWitness
  {
    uint64_t descriptionResourceGeneration{};
    uint32_t referenceWhiteNits{}; // exact integer protocol value
    float logicalReferenceWhiteNits{}; // exact unquantized policy value

    [[nodiscard]] bool IsValid() const noexcept
    {
      return descriptionResourceGeneration != 0 && referenceWhiteNits != 0 &&
             LinearSdrWireReferenceWhiteNits(logicalReferenceWhiteNits) == referenceWhiteNits;
    }
    [[nodiscard]] bool MatchesReferenceWhite(float white) const noexcept
    {
      return IsValid() && white == logicalReferenceWhiteNits;
    }
    friend bool operator==(const NativeLinearSdrWitness&, const NativeLinearSdrWitness&) = default;
  };
  std::optional<NativeLinearSdrWitness> nativeLinearSdr{};
  // Physical storage of the logical PQ domain. The candidate's single PQ image-description
  // resource (imageDescriptionResourceGeneration) is then the ext_linear BT.2020 description of
  // FP16 storage. Logical metadata, processing and GUI semantics are unchanged.
  bool nativeLinearHdr{false};

  [[nodiscard]] bool IsValid() const noexcept;
  friend bool operator==(const VideoOutputPreparationCandidateScope& left,
                         const VideoOutputPreparationCandidateScope& right)
  {
    return left.sourceIdentity.epoch == right.sourceIdentity.epoch &&
           left.sourceIdentity.sequence == right.sourceIdentity.sequence &&
           left.sourceIdentity.timelineGeneration == right.sourceIdentity.timelineGeneration &&
           left.intentGeneration == right.intentGeneration &&
           left.rendererGeneration == right.rendererGeneration &&
           left.displayGeneration == right.displayGeneration &&
           left.settingsGeneration == right.settingsGeneration &&
           left.presentationGeneration == right.presentationGeneration &&
           left.presentationIdentity == right.presentationIdentity &&
           left.runtimeCandidateOwner == right.runtimeCandidateOwner &&
           left.runtimeGeneration == right.runtimeGeneration &&
           left.outputPolicy.authorityIdentity == right.outputPolicy.authorityIdentity &&
           left.outputPolicy.generation == right.outputPolicy.generation &&
           left.outputEnvironment == right.outputEnvironment &&
           left.executionContextGeneration == right.executionContextGeneration &&
           left.imageDescriptionResourceGeneration == right.imageDescriptionResourceGeneration &&
           left.gamescopeWsiHdr10 == right.gamescopeWsiHdr10 &&
           left.nativeLinearSdr == right.nativeLinearSdr &&
           left.nativeLinearHdr == right.nativeLinearHdr &&
           left.desiredOutputState.encoding == right.desiredOutputState.encoding &&
           left.desiredOutputState.mode == right.desiredOutputState.mode &&
           left.desiredOutputState.renderTarget.mode == right.desiredOutputState.renderTarget.mode &&
           left.desiredOutputState.renderTarget.minimumLuminanceNits ==
               right.desiredOutputState.renderTarget.minimumLuminanceNits &&
           left.desiredOutputState.renderTarget.peakLuminanceNits ==
               right.desiredOutputState.renderTarget.peakLuminanceNits &&
           left.desiredOutputState.renderTarget.luminanceSource ==
               right.desiredOutputState.renderTarget.luminanceSource &&
           left.desiredOutputState.outputSignal.decision ==
               right.desiredOutputState.outputSignal.decision &&
           left.desiredOutputState.outputSignal.equivalence ==
               right.desiredOutputState.outputSignal.equivalence &&
           HasSameStaticHdrMetadata(left.desiredOutputState.outputSignal.staticMetadata,
                                    right.desiredOutputState.outputSignal.staticMetadata);
  }
};

//! Shared VIDEO_GUI output-domain expectations. This is a contract for validating prepared
//! facts; it grants neither target ownership nor frame execution/presentation authority.
struct VideoGuiOutputDomainContract
{
  OutputEncoding targetEncoding{OutputEncoding::INVALID};
  VideoOutputMode outputMode{VideoOutputMode::INVALID};
  OutputSurfaceEncoding surfaceEncoding{OutputSurfaceEncoding::SDR};
  uint8_t surfaceChannelDepth{0};
  OutputMetadataPreparationKind metadataKind{OutputMetadataPreparationKind::PREPARED_RESOURCE};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  GuiCompositeEncoding guiEncoding{GuiCompositeEncoding::SDR_DIRECT};
  bool imageDescriptionResourceRequired{false};
};

enum class VideoGuiTargetFactsDomainResult
{
  MATCH,
  TARGET_FACTS_UNAVAILABLE,
  TARGET_DOMAIN_MISMATCH,
};

[[nodiscard]] constexpr VideoGuiTargetFactsDomainResult ClassifyVideoGuiTargetFactsDomain(
    OutputPreparationAvailability availability,
    OutputEncoding targetEncoding,
    OutputEncoding expectedEncoding) noexcept
{
  if (availability != OutputPreparationAvailability::AVAILABLE)
    return VideoGuiTargetFactsDomainResult::TARGET_FACTS_UNAVAILABLE;
  return targetEncoding == expectedEncoding ? VideoGuiTargetFactsDomainResult::MATCH
                                            : VideoGuiTargetFactsDomainResult::TARGET_DOMAIN_MISMATCH;
}

//! Only the exact Gamescope witness can select the WSI-owned PQ preparation
//! contract. Default calls retain the existing Kodi-owned PQ and native SDR paths.
//! This semantic distinction grants no swapchain, frame or presentation authority.
[[nodiscard]] constexpr std::optional<VideoGuiOutputDomainContract>
ExpectedVideoGuiDomainContract(OutputEncoding encoding,
                               VideoOutputMode mode,
                               bool gamescopeWsiHdr10 = false) noexcept
{
  if (encoding == OutputEncoding::PQ_BT2020 && mode == VideoOutputMode::HDR_PQ)
    return VideoGuiOutputDomainContract{OutputEncoding::PQ_BT2020,
                                        VideoOutputMode::HDR_PQ,
                                        OutputSurfaceEncoding::PQ,
                                        10,
                                        gamescopeWsiHdr10
                                            ? OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10
                                            : OutputMetadataPreparationKind::PREPARED_RESOURCE,
                                        OutputColorPrimaries::BT2020,
                                        OutputColorTransfer::PQ,
                                        GuiCompositeEncoding::SDR_IN_PQ,
                                        !gamescopeWsiHdr10};
  if (!gamescopeWsiHdr10 && encoding == OutputEncoding::SDR_BT709 &&
      mode == VideoOutputMode::SDR)
    return VideoGuiOutputDomainContract{OutputEncoding::SDR_BT709,
                                        VideoOutputMode::SDR,
                                        OutputSurfaceEncoding::SDR,
                                        8,
                                        OutputMetadataPreparationKind::NATIVE_SDR,
                                        OutputColorPrimaries::BT709,
                                        OutputColorTransfer::SDR,
                                        GuiCompositeEncoding::SDR_DIRECT,
                                        false};
  return std::nullopt;
}

// The storage representation changes the physical surface facts, not the
// logical SDR domain or its semantic metadata preparation kind.
[[nodiscard]] inline std::optional<VideoGuiOutputDomainContract>
ExpectedVideoGuiDomainContract(const VideoOutputPreparationCandidateScope& scope) noexcept
{
  auto contract = ExpectedVideoGuiDomainContract(scope.desiredOutputState.encoding,
                                                  scope.desiredOutputState.mode,
                                                  scope.gamescopeWsiHdr10.has_value());
  if (scope.nativeLinearSdr)
  {
    if (!contract || scope.gamescopeWsiHdr10 ||
        contract->surfaceEncoding != OutputSurfaceEncoding::SDR ||
        scope.presentationIdentity.output.range != OutputColorRange::FULL ||
        !scope.nativeLinearSdr->IsValid())
      return std::nullopt;
    contract->surfaceChannelDepth = 16;
  }
  if (scope.nativeLinearHdr)
  {
    if (!contract || scope.gamescopeWsiHdr10 || scope.nativeLinearSdr ||
        contract->surfaceEncoding != OutputSurfaceEncoding::PQ ||
        !contract->imageDescriptionResourceRequired ||
        scope.presentationIdentity.output.range != OutputColorRange::FULL)
      return std::nullopt;
    contract->surfaceChannelDepth = 16;
  }
  return contract;
}

enum class VideoGuiTargetNomination
{
  REJECT,
  REUSE_ACTIVE_DOMAIN,
  NOMINATE_SUCCESSOR,
};

//! Classifies whether a qualified VIDEO_GUI preparation request needs a fresh physical target.
//! This is route selection only; it grants no target, execution or presentation authority.
//! activeOutputEnvironmentCurrent states whether the active runtime was realized for the
//! currently published output environment. A same-domain SDR runtime realized for an older
//! environment (for example before a display mode change) cannot execute environment-exact
//! video, so it is replaced through the same successor route as a cross-domain change.
[[nodiscard]] inline VideoGuiTargetNomination ClassifyVideoGuiTargetNomination(
    const VideoGuiOutputDomainContract& desired,
    const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest,
    OutputSurfaceEncoding activeEncoding,
    OutputColorPrimaries activePrimaries,
    bool activeOutputEnvironmentCurrent) noexcept
{
  using KODI::WINDOWING::RuntimeOutputDomain;
  using KODI::WINDOWING::RuntimeOutputParticipants;
  if (!applicationRequest.IsValid() ||
      applicationRequest.participants != RuntimeOutputParticipants::VIDEO_GUI)
    return VideoGuiTargetNomination::REJECT;

  if (!desired.imageDescriptionResourceRequired)
  {
    if (applicationRequest.domain != RuntimeOutputDomain::SDR)
      return VideoGuiTargetNomination::REJECT;
    if (activeEncoding == OutputSurfaceEncoding::SDR &&
        activePrimaries == OutputColorPrimaries::BT709)
      return activeOutputEnvironmentCurrent ? VideoGuiTargetNomination::REUSE_ACTIVE_DOMAIN
                                            : VideoGuiTargetNomination::NOMINATE_SUCCESSOR;
    if (activeEncoding == OutputSurfaceEncoding::PQ &&
        activePrimaries == OutputColorPrimaries::BT2020)
      return VideoGuiTargetNomination::NOMINATE_SUCCESSOR;
    return VideoGuiTargetNomination::REJECT;
  }

  if (applicationRequest.domain != RuntimeOutputDomain::HDR)
    return VideoGuiTargetNomination::REJECT;
  if ((activeEncoding == OutputSurfaceEncoding::SDR &&
       activePrimaries == OutputColorPrimaries::BT709) ||
      (activeEncoding == OutputSurfaceEncoding::PQ &&
       activePrimaries == OutputColorPrimaries::BT2020))
    return VideoGuiTargetNomination::NOMINATE_SUCCESSOR;
  return VideoGuiTargetNomination::REJECT;
}

inline bool VideoOutputPreparationCandidateScope::IsValid() const noexcept
{
  const bool gamescope = gamescopeWsiHdr10.has_value();
  const auto contract = ExpectedVideoGuiDomainContract(*this);
  return contract && (!gamescope || gamescopeWsiHdr10->Matches(*this)) &&
         sourceIdentity.IsPresentationAdmissible() && intentGeneration != 0 &&
         rendererGeneration != 0 && displayGeneration != 0 && settingsGeneration != 0 &&
         presentationGeneration.IsValid() && presentationIdentity.IsValid() &&
         runtimeCandidateOwner.IsValid() && runtimeGeneration != 0 && outputPolicy.IsValid() &&
         outputEnvironment.IsValid() && executionContextGeneration != 0 &&
         ((contract->imageDescriptionResourceRequired &&
           imageDescriptionResourceGeneration != 0) ||
          (!contract->imageDescriptionResourceRequired &&
           imageDescriptionResourceGeneration == 0)) &&
         presentationIdentity.output.surfaceEncoding == contract->surfaceEncoding &&
         presentationIdentity.output.primaries == contract->primaries &&
         presentationIdentity.output.transfer == contract->transfer &&
         presentationIdentity.output.targetEncoding == contract->targetEncoding &&
         IsVideoColorOutputStateValid(desiredOutputState) &&
         desiredOutputState.encoding == contract->targetEncoding &&
         desiredOutputState.mode == contract->outputMode &&
         (contract->imageDescriptionResourceRequired || gamescope ||
          (!desiredOutputState.outputSignal.staticMetadata.masteringDisplay &&
           !desiredOutputState.outputSignal.staticMetadata.contentLight)) &&
         (!gamescope ||
          ((desiredOutputState.outputSignal.decision == OutputStaticMetadataDecision::OMIT &&
            desiredOutputState.outputSignal.equivalence == OutputMetadataEquivalence::NOT_PROVEN &&
            !desiredOutputState.outputSignal.staticMetadata.masteringDisplay &&
            !desiredOutputState.outputSignal.staticMetadata.contentLight) ||
           (desiredOutputState.outputSignal.decision ==
                OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE &&
            desiredOutputState.outputSignal.equivalence != OutputMetadataEquivalence::NOT_PROVEN &&
            desiredOutputState.outputSignal.staticMetadata.masteringDisplay &&
            desiredOutputState.outputSignal.staticMetadata.contentLight &&
            desiredOutputState.outputSignal.staticMetadata.IsStructurallyValid())));
}

// The Gamescope WSI HDR10 tuple has no Kodi-owned image-description resource. This
// predicate validates the exact candidate-owned transport witness and PQ preparation; it
// does not grant native WSI activation or permit metadata fabrication.
[[nodiscard]] inline bool IsGamescopeWsiHdr10MetadataWithoutDescription(
    const VideoOutputPreparationCandidateScope& scope,
    const OutputImageDescriptionPreparation& metadata) noexcept
{
  return scope.IsValid() && scope.gamescopeWsiHdr10.has_value() &&
         scope.imageDescriptionResourceGeneration == 0 &&
         metadata.kind == OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10 &&
         metadata.generation != 0 && metadata.preparedResourceGeneration == 0 &&
         metadata.encoding == OutputSurfaceEncoding::PQ &&
         metadata.primaries == OutputColorPrimaries::BT2020 &&
         metadata.transfer == OutputColorTransfer::PQ &&
         metadata.staticMetadata == OutputPreparationSupport::SUPPORTED &&
         metadata.nativeHlg == OutputPreparationSupport::UNSUPPORTED;
}

// Immutable proof that one exact frame was admitted on this candidate route. The frame handle
// owns its lifetime; this value is copied with that frame, not registered in an independent map.
struct CandidateFrameExecutionAuthorization
{
  VideoOutputPreparationCandidateScope candidateScope;
  RendererOutputExecutionBinding executionBinding;
  VideoPictureIdentity frameIdentity;
  RenderFrameHandle frameHandle;
  uint64_t rendererLifecycleGeneration{0};
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
  std::optional<VideoOutputProcessingIntent> processingIntent;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return candidateScope.IsValid() && executionBinding.IsValid() &&
           frameIdentity.IsPresentationAdmissible() && frameHandle.HasGeneration() &&
           candidateScope.sourceIdentity.epoch == frameIdentity.epoch &&
           candidateScope.sourceIdentity.timelineGeneration == frameIdentity.timelineGeneration &&
           candidateScope.sourceIdentity.sequence <= frameIdentity.sequence &&
           rendererLifecycleGeneration != 0 &&
           rendererGeneration == candidateScope.rendererGeneration &&
           rendererExecutionGeneration != 0 &&
           executionBinding.owner == candidateScope.runtimeCandidateOwner &&
           executionBinding.runtimeGeneration == candidateScope.runtimeGeneration &&
           executionBinding.outputPolicy == candidateScope.outputPolicy &&
           executionBinding.outputEnvironment == candidateScope.outputEnvironment &&
           executionBinding.executionContextGeneration ==
               candidateScope.executionContextGeneration &&
           executionBinding.presentationGeneration == candidateScope.presentationGeneration &&
           executionBinding.presentationIdentity == candidateScope.presentationIdentity &&
           executionBinding.imageDescriptionResourceGeneration ==
               candidateScope.imageDescriptionResourceGeneration &&
           (!processingIntent ||
            (processingIntent->IsValid() &&
            processingIntent->sourceRequirement.sourceEpoch == frameIdentity.epoch &&
            processingIntent->sourceRequirement.sourceSequence <= frameIdentity.sequence &&
            processingIntent->sourceRequirement.timelineGeneration ==
                 frameIdentity.timelineGeneration &&
             processingIntent->sourceRequirement.rendererLifecycleGeneration ==
                 rendererLifecycleGeneration &&
             processingIntent->sourceRequirement.rendererExecutionGeneration ==
                 rendererExecutionGeneration &&
             processingIntent->sourceRequirement.rendererPolicyGeneration == rendererGeneration &&
             processingIntent->sourceRequirement.displayPolicyGeneration ==
                 candidateScope.displayGeneration &&
             processingIntent->sourceRequirement.settingsPolicyGeneration ==
                 candidateScope.settingsGeneration &&
             processingIntent->outputEnvironment == candidateScope.outputEnvironment));
  }
  friend bool operator==(const CandidateFrameExecutionAuthorization&,
                         const CandidateFrameExecutionAuthorization&) = default;
};

[[nodiscard]] inline bool HasSameCandidateOutputEnvironment(
    const VideoOutputPreparationCandidateScope& left,
    const VideoOutputPreparationCandidateScope& right) noexcept
{
  auto normalizedRight = right;
  normalizedRight.sourceIdentity = left.sourceIdentity;
  normalizedRight.intentGeneration = left.intentGeneration;
  return left.IsValid() && right.IsValid() && normalizedRight == left;
}

// Exact pre-correlation authority for a non-video runtime output candidate.
// It binds the generic GUI-only output tuple to the request and staged runtime;
// it does not grant presentation permission or replace PTA/coordinator state.
struct RuntimeOutputCandidateScope
{
  KODI::WINDOWING::RuntimeOutputRequest request;
  PresentationTargetGeneration presentationGeneration;
  PresentationTargetIdentity presentationIdentity;
  OutputOwnerInstanceIdentity runtimeCandidateOwner;
  uint64_t runtimeGeneration{};
  OutputPolicyGenerationIdentity outputPolicy;
  OutputEnvironmentIdentity outputEnvironment;
  uint64_t surfaceResourceGeneration{};
  uint64_t imageDescriptionResourceGeneration{};
  // Exact composition target-pool generation used for runtime qualification. The separate
  // GUI_COMPOSITE owner binding is keyed by runtimeGeneration, which identifies the candidate's
  // graph owner rather than reusing this pool-local generation as an owner identity.
  uint64_t guiResourceGeneration{};
  uint32_t outputWidth{};
  uint32_t outputHeight{};
  uint64_t executionContextGeneration{};
  // Keep the semantic SDR metadata resource absent; seal the physical description separately.
  std::optional<VideoOutputPreparationCandidateScope::NativeLinearSdrWitness> nativeLinearSdr{};
  // FP16 linear storage of the logical PQ domain; see VideoOutputPreparationCandidateScope.
  bool nativeLinearHdr{false};

  [[nodiscard]] bool IsValid() const noexcept
  {
    const bool linearWitnessValid = (!nativeLinearSdr ||
        (request.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
         presentationIdentity.output.range == OutputColorRange::FULL &&
         nativeLinearSdr->IsValid())) &&
        (!nativeLinearHdr ||
         (request.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR && !nativeLinearSdr &&
          presentationIdentity.output.range == OutputColorRange::FULL));
    const bool imageDescriptionRequirementMatches =
        request.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR
            ? imageDescriptionResourceGeneration != 0 &&
                  presentationIdentity.output.surfaceEncoding == OutputSurfaceEncoding::PQ &&
                  presentationIdentity.output.primaries == OutputColorPrimaries::BT2020 &&
                  presentationIdentity.output.transfer == OutputColorTransfer::PQ &&
                  presentationIdentity.output.targetEncoding == OutputEncoding::PQ_BT2020
            : request.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR
                  ? imageDescriptionResourceGeneration == 0 &&
                        presentationIdentity.output.surfaceEncoding == OutputSurfaceEncoding::SDR &&
                        presentationIdentity.output.primaries == OutputColorPrimaries::BT709 &&
                        presentationIdentity.output.transfer == OutputColorTransfer::SDR &&
                        presentationIdentity.output.targetEncoding == OutputEncoding::SDR_BT709
                  : false;
    return request.IsValid() &&
           request.participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
           presentationGeneration.IsValid() && presentationIdentity.IsValid() &&
           runtimeCandidateOwner.IsValid() && runtimeGeneration != 0 && outputPolicy.IsValid() &&
           outputEnvironment.IsValid() && surfaceResourceGeneration != 0 &&
           imageDescriptionRequirementMatches && linearWitnessValid && guiResourceGeneration != 0 &&
           outputWidth != 0 && outputHeight != 0 && executionContextGeneration != 0;
  }
  friend bool operator==(const RuntimeOutputCandidateScope&,
                         const RuntimeOutputCandidateScope&) = default;
};

class VideoOutputPreparationCollector
{
public:
  // publicationGeneration orders producer updates; semanticGeneration identifies normalized
  // contracts; preparedResourceGeneration identifies one exact immutable metadata resource;
  // executionContextGeneration qualifies the renderer context; identity and handle qualify one
  // exact presentation. None of these authorities may substitute for another.
  [[nodiscard]] OutputPreparationPublicationResult PublishSurface(
      const OutputSurfacePreparationPublication& publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishImageDescription(
      const OutputImageDescriptionPreparationPublication& publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishRenderTarget(
      const VideoRenderTargetPreparationPublication& publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishGui(
      const GuiCompositePreparationPublication& publication);

  [[nodiscard]] VideoOutputPreparationResult Prepare(
      const OutputPresentationAuthorization& authorization,
      const VideoOutputColorState& desiredOutput,
      uint64_t executionContextGeneration,
      std::optional<OutputEnvironmentSnapshot> outputEnvironment = std::nullopt) const;

  // Opportunistic ACTIVE adapter evaluation is not a claim that the stored
  // frame-local T publication still qualifies the selected picture.
  [[nodiscard]] VideoOutputPreparationResult PrepareForCurrentTarget(
      const OutputPresentationAuthorization& authorization,
      const VideoOutputColorState& desiredOutput,
      std::optional<OutputEnvironmentSnapshot> outputEnvironment = std::nullopt) const;

  // Exact frame qualification for command construction. This intentionally
  // checks only the render-target authority; surface/metadata/gui lifetimes are
  // independent and must not be republished merely because the frame changed.
  [[nodiscard]] bool HasExactRenderTargetQualification(
      const OutputPresentationAuthorization& authorization,
      uint64_t executionContextGeneration) const;

  // A candidate's S/I/G preparation is output-environment scoped, while its
  // render target is exact to one picture. Retarget only that frame-local T
  // fact when a compatible newer picture joins the same candidate.
  void ClearRenderTarget() noexcept { m_target.reset(); }

  [[nodiscard]] std::optional<OutputSurfacePreparationPublication>
  StoredSurfacePreparation() const;
  [[nodiscard]] std::optional<uint64_t> StoredRenderTargetExecutionContextGeneration() const;
  [[nodiscard]] OutputPreparationComponentMask StoredComponentMask() const;
  [[nodiscard]] size_t StoredComponentCount() const;

private:
  friend class TestVideoOutputPreparationCollector_SemanticGenerationExhaustionIsFailureAtomic_Test;
  friend class ::CTestRenderManagerFlushAccess;
  friend class ::CTestVulkanNativeTransportAccess;

  template<typename Publication>
  struct Record
  {
    Publication publication;
    // Collector-owned normalized contract identity. It advances only for semantic changes and is
    // the component generation copied into VideoOutputAdapterPreparation.
    uint64_t semanticGeneration{0};
  };

  template<typename Publication, typename Equal>
  [[nodiscard]] OutputPreparationPublicationResult PublishRecord(
      const Publication& publication,
      std::optional<Record<Publication>>& record,
      Equal sameSemantics);

  std::optional<Record<OutputSurfacePreparationPublication>> m_surface;
  std::optional<Record<OutputImageDescriptionPreparationPublication>> m_metadata;
  std::optional<Record<VideoRenderTargetPreparationPublication>> m_target;
  std::optional<Record<GuiCompositePreparationPublication>> m_gui;

  void SetSemanticGenerationsForTest(uint64_t surface,
                                     uint64_t metadata,
                                     uint64_t target,
                                     uint64_t gui)
  {
    if (m_surface)
      m_surface->semanticGeneration = surface;
    if (m_metadata)
      m_metadata->semanticGeneration = metadata;
    if (m_target)
      m_target->semanticGeneration = target;
    if (m_gui)
      m_gui->semanticGeneration = gui;
  }
};

// Application-lifetime owner for output-preparation facts. RenderManager is
// a participant in this authority, not the owner of its semantic history.
class VideoOutputPreparationAuthority final
{
public:
  [[nodiscard]] OutputPreparationPublicationResult PublishSurface(
      const OutputSurfacePreparationPublication& publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishImageDescription(
      const OutputImageDescriptionPreparationPublication& publication);
  // Seed an empty metadata slot only when the complete recovered S/I/T/G tuple
  // describes the exact committed output. No partial metadata adoption on mismatch.
  [[nodiscard]] bool PublishRetainedRuntimeMetadata(
      OutputImageDescriptionPreparationPublication publication,
      const OutputPresentationAuthorization& authorization,
      const VideoOutputPolicyContract& policy,
      uint64_t executionContextGeneration,
      const VideoOutputContracts& committed);
  // Requalify the unchanged active PQ target after a timeline reset, with an exact current
  // frame ticket and retained physical metadata witness. Commit T and I atomically only if
  // the complete reconstructed tuple equals the drawable active output contract.
  [[nodiscard]] bool PublishRetainedPqTimelineOutput(
      VideoRenderTargetPreparationPublication target,
      OutputImageDescriptionPreparationPublication metadata,
      const OutputPresentationAuthorization& authorization,
      const VideoOutputPolicyContract& policy,
      uint64_t executionContextGeneration,
      const VideoOutputContracts& committed);
  [[nodiscard]] OutputPreparationPublicationResult PublishRenderTarget(
      const VideoRenderTargetPreparationPublication& publication);
  // Assigns the next application-lifetime render-target publication generation atomically with
  // publication. Gaps are permitted: a candidate may be published for preparation and later
  // fail output realization without reusing its ordering value.
  [[nodiscard]] OutputPreparationPublicationResult PublishFrameRenderTarget(
      const PresentationTargetAuthority& targets,
      const VideoPresentationWorkTicket& ticket,
      const CandidateFrameExecutionAuthorization* candidate,
      VideoRenderTargetPreparationPublication publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishNextRenderTarget(
      VideoRenderTargetPreparationPublication publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishGui(
      const GuiCompositePreparationPublication& publication);

  [[nodiscard]] VideoOutputPreparationResult Prepare(
      const OutputPresentationAuthorization& authorization,
      const VideoOutputColorState& desiredOutput,
      uint64_t executionContextGeneration,
      std::optional<OutputEnvironmentSnapshot> outputEnvironment = std::nullopt) const;

  // Opportunistic ACTIVE adapter evaluation is not a claim that the stored
  // frame-local T publication still qualifies the selected picture.
  [[nodiscard]] VideoOutputPreparationResult PrepareForCurrentTarget(
      const OutputPresentationAuthorization& authorization,
      const VideoOutputColorState& desiredOutput,
      std::optional<OutputEnvironmentSnapshot> outputEnvironment = std::nullopt) const;
  [[nodiscard]] bool HasExactRenderTargetQualification(
      const OutputPresentationAuthorization& authorization,
      uint64_t executionContextGeneration) const;
  [[nodiscard]] std::optional<OutputSurfacePreparationPublication>
  StoredSurfacePreparation() const;
  [[nodiscard]] std::optional<uint64_t> StoredRenderTargetExecutionContextGeneration() const;
  [[nodiscard]] OutputPreparationComponentMask StoredComponentMask() const;
  [[nodiscard]] size_t StoredComponentCount() const;
  [[nodiscard]] uint64_t QualificationGeneration() const;

  // A separate, exact PREPARING tuple may coexist with the ordinary ACTIVE
  // tuple. Its collector is the same generic implementation, scoped by the
  // immutable candidate identity above. Replacing/cancelling the scope drops
  // only candidate facts; it never mutates ACTIVE facts.
  [[nodiscard]] bool BeginCandidate(
      const VideoOutputPreparationCandidateScope& scope);
  [[nodiscard]] bool CandidateMatches(
      const VideoOutputPreparationCandidateScope& scope) const;
  [[nodiscard]] std::optional<VideoOutputPreparationCandidateScope> CandidateScope() const;
  [[nodiscard]] std::optional<OutputPreparationComponentMask> CandidateStoredComponentMask(
      const VideoOutputPreparationCandidateScope& scope) const;
  [[nodiscard]] bool RefreshCandidateFrameScope(
      const VideoOutputPreparationCandidateScope& current,
      const VideoOutputPreparationCandidateScope& next);
  [[nodiscard]] OutputPreparationPublicationResult PublishCandidateSurface(
      const VideoOutputPreparationCandidateScope& scope,
      const OutputSurfacePreparationPublication& publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishCandidateImageDescription(
      const VideoOutputPreparationCandidateScope& scope,
      const OutputImageDescriptionPreparationPublication& publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishCandidateRenderTarget(
      const VideoOutputPreparationCandidateScope& scope,
      VideoRenderTargetPreparationPublication publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishCandidateRenderTarget(
      const CandidateFrameExecutionAuthorization& authorization,
      VideoRenderTargetPreparationPublication publication);
  [[nodiscard]] OutputPreparationPublicationResult PublishCandidateGui(
      const VideoOutputPreparationCandidateScope& scope,
      const GuiCompositePreparationPublication& publication);
  [[nodiscard]] VideoOutputPreparationResult PrepareCandidate(
      const VideoOutputPreparationCandidateScope& scope,
      const OutputPresentationAuthorization& authorization,
      const VideoOutputColorState& desiredOutput,
      uint64_t executionContextGeneration,
      std::optional<OutputEnvironmentSnapshot> outputEnvironment = std::nullopt);
  [[nodiscard]] VideoOutputPreparationResult PrepareCandidate(
      const CandidateFrameExecutionAuthorization& authorization,
      const OutputPresentationAuthorization& presentationAuthorization,
      const VideoOutputColorState& desiredOutput,
      uint64_t executionContextGeneration,
      std::optional<OutputEnvironmentSnapshot> outputEnvironment = std::nullopt);
  [[nodiscard]] bool BindCandidateCorrelation(
      const VideoOutputPreparationCandidateScope& scope,
      OutputTransitionCorrelation correlation);
  [[nodiscard]] bool BindCandidateCorrelation(
      const CandidateFrameExecutionAuthorization& authorization,
      OutputTransitionCorrelation correlation);
  [[nodiscard]] std::optional<OutputTransitionCorrelation> CandidateCorrelation(
      const VideoOutputPreparationCandidateScope& scope) const;
  [[nodiscard]] std::optional<OutputTransitionCorrelation> CandidateCorrelation(
      const CandidateFrameExecutionAuthorization& authorization) const;
  [[nodiscard]] std::optional<CandidateFrameExecutionAuthorization>
  PreparedCandidateFrameAuthorization() const;
  [[nodiscard]] std::optional<VideoOutputAdapterPreparation> PromoteCandidateToActive(
      const VideoOutputPreparationCandidateScope& scope,
      OutputTransitionCorrelation correlation);
  [[nodiscard]] std::optional<VideoOutputAdapterPreparation> PromoteCandidateToActive(
      const CandidateFrameExecutionAuthorization& authorization,
      OutputTransitionCorrelation correlation);
  [[nodiscard]] bool RevokeCandidate(
      const VideoOutputPreparationCandidateScope& scope) noexcept;

  // Clears component state while preserving the authority's monotonic
  // qualification lifetime. This is the existing RenderManager reset
  // operation expressed at the shared owner boundary.
  void ResetQualification();

private:
  friend class ::CTestRenderManagerFlushAccess;
  friend class ::CTestVulkanNativeTransportAccess;
  friend class ::CRenderManager;
  [[nodiscard]] VideoOutputPreparationCollector& Collector() noexcept { return m_collector; }

  void SetQualificationGenerationForTest(uint64_t generation)
  {
    m_qualificationGeneration = generation;
  }

  OutputPreparationPublicationResult PublishNextRenderTargetLocked(
      VideoRenderTargetPreparationPublication publication);
  OutputPreparationPublicationResult PublishCandidateRenderTargetLocked(
      const CandidateFrameExecutionAuthorization& authorization,
      VideoRenderTargetPreparationPublication publication);
  mutable std::mutex m_mutex;
  VideoOutputPreparationCollector m_collector;
  struct CandidateRecord
  {
    VideoOutputPreparationCandidateScope scope;
    VideoOutputPreparationCollector collector;
    std::optional<OutputTransitionCorrelation> correlation;
    std::optional<VideoOutputAdapterPreparation> prepared;
    std::optional<CandidateFrameExecutionAuthorization> targetFrameAuthorization;
  };
  std::optional<CandidateRecord> m_candidate;
  // Shared high-water mark for every render-target publisher participating in this application-
  // lifetime authority, including RenderManager and native output realization.
  uint64_t m_lastRenderTargetPublicationGeneration{0};
  uint64_t m_qualificationGeneration{1};
};

} // namespace KODI::VIDEO
