/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "rendering/GraphicsPhysicalDeviceIdentity.h"

#include <optional>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanDeviceSelectionStatus
{
  SUCCESS_EXPECTED_MATCH,
  SUCCESS_SINGLE_PROVEN_DEVICE,
  NO_PHYSICAL_DEVICES,
  EXPECTED_IDENTITY_INVALID,
  EXPECTED_IDENTITY_NOT_FOUND,
  NO_PROVEN_DRM_IDENTITY,
  AMBIGUOUS_PROVEN_DEVICES,
};

struct VulkanPhysicalDeviceCandidate
{
  VkPhysicalDevice handle{};
  uint32_t apiVersion{};
  GraphicsPhysicalDeviceIdentity canonicalIdentity{};
  bool drmExtensionAdvertised{};
  bool hasRender{};
  std::string deviceName;
  uint32_t vendorId{};
  uint32_t deviceId{};
};

struct VulkanDeviceSelectionResult
{
  VulkanDeviceSelectionStatus status{VulkanDeviceSelectionStatus::NO_PHYSICAL_DEVICES};
  std::optional<VulkanPhysicalDeviceCandidate> selected;

  [[nodiscard]] bool Succeeded() const noexcept { return selected.has_value(); }
};

[[nodiscard]] VulkanDeviceSelectionResult SelectPhysicalDevice(
    const std::vector<VulkanPhysicalDeviceCandidate>& candidates,
    std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity);

} // namespace KODI::RENDERING::VULKAN
