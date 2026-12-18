#pragma once

#include "VulkanRuntimeBundle.h"
#include "rendering/vulkan/wayland/VulkanRuntimeWaylandTarget.h"
#include "VulkanNativeOutputPolicy.h"
#include "cores/VideoPlayer/VideoOutputCoordinator.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"
#include "windowing/RuntimeOutputRequest.h"

#include <cstdint>
#include <functional>
#include <optional>

struct wl_display;
struct wl_surface;

namespace KODI::RENDERING::VULKAN
{
//! Native calls beneath canonical native-runtime construction. Semantic policy stays in Recipe.
struct VulkanNativeRuntimeApis
{
  VulkanWaylandSurfaceNativeApi surface{};
  VulkanWaylandSurfaceFactsNativeApi surfaceFacts{};
  VulkanWaylandSwapchainNativeApi swapchain{};
  VulkanDescriptorNativeApi descriptors{};
  VulkanWaylandPresentationNativeApi presentation{};
  VulkanSdrOutputNativeApi output{};
  VulkanFusedOutputNativeApi fusedOutput{};
};

//! Immutable, pre-submission identity for preparing a video execution route. This is deliberately
//! distinct from OutputTransitionCorrelation: it authorizes neither coordinator state nor physical
//! presentation. Its target identity is nominated by PresentationTargetAuthority before the
//! candidate is built and remains bound to that exact PREPARING target.
struct VulkanVideoOutputPreparationIntent
{
  ::VideoPictureIdentity sourceIdentity;
  uint64_t intentGeneration{};
  uint64_t rendererLifecycleGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t rendererPolicyGeneration{};
  uint64_t displayPolicyGeneration{};
  uint64_t settingsPolicyGeneration{};
  uint64_t outputPolicyAuthorityIdentity{};
  uint64_t outputPolicyGeneration{};
  KODI::VIDEO::PresentationTargetGeneration presentationTargetGeneration;
  KODI::VIDEO::PresentationTargetIdentity presentationTargetIdentity;
  KODI::VIDEO::OutputEncoding desiredEncoding{KODI::VIDEO::OutputEncoding::INVALID};
  KODI::VIDEO::VideoOutputMode desiredMode{KODI::VIDEO::VideoOutputMode::INVALID};
  std::optional<KODI::VIDEO::OutputImageDescriptionContract> outputImageDescription;
  std::optional<KODI::VIDEO::VideoOutputProcessingIntent> outputProcessingIntent;
  KODI::VIDEO::VideoOutputColorState desiredOutputState;

