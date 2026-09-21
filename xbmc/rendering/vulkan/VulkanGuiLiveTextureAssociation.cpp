#include "VulkanGuiLiveTextureAssociation.h"

#include "guilib/Texture.h"
namespace KODI::RENDERING::VULKAN
{
VulkanGuiTextureResolveResult VulkanGuiLiveTextureAssociation::Resolve(const CTexture& texture) noexcept
{
  const auto identity = texture.SourceIdentity();
  if (!identity.IsValid() || !m_resolver)
  {
    return {};
  }

  if (const auto found = m_sources.find(identity); found != m_sources.end())
  {
    auto result = m_resolver->Resolve(*found->second.snapshot);
    return result;
  }

  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  if (captured.status != VulkanGuiTextureSourceSnapshotStatus::SUCCESS)
  {
    VulkanGuiTextureResolveResult result;
    result.status = captured.status == VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE
                        ? VulkanGuiTextureResolveStatus::INVALID_SOURCE
                        : VulkanGuiTextureResolveStatus::UNSUPPORTED;
    return result;
  }

  std::shared_ptr<const VulkanGuiTextureSourceSnapshot> replacement;
  try
  {
    replacement = std::make_shared<const VulkanGuiTextureSourceSnapshot>(captured.snapshot);
  }
  catch (...)
  {
    VulkanGuiTextureResolveResult result;
    result.status = VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
    return result;
  }

  for (auto it = m_sources.begin(); it != m_sources.end();)
  {
    if (it->first.instance == identity.instance)
    {
      (void)m_resolver->RetireSource(it->second.snapshot->Identity());
      it = m_sources.erase(it);
    }
    else
      ++it;
  }

  m_sources.emplace(identity, Entry{replacement});
  auto result = m_resolver->Resolve(*replacement);
  return result;
}

uint64_t VulkanGuiLiveTextureAssociation::SnapshotIdentity(GUITextureSourceIdentity identity) const noexcept
{
  const auto found = m_sources.find(identity);
  return found == m_sources.end() ? 0 : found->second.snapshot->Identity();
}
} // namespace KODI::RENDERING::VULKAN
