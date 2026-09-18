#pragma once

#include "VulkanRuntimeFoundation.h"
#include "VulkanWaylandOutputRealization.h"
#include "VulkanWaylandPresentationTarget.h"

#include <memory>
#include <utility>

struct wl_display;
struct wl_surface;

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeWaylandTargetStatus
{
  SUCCESS,
  INVALID_INPUT,
  SURFACE_FAILED,
  SURFACE_FACTS_FAILED,
  OUTPUT_REALIZATION_FAILED,
  SWAPCHAIN_FAILED,
  TARGET_FAILED,
};

struct VulkanRuntimeWaylandTargetInput
{
  VulkanRuntimeFoundation& foundation;
  wl_display* display{};
  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  VulkanOutputTransformContract outputContract;
  uint64_t presentationGeneration{};
  uint64_t swapchainGeneration{};
  VkSwapchainKHR oldSwapchain{};
};

class VulkanRuntimeWaylandTarget final
{
public:
  VulkanRuntimeWaylandTarget() = default;
  VulkanRuntimeWaylandTarget(const VulkanRuntimeWaylandTarget&) = delete;
  VulkanRuntimeWaylandTarget& operator=(const VulkanRuntimeWaylandTarget&) = delete;
  VulkanRuntimeWaylandTarget(VulkanRuntimeWaylandTarget&&) noexcept = default;
  VulkanRuntimeWaylandTarget& operator=(VulkanRuntimeWaylandTarget&&) noexcept = default;
  ~VulkanRuntimeWaylandTarget() = default;

  [[nodiscard]] static std::pair<VulkanRuntimeWaylandTargetStatus,
                                 std::unique_ptr<VulkanRuntimeWaylandTarget>>
  Create(const VulkanRuntimeWaylandTargetInput& input);

  [[nodiscard]] VulkanWaylandPresentationTarget& Target() noexcept { return m_target; }
  [[nodiscard]] const VulkanWaylandPresentationTarget& Target() const noexcept
  {
    return m_target;
  }
  [[nodiscard]] const VulkanWaylandOutputRealization& Realization() const noexcept
  {
    return m_realization;
  }
  [[nodiscard]] const VulkanWaylandSurfaceSnapshot& SurfaceFacts() const noexcept
  {
    return m_surfaceFacts;
  }

private:
  VulkanRuntimeFoundation* m_foundation{};
  VulkanWaylandPresentationTarget m_target;
  VulkanWaylandSurfaceSnapshot m_surfaceFacts;
  VulkanWaylandOutputRealization m_realization;
};
} // namespace KODI::RENDERING::VULKAN
