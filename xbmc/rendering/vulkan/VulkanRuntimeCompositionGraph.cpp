#include "VulkanRuntimeCompositionGraph.h"

#include "VulkanGuiWorkingTargetContract.h"

#include <thread>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr unsigned int MAX_INITIAL_TARGET_POLLS{2000};

bool PrepareCompositionTarget(VulkanOffscreenTarget& target) noexcept
{
  VulkanOffscreenTransaction transaction;
  if (target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction) !=
      VulkanOffscreenTransitionStatus::SUCCESS)
    return false;

  for (unsigned int poll = 0; poll != MAX_INITIAL_TARGET_POLLS; ++poll)
  {
    const auto status = target.Poll(transaction);
    if (status == VulkanOffscreenPollStatus::COMPLETE)
      return true;
    if (status != VulkanOffscreenPollStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}
} // namespace

std::pair<VulkanRuntimeCompositionGraphStatus, std::unique_ptr<VulkanRuntimeCompositionGraph>>
VulkanRuntimeCompositionGraph::Create(const VulkanRuntimeCompositionGraphInput& input)
{
  if (!input.gui || input.extent.width == 0 || input.extent.height == 0 || input.poolGeneration == 0 ||
      input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeCompositionGraphStatus::INVALID_INPUT, nullptr};
  auto pipeline = CreateVulkanCompositionPipeline(input.foundation.Device(), input.pipelineApi);
  if (!pipeline.pipeline)
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  auto guiOnlyPipeline = CreateVulkanCompositionPipeline(
      input.foundation.Device(), VulkanCompositionMode::GUI_ONLY, input.pipelineApi);
  if (!guiOnlyPipeline.pipeline)
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  auto image = CreateVulkanOwnedImage(
      input.imageApi, input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
      {input.foundation.Device().ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT,
       input.extent, VulkanGuiWorkingTargetContract::USAGE});
  if (!image.image)
    return {VulkanRuntimeCompositionGraphStatus::TARGET_FAILED, nullptr};
  auto target = std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), input.foundation.Commands(), input.foundation.Completion(),
      input.foundation.Device().ExecutionContext(), input.offscreenApi);
  if (!PrepareCompositionTarget(*target))
    return {VulkanRuntimeCompositionGraphStatus::TARGET_FAILED, nullptr};
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(target));
  auto targetPool = std::make_unique<VulkanCompositionTargetPool>(
      std::move(targets), input.foundation.Completion(), input.foundation.Device().ExecutionContext(),
      input.extent, VulkanCompositionWorkingMode::SDR_LINEAR_BT709, input.poolGeneration);
  return {VulkanRuntimeCompositionGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeCompositionGraph>(new VulkanRuntimeCompositionGraph(
              input.foundation, std::move(targetPool), input.gui->Targets(),
              std::move(pipeline.pipeline), std::move(guiOnlyPipeline.pipeline),
              pipeline.descriptorLayout, guiOnlyPipeline.descriptorLayout, input.compositionApi,
              input.foundation.Device().ExecutionContext()))};
}

std::unique_ptr<VulkanCompositionDescriptorSet>
VulkanRuntimeCompositionGraph::CreateDescriptorSet(
    const VulkanCompositionDescriptorImages& images) const noexcept
{
  const auto layout = images.mode == VulkanCompositionMode::GUI_ONLY
                          ? m_guiOnlyDescriptorLayout
                          : m_descriptorLayout;
  if (!m_foundation || !m_pipeline || layout == VK_NULL_HANDLE ||
      images.guiImageView == VK_NULL_HANDLE ||
      (images.mode == VulkanCompositionMode::VIDEO_GUI &&
       images.videoImageView == VK_NULL_HANDLE) ||
      (images.mode == VulkanCompositionMode::VIDEO_GUI &&
       images.videoLayout == VK_IMAGE_LAYOUT_UNDEFINED) ||
      images.guiLayout == VK_IMAGE_LAYOUT_UNDEFINED)
    return nullptr;
  auto result = CreateVulkanCompositionDescriptorSet(
      m_foundation->Device(), layout, images);
  return std::move(result.descriptorSet);
}
} // namespace KODI::RENDERING::VULKAN
