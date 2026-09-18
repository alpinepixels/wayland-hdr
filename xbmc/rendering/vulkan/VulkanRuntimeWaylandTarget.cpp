#include "VulkanRuntimeWaylandTarget.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool QuerySurfaceFacts(VkPhysicalDevice physicalDevice,
                       VkSurfaceKHR surface,
                       uint64_t generation,
                       VulkanWaylandSurfaceSnapshot& facts)
{
  if (physicalDevice == VK_NULL_HANDLE || surface == VK_NULL_HANDLE || generation == 0)
    return false;
  if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &facts.capabilities) !=
      VK_SUCCESS)
    return false;
  uint32_t count{};
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &count, nullptr) != VK_SUCCESS ||
      count == 0)
    return false;
  facts.formats.resize(count);
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &count, facts.formats.data()) !=
      VK_SUCCESS)
    return false;
  facts.formats.resize(count);
  facts.generation = generation;
  return facts.IsValid();
}
} // namespace

std::pair<VulkanRuntimeWaylandTargetStatus, std::unique_ptr<VulkanRuntimeWaylandTarget>>
VulkanRuntimeWaylandTarget::Create(const VulkanRuntimeWaylandTargetInput& input)
{
  if (input.display == nullptr || input.surface == nullptr ||
      !input.surfaceIdentity.IsValid() || !input.drawableGeneration.IsValid() ||
      !input.geometry.IsValid() || !input.geometry.generation.has_value() ||
      !input.geometry.drawableGeneration.has_value() || input.presentationGeneration == 0 ||
      input.swapchainGeneration == 0 || input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeWaylandTargetStatus::INVALID_INPUT, nullptr};

  auto result = std::unique_ptr<VulkanRuntimeWaylandTarget>(new VulkanRuntimeWaylandTarget);
  result->m_foundation = &input.foundation;
  VulkanWaylandSurfaceOwner surface;
  VulkanWaylandSurfaceRequest surfaceRequest{
      input.foundation.Instance().Get(), input.display, input.surface,
      input.surfaceIdentity.generation, input.foundation.Device().ExecutionContext(),
      input.surfaceIdentity, input.drawableGeneration, input.geometry};
  if (surface.Create(surfaceRequest) != VulkanWaylandSurfaceStatus::SUCCESS)
    return {VulkanRuntimeWaylandTargetStatus::SURFACE_FAILED, nullptr};
  if (!QuerySurfaceFacts(input.foundation.Device().PhysicalDevice(), surface.Surface(),
                         input.geometry.generation->value, result->m_surfaceFacts))
    return {VulkanRuntimeWaylandTargetStatus::SURFACE_FACTS_FAILED, nullptr};
  const auto realization = ResolveVulkanWaylandOutputRealization(input.outputContract,
                                                                  result->m_surfaceFacts);
  if (!realization.IsValid())
    return {VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED, nullptr};
  result->m_realization = *realization.realization;
  VulkanWaylandSwapchain swapchain;
  VulkanWaylandSwapchainRequest request{
      input.foundation.Device().Get(), surface.Surface(), input.oldSwapchain,
      input.foundation.Device().ExecutionContext(), input.swapchainGeneration,
      surface.SurfaceGeneration(), result->m_realization.format,
      result->m_realization.colorSpace,
      VkExtent2D{static_cast<uint32_t>(input.geometry.drawableExtent.Width()),
                 static_cast<uint32_t>(input.geometry.drawableExtent.Height())},
      result->m_surfaceFacts.capabilities, input.foundation.Device().GraphicsFamily(),
      input.foundation.Device().PresentFamily(), VK_PRESENT_MODE_FIFO_KHR};
  if (swapchain.Create(request) != VulkanWaylandSwapchainStatus::SUCCESS)
    return {VulkanRuntimeWaylandTargetStatus::SWAPCHAIN_FAILED, nullptr};
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandPresentationTargetIdentity identity{
      input.surfaceIdentity, input.drawableGeneration, input.presentationGeneration,
      input.swapchainGeneration, input.foundation.Device().ExecutionContext()};
  if (result->m_target.Bind(std::move(surface), std::move(swapchain), std::move(lifecycle),
                           input.geometry, identity) != VulkanWaylandPresentationTargetStatus::READY)
    return {VulkanRuntimeWaylandTargetStatus::TARGET_FAILED, nullptr};
  return {VulkanRuntimeWaylandTargetStatus::SUCCESS, std::move(result)};
}
} // namespace KODI::RENDERING::VULKAN
