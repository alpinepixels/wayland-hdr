#include "VulkanDeferredRetirement.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
VulkanDeferredRetirement::~VulkanDeferredRetirement()
{
  AbandonForDeviceTeardown();
}

bool VulkanDeferredRetirement::Retire(
    const VulkanCompletionToken& token,
    std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept
{
  if (!m_completion || !token.IsValid() ||
      token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate() ||
      token.semaphore != m_completion->Semaphore() || !item)
    return false;
  Entry entry{token, std::move(item)};
  try
  {
    m_items.push_back(std::move(entry));
  }
  catch (...)
  {
    if (entry.item)
      entry.item->AbandonForDeviceTeardown();
    return false;
  }
  return true;
}

bool VulkanDeferredRetirement::RetainWithoutCompletion(
    std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept
{
  if (!item)
    return false;
  Entry entry{std::nullopt, std::move(item)};
  try
  {
    m_items.push_back(std::move(entry));
  }
  catch (...)
  {
    if (entry.item)
      entry.item->AbandonForDeviceTeardown();
    return false;
  }
  return true;
}

void VulkanDeferredRetirement::Poll() noexcept
{
  if (!m_completion)
    return;
  for (auto it = m_items.begin(); it != m_items.end();)
  {
    if (!it->token)
    {
      ++it;
      continue;
    }
    if (m_completion->Poll(*it->token) == VulkanCompletionPollStatus::COMPLETE)
      it = m_items.erase(it);
    else
      ++it;
  }
}

void VulkanDeferredRetirement::AbandonForDeviceTeardown() noexcept
{
  for (auto& entry : m_items)
  {
    if (entry.item)
      entry.item->AbandonForDeviceTeardown();
  }
  m_items.clear();
}

bool VulkanDeferredRetirement::CanDestroyAfterTerminalAuthority(
    const VulkanTerminalDeviceTeardownAuthority& authority) const noexcept
{
  return m_completion && authority.IsValid() &&
         authority.Device() == m_completion->Device() &&
         authority.ExecutionContext() == m_completion->ExecutionContext();
}

bool VulkanDeferredRetirement::PrepareForTerminalTeardown(
    const VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  if (!CanDestroyAfterTerminalAuthority(authority))
    return false;
  if (authority.Disposition() == VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN)
  {
    DestroyAfterTerminalAuthority();
    return true;
  }

  // A lost device has no per-command completion witness. Disarm every deferred owner before
  // graph objects (descriptor pools, samplers and device-bound parents) can be destroyed.
  AbandonForDeviceTeardown();
  return true;
}

void VulkanDeferredRetirement::DestroyAfterTerminalAuthority() noexcept
{
  // The device owner has established that submitted work is no longer using
  // these resources. Let their normal RAII destructors issue vkDestroy*/vkFree*.
  m_items.clear();
}
} // namespace KODI::RENDERING::VULKAN
