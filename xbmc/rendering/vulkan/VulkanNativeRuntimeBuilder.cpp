#include "VulkanNativeRuntimeBuilder.h"

namespace KODI::RENDERING::VULKAN
{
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
  return facts.foundation.display != nullptr && facts.surface != nullptr &&
         facts.geometry.IsValid() && facts.surfaceIdentity.IsValid() &&
         facts.drawableGeneration.IsValid() && facts.presentationGeneration != 0 &&
         facts.swapchainGeneration != 0 && facts.guiExtent.width != 0 &&
         facts.guiExtent.height != 0 && facts.guiTargetGeneration != 0 &&
         facts.guiPoolGeneration != 0 && facts.compositionPoolGeneration != 0 &&
         facts.outputPoolGeneration != 0 && facts.presentQueue.family != UINT32_MAX;
}

bool ValidCoreAdmissionFacts(const VulkanNativeRuntimeAdmissionFacts& facts) noexcept
{
  return facts.foundation.display != nullptr && facts.surface != nullptr &&
         facts.geometry.IsValid() && facts.surfaceIdentity.IsValid() &&
         facts.drawableGeneration.IsValid() && facts.guiExtent.width != 0 &&
         facts.guiExtent.height != 0 && facts.guiTargetGeneration != 0 &&
         facts.guiPoolGeneration != 0 && facts.compositionPoolGeneration != 0;
}
} // namespace

VulkanNativeRuntimeBuilderResult VulkanNativeRuntimeBuilder::CreateCore(
    const VulkanNativeRuntimeAdmissionFacts& facts)
{
  if (!ValidCoreAdmissionFacts(facts))
    return Failure(VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);

  auto foundationResult = VulkanRuntimeFoundation::Create(facts.foundation);
  if (foundationResult.first != VulkanRuntimeFoundationStatus::SUCCESS ||
      !foundationResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::FOUNDATION_FAILED);
  auto foundation = std::move(foundationResult.second);

  VulkanRuntimeWaylandTargetInput waylandInput{
      *foundation, facts.foundation.display, facts.surface, facts.surfaceIdentity,
      facts.drawableGeneration, facts.geometry, facts.outputContract,
      facts.presentationGeneration, facts.swapchainGeneration, facts.oldSwapchain};
  auto waylandResult = VulkanRuntimeWaylandTarget::CreateCore(waylandInput);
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
      facts.guiImageApi, facts.guiOffscreenApi};
  auto guiResult = VulkanRuntimeGuiGraph::Create(guiInput);
  if (guiResult.first != VulkanRuntimeGuiGraphStatus::SUCCESS || !guiResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::GUI_GRAPH_FAILED);
  auto gui = std::move(guiResult.second);

  VulkanRuntimeCompositionGraphInput compositionInput{
      *foundation, gui.get(), facts.guiExtent, facts.compositionPoolGeneration,
      facts.compositionPipelineApi, facts.compositionImageApi, facts.compositionOffscreenApi,
      facts.compositionApi};
  auto compositionResult = VulkanRuntimeCompositionGraph::Create(compositionInput);
  if (compositionResult.first != VulkanRuntimeCompositionGraphStatus::SUCCESS ||
      !compositionResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::COMPOSITION_GRAPH_FAILED);

  VulkanRuntimeBundle::NativeGraphSet graphSet;
  graphSet.foundation = std::move(foundation);
  graphSet.wayland = std::move(wayland);
  graphSet.gui = std::move(gui);
  graphSet.composition = std::move(compositionResult.second);
  auto bundleResult = VulkanRuntimeBundle::CreateNative(std::move(graphSet));
  if (bundleResult.first != VulkanRuntimeBundle::NativeCreateStatus::SUCCESS ||
      !bundleResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);
  return {VulkanNativeRuntimeBuilderStatus::SUCCESS, std::move(bundleResult.second)};
}

