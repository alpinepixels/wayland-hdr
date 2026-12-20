/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VulkanDeviceSelection.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanInstanceStatus
{
  SUCCESS,
  INSTANCE_EXTENSION_MISSING,
  INSTANCE_CREATION_FAILED,
  API_VERSION_UNSUPPORTED,
};

struct VulkanInstanceResult
{
  VulkanInstanceStatus status{VulkanInstanceStatus::INSTANCE_CREATION_FAILED};
  uint32_t apiVersion{};
  std::string diagnostic;
};

struct VulkanNativeApi
{
  PFN_vkEnumerateInstanceVersion enumerateInstanceVersion{};
  PFN_vkEnumerateInstanceExtensionProperties enumerateInstanceExtensionProperties{};
  PFN_vkCreateInstance createInstance{};
  PFN_vkDestroyInstance destroyInstance{};
  PFN_vkEnumeratePhysicalDevices enumeratePhysicalDevices{};
  PFN_vkEnumerateDeviceExtensionProperties enumerateDeviceExtensionProperties{};
  PFN_vkGetPhysicalDeviceProperties2 getPhysicalDeviceProperties2{};
};

class VulkanInstance
{
public:
  VulkanInstance() = default;
  VulkanInstance(VkInstance instance,
                 PFN_vkDestroyInstance destroyInstance,
                 bool surfaceMaintenance1Enabled = false,
                 uint32_t apiVersion = VK_API_VERSION_1_3,
                 std::vector<std::string> enabledExtensions = {}) noexcept;
  ~VulkanInstance();

  VulkanInstance(const VulkanInstance&) = delete;
  VulkanInstance& operator=(const VulkanInstance&) = delete;
  VulkanInstance(VulkanInstance&& other) noexcept;
  VulkanInstance& operator=(VulkanInstance&& other) noexcept;

  [[nodiscard]] VkInstance Get() const noexcept { return m_instance; }
  [[nodiscard]] uint32_t ApiVersion() const noexcept { return m_apiVersion; }
  [[nodiscard]] const std::vector<std::string>& EnabledExtensions() const noexcept
  {
    return m_enabledExtensions;
  }
  [[nodiscard]] bool SurfaceMaintenance1Enabled() const noexcept
  {
    return m_surfaceMaintenance1Enabled;
  }
  //! Observed WSI capability for colour authority resolution: whether this instance enabled
  //! VK_EXT_swapchain_colorspace (and therefore whether non-sRGB colour spaces can be reported).
  [[nodiscard]] bool SwapchainColorSpaceEnabled() const noexcept;
  [[nodiscard]] explicit operator bool() const noexcept { return m_instance != VK_NULL_HANDLE; }

private:
  void Reset() noexcept;

  VkInstance m_instance{};
  PFN_vkDestroyInstance m_destroyInstance{};
  bool m_surfaceMaintenance1Enabled{};
  uint32_t m_apiVersion{VK_API_VERSION_1_3};
  std::vector<std::string> m_enabledExtensions;
};

struct VulkanBackendCreationResult
{
  VulkanInstanceStatus status{VulkanInstanceStatus::INSTANCE_CREATION_FAILED};
  std::unique_ptr<VulkanInstance> instance;
  VulkanDeviceSelectionResult deviceSelection;
  //! Every physical device enumerated, for reporting. Handles belong to the instance above.
  std::vector<VulkanPhysicalDeviceCandidate> candidates;
  uint32_t apiVersion{};
  std::string diagnostic;

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanInstanceStatus::SUCCESS && instance && deviceSelection.Succeeded();
  }
};

[[nodiscard]] VulkanNativeApi SystemVulkanNativeApi();

[[nodiscard]] VulkanBackendCreationResult CreateVulkanBackendFoundation(
    const VulkanNativeApi& api,
    std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity,
    VulkanDevicePlacement placement = VulkanDevicePlacement::FOLLOW_COMPOSITOR);

} // namespace KODI::RENDERING::VULKAN
