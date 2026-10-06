/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VulkanQueueAuthority.h"
#include "VulkanRuntimeFoundation.h"

#include <memory>
#include <string>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeBundle;

struct VulkanBackendQueueFamily
{
  uint32_t familyIndex{};
  uint32_t physicalQueueCount{};
  uint32_t createdQueueCount{};
  VkQueueFlags queueFlags{};
  VkVideoCodecOperationFlagsKHR videoCodecOperations{};
  VkVideoCodecOperationFlagsKHR enabledVideoCodecOperations{};
  bool presentSupported{};
  bool videoCodecOperationsKnown{};
  std::vector<VkQueue> createdQueues;
};

// Copyable lifetime lease for the canonical instance/device execution domain.
// It deliberately carries no drawable, swapchain, or FFmpeg state.
class VulkanBackendLease
{
public:
  [[nodiscard]] static std::optional<VulkanBackendLease> Acquire(
      std::shared_ptr<VulkanRuntimeFoundation> foundation, std::string& error);
  [[nodiscard]] static std::optional<VulkanBackendLease> Acquire(const VulkanRuntimeBundle& runtime,
                                                                 std::string& error);

  [[nodiscard]] VkInstance Instance() const noexcept;
  [[nodiscard]] VkPhysicalDevice PhysicalDevice() const noexcept;
  [[nodiscard]] VkDevice Device() const noexcept;
  [[nodiscard]] uint32_t ApiVersion() const noexcept;
  [[nodiscard]] const std::vector<std::string>& EnabledInstanceExtensions() const noexcept;
  [[nodiscard]] const std::vector<std::string>& EnabledDeviceExtensions() const noexcept;
  [[nodiscard]] const VulkanEnabledFeatureChain& EnabledFeatures() const noexcept;
  [[nodiscard]] const std::vector<VulkanBackendQueueFamily>& QueueFamilies() const noexcept
  {
    return m_queueFamilies;
  }
  [[nodiscard]] VulkanQueueAuthority& QueueAuthority() const noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& FoundationIdentity() const noexcept;
  [[nodiscard]] std::shared_ptr<const void> FoundationOwnerToken() const noexcept
  {
    return m_foundation;
  }
  [[nodiscard]] bool IsValid() const noexcept { return m_foundation != nullptr; }

private:
  explicit VulkanBackendLease(std::shared_ptr<VulkanRuntimeFoundation> foundation)
    : m_foundation(std::move(foundation))
  {
  }
  std::shared_ptr<VulkanRuntimeFoundation> m_foundation;
  std::vector<VulkanBackendQueueFamily> m_queueFamilies;
};
} // namespace KODI::RENDERING::VULKAN