VulkanNativeRuntimeBuilderResult VulkanNativeRuntimeBuilder::Create(
    const VulkanNativeRuntimeAdmissionFacts& facts)
{
  if (!ValidAdmissionFacts(facts))
    return Failure(VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);

  auto foundationResult = VulkanRuntimeFoundation::Create(facts.foundation);
  if (foundationResult.first != VulkanRuntimeFoundationStatus::SUCCESS ||
      !foundationResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::FOUNDATION_FAILED);

  auto foundation = std::move(foundationResult.second);

  VulkanRuntimeWaylandTargetInput waylandInput{
      *foundation, facts.foundation.display, facts.surface, facts.surfaceIdentity,
      facts.drawableGeneration, facts.geometry, facts.outputContract,
      facts.presentationGeneration, facts.swapchainGeneration, facts.oldSwapchain};
  auto waylandResult = VulkanRuntimeWaylandTarget::Create(waylandInput);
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
      facts.guiImageApi, facts.guiOffscreenApi};
  auto guiResult = VulkanRuntimeGuiGraph::Create(guiInput);
  if (guiResult.first != VulkanRuntimeGuiGraphStatus::SUCCESS || !guiResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::GUI_GRAPH_FAILED);
  auto gui = std::move(guiResult.second);

  VulkanRuntimeVideoGraphInput videoInput{*foundation, facts.videoRequest};
  auto videoResult = VulkanRuntimeVideoGraph::Create(videoInput);
  if (videoResult.first != VulkanRuntimeVideoGraphStatus::SUCCESS || !videoResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::VIDEO_GRAPH_FAILED);
  auto video = std::move(videoResult.second);

  VulkanRuntimeCompositionGraphInput compositionInput{
      *foundation,
      gui.get(),
      facts.guiExtent,
      facts.compositionPoolGeneration,
      facts.compositionPipelineApi,
      facts.compositionImageApi,
      facts.compositionOffscreenApi,
      facts.compositionApi};
  auto compositionResult = VulkanRuntimeCompositionGraph::Create(compositionInput);
  if (compositionResult.first != VulkanRuntimeCompositionGraphStatus::SUCCESS ||
      !compositionResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::COMPOSITION_GRAPH_FAILED);
  auto composition = std::move(compositionResult.second);

  VulkanRuntimeSdrOutputGraphInput outputInput{
      *foundation,
      *composition,
      wayland->Realization(),
      facts.guiExtent,
      facts.outputPoolGeneration,
      facts.outputPipelineApi,
      facts.outputImageApi,
      facts.outputOffscreenApi};
  auto outputResult = VulkanRuntimeSdrOutputGraph::Create(outputInput);
  if (outputResult.first != VulkanRuntimeSdrOutputGraphStatus::SUCCESS ||
      !outputResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::OUTPUT_GRAPH_FAILED);
  auto output = std::move(outputResult.second);

  VulkanRuntimePresentationGraphInput presentationInput{
      *foundation, *wayland, *output, facts.presentQueue};
  auto presentationResult = VulkanRuntimePresentationGraph::Create(presentationInput);
  if (presentationResult.first != VulkanRuntimePresentationGraphStatus::SUCCESS ||
      !presentationResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::PRESENTATION_GRAPH_FAILED);

  VulkanRuntimeBundle::NativeGraphSet graphSet;
  graphSet.foundation = std::move(foundation);
  graphSet.wayland = std::move(wayland);
  graphSet.gui = std::move(gui);
  graphSet.video = std::move(video);
  graphSet.composition = std::move(composition);
  graphSet.output = std::move(output);
  graphSet.presentation = std::move(presentationResult.second);

  auto bundleResult = VulkanRuntimeBundle::CreateNative(std::move(graphSet));
  if (bundleResult.first != VulkanRuntimeBundle::NativeCreateStatus::SUCCESS ||
      !bundleResult.second)
    return Failure(VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED);

  return {VulkanNativeRuntimeBuilderStatus::SUCCESS, std::move(bundleResult.second)};
}
} // namespace KODI::RENDERING::VULKAN
