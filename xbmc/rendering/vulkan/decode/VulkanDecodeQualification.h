/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <memory>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeFoundation;
}

namespace KODI::RENDERING::VULKAN::DECODE
{
// Runs at most once, and only when KODI_VULKAN_DECODE_QUALIFY=1 is set.
void RunVulkanDecodeQualificationIfRequested(
    const std::shared_ptr<VulkanRuntimeFoundation>& foundation) noexcept;
} // namespace KODI::RENDERING::VULKAN::DECODE