  [[nodiscard]] bool IsValid() const noexcept
  {
    using namespace KODI::VIDEO;
    const auto domain = ExpectedVideoGuiDomainContract(desiredEncoding, desiredMode);
    const bool descriptionMatches =
        domain && outputImageDescription &&
        outputImageDescription->encoding == domain->surfaceEncoding &&
        outputImageDescription->primaries == domain->primaries &&
        outputImageDescription->transfer == domain->transfer &&
        outputImageDescription->range == presentationTargetIdentity.output.range &&
        (outputImageDescription->range == OutputColorRange::FULL ||
         outputImageDescription->range == OutputColorRange::LIMITED);
    const bool pqMetadata =
        domain && domain->imageDescriptionResourceRequired && descriptionMatches &&
        HasSameStaticHdrMetadata(desiredOutputState.outputSignal.staticMetadata,
                                 outputImageDescription->staticMetadata) &&
        outputImageDescription->staticMetadata.IsStructurallyValid();
    const bool nativeSdrMetadata =
        domain && !domain->imageDescriptionResourceRequired && descriptionMatches &&
        !outputImageDescription->staticMetadata.masteringDisplay &&
        !outputImageDescription->staticMetadata.contentLight && !outputProcessingIntent;
    return sourceIdentity.IsPresentationAdmissible() && intentGeneration != 0 &&
           rendererLifecycleGeneration != 0 && rendererExecutionGeneration != 0 &&
           rendererPolicyGeneration != 0 && displayPolicyGeneration != 0 &&
           settingsPolicyGeneration != 0 && outputPolicyAuthorityIdentity != 0 &&
           outputPolicyGeneration != 0 && presentationTargetGeneration.IsValid() &&
           presentationTargetIdentity.IsValid() && domain &&
           presentationTargetIdentity.output.surfaceEncoding == domain->surfaceEncoding &&
           presentationTargetIdentity.output.primaries == domain->primaries &&
           presentationTargetIdentity.output.transfer == domain->transfer &&
           presentationTargetIdentity.output.targetEncoding == domain->targetEncoding &&
           (pqMetadata || nativeSdrMetadata) && IsVideoColorOutputStateValid(desiredOutputState) &&
           desiredOutputState.encoding == desiredEncoding && desiredOutputState.mode == desiredMode &&
           (!domain->imageDescriptionResourceRequired ||
            (desiredOutputState.renderTarget.peakLuminanceNits.has_value() &&
             desiredOutputState.renderTarget.luminanceSource != HdrOutputLuminanceSource::NONE)) &&
           (!outputProcessingIntent ||
            (outputProcessingIntent->IsValid() &&
             outputProcessingIntent->preparationIntentGeneration == intentGeneration &&
             outputProcessingIntent->sourceRequirement.sourceEpoch == sourceIdentity.epoch &&
             outputProcessingIntent->sourceRequirement.sourceSequence == sourceIdentity.sequence &&
             outputProcessingIntent->sourceRequirement.timelineGeneration ==
                 sourceIdentity.timelineGeneration &&
             outputProcessingIntent->sourceRequirement.rendererLifecycleGeneration ==
                 rendererLifecycleGeneration &&
             outputProcessingIntent->sourceRequirement.rendererExecutionGeneration ==
                 rendererExecutionGeneration &&
             outputProcessingIntent->sourceRequirement.rendererPolicyGeneration ==
                 rendererPolicyGeneration &&
             outputProcessingIntent->sourceRequirement.displayPolicyGeneration ==
                 displayPolicyGeneration &&
             outputProcessingIntent->sourceRequirement.settingsPolicyGeneration ==
                 settingsPolicyGeneration &&
             outputProcessingIntent->outputEnvironment.displayGeneration ==
                 displayPolicyGeneration &&
             outputProcessingIntent->outputRange == outputImageDescription->range &&
             desiredOutputState.renderTarget.mode ==
                 KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT &&
             desiredOutputState.renderTarget.peakLuminanceNits &&
             outputProcessingIntent->guiReferenceWhiteNits <=
                 *desiredOutputState.renderTarget.peakLuminanceNits));
  }

  friend bool operator==(const VulkanVideoOutputPreparationIntent& left,
                         const VulkanVideoOutputPreparationIntent& right) noexcept
  {
    return left.sourceIdentity.epoch == right.sourceIdentity.epoch &&
           left.sourceIdentity.sequence == right.sourceIdentity.sequence &&
           left.sourceIdentity.timelineGeneration == right.sourceIdentity.timelineGeneration &&
           left.intentGeneration == right.intentGeneration &&
           left.rendererLifecycleGeneration == right.rendererLifecycleGeneration &&
           left.rendererExecutionGeneration == right.rendererExecutionGeneration &&
           left.rendererPolicyGeneration == right.rendererPolicyGeneration &&
           left.displayPolicyGeneration == right.displayPolicyGeneration &&
           left.settingsPolicyGeneration == right.settingsPolicyGeneration &&
           left.outputPolicyAuthorityIdentity == right.outputPolicyAuthorityIdentity &&
           left.outputPolicyGeneration == right.outputPolicyGeneration &&
           left.presentationTargetGeneration == right.presentationTargetGeneration &&
           left.presentationTargetIdentity == right.presentationTargetIdentity &&
           left.desiredEncoding == right.desiredEncoding && left.desiredMode == right.desiredMode &&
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
           KODI::VIDEO::HasSameStaticHdrMetadata(
               left.desiredOutputState.outputSignal.staticMetadata,
               right.desiredOutputState.outputSignal.staticMetadata) &&
           left.outputImageDescription.has_value() == right.outputImageDescription.has_value() &&
           (!left.outputImageDescription ||
            KODI::VIDEO::HasSameOutputImageDescriptionContract(
                *left.outputImageDescription, *right.outputImageDescription)) &&
           left.outputProcessingIntent == right.outputProcessingIntent;
  }
};

//! Exact later binding from a coordinator transition to the staged execution-only candidate.
//! Candidate owner/generation prevent a correlation from being attached to a newer PQ candidate.
struct VulkanVideoOutputPresentationBinding
{
  VulkanVideoOutputPreparationIntent intent;
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  KODI::VIDEO::OutputCoordinatorResult coordinatorRequest;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidateOwner;
  uint64_t candidateRuntimeGeneration{};
  std::optional<VulkanRuntimeRealizationKey> realizationKey;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return intent.IsValid() && authorization.IsValid() &&
           authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION &&
           authorization.identity.epoch == intent.sourceIdentity.epoch &&
           authorization.identity.timelineGeneration == intent.sourceIdentity.timelineGeneration &&
           authorization.rendererGeneration == intent.rendererPolicyGeneration &&
           authorization.displayGeneration == intent.displayPolicyGeneration &&
           authorization.settingsGeneration == intent.settingsPolicyGeneration &&
           (coordinatorRequest.code == KODI::VIDEO::OutputCoordinatorResultCode::REQUESTED ||
            (coordinatorRequest.code ==
                 KODI::VIDEO::OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING &&
             coordinatorRequest.cancelledTransitionGeneration &&
             *coordinatorRequest.cancelledTransitionGeneration !=
                 coordinatorRequest.transitionGeneration)) &&
           coordinatorRequest.correlation && coordinatorRequest.correlation->IsValid() &&
           coordinatorRequest.correlation->transitionGeneration ==
               coordinatorRequest.transitionGeneration &&
           candidateOwner.IsValid() && candidateRuntimeGeneration != 0 && realizationKey.has_value();
  }

