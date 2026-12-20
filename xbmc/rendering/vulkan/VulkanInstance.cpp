/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanInstance.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr uint32_t RequestedApiVersion = VK_API_VERSION_1_3;
constexpr char WaylandSurfaceExtensionName[] = "VK_KHR_wayland_surface";
constexpr char SurfaceCapabilities2ExtensionName[] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
constexpr char SurfaceMaintenance1ExtensionName[] = VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME;
constexpr std::array<const char*, 2> RequiredInstanceExtensions{
    VK_KHR_SURFACE_EXTENSION_NAME, WaylandSurfaceExtensionName};

bool HasExtension(PFN_vkEnumerateInstanceExtensionProperties enumerate, const char* name)
{
  uint32_t count{};
  if (enumerate(nullptr, &count, nullptr) != VK_SUCCESS)
    return false;

  std::vector<VkExtensionProperties> extensions(count);
  if (enumerate(nullptr, &count, extensions.data()) != VK_SUCCESS)
    return false;

  return std::any_of(extensions.begin(), extensions.end(), [name](const auto& extension) {
    return std::strcmp(extension.extensionName, name) == 0;
  });
}

bool HasDeviceExtension(PFN_vkEnumerateDeviceExtensionProperties enumerate,
                        VkPhysicalDevice device,
                        const char* name)
{
  uint32_t count{};
  if (enumerate(device, nullptr, &count, nullptr) != VK_SUCCESS)
    return false;

  std::vector<VkExtensionProperties> extensions(count);
  if (enumerate(device, nullptr, &count, extensions.data()) != VK_SUCCESS)
    return false;

  return std::any_of(extensions.begin(), extensions.end(), [name](const auto& extension) {
    return std::strcmp(extension.extensionName, name) == 0;
  });
}

} // namespace

VulkanInstance::VulkanInstance(VkInstance instance,
                               PFN_vkDestroyInstance destroyInstance,
                               bool surfaceMaintenance1Enabled,
                               uint32_t apiVersion,
                               std::vector<std::string> enabledExtensions) noexcept
  : m_instance(instance),
    m_destroyInstance(destroyInstance),
    m_surfaceMaintenance1Enabled(surfaceMaintenance1Enabled),
    m_apiVersion(apiVersion),
    m_enabledExtensions(std::move(enabledExtensions))
{
}

VulkanInstance::~VulkanInstance()
{
  Reset();
}

VulkanInstance::VulkanInstance(VulkanInstance&& other) noexcept
  : m_instance(other.m_instance),
    m_destroyInstance(other.m_destroyInstance),
    m_surfaceMaintenance1Enabled(other.m_surfaceMaintenance1Enabled),
    m_apiVersion(other.m_apiVersion),
    m_enabledExtensions(std::move(other.m_enabledExtensions))
{
  other.m_instance = VK_NULL_HANDLE;
  other.m_destroyInstance = nullptr;
  other.m_surfaceMaintenance1Enabled = false;
  other.m_apiVersion = VK_API_VERSION_1_3;
}

VulkanInstance& VulkanInstance::operator=(VulkanInstance&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_instance = other.m_instance;
    m_destroyInstance = other.m_destroyInstance;
    m_surfaceMaintenance1Enabled = other.m_surfaceMaintenance1Enabled;
    m_apiVersion = other.m_apiVersion;
    m_enabledExtensions = std::move(other.m_enabledExtensions);
    other.m_instance = VK_NULL_HANDLE;
    other.m_destroyInstance = nullptr;
    other.m_surfaceMaintenance1Enabled = false;
    other.m_apiVersion = VK_API_VERSION_1_3;
  }
  return *this;
}

void VulkanInstance::Reset() noexcept
{
  if (m_instance != VK_NULL_HANDLE && m_destroyInstance)
    m_destroyInstance(m_instance, nullptr);
  m_instance = VK_NULL_HANDLE;
  m_destroyInstance = nullptr;
  m_surfaceMaintenance1Enabled = false;
  m_enabledExtensions.clear();
}

VulkanNativeApi SystemVulkanNativeApi()
{
  return {vkEnumerateInstanceVersion,
          vkEnumerateInstanceExtensionProperties,
          vkCreateInstance,
          vkDestroyInstance,
          vkEnumeratePhysicalDevices,
          vkEnumerateDeviceExtensionProperties,
          vkGetPhysicalDeviceProperties2};
}

bool VulkanInstance::SwapchainColorSpaceEnabled() const noexcept
{
  for (const auto& extension : m_enabledExtensions)
  {
    if (extension == VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)
      return true;
  }
  return false;
}

