#pragma once

#include "VulkanDeviceSelection.h"
#include "VulkanQueueAuthority.h"
#include "VulkanQueueSelection.h"
#include "rendering/GraphicsExecutionContext.h"

#include <memory>
#include <optional>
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
  bool swapchainMaintenance1{false};
  bool swapchainPresentFence{false};
  bool swapchainImageRelease{false};
  //! Device extension enabled; this alone never authorizes WSI HDR metadata.
  bool hdrMetadata{false};

  [[nodiscard]] bool DirectDmaBufImportCapable() const noexcept { return directDmaBufImport; }
  [[nodiscard]] bool DynamicRenderingEnabled() const noexcept { return dynamicRendering; }
  [[nodiscard]] bool SwapchainMaintenance1Enabled() const noexcept { return swapchainMaintenance1; }
  [[nodiscard]] bool SwapchainPresentFenceEnabled() const noexcept { return swapchainPresentFence; }
  [[nodiscard]] bool SwapchainImageReleaseEnabled() const noexcept { return swapchainImageRelease; }
  [[nodiscard]] bool HdrMetadataEnabled() const noexcept { return hdrMetadata; }
};

struct VulkanEnabledFeatureChain
{
  VulkanEnabledFeatureChain(bool swapchainMaintenance1Enabled = false,
                            VkVideoCodecOperationFlagsKHR videoCodecOperations = 0,
                            bool synchronization2Enabled = false) noexcept;
  VulkanEnabledFeatureChain(const VulkanEnabledFeatureChain&) = delete;
  VulkanEnabledFeatureChain& operator=(const VulkanEnabledFeatureChain&) = delete;
  VulkanEnabledFeatureChain(VulkanEnabledFeatureChain&&) = delete;
  VulkanEnabledFeatureChain& operator=(VulkanEnabledFeatureChain&&) = delete;
  VkPhysicalDeviceFeatures2 features{};
  VkPhysicalDeviceVulkan12Features vulkan12{};
  VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR swapchainMaintenance1{};
  VkPhysicalDeviceVulkan13Features vulkan13{};
  VkPhysicalDeviceVideoDecodeVP9FeaturesKHR videoVP9{};
};

struct VulkanDeviceQueueFamily
{
  uint32_t familyIndex{};
  uint32_t physicalQueueCount{};
  uint32_t createdQueueCount{};
  VkQueueFlags queueFlags{};
  bool presentSupported{};
  std::vector<VkQueue> createdQueues;
  // Exact physical-device report from VkQueueFamilyVideoPropertiesKHR.
  VkVideoCodecOperationFlagsKHR videoCodecOperations{};
  // Physical operations with required extensions/features enabled on this VkDevice.
  VkVideoCodecOperationFlagsKHR enabledVideoCodecOperations{};
  bool videoCodecOperationsKnown{};
  uint32_t timestampValidBits{};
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
  PFN_vkDeviceWaitIdle waitIdle{vkDeviceWaitIdle};
  PFN_vkGetPhysicalDeviceQueueFamilyProperties2 getQueueFamilies2{
      vkGetPhysicalDeviceQueueFamilyProperties2};
};

enum class VulkanTerminalDeviceTeardownDisposition
{
  DEVICE_IDLE_PROVEN,
  DEVICE_LOST_PROVEN,
};

class VulkanTerminalDeviceTeardownAuthority
{
public:
  VulkanTerminalDeviceTeardownAuthority() = default;
  VulkanTerminalDeviceTeardownAuthority(const VulkanTerminalDeviceTeardownAuthority&) = delete;
  VulkanTerminalDeviceTeardownAuthority& operator=(const VulkanTerminalDeviceTeardownAuthority&) =
      delete;
  VulkanTerminalDeviceTeardownAuthority(VulkanTerminalDeviceTeardownAuthority&& other) noexcept;
  VulkanTerminalDeviceTeardownAuthority& operator=(
      VulkanTerminalDeviceTeardownAuthority&& other) noexcept;

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] VkDevice Device() const noexcept { return m_device; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] VulkanTerminalDeviceTeardownDisposition Disposition() const noexcept
  {
    return m_disposition;
  }
  [[nodiscard]] VkResult Result() const noexcept { return m_result; }

