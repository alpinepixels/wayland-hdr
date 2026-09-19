#pragma once

#include "VulkanDeviceSelection.h"
#include "VulkanQueueAuthority.h"
#include "VulkanQueueSelection.h"
#include "rendering/GraphicsExecutionContext.h"

#include <memory>
#include <string>
#include <vector>

#ifndef VK_USE_PLATFORM_WAYLAND_KHR
#define VK_USE_PLATFORM_WAYLAND_KHR
#endif
#include <vulkan/vulkan.h>

struct wl_display;

using VulkanWaylandPresentationSupportFn = VkBool32(VKAPI_PTR*)(VkPhysicalDevice,
                                                                uint32_t,
                                                                wl_display*);

namespace KODI::RENDERING::VULKAN
{
enum class VulkanDeviceStatus
{
  SUCCESS_COMBINED_GRAPHICS_PRESENT,
  SUCCESS_SPLIT_GRAPHICS_PRESENT,
  INVALID_PHYSICAL_DEVICE_INPUT,
  NO_GRAPHICS_QUEUE,
  NO_WAYLAND_PRESENT_QUEUE,
  PHYSICAL_DEVICE_API_VERSION_UNSUPPORTED,
  REQUIRED_DEVICE_EXTENSION_MISSING,
  REQUIRED_DEVICE_FEATURE_MISSING,
  DYNAMIC_RENDERING_EXTENSION_MISSING,
  DYNAMIC_RENDERING_FEATURE_MISSING,
  DYNAMIC_RENDERING_FUNCTION_MISSING,
  DEVICE_CREATION_FAILED,
  QUEUE_ACQUISITION_FAILED,
};

struct VulkanDeviceCapabilitySnapshot
{
  bool directDmaBufImport{false};
  bool dynamicRendering{false};

  [[nodiscard]] bool DirectDmaBufImportCapable() const noexcept
  {
    return directDmaBufImport;
  }
  [[nodiscard]] bool DynamicRenderingEnabled() const noexcept { return dynamicRendering; }
};

struct VulkanDynamicRenderingCommands
{
  PFN_vkCmdBeginRendering beginRendering{nullptr};
  PFN_vkCmdEndRendering endRendering{nullptr};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return beginRendering != nullptr && endRendering != nullptr;
  }
};

struct VulkanDeviceNativeApi
{
  PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueueFamilies{};
  VulkanWaylandPresentationSupportFn getWaylandSupport{};
  PFN_vkEnumerateDeviceExtensionProperties enumerateExtensions{};
  PFN_vkGetPhysicalDeviceFeatures2 getFeatures2{};
  PFN_vkGetPhysicalDeviceProperties2 getProperties2{};
  PFN_vkCreateDevice createDevice{};
  PFN_vkDestroyDevice destroyDevice{};
  PFN_vkGetDeviceQueue getDeviceQueue{};
  PFN_vkGetDeviceProcAddr getDeviceProcAddr{vkGetDeviceProcAddr};
};

struct VulkanDeviceResult
{
  VulkanDeviceStatus status{VulkanDeviceStatus::INVALID_PHYSICAL_DEVICE_INPUT};
  std::unique_ptr<class VulkanDevice> device;
  std::string diagnostic;
};

class VulkanDevice
{
public:
  VulkanDevice() = default;
  VulkanDevice(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
               PFN_vkDestroyDevice destroy, uint32_t graphicsFamily,
               uint32_t presentFamily, VkQueue graphicsQueue, VkQueue presentQueue,
               GraphicsExecutionContextIdentity identity,
               std::vector<std::string> enabledExtensions = {},
               uint64_t timelineSemaphoreMaxValueDifference = UINT64_MAX,
               VulkanDynamicRenderingCommands dynamicRenderingCommands = {},
               uint32_t apiVersion = VK_API_VERSION_1_3) noexcept;
  ~VulkanDevice();
  VulkanDevice(const VulkanDevice&) = delete;
  VulkanDevice& operator=(const VulkanDevice&) = delete;
  VulkanDevice(VulkanDevice&&) noexcept;
  VulkanDevice& operator=(VulkanDevice&&) noexcept;

  [[nodiscard]] VkDevice Get() const noexcept { return m_device; }
  [[nodiscard]] VkInstance Instance() const noexcept { return m_instance; }
  [[nodiscard]] VkPhysicalDevice PhysicalDevice() const noexcept { return m_physicalDevice; }
  [[nodiscard]] VkQueue GraphicsQueue() const noexcept { return m_graphicsQueue; }
  [[nodiscard]] VkQueue PresentQueue() const noexcept { return m_presentQueue; }
  [[nodiscard]] uint32_t GraphicsFamily() const noexcept { return m_graphicsFamily; }
  [[nodiscard]] uint32_t PresentFamily() const noexcept { return m_presentFamily; }
  [[nodiscard]] uint32_t ApiVersion() const noexcept { return m_apiVersion; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] VulkanQueueAuthority& QueueAuthority() noexcept { return *m_queueAuthority; }
  [[nodiscard]] const VulkanQueueAuthority& QueueAuthority() const noexcept
  {
    return *m_queueAuthority;
  }
  [[nodiscard]] const std::vector<std::string>& EnabledDeviceExtensions() const noexcept
  {
    return m_enabledExtensions;
  }
  [[nodiscard]] const VulkanDeviceCapabilitySnapshot& Capabilities() const noexcept
  {
    return m_capabilities;
  }
  [[nodiscard]] uint64_t TimelineSemaphoreMaxValueDifference() const noexcept
  {
    return m_timelineSemaphoreMaxValueDifference;
  }
  [[nodiscard]] const VulkanDynamicRenderingCommands& DynamicRenderingCommands() const noexcept
  {
    return m_dynamicRenderingCommands;
  }

private:
  void Reset() noexcept;
  VkInstance m_instance{};
  VkPhysicalDevice m_physicalDevice{};
  VkDevice m_device{};
  PFN_vkDestroyDevice m_destroy{};
  uint32_t m_graphicsFamily{};
  uint32_t m_presentFamily{};
  VkQueue m_graphicsQueue{};
  VkQueue m_presentQueue{};
  GraphicsExecutionContextIdentity m_identity{};
  std::unique_ptr<VulkanQueueAuthority> m_queueAuthority;
  std::vector<std::string> m_enabledExtensions;
  VulkanDeviceCapabilitySnapshot m_capabilities;
  uint64_t m_timelineSemaphoreMaxValueDifference{UINT64_MAX};
  uint32_t m_apiVersion{VK_API_VERSION_1_3};
  VulkanDynamicRenderingCommands m_dynamicRenderingCommands;
};

[[nodiscard]] VulkanDeviceResult CreateVulkanDevice(
    const VulkanDeviceNativeApi& api,
    const VulkanPhysicalDeviceCandidate& selected,
    wl_display* display,
    GraphicsExecutionContextIdentity identity,
    VkInstance instance);

[[nodiscard]] VulkanDeviceNativeApi SystemVulkanDeviceNativeApi();
} // namespace KODI::RENDERING::VULKAN
