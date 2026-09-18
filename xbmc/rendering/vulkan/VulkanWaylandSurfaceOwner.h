#pragma once

#include "rendering/GraphicsExecutionContext.h"
#include "windowing/PresentationGeometry.h"
#include "windowing/PresentationSurfaceIdentity.h"

#include <cstdint>
#include <memory>

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_wayland.h>

struct wl_display;
struct wl_surface;

namespace KODI::RENDERING::VULKAN
{
struct VulkanWaylandSurfaceRequest
{
  VkInstance instance{};
  wl_display* display{};
  wl_surface* surface{};
  uint64_t surfaceGeneration{};
  GraphicsExecutionContextIdentity executionContext;
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
};

struct VulkanWaylandSurfaceNativeApi
{
  PFN_vkCreateWaylandSurfaceKHR createSurface{vkCreateWaylandSurfaceKHR};
  PFN_vkDestroySurfaceKHR destroySurface{vkDestroySurfaceKHR};
};

enum class VulkanWaylandSurfaceStatus
{
  SUCCESS,
  INVALID_REQUEST,
  CREATE_FAILED,
  ALREADY_CREATED,
};

class VulkanWaylandSurfaceOwner final
{
public:
  VulkanWaylandSurfaceOwner() = default;
  ~VulkanWaylandSurfaceOwner();

  VulkanWaylandSurfaceOwner(const VulkanWaylandSurfaceOwner&) = delete;
  VulkanWaylandSurfaceOwner& operator=(const VulkanWaylandSurfaceOwner&) = delete;
  VulkanWaylandSurfaceOwner(VulkanWaylandSurfaceOwner&&) noexcept;
  VulkanWaylandSurfaceOwner& operator=(VulkanWaylandSurfaceOwner&&) noexcept;

  [[nodiscard]] VulkanWaylandSurfaceStatus Create(
      const VulkanWaylandSurfaceRequest& request,
      VulkanWaylandSurfaceNativeApi api = {}) noexcept;
  void Destroy() noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_surface != VK_NULL_HANDLE; }
  [[nodiscard]] VkSurfaceKHR Surface() const noexcept { return m_surface; }
  [[nodiscard]] VkInstance Instance() const noexcept { return m_instance; }
  [[nodiscard]] wl_display* Display() const noexcept { return m_display; }
  [[nodiscard]] wl_surface* WaylandSurface() const noexcept { return m_waylandSurface; }
  [[nodiscard]] uint64_t SurfaceGeneration() const noexcept { return m_surfaceGeneration; }
  [[nodiscard]] const KODI::WINDOWING::PresentationSurfaceIdentity& SurfaceIdentity() const noexcept
  {
    return m_surfaceIdentity;
  }
  [[nodiscard]] const KODI::WINDOWING::PresentationDrawableGeneration& DrawableGeneration() const noexcept
  {
    return m_drawableGeneration;
  }
  [[nodiscard]] const KODI::WINDOWING::PresentationGeometry& Geometry() const noexcept
  {
    return m_geometry;
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }

private:
  VkInstance m_instance{};
  VkSurfaceKHR m_surface{};
  wl_display* m_display{};
  wl_surface* m_waylandSurface{};
  uint64_t m_surfaceGeneration{};
  KODI::WINDOWING::PresentationSurfaceIdentity m_surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration m_drawableGeneration;
  KODI::WINDOWING::PresentationGeometry m_geometry;
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanWaylandSurfaceNativeApi m_api;
};
} // namespace KODI::RENDERING::VULKAN
