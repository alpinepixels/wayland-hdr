#include "VulkanRuntimeSdrOutputGraph.h"

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeSdrOutputGraph::~VulkanRuntimeSdrOutputGraph()
{
  m_executor.reset();
  m_pipeline.reset();
  m_descriptorRecycler.reset();
  if (m_descriptorLayout != VK_NULL_HANDLE && m_foundation && m_foundation->Device().Get())
    m_descriptorApi.destroyDescriptorSetLayout(m_foundation->Device().Get(), m_descriptorLayout, nullptr);
}

std::pair<VulkanRuntimeSdrOutputGraphStatus, std::unique_ptr<VulkanRuntimeSdrOutputGraph>>
VulkanRuntimeSdrOutputGraph::Create(const VulkanRuntimeSdrOutputGraphInput& input)
{
  if (input.extent.width == 0 || input.extent.height == 0 || input.poolGeneration == 0 ||
      input.targetCount == 0 || input.targetCount > 2 ||
      input.realization.format == VK_FORMAT_UNDEFINED ||
      input.realization.executionContext != input.foundation.Device().ExecutionContext())
    return {VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT, nullptr};
  auto pipeline = CreateVulkanSdrOutputPipeline(input.foundation.Device(), input.realization.format,
                                                 input.pipelineApi, input.descriptorApi);
  if (!pipeline.pipeline)
    return {VulkanRuntimeSdrOutputGraphStatus::PIPELINE_FAILED, nullptr};
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.reserve(input.targetCount);
  for (std::size_t index = 0; index < input.targetCount; ++index)
  {
    auto image = CreateVulkanOwnedImage(
        input.imageApi, input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
        {input.foundation.Device().ExecutionContext(), input.realization.format, input.extent,
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_SAMPLED_BIT});
    if (!image.image)
    {
      input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(),
                                                      pipeline.descriptorLayout, nullptr);
      return {VulkanRuntimeSdrOutputGraphStatus::TARGET_FAILED, nullptr};
    }
    targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
        std::move(image.image), input.foundation.Commands(), input.foundation.Completion(),
        input.foundation.Device().ExecutionContext(), input.offscreenApi));
  }
  auto targetPool = std::make_unique<VulkanOutputTargetPool>(
      std::move(targets), input.foundation.Completion(), input.foundation.Device().ExecutionContext(),
      input.extent, input.realization.format, input.poolGeneration);
  if (!targetPool || !targetPool->IsValid())
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(), pipeline.descriptorLayout, nullptr);
    return {VulkanRuntimeSdrOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  return {VulkanRuntimeSdrOutputGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeSdrOutputGraph>(new VulkanRuntimeSdrOutputGraph(
              input.foundation, input.composition, std::move(targetPool), std::move(pipeline.pipeline),
              pipeline.descriptorLayout, input.realization, input.outputApi,
              input.descriptorApi,
              input.foundation.Device().ExecutionContext()))};
}

std::unique_ptr<VulkanRuntimeSdrOutputDescriptor>
VulkanRuntimeSdrOutputGraph::CreateDescriptorSet(
    VkImageView imageView, VkImageLayout imageLayout, uint64_t sourceGeneration) const noexcept
{
  if (!m_foundation || !m_pipeline || m_descriptorLayout == VK_NULL_HANDLE ||
      m_realization.executionContext != m_identity || !m_descriptorRecycler ||
      !m_descriptorRecycler->IsValid())
    return nullptr;
  return VulkanRuntimeSdrOutputDescriptor::Create(
      m_foundation->Device(), *m_descriptorRecycler, imageView, imageLayout, sourceGeneration,
      m_descriptorApi);
}
} // namespace KODI::RENDERING::VULKAN