private:
  friend class VulkanDevice;
  friend class VulkanRuntimeFoundation;

  VulkanTerminalDeviceTeardownAuthority(VkDevice device,
                                        GraphicsExecutionContextIdentity executionContext,
                                        VulkanTerminalDeviceTeardownDisposition disposition,
                                        VkResult result) noexcept;
  void Consume() noexcept;

  VkDevice m_device{VK_NULL_HANDLE};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanTerminalDeviceTeardownDisposition m_disposition{
      VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN};
  VkResult m_result{VK_NOT_READY};
  bool m_consumed{};
};

enum class VulkanDeviceTerminalTeardownStatus
{
  AUTHORIZED,
  INVALID_DEVICE,
  QUEUE_AUTHORITY_UNAVAILABLE,
  WAIT_FUNCTION_UNAVAILABLE,
  WAIT_FAILED,
};

struct VulkanDeviceTerminalTeardownAttempt
{
  VulkanDeviceTerminalTeardownStatus status{VulkanDeviceTerminalTeardownStatus::INVALID_DEVICE};
  VkResult result{VK_NOT_READY};
  std::optional<VulkanTerminalDeviceTeardownAuthority> authority;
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
  VulkanDevice(VkInstance instance,
               VkPhysicalDevice physicalDevice,
               VkDevice device,
               PFN_vkDestroyDevice destroy,
               uint32_t graphicsFamily,
               uint32_t presentFamily,
               VkQueue graphicsQueue,
               VkQueue presentQueue,
               GraphicsExecutionContextIdentity identity,
               std::vector<std::string> enabledExtensions = {},
               uint64_t timelineSemaphoreMaxValueDifference = UINT64_MAX,
               VulkanDynamicRenderingCommands dynamicRenderingCommands = {},
               uint32_t apiVersion = VK_API_VERSION_1_3,
               PFN_vkDeviceWaitIdle waitIdle = vkDeviceWaitIdle,
               std::shared_ptr<const VulkanEnabledFeatureChain> enabledFeatures = {},
               std::vector<VulkanDeviceQueueFamily> queueFamilies = {},
               float timestampPeriod = 0.0F,
               uint32_t maxImageDimension2D = 0,
               VkPhysicalDeviceType physicalDeviceType = VK_PHYSICAL_DEVICE_TYPE_OTHER) noexcept;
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
  [[nodiscard]] const std::vector<VulkanDeviceQueueFamily>& QueueFamilies() const noexcept
  {
    return m_queueFamilies;
  }
  [[nodiscard]] const VulkanEnabledFeatureChain& EnabledFeatures() const noexcept
  {
    return *m_enabledFeatures;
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
  //! VkPhysicalDeviceLimits::maxImageDimension2D, or 0 when not queried.
  [[nodiscard]] uint32_t MaxImageDimension2D() const noexcept { return m_maxImageDimension2D; }
  [[nodiscard]] VkPhysicalDeviceType PhysicalDeviceType() const noexcept
  {
    return m_physicalDeviceType;
  }
  [[nodiscard]] const VulkanDynamicRenderingCommands& DynamicRenderingCommands() const noexcept
  {
    return m_dynamicRenderingCommands;
  }
  [[nodiscard]] VulkanDeviceTerminalTeardownAttempt EstablishTerminalTeardownAuthority() noexcept;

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
  std::shared_ptr<const VulkanEnabledFeatureChain> m_enabledFeatures;
  std::vector<VulkanDeviceQueueFamily> m_queueFamilies;
  VulkanDeviceCapabilitySnapshot m_capabilities;
  uint64_t m_timelineSemaphoreMaxValueDifference{UINT64_MAX};
  uint32_t m_maxImageDimension2D{0};
  VkPhysicalDeviceType m_physicalDeviceType{VK_PHYSICAL_DEVICE_TYPE_OTHER};
  uint32_t m_apiVersion{VK_API_VERSION_1_3};
  VulkanDynamicRenderingCommands m_dynamicRenderingCommands;
  PFN_vkDeviceWaitIdle m_waitIdle{vkDeviceWaitIdle};
};

[[nodiscard]] VulkanDeviceResult CreateVulkanDevice(const VulkanDeviceNativeApi& api,
                                                    const VulkanPhysicalDeviceCandidate& selected,
                                                    wl_display* display,
                                                    GraphicsExecutionContextIdentity identity,
                                                    VkInstance instance,
                                                    bool surfaceMaintenance1Enabled = false);

[[nodiscard]] VulkanDeviceNativeApi SystemVulkanDeviceNativeApi();
} // namespace KODI::RENDERING::VULKAN
