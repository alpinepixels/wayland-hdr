#pragma once

#include "rendering/vulkan/VulkanDeferredRetirement.h"
#include "rendering/vulkan/VulkanGuiTextureResolver.h"

namespace KODI::RENDERING::VULKAN
{
class VulkanGuiTextureResolverTestAccess
{
public:
  [[nodiscard]] static bool DestroyAfterTerminalAuthority(
      VulkanDeferredRetirement& retirement) noexcept
  {
    return retirement.DestroyAfterTerminalAuthority();
  }

  [[nodiscard]] static bool HasSourceMetadata(
      const VulkanGuiTextureResolver& resolver, uint64_t sourceIdentity,
      VulkanGuiSamplingPolicy policy) noexcept
  {
    const auto it = resolver.m_entries.find(sourceIdentity);
    return it != resolver.m_entries.end() && it->second.sourceIdentity == sourceIdentity &&
           it->second.samplingPolicy == policy;
  }
};
} // namespace KODI::RENDERING::VULKAN
