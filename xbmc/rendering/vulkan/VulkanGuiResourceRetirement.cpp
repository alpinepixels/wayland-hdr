#include "VulkanGuiResourceRetirement.h"

namespace KODI::RENDERING::VULKAN
{
class VulkanOffscreenTargetRetirement final : public VulkanDeferredRetirementItem
{
public:
  explicit VulkanOffscreenTargetRetirement(
      std::unique_ptr<VulkanOffscreenTarget> target) noexcept
    : m_target(std::move(target))
  {
  }

  bool PrepareForDestruction() noexcept override
  {
    return m_target && m_target->PrepareForPermanentRetirement();
  }

  bool PrepareForDestructionAfterCompletion(
      const VulkanCompletionToken& completed) noexcept override
  {
    return m_target && m_target->PrepareForPermanentRetirement(&completed);
  }

  void AbandonForDeviceTeardown() noexcept override
  {
    if (m_target)
      m_target->AbandonForDeviceTeardown();
  }

private:
  std::unique_ptr<VulkanOffscreenTarget> m_target;
};

class VulkanGuiFrameRetirement final : public VulkanDeferredRetirementItem
{
public:
  VulkanGuiFrameRetirement(
      std::unique_ptr<VulkanOffscreenTarget> target,
      std::unique_ptr<VulkanGuiPipelineSet> pipelines,
      std::vector<std::unique_ptr<VulkanGuiGeometryArena>> geometryArenas,
      std::vector<VulkanGuiTextureBindingLease> textureLeases,
      std::vector<VulkanGuiTexturePendingDependencyLease> pendingTextureLeases) noexcept
    : m_target(std::move(target)),
      m_pipelines(std::move(pipelines)),
      m_geometryArenas(std::move(geometryArenas)),
      m_textureLeases(std::move(textureLeases)),
      m_pendingTextureLeases(std::move(pendingTextureLeases))
  {
  }

  bool PrepareForDestruction() noexcept override
  {
    return !m_target || m_target->PrepareForPermanentRetirement();
  }

  bool PrepareForDestructionAfterCompletion(
      const VulkanCompletionToken& completed) noexcept override
  {
    return !m_target || m_target->PrepareForPermanentRetirement(&completed);
  }

  void AbandonForDeviceTeardown() noexcept override
  {
    if (m_target)
      m_target->AbandonForDeviceTeardown();
    if (m_pipelines)
      m_pipelines->AbandonForDeviceTeardown();
    for (auto& arena : m_geometryArenas)
    {
      if (arena)
        arena->AbandonForDeviceTeardown();
    }
    for (const auto& lease : m_textureLeases)
      lease.AbandonForDeviceTeardown();
    for (const auto& lease : m_pendingTextureLeases)
      lease.AbandonForDeviceTeardown();
  }

private:
  std::unique_ptr<VulkanOffscreenTarget> m_target;
  std::unique_ptr<VulkanGuiPipelineSet> m_pipelines;
  std::vector<std::unique_ptr<VulkanGuiGeometryArena>> m_geometryArenas;
  std::vector<VulkanGuiTextureBindingLease> m_textureLeases;
  std::vector<VulkanGuiTexturePendingDependencyLease> m_pendingTextureLeases;
};

std::unique_ptr<VulkanDeferredRetirementItem> MakeVulkanOffscreenTargetRetirement(
    std::unique_ptr<VulkanOffscreenTarget> target) noexcept
{
  if (!target)
    return nullptr;
  try
  {
    return std::make_unique<VulkanOffscreenTargetRetirement>(std::move(target));
  }
  catch (...)
  {
    if (target)
      target->AbandonForDeviceTeardown();
    return nullptr;
  }
}

std::unique_ptr<VulkanDeferredRetirementItem> MakeVulkanGuiFrameRetirement(
    std::unique_ptr<VulkanOffscreenTarget> target,
    std::unique_ptr<VulkanGuiPipelineSet> pipelines,
    std::vector<std::unique_ptr<VulkanGuiGeometryArena>> geometryArenas,
    std::vector<VulkanGuiTextureBindingLease> textureLeases,
    std::vector<VulkanGuiTexturePendingDependencyLease> pendingTextureLeases) noexcept
{
  if (!target && !pipelines && geometryArenas.empty() && textureLeases.empty() &&
      pendingTextureLeases.empty())
    return nullptr;
  try
  {
    return std::make_unique<VulkanGuiFrameRetirement>(std::move(target), std::move(pipelines),
                                                       std::move(geometryArenas),
                                                       std::move(textureLeases),
                                                       std::move(pendingTextureLeases));
  }
  catch (...)
  {
    if (target)
      target->AbandonForDeviceTeardown();
    if (pipelines)
      pipelines->AbandonForDeviceTeardown();
    for (auto& arena : geometryArenas)
    {
      if (arena)
        arena->AbandonForDeviceTeardown();
    }
    for (const auto& lease : textureLeases)
      lease.AbandonForDeviceTeardown();
    for (const auto& lease : pendingTextureLeases)
      lease.AbandonForDeviceTeardown();
    return nullptr;
  }
}
} // namespace KODI::RENDERING::VULKAN
