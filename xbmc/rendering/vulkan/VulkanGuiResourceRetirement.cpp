#include "VulkanGuiResourceRetirement.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
class OffscreenTargetRetirement final : public VulkanDeferredRetirementItem
{
public:
  explicit OffscreenTargetRetirement(std::unique_ptr<VulkanOffscreenTarget> target) noexcept
    : m_target(std::move(target))
  {
  }

  void AbandonForDeviceTeardown() noexcept override
  {
    if (m_target)
      m_target->AbandonForDeviceTeardown();
  }

private:
  std::unique_ptr<VulkanOffscreenTarget> m_target;
};

class GuiFrameRetirement final : public VulkanDeferredRetirementItem
{
public:
  GuiFrameRetirement(std::unique_ptr<VulkanOffscreenTarget> target,
                     std::unique_ptr<VulkanGuiPipelineSet> pipelines,
                     std::vector<std::unique_ptr<VulkanGuiGeometryArena>> geometryArenas) noexcept
    : m_target(std::move(target)),
      m_pipelines(std::move(pipelines)),
      m_geometryArenas(std::move(geometryArenas))
  {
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
  }

private:
  std::unique_ptr<VulkanOffscreenTarget> m_target;
  std::unique_ptr<VulkanGuiPipelineSet> m_pipelines;
  std::vector<std::unique_ptr<VulkanGuiGeometryArena>> m_geometryArenas;
};
} // namespace

std::unique_ptr<VulkanDeferredRetirementItem> MakeVulkanOffscreenTargetRetirement(
    std::unique_ptr<VulkanOffscreenTarget> target) noexcept
{
  if (!target)
    return nullptr;
  try
  {
    return std::make_unique<OffscreenTargetRetirement>(std::move(target));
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
    std::vector<std::unique_ptr<VulkanGuiGeometryArena>> geometryArenas) noexcept
{
  if (!target && !pipelines && geometryArenas.empty())
    return nullptr;
  try
  {
    return std::make_unique<GuiFrameRetirement>(std::move(target), std::move(pipelines),
                                                std::move(geometryArenas));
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
    return nullptr;
  }
}
} // namespace KODI::RENDERING::VULKAN
