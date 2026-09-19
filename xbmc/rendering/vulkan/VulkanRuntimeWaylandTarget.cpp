#include "VulkanRuntimeWaylandTarget.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
const char* VulkanRuntimeWaylandTargetStatusToString(
    VulkanRuntimeWaylandTargetStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeWaylandTargetStatus::SUCCESS: return "success";
    case VulkanRuntimeWaylandTargetStatus::INVALID_INPUT: return "invalid_input";
    case VulkanRuntimeWaylandTargetStatus::SURFACE_FAILED: return "surface_failed";
    case VulkanRuntimeWaylandTargetStatus::SURFACE_FACTS_FAILED: return "surface_facts_failed";
    case VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED:
      return "output_realization_failed";
    case VulkanRuntimeWaylandTargetStatus::SWAPCHAIN_FAILED: return "swapchain_failed";
    case VulkanRuntimeWaylandTargetStatus::TARGET_FAILED: return "target_failed";
  }
  return "unknown";
}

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
  auto result = CreateCore(input);
  if (result.first != VulkanRuntimeWaylandTargetStatus::SUCCESS || !result.second)
    return result;
  const auto status = result.second->RealizeOutput(input.outputContract,
                                                   input.presentationGeneration);
  if (status != VulkanRuntimeWaylandTargetStatus::SUCCESS)
    return {status, nullptr};
  return result;
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::RealizeOutput(
    const VulkanOutputTransformContract& contract, uint64_t presentationGeneration)
{
  if (m_nextSwapchainGeneration == 0)
    return VulkanRuntimeWaylandTargetStatus::INVALID_INPUT;
  const auto generation = m_nextSwapchainGeneration;
  const auto status = RealizeOutput(contract, presentationGeneration, generation);
  if (status == VulkanRuntimeWaylandTargetStatus::SUCCESS)
    ++m_nextSwapchainGeneration;
  return status;
}

std::pair<VulkanRuntimeWaylandTargetStatus, std::unique_ptr<VulkanRuntimeWaylandTarget>>
VulkanRuntimeWaylandTarget::CreateCore(const VulkanRuntimeWaylandTargetInput& input)
{
  if (input.display == nullptr || input.surface == nullptr ||
      !input.surfaceIdentity.IsValid() || !input.drawableGeneration.IsValid() ||
      !input.geometry.IsValid() || !input.geometry.generation.has_value() ||
      !input.geometry.drawableGeneration.has_value() || input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeWaylandTargetStatus::INVALID_INPUT, nullptr};

  auto result = std::unique_ptr<VulkanRuntimeWaylandTarget>(new VulkanRuntimeWaylandTarget);
  result->m_foundation = &input.foundation;
  result->m_geometry = input.geometry;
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
  result->m_surface = std::move(surface);
  return {VulkanRuntimeWaylandTargetStatus::SUCCESS, std::move(result)};
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::RealizeOutput(
    const VulkanOutputTransformContract& contract,
    uint64_t presentationGeneration,
    uint64_t swapchainGeneration,
    VkSwapchainKHR oldSwapchain)
{
  if (!m_foundation || !m_surface.IsValid() || presentationGeneration == 0 ||
      swapchainGeneration == 0)
    return VulkanRuntimeWaylandTargetStatus::INVALID_INPUT;
  const auto realization = ResolveVulkanWaylandOutputRealization(contract, m_surfaceFacts);
  if (!realization.IsValid())
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;
  m_realization = *realization.realization;
  VulkanWaylandSwapchain swapchain;
  VulkanWaylandSwapchainRequest request{
      m_foundation->Device().Get(), m_surface.Surface(), oldSwapchain,
      m_foundation->Device().ExecutionContext(), swapchainGeneration,
      m_surface.SurfaceGeneration(), m_realization.format,
      m_realization.colorSpace,
      VkExtent2D{static_cast<uint32_t>(m_surface.Geometry().drawableExtent.Width()),
                 static_cast<uint32_t>(m_surface.Geometry().drawableExtent.Height())},
      m_surfaceFacts.capabilities, m_foundation->Device().GraphicsFamily(),
      m_foundation->Device().PresentFamily(), VK_PRESENT_MODE_FIFO_KHR};
  if (swapchain.Create(request) != VulkanWaylandSwapchainStatus::SUCCESS)
    return VulkanRuntimeWaylandTargetStatus::SWAPCHAIN_FAILED;
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandPresentationTargetIdentity identity{
      m_surface.SurfaceIdentity(), m_surface.DrawableGeneration(), presentationGeneration,
      swapchainGeneration, m_foundation->Device().ExecutionContext()};
  if (m_target.Bind(std::move(m_surface), std::move(swapchain), std::move(lifecycle),
                    m_geometry, identity) != VulkanWaylandPresentationTargetStatus::READY)
    return VulkanRuntimeWaylandTargetStatus::TARGET_FAILED;
  return VulkanRuntimeWaylandTargetStatus::SUCCESS;
}
} // namespace KODI::RENDERING::VULKAN
