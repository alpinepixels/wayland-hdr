#pragma once

#include "../VulkanRuntimeExecutionAuthority.h"

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanRuntimeExecutionAuthorityTestAccess final
{
public:
  using Lease = VulkanRuntimeExecutionAuthority::Lease;
  using GraphLifetimePin = VulkanRuntimeExecutionAuthority::GraphLifetimePin;

  static bool TryLockSelectionMutex(VulkanRuntimeExecutionAuthority& authority)
  {
    if (!authority.m_mutex.try_lock())
      return false;
    authority.m_mutex.unlock();
    return true;
  }

  static Lease DuplicateLease(VulkanRuntimeExecutionAuthority& authority,
                              const Lease& selected)
  {
    return authority.DuplicateLease(selected);
  }

  static GraphLifetimePin PinGraph(VulkanRuntimeExecutionAuthority& authority,
                                   const Lease& selected,
                                   const VulkanRuntimeVideoGraph* expectedGraph = nullptr)
  {
    return authority.AcquireGraphLifetimePin(selected, expectedGraph);
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST
