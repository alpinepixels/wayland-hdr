#include "VulkanNativeRuntimeBuilder.h"
#include "rendering/vulkan/decode/VulkanDecodeQualification.h"

#include "utils/log.h"

#include <cmath>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
std::optional<VulkanRuntimeRealizationKey> MakeVulkanRuntimeRealizationKey(
    const VulkanNativeRuntimeSnapshot& snapshot,
    GraphicsPhysicalDeviceIdentity fallbackPhysicalDevice) noexcept
{
  if (!snapshot.surfaceIdentity.IsValid() || !snapshot.geometry.generation ||
      !snapshot.drawableGeneration.IsValid() ||
      snapshot.geometry.drawableGeneration != snapshot.drawableGeneration)
    return std::nullopt;
  const auto physicalDevice = snapshot.physicalDeviceIdentity.value_or(fallbackPhysicalDevice);
  return VulkanRuntimeRealizationKey{snapshot.surfaceIdentity, *snapshot.geometry.generation,
                                     snapshot.drawableGeneration, physicalDevice};
}

namespace
{
VulkanNativeRuntimeBuilderResult Failure(VulkanNativeRuntimeBuilderStatus status)
{
  VulkanNativeRuntimeBuilderResult result;
  result.status = status;
  return result;
}

bool ValidAdmissionFacts(const VulkanNativeRuntimeAdmissionFacts& facts) noexcept
{
  return facts.outputPolicy.IsValid() && facts.outputEnvironment.Identity().IsValid() &&
         facts.outputEnvironment.HasAuthoritativeGuiFacts() &&
         std::isfinite(*facts.outputEnvironment.guiReferenceWhiteNits) &&
         facts.foundation.display != nullptr &&
         facts.surface != nullptr &&
         facts.geometry.IsValid() && facts.surfaceIdentity.IsValid() &&
         facts.drawableGeneration.IsValid() && facts.presentationGeneration != 0 &&
         facts.guiExtent.width != 0 &&
         facts.guiExtent.height != 0 && facts.guiTargetGeneration != 0 &&
         facts.guiPoolGeneration != 0 && facts.compositionPoolGeneration != 0;
}

bool ValidCoreAdmissionFacts(const VulkanNativeRuntimeAdmissionFacts& facts) noexcept
{
  return facts.outputPolicy.IsValid() && facts.outputEnvironment.Identity().IsValid() &&
         facts.outputEnvironment.HasAuthoritativeGuiFacts() &&
         std::isfinite(*facts.outputEnvironment.guiReferenceWhiteNits) &&
         facts.foundation.display != nullptr &&
         facts.surface != nullptr &&
         facts.geometry.IsValid() && facts.surfaceIdentity.IsValid() &&
         facts.drawableGeneration.IsValid() && facts.guiExtent.width != 0 &&
         facts.guiExtent.height != 0 && facts.guiTargetGeneration != 0 &&
         facts.guiPoolGeneration != 0 && facts.compositionPoolGeneration != 0;
}

const char* CompositionGraphStatusName(VulkanRuntimeCompositionGraphStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeCompositionGraphStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimeCompositionGraphStatus::INVALID_INPUT: return "INVALID_INPUT";
    case VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED: return "PIPELINE_FAILED";
    case VulkanRuntimeCompositionGraphStatus::TARGET_FAILED: return "TARGET_FAILED";
  }
  return "UNKNOWN";
}

} // namespace

VulkanNativeRuntimeBuilderResult VulkanNativeRuntimeBuilder::CreateCore(
    const VulkanNativeRuntimeAdmissionFacts& facts,
    const VulkanNativeRuntimeApis& apis,
    std::shared_ptr<VulkanRuntimeFoundation> foundationDomain,
    std::shared_ptr<VulkanWaylandSurfaceOwner> surfaceDomain)
{
  if (!ValidCoreAdmissionFacts(facts))
    return Failure(VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);

  const auto outputIntent = facts.outputPolicy.MakeRealizationIntent();
  if (!outputIntent)
    return Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_INTENT_UNSUPPORTED);
  const auto workingDomain = ResolveVulkanCompositionWorkingDomain(*outputIntent);
  if (!workingDomain.IsValid())
    return Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_INTENT_UNSUPPORTED);

  if (!foundationDomain)
  {
    auto foundationResult = VulkanRuntimeFoundation::Create(facts.foundation);
    if (foundationResult.first != VulkanRuntimeFoundationStatus::SUCCESS ||
        !foundationResult.second)
      return Failure(VulkanNativeRuntimeBuilderStatus::FOUNDATION_FAILED);
    foundationDomain = std::move(foundationResult.second);
  }
  auto* foundation = foundationDomain.get();
  KODI::RENDERING::VULKAN::DECODE::RunVulkanDecodeQualificationIfRequested(
      foundationDomain);

  VulkanRuntimeWaylandTargetInput waylandInput{
      *foundation, facts.foundation.display, facts.surface, facts.surfaceIdentity,
      facts.drawableGeneration, facts.geometry, facts.outputContract,
      facts.presentationGeneration, apis.surface, apis.surfaceFacts, apis.swapchain};
  auto waylandResult = VulkanRuntimeWaylandTarget::CreateCore(waylandInput,
                                                               std::move(surfaceDomain));
  if (waylandResult.first != VulkanRuntimeWaylandTargetStatus::SUCCESS ||
      !waylandResult.second)
  {
    auto result = Failure(VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED);
    result.waylandTargetStatus = waylandResult.first;
    return result;
  }
  auto wayland = std::move(waylandResult.second);

  VulkanRuntimeGuiGraphInput guiInput{
      *foundation, facts.guiExtent, facts.guiTargetGeneration, facts.guiPoolGeneration,
      facts.guiDescriptorCapacity, facts.samplerApi, facts.descriptorApi, facts.guiPipelineApi,
      facts.guiImageApi, facts.guiOffscreenApi, facts.guiDrawApi, facts.guiGeometryApi,
      facts.guiTextureUploadApi};
  auto guiResult = VulkanRuntimeGuiGraph::Create(guiInput);
  if (guiResult.first != VulkanRuntimeGuiGraphStatus::SUCCESS || !guiResult.second)
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "stage=GUI_GRAPH status={}",
              facts.drawableGeneration.value, facts.geometry.drawableExtent.Width(),
              facts.geometry.drawableExtent.Height(), static_cast<int>(guiResult.first));
    return Failure(VulkanNativeRuntimeBuilderStatus::GUI_GRAPH_FAILED);
  }
  auto gui = std::move(guiResult.second);

  VulkanRuntimeCompositionGraphInput compositionInput{
      *foundation, gui.get(), facts.guiExtent, facts.compositionPoolGeneration,
      facts.compositionPipelineApi, facts.compositionImageApi, facts.compositionOffscreenApi,
      facts.compositionApi, apis.descriptors, workingDomain.domain};
  // The runtime has one current and one bounded preparation executor. Their
  // completed composition targets can overlap while the current frame's PQ
  // consumer still owns its source, so give this graph the minimum two slots.
  compositionInput.targetCount = 2;
  auto compositionResult = VulkanRuntimeCompositionGraph::Create(compositionInput);
  if (compositionResult.first != VulkanRuntimeCompositionGraphStatus::SUCCESS ||
      !compositionResult.second)
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "stage=COMPOSITION_GRAPH status={}({}) execution_context_generation={} "
              "physical_device_identity={}",
              facts.drawableGeneration.value, facts.geometry.drawableExtent.Width(),
              facts.geometry.drawableExtent.Height(),
              CompositionGraphStatusName(compositionResult.first),
              static_cast<int>(compositionResult.first),
      foundation->Device().ExecutionContext().contextGeneration,
              foundation->Device().ExecutionContext().physicalDevice.value);
    return Failure(VulkanNativeRuntimeBuilderStatus::COMPOSITION_GRAPH_FAILED);
  }

  VulkanRuntimeBundle::NativeGraphSet graphSet;
  graphSet.foundation = std::move(foundationDomain);
  graphSet.wayland = std::move(wayland);
  graphSet.gui = std::move(gui);
  graphSet.composition = std::move(compositionResult.second);
  auto bundleResult = VulkanRuntimeBundle::CreateNative(std::move(graphSet));
  if (bundleResult.first != VulkanRuntimeBundle::NativeCreateStatus::SUCCESS ||
      !bundleResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  if (!bundleResult.second->SetOutputPolicy(facts.outputPolicy))
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  if (!bundleResult.second->SetOutputEnvironment(facts.outputEnvironment))
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  return {VulkanNativeRuntimeBuilderStatus::SUCCESS, std::move(bundleResult.second), {}, {}};
}

