/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/Geometry.h"

namespace KODI::RENDERING::VULKAN
{

struct VulkanSurfaceExtentConstraints
{
  bool fixed{false};
  CSizeInt currentExtent;
  CSizeInt minimumExtent;
  CSizeInt maximumExtent;

  [[nodiscard]] bool IsWellFormed() const noexcept
  {
    if (fixed)
      return currentExtent.Width() > 0 && currentExtent.Height() > 0;

    return minimumExtent.Width() > 0 && minimumExtent.Height() > 0 &&
           maximumExtent.Width() >= minimumExtent.Width() &&
           maximumExtent.Height() >= minimumExtent.Height();
  }
};

enum class VulkanExtentQualification
{
  INVALID_REQUEST,
  INVALID_CONSTRAINTS,
  EXACT,
  FIXED,
  CLAMPED,
};

struct VulkanSwapchainExtent
{
  CSizeInt requestedDrawableExtent;
  CSizeInt actualSwapchainExtent;
  VulkanExtentQualification qualification{VulkanExtentQualification::INVALID_REQUEST};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return qualification == VulkanExtentQualification::EXACT ||
           qualification == VulkanExtentQualification::FIXED ||
           qualification == VulkanExtentQualification::CLAMPED;
  }
};

[[nodiscard]] VulkanSwapchainExtent QualifyVulkanSwapchainExtent(
    CSizeInt requestedDrawableExtent,
    const VulkanSurfaceExtentConstraints& constraints);

} // namespace KODI::RENDERING::VULKAN
