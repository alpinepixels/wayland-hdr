#pragma once

#include "VulkanWaylandFrameLifecycle.h"
#include "VulkanWaylandSurfaceOwner.h"
#include "VulkanWaylandSwapchain.h"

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
      VulkanWaylandPresentationTargetIdentity identity) noexcept;
  [[nodiscard]] bool IsReady() const noexcept { return m_ready; }
  [[nodiscard]] bool CanDestroy() const noexcept;
  [[nodiscard]] const VulkanWaylandPresentationTargetIdentity& Identity() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] VulkanWaylandSurfaceOwner* Surface() noexcept { return &m_surface; }
  [[nodiscard]] VulkanWaylandSwapchain* Swapchain() noexcept { return &m_swapchain; }
  [[nodiscard]] VulkanWaylandFrameLifecycle* Lifecycle() noexcept { return &m_lifecycle; }

private:
  VulkanWaylandSurfaceOwner m_surface;
  VulkanWaylandSwapchain m_swapchain;
  VulkanWaylandFrameLifecycle m_lifecycle;
  VulkanWaylandPresentationTargetIdentity m_identity;
  bool m_ready{};
};

} // namespace KODI::RENDERING::VULKAN
