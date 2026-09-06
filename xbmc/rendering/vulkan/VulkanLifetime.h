/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::RENDERING::VULKAN
{

struct VulkanDeviceGeneration
{
  std::uint64_t value{0};

  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  friend bool operator==(const VulkanDeviceGeneration&, const VulkanDeviceGeneration&) = default;
};

struct VulkanSurfaceGeneration
{
  std::uint64_t value{0};

  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  friend bool operator==(const VulkanSurfaceGeneration&, const VulkanSurfaceGeneration&) = default;
};

struct VulkanSwapchainGeneration
{
  std::uint64_t value{0};

  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  friend bool operator==(const VulkanSwapchainGeneration&,
                         const VulkanSwapchainGeneration&) = default;
};

enum class VulkanLifetimeState
{
  UNAVAILABLE,
  ACTIVE,
  INVALIDATED,
};

struct VulkanDeviceLifetime
{
  VulkanLifetimeState state{VulkanLifetimeState::UNAVAILABLE};
  VulkanDeviceGeneration generation;

  [[nodiscard]] bool IsActive() const noexcept
  {
    return state == VulkanLifetimeState::ACTIVE && generation.IsValid();
  }

  friend bool operator==(const VulkanDeviceLifetime&, const VulkanDeviceLifetime&) = default;
};

struct VulkanSurfaceLifetime
{
  VulkanLifetimeState state{VulkanLifetimeState::UNAVAILABLE};
  VulkanSurfaceGeneration generation;

  [[nodiscard]] bool IsActive() const noexcept
  {
    return state == VulkanLifetimeState::ACTIVE && generation.IsValid();
  }

  friend bool operator==(const VulkanSurfaceLifetime&, const VulkanSurfaceLifetime&) = default;
};

struct VulkanSwapchainLifetime
{
  VulkanLifetimeState state{VulkanLifetimeState::UNAVAILABLE};
  VulkanSwapchainGeneration generation;

  [[nodiscard]] bool IsActive() const noexcept
  {
    return state == VulkanLifetimeState::ACTIVE && generation.IsValid();
  }

  friend bool operator==(const VulkanSwapchainLifetime&,
                         const VulkanSwapchainLifetime&) = default;
};

struct VulkanLifetimeSnapshot
{
  VulkanDeviceLifetime device;
  VulkanSurfaceLifetime surface;
  VulkanSwapchainLifetime swapchain;

  friend bool operator==(const VulkanLifetimeSnapshot&, const VulkanLifetimeSnapshot&) = default;
};

enum class VulkanLifetimeEvent
{
  DRAWABLE_RESIZE,
  FRACTIONAL_SCALE_CHANGE,
  SWAPCHAIN_OUT_OF_DATE,
  SURFACE_REPLACED,
  DEVICE_REPLACED,
  GUI_RESOURCE_REPLACED,
};

struct VulkanLifetimeReplacement
{
  VulkanDeviceGeneration device;
  VulkanSurfaceGeneration surface;
  VulkanSwapchainGeneration swapchain;
};

[[nodiscard]] VulkanLifetimeSnapshot ApplyVulkanLifetimeEvent(
    const VulkanLifetimeSnapshot& current,
    VulkanLifetimeEvent event,
    const VulkanLifetimeReplacement& replacement = {});

} // namespace KODI::RENDERING::VULKAN
