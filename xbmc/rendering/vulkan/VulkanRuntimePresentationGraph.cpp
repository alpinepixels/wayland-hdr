#include "VulkanRuntimePresentationGraph.h"

namespace KODI::RENDERING::VULKAN
{
std::pair<VulkanRuntimePresentationGraphStatus, std::unique_ptr<VulkanRuntimePresentationGraph>>
VulkanRuntimePresentationGraph::Create(const VulkanRuntimePresentationGraphInput& input)
{
  if (!input.foundation.HasDevice() || input.presentQueue.family == UINT32_MAX)
    return {VulkanRuntimePresentationGraphStatus::INVALID_INPUT, nullptr};
  const auto identity = input.foundation.Device().ExecutionContext();
  if (input.foundation.Device().Get() == VK_NULL_HANDLE ||
      input.wayland.Target().Identity().executionContext != identity ||
      input.output.ExecutionContext() != identity)
    return {VulkanRuntimePresentationGraphStatus::INVALID_INPUT, nullptr};
  return {VulkanRuntimePresentationGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimePresentationGraph>(new VulkanRuntimePresentationGraph(
              input.foundation, input.wayland, input.output, input.presentQueue, identity))};
}
} // namespace KODI::RENDERING::VULKAN
