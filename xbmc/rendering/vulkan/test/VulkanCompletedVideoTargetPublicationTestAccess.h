/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "rendering/vulkan/VulkanCompletedVideoTargetPublication.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanCompletedVideoTargetPublicationTestAccess final
{
public:
  static void FailNextReadOwnershipRegistration(
      VulkanCompletedVideoTargetPublication& publication)
  {
    publication.m_failNextReadOwnershipRegistrationForTesting = true;
  }

  static void FailNextReadRelease(VulkanCompletedVideoTargetPublication& publication)
  {
    publication.m_failNextReadReleaseForTesting = true;
  }

  static void FailNextPresenterUseRegistration(
      KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target)
  {
    target.m_failNextPresenterUseRegistrationForTesting = true;
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST
