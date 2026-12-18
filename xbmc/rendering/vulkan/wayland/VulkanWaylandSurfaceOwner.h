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
  GraphicsExecutionContextIdentity executionContext;
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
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
  [[nodiscard]] uint64_t SurfaceGeneration() const noexcept
  {
    return m_surfaceIdentity.generation;
  }
  [[nodiscard]] const KODI::WINDOWING::PresentationSurfaceIdentity& SurfaceIdentity() const noexcept
  {
    return m_surfaceIdentity;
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
  KODI::WINDOWING::PresentationSurfaceIdentity m_surfaceIdentity;
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanWaylandSurfaceNativeApi m_api;
};
} // namespace KODI::RENDERING::VULKAN
