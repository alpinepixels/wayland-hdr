#include "VulkanRuntimePresentationGraph.h"

namespace KODI::RENDERING::VULKAN
{
std::pair<VulkanRuntimePresentationGraphStatus, std::unique_ptr<VulkanRuntimePresentationGraph>>
VulkanRuntimePresentationGraph::Create(const VulkanRuntimePresentationGraphInput& input)
{
  if (!input.foundation.HasDevice() || input.foundation.Device().PresentFamily() == UINT32_MAX ||
      !input.foundation.Device().QueueAuthority().Contains(
          {input.foundation.Device().PresentFamily(), 0}))
    return {VulkanRuntimePresentationGraphStatus::INVALID_INPUT, nullptr};
  const auto identity = input.foundation.Device().ExecutionContext();
  if (input.foundation.Device().Get() == VK_NULL_HANDLE ||
      input.wayland.Target().Identity().executionContext != identity ||
      input.output.ExecutionContext() != identity)
    return {VulkanRuntimePresentationGraphStatus::INVALID_INPUT, nullptr};
  return {VulkanRuntimePresentationGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimePresentationGraph>(new VulkanRuntimePresentationGraph(
              input.foundation, input.wayland, input.output,
              VulkanQueueCoordinate{input.foundation.Device().PresentFamily(), 0},
              input.presentationApi, identity))};
}
} // namespace KODI::RENDERING::VULKAN
