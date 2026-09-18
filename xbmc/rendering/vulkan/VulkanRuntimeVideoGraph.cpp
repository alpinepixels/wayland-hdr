#include "VulkanRuntimeVideoGraph.h"

namespace KODI::RENDERING::VULKAN
{
std::pair<VulkanRuntimeVideoGraphStatus, std::unique_ptr<VulkanRuntimeVideoGraph>>
VulkanRuntimeVideoGraph::Create(const VulkanRuntimeVideoGraphInput& input)
{
  if (input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeVideoGraphStatus::INVALID_INPUT, nullptr};

  auto request = input.request;
  request.device = &input.foundation.Device();
  request.completion = &input.foundation.Completion();
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  if (!result.Succeeded())
    return {VulkanRuntimeVideoGraphStatus::PRODUCER_FAILED, nullptr};
  return {VulkanRuntimeVideoGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeVideoGraph>(new VulkanRuntimeVideoGraph(
              input.foundation, std::move(result.bundle), input.foundation.Device().ExecutionContext()))};
}
} // namespace KODI::RENDERING::VULKAN
