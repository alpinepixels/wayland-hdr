#include "VulkanDevice.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

#include <wayland-client-core.h>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr char Swapchain[] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
uint64_t NextGeneration()
{
  static uint64_t generation{};
  return ++generation;
}

bool HasExtension(PFN_vkEnumerateDeviceExtensionProperties enumerate, VkPhysicalDevice device,
                  const char* name)
{
  uint32_t count{};
  if (enumerate(device, nullptr, &count, nullptr) != VK_SUCCESS)
    return false;
  std::vector<VkExtensionProperties> extensions(count);
  if (enumerate(device, nullptr, &count, extensions.data()) != VK_SUCCESS)
    return false;
  return std::any_of(extensions.begin(), extensions.end(), [name](const auto& ext) {
    return std::strcmp(ext.extensionName, name) == 0;
  });
}
} // namespace

VulkanDevice::VulkanDevice(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
                           PFN_vkDestroyDevice destroy, uint32_t graphicsFamily,
                           uint32_t presentFamily, VkQueue graphicsQueue, VkQueue presentQueue,
                           GraphicsExecutionContextIdentity identity) noexcept
  : m_instance(instance),
    m_physicalDevice(physicalDevice),
    m_device(device),
    m_destroy(destroy),
    m_graphicsFamily(graphicsFamily),
    m_presentFamily(presentFamily),
    m_graphicsQueue(graphicsQueue),
    m_presentQueue(presentQueue),
    m_identity(identity),
    m_queueAuthority(std::make_unique<VulkanQueueAuthority>(
        identity,
        std::vector<VulkanQueueAuthority::QueueBinding>{{{graphicsFamily, 0}, graphicsQueue},
                                                         {{presentFamily, 0}, presentQueue}}))
{
}

VulkanDevice::~VulkanDevice()
{
  Reset();
}

VulkanDevice::VulkanDevice(VulkanDevice&& other) noexcept
  : m_instance(other.m_instance),
    m_physicalDevice(other.m_physicalDevice),
    m_device(other.m_device),
    m_destroy(other.m_destroy),
    m_graphicsFamily(other.m_graphicsFamily),
    m_presentFamily(other.m_presentFamily),
    m_graphicsQueue(other.m_graphicsQueue),
    m_presentQueue(other.m_presentQueue),
    m_identity(other.m_identity),
    m_queueAuthority(std::move(other.m_queueAuthority)),
    m_apiVersion(other.m_apiVersion)
{
  other.m_instance = VK_NULL_HANDLE;
  other.m_physicalDevice = VK_NULL_HANDLE;
  other.m_device = VK_NULL_HANDLE;
  other.m_destroy = nullptr;
}

VulkanDevice& VulkanDevice::operator=(VulkanDevice&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_instance = other.m_instance;
    m_physicalDevice = other.m_physicalDevice;
    m_device = other.m_device;
    m_destroy = other.m_destroy;
    m_graphicsFamily = other.m_graphicsFamily;
    m_presentFamily = other.m_presentFamily;
    m_graphicsQueue = other.m_graphicsQueue;
    m_presentQueue = other.m_presentQueue;
    m_identity = other.m_identity;
    m_apiVersion = other.m_apiVersion;
    m_queueAuthority = std::move(other.m_queueAuthority);
    other.m_instance = VK_NULL_HANDLE;
    other.m_physicalDevice = VK_NULL_HANDLE;
    other.m_device = VK_NULL_HANDLE;
    other.m_destroy = nullptr;
  }
  return *this;
}

void VulkanDevice::Reset() noexcept
{
  m_queueAuthority.reset();
  if (m_device != VK_NULL_HANDLE && m_destroy)
    m_destroy(m_device, nullptr);
  m_device = VK_NULL_HANDLE;
  m_instance = VK_NULL_HANDLE;
  m_physicalDevice = VK_NULL_HANDLE;
  m_destroy = nullptr;
}

