#pragma once

#include "VulkanCompositionTargetPool.h"
#include "VulkanGuiTargetPool.h"
#include "VulkanOutputTargetPool.h"
#include "utils/FlightRecorder.h"

namespace KODI::RENDERING::VULKAN
{
[[nodiscard]] inline KODI::UTILS::FlightGuiNavigationSnapshotIdentity
MakeFlightGuiNavigationSnapshotIdentity(const VulkanGuiCurrentContentIdentity& gui) noexcept
{
  return {gui.navigationEventWatermark,
          gui.watermarkInputIdentity,
          gui.watermarkApplicationIteration,
          gui.contentGeneration,
          gui.target.poolGeneration,
          gui.target.slot,
          gui.target.slotGeneration,
          gui.target.targetGeneration,
          gui.imageGeneration,
          gui.target.executionContext.contextGeneration};
}

[[nodiscard]] inline KODI::UTILS::FlightGuiTargetResourceIdentity
MakeFlightGuiTargetResourceIdentity(const VulkanCompositionTargetIdentity& identity) noexcept
{
  return {identity.poolGeneration, static_cast<uint64_t>(identity.slot),
          identity.slotGeneration, identity.targetGeneration, identity.imageGeneration,
          identity.executionContext.contextGeneration};
}

[[nodiscard]] inline KODI::UTILS::FlightGuiTargetResourceIdentity
MakeFlightGuiTargetResourceIdentity(const VulkanOutputTargetHandle& identity) noexcept
{
  return {identity.poolGeneration, static_cast<uint64_t>(identity.slot),
          identity.slotGeneration, identity.targetGeneration, identity.imageGeneration,
          identity.executionContext.contextGeneration};
}
} // namespace KODI::RENDERING::VULKAN
