/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanPresentationState.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{

VulkanSwapchainExtent QualifyVulkanSwapchainExtent(
    CSizeInt requestedDrawableExtent,
    const VulkanSurfaceExtentConstraints& constraints)
{
  VulkanSwapchainExtent result{requestedDrawableExtent, {},
                               VulkanExtentQualification::INVALID_REQUEST};

  if (requestedDrawableExtent.Width() <= 0 || requestedDrawableExtent.Height() <= 0)
    return result;

  if (!constraints.IsWellFormed())
  {
    result.qualification = VulkanExtentQualification::INVALID_CONSTRAINTS;
    return result;
  }

  if (constraints.fixed)
  {
    result.actualSwapchainExtent = constraints.currentExtent;
    result.qualification = VulkanExtentQualification::FIXED;
    return result;
  }

  result.actualSwapchainExtent = {
      std::clamp(requestedDrawableExtent.Width(), constraints.minimumExtent.Width(),
                 constraints.maximumExtent.Width()),
      std::clamp(requestedDrawableExtent.Height(), constraints.minimumExtent.Height(),
                 constraints.maximumExtent.Height())};
  result.qualification = result.actualSwapchainExtent == requestedDrawableExtent
                             ? VulkanExtentQualification::EXACT
                             : VulkanExtentQualification::CLAMPED;
  return result;
}

} // namespace KODI::RENDERING::VULKAN
