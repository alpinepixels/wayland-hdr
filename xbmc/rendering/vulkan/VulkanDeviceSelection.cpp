/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanDeviceSelection.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{

VulkanDeviceSelectionResult SelectPhysicalDevice(
    const std::vector<VulkanPhysicalDeviceCandidate>& candidates,
    std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity)
{
  VulkanDeviceSelectionResult result;
  if (candidates.empty())
  {
    result.status = VulkanDeviceSelectionStatus::NO_PHYSICAL_DEVICES;
    return result;
  }

  if (expectedIdentity && !expectedIdentity->IsValid())
  {
    result.status = VulkanDeviceSelectionStatus::EXPECTED_IDENTITY_INVALID;
    return result;
  }

  std::vector<const VulkanPhysicalDeviceCandidate*> proven;
  for (const auto& candidate : candidates)
  {
    if (candidate.drmExtensionAdvertised && candidate.hasRender &&
        candidate.canonicalIdentity.IsValid())
      proven.push_back(&candidate);
  }

  if (expectedIdentity)
  {
    const auto matches = std::count_if(proven.begin(), proven.end(), [&](const auto* candidate) {
      return candidate->canonicalIdentity == *expectedIdentity;
    });
    if (matches == 0)
    {
      result.status = VulkanDeviceSelectionStatus::EXPECTED_IDENTITY_NOT_FOUND;
      return result;
    }
    if (matches != 1)
    {
      result.status = VulkanDeviceSelectionStatus::AMBIGUOUS_PROVEN_DEVICES;
      return result;
    }
    for (const auto* candidate : proven)
    {
      if (candidate->canonicalIdentity == *expectedIdentity)
      {
        result.selected = *candidate;
        result.status = VulkanDeviceSelectionStatus::SUCCESS_EXPECTED_MATCH;
        return result;
      }
    }
  }

  if (proven.empty())
  {
    result.status = VulkanDeviceSelectionStatus::NO_PROVEN_DRM_IDENTITY;
    return result;
  }
  if (proven.size() != 1)
  {
    result.status = VulkanDeviceSelectionStatus::AMBIGUOUS_PROVEN_DEVICES;
    return result;
  }
  result.selected = *proven.front();
  result.status = VulkanDeviceSelectionStatus::SUCCESS_SINGLE_PROVEN_DEVICE;
  return result;
}

} // namespace KODI::RENDERING::VULKAN
