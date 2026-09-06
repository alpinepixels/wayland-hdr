/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanLifetime.h"

namespace KODI::RENDERING::VULKAN
{

namespace
{
template<typename Lifetime>
Lifetime Invalidate(Lifetime lifetime)
{
  if (lifetime.IsActive())
    lifetime.state = VulkanLifetimeState::INVALIDATED;
  return lifetime;
}
} // namespace

VulkanLifetimeSnapshot ApplyVulkanLifetimeEvent(const VulkanLifetimeSnapshot& current,
                                                VulkanLifetimeEvent event,
                                                const VulkanLifetimeReplacement& replacement)
{
  VulkanLifetimeSnapshot next = current;

  switch (event)
  {
    case VulkanLifetimeEvent::DRAWABLE_RESIZE:
    case VulkanLifetimeEvent::FRACTIONAL_SCALE_CHANGE:
    case VulkanLifetimeEvent::GUI_RESOURCE_REPLACED:
      break;
    case VulkanLifetimeEvent::SWAPCHAIN_OUT_OF_DATE:
      next.swapchain = Invalidate(next.swapchain);
      break;
    case VulkanLifetimeEvent::SURFACE_REPLACED:
      next.surface = Invalidate(next.surface);
      next.swapchain = Invalidate(next.swapchain);
      break;
    case VulkanLifetimeEvent::DEVICE_REPLACED:
      next.device = Invalidate(next.device);
      next.surface = Invalidate(next.surface);
      next.swapchain = Invalidate(next.swapchain);
      break;
  }

  if (replacement.device.IsValid())
    next.device = {VulkanLifetimeState::ACTIVE, replacement.device};
  if (replacement.surface.IsValid())
    next.surface = {VulkanLifetimeState::ACTIVE, replacement.surface};
  if (replacement.swapchain.IsValid())
    next.swapchain = {VulkanLifetimeState::ACTIVE, replacement.swapchain};

  return next;
}

} // namespace KODI::RENDERING::VULKAN
