#pragma once

#include "VulkanDeferredRetirement.h"
#include "VulkanGuiGeometryArena.h"
#include "VulkanGuiPipelineSet.h"
#include "VulkanGuiTextureBindingLease.h"
#include "VulkanGuiTexturePendingDependencyLease.h"
#include "VulkanOffscreenTarget.h"

#include <memory>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
[[nodiscard]] std::unique_ptr<VulkanDeferredRetirementItem> MakeVulkanOffscreenTargetRetirement(
    std::unique_ptr<VulkanOffscreenTarget> target) noexcept;

[[nodiscard]] std::unique_ptr<VulkanDeferredRetirementItem> MakeVulkanGuiFrameRetirement(
    std::unique_ptr<VulkanOffscreenTarget> target,
    std::unique_ptr<VulkanGuiPipelineSet> pipelines,
    std::vector<std::unique_ptr<VulkanGuiGeometryArena>> geometryArenas,
    std::vector<VulkanGuiTextureBindingLease> textureLeases,
    std::vector<VulkanGuiTexturePendingDependencyLease> pendingTextureLeases) noexcept;
} // namespace KODI::RENDERING::VULKAN