VulkanDeviceResult CreateVulkanDevice(const VulkanDeviceNativeApi& api,
                                      const VulkanPhysicalDeviceCandidate& selected,
                                      wl_display* display,
                                      GraphicsExecutionContextIdentity identity,
                                      VkInstance instance)
{
  VulkanDeviceResult result;
  if (selected.handle == VK_NULL_HANDLE || !selected.canonicalIdentity.IsValid() ||
      !instance || !display || !api.getQueueFamilies || !api.getWaylandSupport || !api.enumerateExtensions ||
      !api.getFeatures2 || !api.createDevice || !api.destroyDevice || !api.getDeviceQueue)
  {
    result.status = VulkanDeviceStatus::INVALID_PHYSICAL_DEVICE_INPUT;
    return result;
  }
  if (identity.backendType != GraphicsBackendType::VULKAN ||
      identity.physicalDevice != selected.canonicalIdentity || identity.contextGeneration != 0)
  {
    result.status = VulkanDeviceStatus::INVALID_PHYSICAL_DEVICE_INPUT;
    return result;
  }
  if (!HasExtension(api.enumerateExtensions, selected.handle, Swapchain))
  {
    result.status = VulkanDeviceStatus::REQUIRED_DEVICE_EXTENSION_MISSING;
    return result;
  }

  uint32_t count{};
  api.getQueueFamilies(selected.handle, &count, nullptr);
  std::vector<VkQueueFamilyProperties> properties(count);
  api.getQueueFamilies(selected.handle, &count, properties.data());
  std::vector<VulkanQueueFamilyCandidate> candidates;
  candidates.reserve(count);
  for (uint32_t index = 0; index < count; ++index)
    candidates.push_back({index, properties[index].queueCount, properties[index].queueFlags,
                          api.getWaylandSupport(selected.handle, index, display) == VK_TRUE});
  const auto queues = SelectQueueFamilies(candidates);
  if (!queues.Succeeded())
  {
    result.status = queues.status == VulkanQueueSelectionStatus::NO_GRAPHICS_QUEUE
                        ? VulkanDeviceStatus::NO_GRAPHICS_QUEUE
                        : VulkanDeviceStatus::NO_WAYLAND_PRESENT_QUEUE;
    return result;
  }

  VkPhysicalDeviceVulkan12Features supported12{};
  supported12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  VkPhysicalDeviceFeatures2 supported{};
  supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  supported.pNext = &supported12;
  api.getFeatures2(selected.handle, &supported);
  if (!supported12.hostQueryReset || !supported12.timelineSemaphore)
  {
    result.status = VulkanDeviceStatus::REQUIRED_DEVICE_FEATURE_MISSING;
    return result;
  }
  VkPhysicalDeviceVulkan12Features enabled12{};
  enabled12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  enabled12.hostQueryReset = VK_TRUE;
  enabled12.timelineSemaphore = VK_TRUE;
  VkPhysicalDeviceFeatures2 enabled{};
  enabled.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  enabled.pNext = &enabled12;
  const float priority = 1.0F;
  std::array<VkDeviceQueueCreateInfo, 2> queueInfos{};
  uint32_t queueInfoCount = 1;
  queueInfos[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  queueInfos[0].queueFamilyIndex = queues.graphicsFamily;
  queueInfos[0].queueCount = 1;
  queueInfos[0].pQueuePriorities = &priority;
  if (queues.presentFamily != queues.graphicsFamily)
  {
    queueInfoCount = 2;
    queueInfos[1] = queueInfos[0];
    queueInfos[1].queueFamilyIndex = queues.presentFamily;
  }
  VkDeviceCreateInfo createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  createInfo.pNext = &enabled;
  createInfo.queueCreateInfoCount = queueInfoCount;
  createInfo.pQueueCreateInfos = queueInfos.data();
  createInfo.enabledExtensionCount = 1;
  const char* enabledExtension = Swapchain;
  createInfo.ppEnabledExtensionNames = &enabledExtension;
  VkDevice device{};
  if (api.createDevice(selected.handle, &createInfo, nullptr, &device) != VK_SUCCESS ||
      device == VK_NULL_HANDLE)
  {
    result.status = VulkanDeviceStatus::DEVICE_CREATION_FAILED;
    return result;
  }
  VkQueue graphicsQueue{}, presentQueue{};
  api.getDeviceQueue(device, queues.graphicsFamily, 0, &graphicsQueue);
  api.getDeviceQueue(device, queues.presentFamily, 0, &presentQueue);
  if (!graphicsQueue || !presentQueue)
  {
    api.destroyDevice(device, nullptr);
    result.status = VulkanDeviceStatus::QUEUE_ACQUISITION_FAILED;
    return result;
  }
  identity.contextGeneration = NextGeneration();
  result.device = std::make_unique<VulkanDevice>(instance, selected.handle, device,
                                                 api.destroyDevice, queues.graphicsFamily,
                                                 queues.presentFamily, graphicsQueue, presentQueue,
                                                 identity);
  result.status = queues.status == VulkanQueueSelectionStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT
                      ? VulkanDeviceStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT
                      : VulkanDeviceStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT;
  return result;
}
} // namespace KODI::RENDERING::VULKAN