VulkanNativeRuntimeBuilderResult VulkanNativeRuntimeBuilder::Create(
    const VulkanNativeRuntimeAdmissionFacts& facts)
{
  if (!ValidAdmissionFacts(facts))
    return Failure(VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);

  VulkanNativeRuntimeRecipe recipe;
  recipe.outputTransitionCorrelation = facts.outputTransitionCorrelation;
  recipe.videoOutputPreparationIntent = facts.videoOutputPreparationIntent;
  recipe.outputPolicy = facts.outputPolicy;
  recipe.outputEnvironment = facts.outputEnvironment;
  recipe.foundation = facts.foundation;
  recipe.surface = facts.surface;
  recipe.surfaceIdentity = facts.surfaceIdentity;
  recipe.guiTargetGeneration = facts.guiTargetGeneration;
  recipe.guiPoolGeneration = facts.guiPoolGeneration;
  recipe.guiDescriptorCapacity = facts.guiDescriptorCapacity;
  recipe.samplerApi = facts.samplerApi;
  recipe.descriptorApi = facts.descriptorApi;
  recipe.guiPipelineApi = facts.guiPipelineApi;
  recipe.guiImageApi = facts.guiImageApi;
  recipe.guiOffscreenApi = facts.guiOffscreenApi;
  recipe.guiDrawApi = facts.guiDrawApi;
  recipe.guiGeometryApi = facts.guiGeometryApi;
  recipe.guiTextureUploadApi = facts.guiTextureUploadApi;
  // Create(facts) is the explicit full-admission API and therefore retains its
  // mandatory video-graph semantics even when the supplied request is invalid.
  recipe.videoRequest = facts.videoRequest;
  recipe.compositionPoolGeneration = facts.compositionPoolGeneration;
  recipe.compositionPipelineApi = facts.compositionPipelineApi;
  recipe.compositionImageApi = facts.compositionImageApi;
  recipe.compositionOffscreenApi = facts.compositionOffscreenApi;
  recipe.compositionApi = facts.compositionApi;
  recipe.outputPipelineApi = facts.outputPipelineApi;
  recipe.outputImageApi = facts.outputImageApi;
  recipe.outputOffscreenApi = facts.outputOffscreenApi;

  const VulkanNativeRuntimeSnapshot snapshot{facts.foundation.display,
                                              facts.surface,
                                              facts.surfaceIdentity,
                                              facts.drawableGeneration,
                                              facts.geometry,
                                              facts.guiExtent,
                                              facts.foundation.expectedIdentity,
                                              facts.outputEnvironment.Identity()};
  return CreateFromRecipe(
      recipe, snapshot,
      [&facts](VulkanRuntimeBundle&, const VulkanNativeRuntimeSnapshot&)
          -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
        VulkanRuntimeBundle::OutputRealizationInput output;
        output.contract = facts.outputContract;
        output.presentationGeneration = facts.presentationGeneration;
        output.outputPipelineApi = facts.outputPipelineApi;
        output.outputImageApi = facts.outputImageApi;
        output.outputOffscreenApi = facts.outputOffscreenApi;
        return output;
      });
}

