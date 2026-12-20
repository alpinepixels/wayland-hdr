/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanDeviceSelection.h"

#include <algorithm>
#include <string_view>

namespace KODI::RENDERING::VULKAN
{

const char* VulkanDevicePlacementName(VulkanDevicePlacement placement) noexcept
{
  switch (placement)
  {
    case VulkanDevicePlacement::FOLLOW_COMPOSITOR:
      return "FOLLOW_COMPOSITOR";
    case VulkanDevicePlacement::OFFLOAD:
      return "OFFLOAD";
    case VulkanDevicePlacement::USER_SELECTED:
      return "USER_SELECTED";
  }
  return "UNKNOWN";
}

VulkanDevicePlacement ResolveVulkanDevicePlacement(const char* driPrime,
                                                   const char* nvPrimeRenderOffload) noexcept
{
  const std::string_view dri = driPrime ? driPrime : "";
  const std::string_view nv = nvPrimeRenderOffload ? nvPrimeRenderOffload : "";
  if ((!dri.empty() && dri != "0") || nv == "1")
    return VulkanDevicePlacement::OFFLOAD;
  return VulkanDevicePlacement::FOLLOW_COMPOSITOR;
}

std::optional<GraphicsPhysicalDeviceIdentity> RequiredRenderDeviceIdentity(
    VulkanDevicePlacement placement,
    std::optional<GraphicsPhysicalDeviceIdentity> compositorIdentity) noexcept
{
  if (placement == VulkanDevicePlacement::OFFLOAD)
    return std::nullopt;
  return compositorIdentity;
}

VulkanDeviceSelectionResult SelectPhysicalDevice(
    const std::vector<VulkanPhysicalDeviceCandidate>& candidates,
    std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity,
    VulkanDevicePlacement placement)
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
    if (candidate.IsProven())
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
  if (proven.size() != 1 && placement == VulkanDevicePlacement::OFFLOAD)
  {
    // Enumeration order carries the offload choice (Mesa device-select, NVIDIA optimus layer).
    result.selected = *proven.front();
    result.status = VulkanDeviceSelectionStatus::SUCCESS_OFFLOAD_FIRST_PROVEN;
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

std::optional<GraphicsPhysicalDeviceIdentity> FindProvenModelIdentity(
    const std::vector<VulkanPhysicalDeviceCandidate>& candidates,
    GraphicsRenderDeviceModel model) noexcept
{
  if (!model.IsValid())
    return std::nullopt;
  const auto found = std::find_if(candidates.begin(), candidates.end(), [&](const auto& candidate) {
    return candidate.IsProven() && candidate.vendorId == model.vendorId &&
           candidate.deviceId == model.deviceId;
  });
  if (found == candidates.end())
    return std::nullopt;
  return found->canonicalIdentity;
}

} // namespace KODI::RENDERING::VULKAN
