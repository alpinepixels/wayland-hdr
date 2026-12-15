#include "VulkanWaylandPresentationTarget.h"

#include "VulkanDevice.h"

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
  if (m_swapchain.HasActiveDirectWrappers())
    return false;
  for (uint32_t i = 0; i < m_swapchain.ImageCount(); ++i)
  {
    if (m_lifecycle.State(i) != VulkanWaylandImageState::FREE &&
        m_lifecycle.State(i) != VulkanWaylandImageState::PRESENT_RELEASED)
      return false;
  }
  return true;
}

bool VulkanWaylandPresentationTarget::CanDestroyForDestructiveActivation() noexcept
{
  if (!m_ready)
    return true;
  return m_lifecycle.CanDestroyForDestructiveActivation(m_swapchain);
}

bool VulkanWaylandPresentationTarget::DestroyForDestructiveActivation() noexcept
{
  if (!m_ready || !CanDestroyForDestructiveActivation())
    return false;
  m_swapchain.Destroy();
  m_surface.reset();
  m_lifecycle = {};
  m_geometry = {};
  m_identity = {};
  m_ready = false;
  return true;
}

VulkanWaylandPresentationShutdownStatus VulkanWaylandPresentationTarget::InspectFinalShutdown(
    const VulkanTerminalDeviceTeardownAuthority* authority,
    const VulkanWaylandPresentationTargetIdentity& expectedIdentity) const noexcept
{
  if (!m_ready)
    return VulkanWaylandPresentationShutdownStatus::NOT_READY;
  if (expectedIdentity != m_identity)
    return VulkanWaylandPresentationShutdownStatus::STALE_TARGET;
  if (!m_surface || !m_surface->IsValid() || !m_swapchain.IsValid() ||
      m_surface->SurfaceIdentity() != m_identity.surface ||
      m_surface->ExecutionContext() != m_identity.executionContext ||
      m_swapchain.Generation() != m_identity.swapchainGeneration ||
      m_swapchain.SurfaceGeneration() != m_identity.surface.generation ||
      m_swapchain.ExecutionContext() != m_identity.executionContext ||
      m_swapchain.ImageCount() == 0)
    return VulkanWaylandPresentationShutdownStatus::INVALID_TARGET_STATE;

  if (!authority)
    return CanDestroy() ? VulkanWaylandPresentationShutdownStatus::NORMALLY_RETIRABLE
                        : VulkanWaylandPresentationShutdownStatus::WAITING_FOR_TERMINAL_DEVICE_AUTHORITY;
  if (!authority->IsValid() || authority->Device() != m_swapchain.Device() ||
      authority->ExecutionContext() != m_identity.executionContext)
    return VulkanWaylandPresentationShutdownStatus::INVALID_AUTHORITY;

  // Terminal device authority covers Vulkan queue work, not the presentation engine's use of an
  // enqueued image. Require the exact per-present release fence to be consumed before teardown.
  if (m_lifecycle.HasOutstandingPresentationOwnership() || m_swapchain.HasActiveDirectWrappers())
    return VulkanWaylandPresentationShutdownStatus::PRESENTATION_RELEASE_PENDING;
  return VulkanWaylandPresentationShutdownStatus::TERMINALLY_DESTRUCTIBLE;
}

VulkanWaylandPresentationShutdownStatus VulkanWaylandPresentationTarget::DestroyForFinalShutdown(
    const VulkanTerminalDeviceTeardownAuthority& authority,
    const VulkanWaylandPresentationTargetIdentity& expectedIdentity) noexcept
{
  auto readiness = InspectFinalShutdown(&authority, expectedIdentity);
  if (readiness == VulkanWaylandPresentationShutdownStatus::PRESENTATION_RELEASE_PENDING)
  {
    // Validate the caller's exact authority and target before polling any present fence. A stale
    // teardown request must neither consume another generation's evidence nor mutate its record.
    const auto release = m_lifecycle.ProgressPresentedReleases(m_swapchain);
    if (release == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
      return VulkanWaylandPresentationShutdownStatus::PRESENTATION_RELEASE_PENDING;
    if (release != VulkanWaylandFrameStatus::SUCCESS)
      return VulkanWaylandPresentationShutdownStatus::INVALID_TARGET_STATE;
    readiness = InspectFinalShutdown(&authority, expectedIdentity);
  }
  if (readiness != VulkanWaylandPresentationShutdownStatus::TERMINALLY_DESTRUCTIBLE)
    return readiness;

  // Do not fabricate PRESENTED -> FREE. Terminal destruction ends this lifecycle as a whole.
  m_swapchain.Destroy();
  m_surface.reset();
  m_lifecycle = {};
  m_geometry = {};
  m_identity = {};
  m_ready = false;
  return VulkanWaylandPresentationShutdownStatus::DESTROYED;
}
} // namespace KODI::RENDERING::VULKAN
