#pragma once

#include "VulkanWaylandFrameLifecycle.h"
#include "rendering/vulkan/wayland/VulkanWaylandSurfaceOwner.h"
#include "VulkanWaylandSwapchain.h"

#include <memory>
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

//! Final-shutdown disposition for a target whose ordinary image-reacquire lifecycle may not finish.
enum class VulkanWaylandPresentationShutdownStatus
{
  NOT_READY,
  NORMALLY_RETIRABLE,
  WAITING_FOR_TERMINAL_DEVICE_AUTHORITY,
  PRESENTATION_RELEASE_PENDING,
  TERMINALLY_DESTRUCTIBLE,
  INVALID_AUTHORITY,
  STALE_TARGET,
  INVALID_TARGET_STATE,
  DESTROYED,
};

class VulkanTerminalDeviceTeardownAuthority;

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
      std::shared_ptr<VulkanWaylandSurfaceOwner> surface,
      VulkanWaylandSwapchain swapchain,
      VulkanWaylandFrameLifecycle lifecycle,
      KODI::WINDOWING::PresentationGeometry geometry,
      VulkanWaylandPresentationTargetIdentity identity) noexcept;
  [[nodiscard]] bool IsReady() const noexcept { return m_ready; }
  [[nodiscard]] bool CanDestroy() const noexcept;
  //! Nonterminal destructive replacement additionally requires exact WSI present-release proof.
  [[nodiscard]] bool CanDestroyForDestructiveActivation() noexcept;
  [[nodiscard]] bool DestroyForDestructiveActivation() noexcept;
  [[nodiscard]] VulkanWaylandPresentationShutdownStatus InspectFinalShutdown(
      const VulkanTerminalDeviceTeardownAuthority* authority,
      const VulkanWaylandPresentationTargetIdentity& expectedIdentity) const noexcept;
  [[nodiscard]] VulkanWaylandPresentationShutdownStatus DestroyForFinalShutdown(
      const VulkanTerminalDeviceTeardownAuthority& authority,
      const VulkanWaylandPresentationTargetIdentity& expectedIdentity) noexcept;
  [[nodiscard]] const VulkanWaylandPresentationTargetIdentity& Identity() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] VulkanWaylandSurfaceOwner* Surface() noexcept { return m_surface.get(); }
  [[nodiscard]] const VulkanWaylandSurfaceOwner* Surface() const noexcept
  {
    return m_surface.get();
  }
  [[nodiscard]] const std::shared_ptr<VulkanWaylandSurfaceOwner>& SurfaceDomain() const noexcept
  {
    return m_surface;
  }
  [[nodiscard]] const KODI::WINDOWING::PresentationGeometry& Geometry() const noexcept
  {
    return m_geometry;
  }
  [[nodiscard]] VulkanWaylandSwapchain* Swapchain() noexcept { return &m_swapchain; }
  [[nodiscard]] const VulkanWaylandSwapchain* Swapchain() const noexcept { return &m_swapchain; }
  [[nodiscard]] VulkanWaylandFrameLifecycle* Lifecycle() noexcept { return &m_lifecycle; }
  [[nodiscard]] const VulkanWaylandFrameLifecycle* Lifecycle() const noexcept
  {
    return &m_lifecycle;
  }

private:
  std::shared_ptr<VulkanWaylandSurfaceOwner> m_surface;
  VulkanWaylandSwapchain m_swapchain;
  VulkanWaylandFrameLifecycle m_lifecycle;
  KODI::WINDOWING::PresentationGeometry m_geometry;
  VulkanWaylandPresentationTargetIdentity m_identity;
  bool m_ready{};
};

} // namespace KODI::RENDERING::VULKAN