VulkanNativeRuntimeBuilderResult VulkanNativeRuntimeBuilder::CreateFromRecipe(
    const VulkanNativeRuntimeRecipe& recipe,
    const VulkanNativeRuntimeSnapshot& snapshot,
    OutputResolver resolveOutput,
    const VulkanNativeRuntimeApis& apis,
    VulkanRuntimeBundle* predecessor)
{
  std::unique_ptr<VulkanRuntimeBundle> candidate;
  std::shared_ptr<VulkanRuntimeFoundation> foundationDomain;
  std::shared_ptr<VulkanWaylandSurfaceOwner> surfaceDomain;
  const auto drawableGeneration = snapshot.drawableGeneration.value;
  const auto drawableWidth = snapshot.geometry.drawableExtent.Width();
  const auto drawableHeight = snapshot.geometry.drawableExtent.Height();
  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "stage=RECIPE_START",
            drawableGeneration, drawableWidth, drawableHeight);
  VulkanNativeRuntimeAdmissionFacts facts;
  facts.outputTransitionCorrelation = recipe.outputTransitionCorrelation;
  facts.videoOutputPreparationIntent = recipe.videoOutputPreparationIntent;
  facts.outputPolicy = recipe.outputPolicy;
  facts.outputEnvironment = recipe.outputEnvironment;
  facts.foundation = recipe.foundation;
  facts.foundation.display = snapshot.display;
  facts.surface = snapshot.surface;
  facts.surfaceIdentity = snapshot.surfaceIdentity;
  facts.drawableGeneration = snapshot.drawableGeneration;
  facts.geometry = snapshot.geometry;
  if (!snapshot.outputEnvironmentIdentity.IsValid() ||
      snapshot.outputEnvironmentIdentity != recipe.outputEnvironment.Identity())
  {
    CLog::Log(LOGERROR,
              "VULKAN_RUNTIME_BUILD stage=ADMISSION_REJECT reason=OUTPUT_ENVIRONMENT_IDENTITY "
              "snapshotValid={} snapshot={}:{} recipe={}:{} drawable={}",
              snapshot.outputEnvironmentIdentity.IsValid(),
              snapshot.outputEnvironmentIdentity.displayGeneration,
              snapshot.outputEnvironmentIdentity.settingsGeneration,
              recipe.outputEnvironment.Identity().displayGeneration,
              recipe.outputEnvironment.Identity().settingsGeneration, drawableGeneration);
    return Failure(VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  }
  facts.guiExtent = snapshot.guiExtent;
  facts.guiTargetGeneration = recipe.guiTargetGeneration;
  facts.guiPoolGeneration = recipe.guiPoolGeneration;
  facts.guiDescriptorCapacity = recipe.guiDescriptorCapacity;
  facts.samplerApi = recipe.samplerApi;
  facts.descriptorApi = recipe.descriptorApi;
  facts.guiPipelineApi = recipe.guiPipelineApi;
  facts.guiImageApi = recipe.guiImageApi;
  facts.guiOffscreenApi = recipe.guiOffscreenApi;
  facts.guiDrawApi = recipe.guiDrawApi;
  facts.guiGeometryApi = recipe.guiGeometryApi;
  facts.guiTextureUploadApi = recipe.guiTextureUploadApi;
  facts.videoRequest = recipe.videoRequest.value_or(VulkanLibplaceboProducerBundleRequest{});
  facts.compositionPoolGeneration = recipe.compositionPoolGeneration;
  facts.compositionPipelineApi = recipe.compositionPipelineApi;
  facts.compositionImageApi = recipe.compositionImageApi;
  facts.compositionOffscreenApi = recipe.compositionOffscreenApi;
  facts.compositionApi = recipe.compositionApi;
  facts.outputPipelineApi = recipe.outputPipelineApi;
  facts.outputImageApi = recipe.outputImageApi;
  facts.outputOffscreenApi = recipe.outputOffscreenApi;
  if (!ValidCoreAdmissionFacts(facts) || !resolveOutput)
  {
    CLog::Log(LOGERROR,
              "VULKAN_RUNTIME_BUILD stage=ADMISSION_REJECT reason={} "
              "outputPolicyValid={} outputEnvironmentValid={} guiFactsValid={} "
              "displayPresent={} surfacePresent={} geometryValid={} surfaceIdentityValid={} "
              "drawableValid={} guiExtent={}x{} guiTargetGeneration={} guiPoolGeneration={} "
              "compositionPoolGeneration={} resolverPresent={} drawable={}",
              !ValidCoreAdmissionFacts(facts) ? "CORE_FACTS" : "OUTPUT_RESOLVER_MISSING",
              facts.outputPolicy.IsValid(), facts.outputEnvironment.Identity().IsValid(),
              facts.outputEnvironment.HasAuthoritativeGuiFacts(), facts.foundation.display != nullptr,
              facts.surface != nullptr, facts.geometry.IsValid(), facts.surfaceIdentity.IsValid(),
              facts.drawableGeneration.IsValid(), facts.guiExtent.width, facts.guiExtent.height,
              facts.guiTargetGeneration, facts.guiPoolGeneration, facts.compositionPoolGeneration,
              static_cast<bool>(resolveOutput), drawableGeneration);
    return Failure(VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  }

  bool sameSurfaceIdentity = false;
  if (predecessor && predecessor->WaylandTarget() &&
      predecessor->WaylandTarget()->Target().IsReady())
  {
    sameSurfaceIdentity = predecessor->WaylandTarget()->Target().Identity().surface ==
                          snapshot.surfaceIdentity;
    const auto* oldOwner = predecessor->WaylandTarget()->SurfaceOwner();
    if (oldOwner && oldOwner->IsValid() && oldOwner->WaylandSurface() == snapshot.surface &&
        !sameSurfaceIdentity)
    {
      CLog::Log(LOGERROR,
                "VULKAN_WAYLAND_SURFACE_ROLLOVER mode=identity_change_same_native_surface "
                "stage=REJECT surface_identity={} previous_identity={}",
                snapshot.surfaceIdentity.generation,
                predecessor->WaylandTarget()->Target().Identity().surface.generation);
      return Failure(VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED);
    }
    if (sameSurfaceIdentity &&
        (!oldOwner || !oldOwner->IsValid() || oldOwner->WaylandSurface() != snapshot.surface ||
         oldOwner->Display() != snapshot.display || !predecessor->FoundationDomain() ||
         (recipe.foundation.expectedIdentity &&
          *recipe.foundation.expectedIdentity != predecessor->Foundation()->Device()
                                                     .ExecutionContext()
                                                     .physicalDevice)))
    {
      CLog::Log(LOGERROR,
                "VULKAN_WAYLAND_SURFACE_ROLLOVER mode=same_surface stage=REJECT "
                "drawable={} surface_identity={}",
                drawableGeneration, snapshot.surfaceIdentity.generation);
      return Failure(VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED);
    }
    if (predecessor->FoundationDomain() &&
        (!recipe.foundation.expectedIdentity ||
         *recipe.foundation.expectedIdentity == predecessor->Foundation()->Device()
                                                    .ExecutionContext()
                                                    .physicalDevice))
      foundationDomain = predecessor->FoundationDomain();
    if (sameSurfaceIdentity)
      surfaceDomain = predecessor->WaylandTarget()->SurfaceDomain();
  }

  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "stage=CORE_START",
            drawableGeneration, drawableWidth, drawableHeight);
  auto core = CreateCore(facts, apis, std::move(foundationDomain), std::move(surfaceDomain));
  if (!core.Succeeded() || !core.bundle)
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "stage=CORE_START status={}",
              drawableGeneration, drawableWidth, drawableHeight,
              static_cast<int>(core.status));
    return core;
  }
  candidate = std::move(core.bundle);
  const auto realizationKey = MakeVulkanRuntimeRealizationKey(
      snapshot, candidate->Foundation()->Device().ExecutionContext().physicalDevice);
  if (!realizationKey || !candidate->SetRealizationKey(*realizationKey))
    return Failure(VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  if (recipe.outputTransitionCorrelation &&
      !candidate->SetOutputTransitionProvenance(*recipe.outputTransitionCorrelation))
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  if (recipe.runtimeOutputRequest &&
      !candidate->SetRuntimeOutputRequestProvenance(*recipe.runtimeOutputRequest))
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  if (!candidate->OutputPolicy() || *candidate->OutputPolicy() != recipe.outputPolicy)
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} stage=CORE_COMPLETE",
            drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
  if (recipe.videoRequest)
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "candidate_generation={} stage=VIDEO_START",
              drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
    if (!candidate->AttachVideoGraph(*recipe.videoRequest))
    {
      CLog::Log(LOGINFO,
                "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
                "candidate_generation={} stage=VIDEO_START status=VIDEO_GRAPH_FAILED",
                drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
      return Failure(VulkanNativeRuntimeBuilderStatus::VIDEO_GRAPH_FAILED);
    }
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "candidate_generation={} stage=VIDEO_COMPLETE",
              drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
  }
  else
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "candidate_generation={} stage=VIDEO_SKIPPED",
              drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
  }

  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} stage=OUTPUT_RESOLVE_START",
            drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
  auto output = resolveOutput(*candidate, snapshot);
  if (!output)
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "candidate_generation={} stage=OUTPUT_RESOLVE_COMPLETE "
              "status=OUTPUT_RESOLUTION_FAILED",
              drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
    return Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_RESOLUTION_FAILED);
  }
  const auto& outputPolicy = candidate->OutputPolicy();
  if (!outputPolicy)
    return Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_RESOLUTION_FAILED);
  const auto referenceWhite = outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
                                      output->contract && output->contract->IsValid()
                                  ? std::optional<float>{output->contract->sdrReferenceWhiteNits}
                                  : std::nullopt;
  const auto expectedIntent = outputPolicy->MakeRealizationIntent(referenceWhite);
  if (!expectedIntent)
    return Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_RESOLUTION_FAILED);
  if (!output->intent.IsValid())
    output->intent = *expectedIntent;
  else if (output->intent.policy != expectedIntent->policy ||
           output->intent.transfer != expectedIntent->transfer ||
           output->intent.outputPrimaries != expectedIntent->outputPrimaries ||
           output->intent.referenceWhiteNits != expectedIntent->referenceWhiteNits)
    return Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_RESOLUTION_FAILED);
  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} presentation_generation={} stage=OUTPUT_RESOLVE_COMPLETE "
            "status=SUCCESS",
            drawableGeneration, drawableWidth, drawableHeight, candidate->Generation(),
            output->presentationGeneration);
  output->outputPipelineApi = recipe.outputPipelineApi;
  output->outputImageApi = recipe.outputImageApi;
  output->outputOffscreenApi = recipe.outputOffscreenApi;
  output->outputApi = apis.output;
  output->descriptorApi = apis.descriptors;
  output->presentationApi = apis.presentation;
  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} presentation_generation={} stage=OUTPUT_REALIZE_START",
            drawableGeneration, drawableWidth, drawableHeight, candidate->Generation(),
            output->presentationGeneration);
  const auto realization = candidate->PrepareOutput(*output);
  if (!realization.Succeeded())
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "candidate_generation={} presentation_generation={} "
              "stage=OUTPUT_REALIZE_COMPLETE status={} wayland_status={} output_status={} "
              "presentation_status={}",
              drawableGeneration, drawableWidth, drawableHeight, candidate->Generation(),
              output->presentationGeneration, static_cast<int>(realization.status),
              static_cast<int>(realization.waylandTargetStatus),
              static_cast<int>(realization.outputGraphStatus),
              static_cast<int>(realization.presentationGraphStatus));
    auto result = Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_GRAPH_FAILED);
    result.outputRealization = realization;
    if (realization.status ==
        VulkanRuntimeOutputRealizationStatus::UNSUPPORTED_OUTPUT_INTENT)
      result.status = VulkanNativeRuntimeBuilderStatus::OUTPUT_INTENT_UNSUPPORTED;
    else if (realization.status == VulkanRuntimeOutputRealizationStatus::PQ_GRAPH_FAILED)
      result.status = VulkanNativeRuntimeBuilderStatus::PQ_GRAPH_FAILED;
    else if (realization.status == VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED)
    {
      result.status = VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED;
      result.waylandTargetStatus = realization.waylandTargetStatus;
    }
    else if (realization.status ==
             VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED)
      result.status = VulkanNativeRuntimeBuilderStatus::PRESENTATION_GRAPH_FAILED;
    return result;
  }
  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} presentation_generation={} stage=OUTPUT_REALIZE_COMPLETE "
            "status=SUCCESS",
            drawableGeneration, drawableWidth, drawableHeight, candidate->Generation(),
            output->presentationGeneration);
  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} stage=READY_VERIFY",
            drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
  if (!candidate->IsInternallyPrepared())
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
              "candidate_generation={} stage=READY_VERIFY status=BUNDLE_FAILED",
              drawableGeneration, drawableWidth, drawableHeight, candidate->Generation());
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  }
  CLog::Log(LOGINFO,
            "VULKAN_RUNTIME_BUILD drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} stage=BUILD_COMPLETE status=INTERNALLY_PREPARED "
            "presentation_eligibility={}",
            drawableGeneration, drawableWidth, drawableHeight, candidate->Generation(),
            static_cast<int>(candidate->PresentationEligibility()));
  return {VulkanNativeRuntimeBuilderStatus::SUCCESS, std::move(candidate), {}, {}};
}
} // namespace KODI::RENDERING::VULKAN
