#include "VulkanDeferredRetirement.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool MatchesCompletionDomain(const VulkanCompletionAuthority& completion,
                             const VulkanCompletionToken& token) noexcept
{
  return token.IsValid() && token.executionContext == completion.ExecutionContext() &&
         token.queue == completion.QueueCoordinate() && token.semaphore == completion.Semaphore();
}
} // namespace

VulkanDeferredRetirement::~VulkanDeferredRetirement()
{
  AbandonForDeviceTeardown();
}

bool VulkanDeferredRetirement::Retire(
    const VulkanCompletionToken& token,
    std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept
{
  if (!m_completion || !MatchesCompletionDomain(*m_completion, token) || !item)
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
  // All admitted tokens belong to this owner-local completion domain. A single
  // successful timeline observation proves every matching value at or below it.
  // Pending values are revisited on the next poll; never persist the observation
  // across owner passes or use it to resolve an unmarked resource.
  std::optional<uint64_t> observedCounter;
  for (auto it = m_items.begin(); it != m_items.end();)
  {
    if (!it->token || !MatchesCompletionDomain(*m_completion, *it->token))
    {
      ++it;
      continue;
    }
    if (!observedCounter)
    {
      uint64_t counter{};
      const auto status = m_completion->Poll(*it->token, counter);
      if (status != VulkanCompletionPollStatus::COMPLETE &&
          status != VulkanCompletionPollStatus::PENDING)
      {
        ++it;
        continue;
      }
      observedCounter = counter;
    }
    if (it->token->timelineValue <= *observedCounter)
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
