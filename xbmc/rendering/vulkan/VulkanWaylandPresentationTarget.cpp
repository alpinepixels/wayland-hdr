#include "VulkanWaylandPresentationTarget.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanWaylandPresentationTargetStatus VulkanWaylandPresentationTarget::Bind(
    std::shared_ptr<VulkanWaylandSurfaceOwner> surface,
    VulkanWaylandSwapchain swapchain,
    VulkanWaylandFrameLifecycle lifecycle,
    KODI::WINDOWING::PresentationGeometry geometry,
    VulkanWaylandPresentationTargetIdentity identity) noexcept
{
  if (m_ready || !identity.IsValid() || !surface || !surface->IsValid() || !swapchain.IsValid() ||
      swapchain.Generation() != identity.swapchainGeneration ||
      surface->SurfaceGeneration() != identity.surface.generation ||
      swapchain.SurfaceGeneration() != identity.surface.generation ||
      surface->ExecutionContext() != identity.executionContext ||
      surface->SurfaceIdentity() != identity.surface ||
      !geometry.IsValid())
    return VulkanWaylandPresentationTargetStatus::INVALID_REQUEST;
  if (swapchain.Generation() != identity.swapchainGeneration ||
      swapchain.ImageCount() == 0)
    return VulkanWaylandPresentationTargetStatus::SWAPCHAIN_MISMATCH;
  m_surface = std::move(surface);
  m_swapchain = std::move(swapchain);
  m_lifecycle = std::move(lifecycle);
  m_geometry = geometry;
  m_identity = identity;
  m_ready = true;
  return VulkanWaylandPresentationTargetStatus::READY;
}

bool VulkanWaylandPresentationTarget::CanDestroy() const noexcept
{
  if (!m_ready)
    return true;
  for (uint32_t i = 0; i < m_swapchain.ImageCount(); ++i)
  {
    if (m_lifecycle.State(i) != VulkanWaylandImageState::FREE)
      return false;
  }
  return true;
}

bool VulkanWaylandPresentationTarget::DestroyForDestructiveActivation() noexcept
{
  if (!m_ready || !CanDestroy())
    return false;
  m_swapchain.Destroy();
  m_surface.reset();
  m_lifecycle = {};
  m_geometry = {};
  m_identity = {};
  m_ready = false;
  return true;
}
} // namespace KODI::RENDERING::VULKAN