  [[nodiscard]] KODI::VIDEO::OutputTransitionCorrelation Correlation() const noexcept
  {
    return coordinatorRequest.correlation.value_or(KODI::VIDEO::OutputTransitionCorrelation{});
  }
};

//! All facts required to construct one native runtime generation.  This is an
//! admission-time value object; frame and media state deliberately do not
//! belong here.
struct VulkanNativeRuntimeAdmissionFacts
{
  std::optional<KODI::VIDEO::OutputTransitionCorrelation> outputTransitionCorrelation;
  std::optional<VulkanVideoOutputPreparationIntent> videoOutputPreparationIntent;
  VulkanNativeOutputPolicySnapshot outputPolicy;
  KODI::VIDEO::OutputEnvironmentSnapshot outputEnvironment;
  VulkanRuntimeFoundationInput foundation;

  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  VulkanOutputTransformContract outputContract;
  uint64_t presentationGeneration{};

  VkExtent2D guiExtent{};
  uint64_t guiTargetGeneration{};
  uint64_t guiPoolGeneration{};
  std::size_t guiDescriptorCapacity{64};
  VulkanGuiSamplerNativeApi samplerApi{};
  VulkanGuiDescriptorNativeApi descriptorApi{};
  VulkanGraphicsPipelineNativeApi guiPipelineApi{};
  VulkanOwnedImageNativeApi guiImageApi{};
  VulkanOffscreenNativeApi guiOffscreenApi{};
  VulkanGuiOffscreenDrawNativeApi guiDrawApi{};
  VulkanGuiGeometryNativeApi guiGeometryApi{};
  VulkanGuiTextureUploadNativeApi guiTextureUploadApi{};

  VulkanLibplaceboProducerBundleRequest videoRequest{};

  uint64_t compositionPoolGeneration{};
  VulkanGraphicsPipelineNativeApi compositionPipelineApi{};
  VulkanOwnedImageNativeApi compositionImageApi{};
  VulkanOffscreenNativeApi compositionOffscreenApi{};
  VulkanCompositionNativeApi compositionApi{};

  VulkanGraphicsPipelineNativeApi outputPipelineApi{};
  VulkanOwnedImageNativeApi outputImageApi{};
  VulkanOffscreenNativeApi outputOffscreenApi{};
};

//! Stable owner-side inputs for rebuilding a runtime against a fresh
//! Wayland drawable snapshot. Per-snapshot geometry, drawable generation,
//! output contract, and extents deliberately do not belong here.
struct VulkanNativeRuntimeRecipe
{
  std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest;
  std::optional<KODI::VIDEO::OutputTransitionCorrelation> outputTransitionCorrelation;
  std::optional<VulkanVideoOutputPreparationIntent> videoOutputPreparationIntent;
  VulkanNativeOutputPolicySnapshot outputPolicy;
  KODI::VIDEO::OutputEnvironmentSnapshot outputEnvironment;
  VulkanRuntimeFoundationInput foundation;
  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  uint64_t guiTargetGeneration{};
  uint64_t guiPoolGeneration{};
  std::size_t guiDescriptorCapacity{64};
  VulkanGuiSamplerNativeApi samplerApi{};
  VulkanGuiDescriptorNativeApi descriptorApi{};
  VulkanGraphicsPipelineNativeApi guiPipelineApi{};
  VulkanOwnedImageNativeApi guiImageApi{};
  VulkanOffscreenNativeApi guiOffscreenApi{};
  VulkanGuiOffscreenDrawNativeApi guiDrawApi{};
  VulkanGuiGeometryNativeApi guiGeometryApi{};
  VulkanGuiTextureUploadNativeApi guiTextureUploadApi{};
  std::optional<VulkanLibplaceboProducerBundleRequest> videoRequest;
  uint64_t compositionPoolGeneration{};
  VulkanGraphicsPipelineNativeApi compositionPipelineApi{};
  VulkanOwnedImageNativeApi compositionImageApi{};
  VulkanOffscreenNativeApi compositionOffscreenApi{};
  VulkanCompositionNativeApi compositionApi{};
  VulkanGraphicsPipelineNativeApi outputPipelineApi{};
  VulkanOwnedImageNativeApi outputImageApi{};
  VulkanOffscreenNativeApi outputOffscreenApi{};
};

