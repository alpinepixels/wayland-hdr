#include "VulkanRuntimeCompositionGraph.h"

#include "VulkanGuiWorkingTargetContract.h"

namespace KODI::RENDERING::VULKAN
{
std::pair<VulkanRuntimeCompositionGraphStatus, std::unique_ptr<VulkanRuntimeCompositionGraph>>
VulkanRuntimeCompositionGraph::Create(const VulkanRuntimeCompositionGraphInput& input)
{
  if (input.extent.width == 0 || input.extent.height == 0 || input.poolGeneration == 0 ||
      input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeCompositionGraphStatus::INVALID_INPUT, nullptr};
  auto pipeline = CreateVulkanCompositionPipeline(input.foundation.Device(), input.pipelineApi);
  if (!pipeline.pipeline)
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  auto image = CreateVulkanOwnedImage(
      input.imageApi, input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
      {input.foundation.Device().ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT,
       input.extent, VulkanGuiWorkingTargetContract::USAGE});
  if (!image.image)
    return {VulkanRuntimeCompositionGraphStatus::TARGET_FAILED, nullptr};
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), input.foundation.Commands(), input.foundation.Completion(),
      input.foundation.Device().ExecutionContext(), input.offscreenApi));
  auto targetPool = std::make_unique<VulkanCompositionTargetPool>(
      std::move(targets), input.foundation.Completion(), input.foundation.Device().ExecutionContext(),
      input.extent, VulkanCompositionWorkingMode::SDR_LINEAR_BT709, input.poolGeneration);
  auto guiPool = std::make_unique<VulkanGuiTargetPool>(
      std::vector<std::unique_ptr<VulkanOffscreenTarget>>{}, input.foundation.Completion(),
      input.foundation.Device().ExecutionContext(), input.extent, input.poolGeneration);
  return {VulkanRuntimeCompositionGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeCompositionGraph>(new VulkanRuntimeCompositionGraph(
              input.foundation, std::move(targetPool), std::move(guiPool),
              std::move(pipeline.pipeline), input.compositionApi,
              input.foundation.Device().ExecutionContext()))};
}
} // namespace KODI::RENDERING::VULKAN
