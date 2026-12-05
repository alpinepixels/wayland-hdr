#pragma once

#include "rendering/vulkan/VulkanDeferredRetirement.h"
#include "rendering/vulkan/VulkanGuiTextureResolver.h"

namespace KODI::RENDERING::VULKAN
{
class VulkanGuiTextureResolverTestAccess
{
public:
  static void DestroyAfterTerminalAuthority(VulkanDeferredRetirement& retirement) noexcept
  {
    retirement.DestroyAfterTerminalAuthority();
  }

  [[nodiscard]] static std::shared_ptr<const VulkanGuiTextureSourceSnapshot> RetainedSource(
      const VulkanGuiTextureResolver& resolver, uint64_t sourceIdentity) noexcept
  {
    const auto it = resolver.m_entries.find(sourceIdentity);
    return it == resolver.m_entries.end() ? nullptr : it->second.source;
  }
};
} // namespace KODI::RENDERING::VULKAN