//! Geometry and Wayland surface facts refreshed for each runtime generation.
struct VulkanNativeRuntimeSnapshot
{
  wl_display* display{};
  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  VkExtent2D guiExtent{};
  std::optional<GraphicsPhysicalDeviceIdentity> physicalDeviceIdentity;
  KODI::VIDEO::OutputEnvironmentIdentity outputEnvironmentIdentity;
};

[[nodiscard]] std::optional<VulkanRuntimeRealizationKey> MakeVulkanRuntimeRealizationKey(
    const VulkanNativeRuntimeSnapshot& snapshot,
    GraphicsPhysicalDeviceIdentity fallbackPhysicalDevice =
        GraphicsPhysicalDeviceIdentity::UNKNOWN) noexcept;

enum class VulkanNativeRuntimeBuilderStatus
{
  SUCCESS,
  INVALID_ADMISSION_FACTS,
  FOUNDATION_FAILED,
  WAYLAND_TARGET_FAILED,
  GUI_GRAPH_FAILED,
  VIDEO_GRAPH_FAILED,
  COMPOSITION_GRAPH_FAILED,
  OUTPUT_INTENT_UNSUPPORTED,
  OUTPUT_GRAPH_FAILED,
  PQ_GRAPH_FAILED,
  OUTPUT_RESOLUTION_FAILED,
  PRESENTATION_GRAPH_FAILED,
  BUNDLE_FAILED,
};

struct VulkanNativeRuntimeBuilderResult
{
  VulkanNativeRuntimeBuilderStatus status{
      VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS};
  std::unique_ptr<VulkanRuntimeBundle> bundle;
  VulkanRuntimeWaylandTargetStatus waylandTargetStatus{
      VulkanRuntimeWaylandTargetStatus::INVALID_INPUT};
  VulkanRuntimeOutputRealizationResult outputRealization;

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanNativeRuntimeBuilderStatus::SUCCESS && bundle != nullptr;
  }
};

//! Failure-atomic construction of the complete native runtime graph.
class VulkanNativeRuntimeBuilder final
{
public:
  using OutputResolver = std::function<std::optional<VulkanRuntimeBundle::OutputRealizationInput>(
      VulkanRuntimeBundle&, const VulkanNativeRuntimeSnapshot&)>;

  [[nodiscard]] static VulkanNativeRuntimeBuilderResult CreateCore(
      const VulkanNativeRuntimeAdmissionFacts& facts,
      const VulkanNativeRuntimeApis& apis = {},
      std::shared_ptr<VulkanRuntimeFoundation> foundationDomain = {},
      std::shared_ptr<VulkanWaylandSurfaceOwner> surfaceDomain = {});
  //! The canonical complete-runtime transaction. It constructs the core and optional
  //! video graph, resolves output against candidate-owned composition state, realizes
  //! output/presentation, validates readiness, and returns only an unpublished bundle.
  [[nodiscard]] static VulkanNativeRuntimeBuilderResult CreateFromRecipe(
      const VulkanNativeRuntimeRecipe& recipe,
      const VulkanNativeRuntimeSnapshot& snapshot,
      OutputResolver resolveOutput,
      const VulkanNativeRuntimeApis& apis = {},
      VulkanRuntimeBundle* predecessor = nullptr);
  [[nodiscard]] static VulkanNativeRuntimeBuilderResult Create(
      const VulkanNativeRuntimeAdmissionFacts& facts);
};
} // namespace KODI::RENDERING::VULKAN
