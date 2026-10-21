#pragma once

#include "VulkanGuiTextureResolver.h"
#include "guilib/TextureSourceIdentity.h"

#include <memory>
#include <unordered_map>

class CTexture;

namespace KODI::RENDERING::VULKAN
{
class VulkanGuiLiveTextureAssociation
{
public:
  explicit VulkanGuiLiveTextureAssociation(VulkanGuiTextureResolver& resolver) noexcept
    : m_resolver(&resolver)
  {
  }

  [[nodiscard]] VulkanGuiTextureResolveResult Resolve(const CTexture& texture) noexcept;
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveForDraw(const CTexture& texture) noexcept;
  [[nodiscard]] VulkanGuiTextureResolverPollStatus Poll() noexcept { return m_resolver ? m_resolver->Poll() : VulkanGuiTextureResolverPollStatus::FAILED; }
  void SetResolver(VulkanGuiTextureResolver& resolver) noexcept { m_resolver = &resolver; }
  [[nodiscard]] std::size_t AssociationCount() const noexcept { return m_sources.size(); }
  [[nodiscard]] uint64_t SnapshotIdentity(GUITextureSourceIdentity identity) const noexcept;
  [[nodiscard]] std::shared_ptr<const VulkanGuiTextureSourceSnapshot> Snapshot(
      GUITextureSourceIdentity identity) const noexcept;

private:
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveInternal(const CTexture& texture,
                                                              bool allowPendingDependency) noexcept;
  struct Entry
  {
    std::shared_ptr<const VulkanGuiTextureSourceSnapshot> snapshot;
  };

  VulkanGuiTextureResolver* m_resolver{};
  std::unordered_map<GUITextureSourceIdentity, Entry> m_sources;
};
} // namespace KODI::RENDERING::VULKAN
