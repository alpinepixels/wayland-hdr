/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanBackendLease.h"

#include "VulkanRuntimeBundle.h"

namespace KODI::RENDERING::VULKAN
{
std::optional<VulkanBackendLease> VulkanBackendLease::Acquire(const VulkanRuntimeBundle& runtime,
                                                              std::string& error)
{
  return Acquire(runtime.FoundationDomain(), error);
}

std::optional<VulkanBackendLease> VulkanBackendLease::Acquire(
    std::shared_ptr<VulkanRuntimeFoundation> foundation, std::string& error)
{
  error.clear();
  if (!foundation)
  {
    error = "canonical Vulkan backend lease unavailable: foundation owner is missing";
    return std::nullopt;
  }
  if (!foundation->HasInstance() || !foundation->HasDevice() || !foundation->Instance())
  {
    error = "canonical Vulkan backend lease unavailable: live instance/device is missing";
    return std::nullopt;
  }
  auto& device = foundation->Device();
  if (!device.Get() || !device.PhysicalDevice() || !device.Instance())
  {
    error = "canonical Vulkan backend lease unavailable: live Vulkan handles are invalid";
    return std::nullopt;
  }

  VulkanBackendLease lease{std::move(foundation)};
  auto& authority = device.QueueAuthority();
  if (authority.IsClosedForTerminalTeardown())
  {
    error = "canonical Vulkan queue callback authority is closed";
    return std::nullopt;
  }
  const auto& inventory = device.QueueFamilies();
  if (inventory.empty())
  {
    error = "canonical Vulkan backend has no retained created-queue inventory";
    return std::nullopt;
  }
  for (const auto& created : inventory)
  {
    if (created.createdQueueCount != created.createdQueues.size() ||
        created.physicalQueueCount < created.createdQueueCount)
    {
      error = "invalid created queue-family description in canonical Vulkan device";
      return std::nullopt;
    }
    VulkanBackendQueueFamily family;
    family.familyIndex = created.familyIndex;
    family.physicalQueueCount = created.physicalQueueCount;
    family.createdQueueCount = created.createdQueueCount;
    family.queueFlags = created.queueFlags;
    family.presentSupported = created.presentSupported;
    family.videoCodecOperations = created.videoCodecOperations;
    family.enabledVideoCodecOperations = created.enabledVideoCodecOperations;
    family.videoCodecOperationsKnown = created.videoCodecOperationsKnown;
    family.createdQueues = created.createdQueues;
    for (uint32_t index = 0; index < family.createdQueueCount; ++index)
    {
      const VulkanQueueCoordinate coordinate{family.familyIndex, index};
      const auto queue = authority.Queue(coordinate);
      if (!queue || *queue != family.createdQueues[index])
      {
        error = "created Vulkan queue does not match canonical queue authority binding";
        return std::nullopt;
      }
    }
    lease.m_queueFamilies.emplace_back(std::move(family));
  }
  return lease;
}

VkInstance VulkanBackendLease::Instance() const noexcept
{
  return m_foundation ? m_foundation->Instance().Get() : VK_NULL_HANDLE;
}
VkPhysicalDevice VulkanBackendLease::PhysicalDevice() const noexcept
{
  return m_foundation && m_foundation->HasDevice() ? m_foundation->Device().PhysicalDevice()
                                                   : VK_NULL_HANDLE;
}
VkDevice VulkanBackendLease::Device() const noexcept
{
  return m_foundation && m_foundation->HasDevice() ? m_foundation->Device().Get() : VK_NULL_HANDLE;
}
uint32_t VulkanBackendLease::ApiVersion() const noexcept
{
  return m_foundation ? m_foundation->Instance().ApiVersion() : 0;
}
const std::vector<std::string>& VulkanBackendLease::EnabledInstanceExtensions() const noexcept
{
  static const std::vector<std::string> empty;
  return m_foundation ? m_foundation->Instance().EnabledExtensions() : empty;
}
const std::vector<std::string>& VulkanBackendLease::EnabledDeviceExtensions() const noexcept
{
  static const std::vector<std::string> empty;
  return m_foundation && m_foundation->HasDevice()
             ? m_foundation->Device().EnabledDeviceExtensions()
             : empty;
}
const VulkanEnabledFeatureChain& VulkanBackendLease::EnabledFeatures() const noexcept
{
  static const VulkanEnabledFeatureChain empty;
  return m_foundation && m_foundation->HasDevice() ? m_foundation->Device().EnabledFeatures()
                                                   : empty;
}
VulkanQueueAuthority& VulkanBackendLease::QueueAuthority() const noexcept
{
  return m_foundation->Device().QueueAuthority();
}
const GraphicsExecutionContextIdentity& VulkanBackendLease::FoundationIdentity() const noexcept
{
  return m_foundation->Device().ExecutionContext();
}

} // namespace KODI::RENDERING::VULKAN
