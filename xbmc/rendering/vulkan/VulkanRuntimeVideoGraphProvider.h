/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "VulkanCompletedVideoTargetPublication.h"

namespace KODI::RENDERING::VULKAN
{
//! Narrow provider contract bound by the composition executor. Production's
//! implementation is owned by VulkanRuntimeVideoGraph; implementations in
//! tests may adapt the existing publication fixture. It conveys no ownership
//! beyond the exact read lease returned by the existing publication owner.
class VulkanRuntimeVideoGraphProvider
{
public:
  virtual ~VulkanRuntimeVideoGraphProvider() = default;
  [[nodiscard]] virtual const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept = 0;
  [[nodiscard]] virtual uint64_t RuntimeGeneration() const noexcept = 0;
  [[nodiscard]] virtual bool OwnsExactReadLease(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      const VulkanCompletedVideoTargetReadLease& lease) const noexcept = 0;
  [[nodiscard]] virtual VulkanCompletedVideoTargetReadStatus PollReadCompletions() noexcept = 0;
};
} // namespace KODI::RENDERING::VULKAN