VulkanBackendCreationResult CreateVulkanBackendFoundation(
    const VulkanNativeApi& api,
    std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity,
    VulkanDevicePlacement placement)
{
  VulkanBackendCreationResult result;
  if (!api.enumerateInstanceVersion || !api.enumerateInstanceExtensionProperties ||
      !api.createInstance || !api.destroyInstance || !api.enumeratePhysicalDevices ||
      !api.enumerateDeviceExtensionProperties || !api.getPhysicalDeviceProperties2)
  {
    result.status = VulkanInstanceStatus::API_VERSION_UNSUPPORTED;
    result.diagnostic = "incomplete Vulkan native API";
    return result;
  }

  uint32_t loaderVersion{};
  if (api.enumerateInstanceVersion(&loaderVersion) != VK_SUCCESS ||
      VK_VERSION_MAJOR(loaderVersion) < VK_VERSION_MAJOR(RequestedApiVersion) ||
      (VK_VERSION_MAJOR(loaderVersion) == VK_VERSION_MAJOR(RequestedApiVersion) &&
       VK_VERSION_MINOR(loaderVersion) < VK_VERSION_MINOR(RequestedApiVersion)))
  {
    result.status = VulkanInstanceStatus::API_VERSION_UNSUPPORTED;
    result.diagnostic = "Vulkan 1.3 instance API unavailable";
    return result;
  }
  result.apiVersion = RequestedApiVersion;

  for (const auto* extension : RequiredInstanceExtensions)
  {
    if (!HasExtension(api.enumerateInstanceExtensionProperties, extension))
    {
      result.status = VulkanInstanceStatus::INSTANCE_EXTENSION_MISSING;
      result.diagnostic = std::string("missing instance extension: ") + extension;
      return result;
    }
  }

  const bool enableSurfaceMaintenance1 =
      HasExtension(api.enumerateInstanceExtensionProperties, SurfaceCapabilities2ExtensionName) &&
      HasExtension(api.enumerateInstanceExtensionProperties, SurfaceMaintenance1ExtensionName);
  std::vector<const char*> enabledExtensions{VK_KHR_SURFACE_EXTENSION_NAME,
                                             WaylandSurfaceExtensionName};
  if (enableSurfaceMaintenance1)
  {
    enabledExtensions.emplace_back(SurfaceCapabilities2ExtensionName);
    enabledExtensions.emplace_back(SurfaceMaintenance1ExtensionName);
  }
  // When offered, the Wayland swapchain presents with VK_COLOR_SPACE_PASS_THROUGH_EXT (Kodi's
  // image description owns the transfer), which is only a valid colour space with this
  // extension. Without it the surface resolves to SRGB_UNMANAGED_NONE. The separate optional
  // VK_EXT_hdr_metadata *device* extension is used only by the explicit Gamescope WSI-owned PQ
  // commit; it never replaces Kodi's ColorManager in the ordinary Wayland output path.
  if (HasExtension(api.enumerateInstanceExtensionProperties,
                   VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
    enabledExtensions.emplace_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
  VkApplicationInfo applicationInfo{};
  applicationInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  applicationInfo.pApplicationName = "Kodi Vulkan foundation";
  applicationInfo.applicationVersion = 1;
  applicationInfo.pEngineName = "Kodi";
  applicationInfo.engineVersion = 1;
  applicationInfo.apiVersion = RequestedApiVersion;
  VkInstanceCreateInfo createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  createInfo.pApplicationInfo = &applicationInfo;
  createInfo.enabledExtensionCount = enabledExtensions.size();
  createInfo.ppEnabledExtensionNames = enabledExtensions.data();

  VkInstance instance{};
  if (api.createInstance(&createInfo, nullptr, &instance) != VK_SUCCESS ||
      instance == VK_NULL_HANDLE)
  {
    result.status = VulkanInstanceStatus::INSTANCE_CREATION_FAILED;
    result.diagnostic = "vkCreateInstance failed";
    return result;
  }
  std::vector<std::string> enabledInstanceExtensions;
  enabledInstanceExtensions.reserve(enabledExtensions.size());
  for (const auto* extension : enabledExtensions)
    enabledInstanceExtensions.emplace_back(extension);
  result.instance = std::make_unique<VulkanInstance>(instance, api.destroyInstance,
                                                      enableSurfaceMaintenance1, RequestedApiVersion,
                                                      std::move(enabledInstanceExtensions));

  uint32_t deviceCount{};
  if (api.enumeratePhysicalDevices(instance, &deviceCount, nullptr) != VK_SUCCESS)
  {
    result.status = VulkanInstanceStatus::INSTANCE_CREATION_FAILED;
    result.diagnostic = "physical-device enumeration failed";
    return result;
  }
  if (deviceCount == 0)
  {
    result.deviceSelection.status = VulkanDeviceSelectionStatus::NO_PHYSICAL_DEVICES;
    result.status = VulkanInstanceStatus::SUCCESS;
    return result;
  }

  std::vector<VkPhysicalDevice> devices(deviceCount);
  if (api.enumeratePhysicalDevices(instance, &deviceCount, devices.data()) != VK_SUCCESS)
  {
    result.status = VulkanInstanceStatus::INSTANCE_CREATION_FAILED;
    result.diagnostic = "physical-device enumeration failed";
    return result;
  }

  std::vector<VulkanPhysicalDeviceCandidate> candidates;
  candidates.reserve(devices.size());
  for (const auto device : devices)
  {
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = nullptr;
    api.getPhysicalDeviceProperties2(device, &properties2);
    properties = properties2.properties;

    VulkanPhysicalDeviceCandidate candidate{device, properties.apiVersion, {}, false, false, properties.deviceName,
                                            properties.vendorID, properties.deviceID,
                                            properties.deviceType};
    candidate.drmExtensionAdvertised = HasDeviceExtension(
        api.enumerateDeviceExtensionProperties, device, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME);
    if (candidate.drmExtensionAdvertised)
    {
      VkPhysicalDeviceDrmPropertiesEXT drmProperties{};
      drmProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT;
      properties2.pNext = &drmProperties;
      api.getPhysicalDeviceProperties2(device, &properties2);
      candidate.hasRender = drmProperties.hasRender;
      if (candidate.hasRender)
      {
        candidate.canonicalIdentity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(
            drmProperties.renderMajor, drmProperties.renderMinor);
      }
    }
    candidates.push_back(std::move(candidate));
  }

  result.deviceSelection = SelectPhysicalDevice(candidates, expectedIdentity, placement);
  result.candidates = std::move(candidates);
  result.status = VulkanInstanceStatus::SUCCESS;
  return result;
}

} // namespace KODI::RENDERING::VULKAN
