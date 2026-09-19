#include "VulkanWaylandSurfaceOwner.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanWaylandSurfaceOwner::~VulkanWaylandSurfaceOwner()
{
  Destroy();
}

VulkanWaylandSurfaceOwner::VulkanWaylandSurfaceOwner(VulkanWaylandSurfaceOwner&& other) noexcept
  : m_instance(std::exchange(other.m_instance, VK_NULL_HANDLE)),
    m_surface(std::exchange(other.m_surface, VK_NULL_HANDLE)),
    m_display(std::exchange(other.m_display, nullptr)),
    m_waylandSurface(std::exchange(other.m_waylandSurface, nullptr)),
    m_surfaceGeneration(std::exchange(other.m_surfaceGeneration, 0)),
    m_surfaceIdentity(other.m_surfaceIdentity),
    m_drawableGeneration(other.m_drawableGeneration),
    m_geometry(other.m_geometry),
    m_executionContext(other.m_executionContext),
    m_api(other.m_api)
{
}

VulkanWaylandSurfaceOwner& VulkanWaylandSurfaceOwner::operator=(
    VulkanWaylandSurfaceOwner&& other) noexcept
{
  if (this != &other)
  {
    Destroy();
    m_instance = std::exchange(other.m_instance, VK_NULL_HANDLE);
    m_surface = std::exchange(other.m_surface, VK_NULL_HANDLE);
    m_display = std::exchange(other.m_display, nullptr);
    m_waylandSurface = std::exchange(other.m_waylandSurface, nullptr);
    m_surfaceGeneration = std::exchange(other.m_surfaceGeneration, 0);
    m_surfaceIdentity = other.m_surfaceIdentity;
    m_drawableGeneration = other.m_drawableGeneration;
    m_geometry = other.m_geometry;
    m_executionContext = other.m_executionContext;
    m_api = other.m_api;
  }
  return *this;
}

VulkanWaylandSurfaceStatus VulkanWaylandSurfaceOwner::Create(
    const VulkanWaylandSurfaceRequest& request,
    VulkanWaylandSurfaceNativeApi api) noexcept
{
  if (IsValid())
    return VulkanWaylandSurfaceStatus::ALREADY_CREATED;
  if (request.instance == VK_NULL_HANDLE || request.display == nullptr ||
      request.surface == nullptr || request.surfaceGeneration == 0 ||
      !request.executionContext.IsValid() ||
      ((request.surfaceIdentity.IsValid() || request.drawableGeneration.IsValid() ||
        request.geometry.IsValid()) &&
       (!request.surfaceIdentity.IsValid() || !request.drawableGeneration.IsValid() ||
        !request.geometry.IsValid() || !request.geometry.generation ||
        request.surfaceIdentity.generation != request.surfaceGeneration ||
        request.geometry.drawableGeneration != request.drawableGeneration)) ||
      api.createSurface == nullptr ||
      api.destroySurface == nullptr)
    return VulkanWaylandSurfaceStatus::INVALID_REQUEST;

  VkWaylandSurfaceCreateInfoKHR createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
  createInfo.display = request.display;
  createInfo.surface = request.surface;
  VkSurfaceKHR surface{};
  if (api.createSurface(request.instance, &createInfo, nullptr, &surface) != VK_SUCCESS ||
      surface == VK_NULL_HANDLE)
    return VulkanWaylandSurfaceStatus::CREATE_FAILED;

  m_instance = request.instance;
  m_surface = surface;
  m_display = request.display;
  m_waylandSurface = request.surface;
  m_surfaceGeneration = request.surfaceGeneration;
  m_surfaceIdentity = request.surfaceIdentity;
  m_drawableGeneration = request.drawableGeneration;
  m_geometry = request.geometry;
  m_executionContext = request.executionContext;
  m_api = api;
  return VulkanWaylandSurfaceStatus::SUCCESS;
}

void VulkanWaylandSurfaceOwner::Destroy() noexcept
{
  if (m_surface != VK_NULL_HANDLE && m_api.destroySurface != nullptr &&
      m_instance != VK_NULL_HANDLE)
    m_api.destroySurface(m_instance, m_surface, nullptr);
  m_instance = VK_NULL_HANDLE;
  m_surface = VK_NULL_HANDLE;
  m_display = nullptr;
  m_waylandSurface = nullptr;
  m_surfaceGeneration = 0;
  m_surfaceIdentity = {};
  m_drawableGeneration = {};
  m_geometry = {};
  m_executionContext = {};
}
} // namespace KODI::RENDERING::VULKAN
