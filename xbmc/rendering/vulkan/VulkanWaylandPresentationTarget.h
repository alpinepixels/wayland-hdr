#pragma once

#include "VulkanWaylandFrameLifecycle.h"
#include "VulkanWaylandSurfaceOwner.h"
#include "VulkanWaylandSwapchain.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{

struct VulkanWaylandPresentationTargetIdentity
{
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  uint64_t presentationGeneration{};
  uint64_t swapchainGeneration{};
  GraphicsExecutionContextIdentity executionContext;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return surface.IsValid() && drawable.IsValid() && presentationGeneration != 0 &&
           swapchainGeneration != 0 && executionContext.IsValid();
  }
  friend bool operator==(const VulkanWaylandPresentationTargetIdentity&,
                         const VulkanWaylandPresentationTargetIdentity&) = default;
};

enum class VulkanWaylandPresentationTargetStatus
{
  READY,
  INVALID_REQUEST,
  SURFACE_MISMATCH,
  SWAPCHAIN_MISMATCH,
  NOT_QUIESCENT,
};

//! Native realization bound to one immutable logical presentation snapshot.
//! It does not own or recreate the logical PresentationTargetCoordinator.
class VulkanWaylandPresentationTarget final
{
public:
  VulkanWaylandPresentationTarget() = default;
  ~VulkanWaylandPresentationTarget() = default;
  VulkanWaylandPresentationTarget(const VulkanWaylandPresentationTarget&) = delete;
  VulkanWaylandPresentationTarget& operator=(const VulkanWaylandPresentationTarget&) = delete;
  VulkanWaylandPresentationTarget(VulkanWaylandPresentationTarget&&) noexcept = default;
  VulkanWaylandPresentationTarget& operator=(VulkanWaylandPresentationTarget&&) noexcept = default;

  [[nodiscard]] VulkanWaylandPresentationTargetStatus Bind(
      VulkanWaylandSurfaceOwner surface,
      VulkanWaylandSwapchain swapchain,
      VulkanWaylandFrameLifecycle lifecycle,
      KODI::WINDOWING::PresentationGeometry geometry,
      VulkanWaylandPresentationTargetIdentity identity) noexcept;
  [[nodiscard]] bool IsReady() const noexcept { return m_ready; }
  [[nodiscard]] bool CanDestroy() const noexcept;
  [[nodiscard]] const VulkanWaylandPresentationTargetIdentity& Identity() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] VulkanWaylandSurfaceOwner* Surface() noexcept { return &m_surface; }
  //! Transfer the surface-scoped native owner to a successor target.
  //! Swapchain retirement must not destroy the wl_surface/VkSurface pair.
  [[nodiscard]] VulkanWaylandSurfaceOwner ReleaseSurface() noexcept
  {
    return std::move(m_surface);
  }
  //! Restore a surface owner after a failed successor-generation transaction.
  [[nodiscard]] bool RestoreSurface(VulkanWaylandSurfaceOwner surface) noexcept
  {
    if (!m_ready || m_surface.IsValid() || !surface.IsValid() ||
        surface.SurfaceIdentity() != m_identity.surface ||
        surface.ExecutionContext() != m_identity.executionContext)
      return false;
    m_surface = std::move(surface);
    return true;
  }
  [[nodiscard]] const KODI::WINDOWING::PresentationGeometry& Geometry() const noexcept
  {
    return m_geometry;
  }
  [[nodiscard]] VulkanWaylandSwapchain* Swapchain() noexcept { return &m_swapchain; }
  [[nodiscard]] VulkanWaylandFrameLifecycle* Lifecycle() noexcept { return &m_lifecycle; }

private:
  VulkanWaylandSurfaceOwner m_surface;
  VulkanWaylandSwapchain m_swapchain;
  VulkanWaylandFrameLifecycle m_lifecycle;
  KODI::WINDOWING::PresentationGeometry m_geometry;
  VulkanWaylandPresentationTargetIdentity m_identity;
  bool m_ready{};
};

} // namespace KODI::RENDERING::VULKAN
