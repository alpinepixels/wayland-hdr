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

bool VulkanDeferredRetirement::TryAdmit(
    std::optional<VulkanCompletionToken> token,
    std::unique_ptr<VulkanDeferredRetirementItem>& item) noexcept
{
  if (!item || (token && (!m_completion || !MatchesCompletionDomain(*m_completion, *token))))
    return false;

  // Grow the queue before moving the caller's resource. Allocation failure
  // must leave the exact host owner intact, not trigger a native destructor.
  try
  {
    m_items.emplace_back();
  }
  catch (...)
  {
    return false;
  }
  m_items.back().token = token;
  m_items.back().item = std::move(item);
  return true;
}

bool VulkanDeferredRetirement::Retire(
    const VulkanCompletionToken& token,
    std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept
{
  if (TryAdmit(token, item))
    return true;
  if (item)
    item->AbandonForDeviceTeardown();
  return false;
}

bool VulkanDeferredRetirement::RetainWithoutCompletion(
    std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept
{
  if (TryAdmit(std::nullopt, item))
    return true;
  if (item)
    item->AbandonForDeviceTeardown();
  return false;
}

bool VulkanDeferredRetirement::RetireAlreadyCompleted(
    std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept
{
  if (TryAdmit(std::nullopt, item))
  {
    m_items.back().alreadyCompleted = true;
    return true;
  }
  if (item)
    item->AbandonForDeviceTeardown();
  return false;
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
    if (it->alreadyCompleted)
    {
      if (it->item->PrepareForDestruction())
        it = m_items.erase(it);
      else
        ++it;
      continue;
    }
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
    if (it->token->timelineValue <= *observedCounter &&
        it->item->PrepareForDestructionAfterCompletion(*it->token))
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
    return DestroyAfterTerminalAuthority();
  }

  // A lost device has no per-command completion witness. Disarm every deferred owner before
  // graph objects (descriptor pools, samplers and device-bound parents) can be destroyed.
  AbandonForDeviceTeardown();
  return true;
}

bool VulkanDeferredRetirement::DestroyAfterTerminalAuthority() noexcept
{
  // Device idle proves GPU completion, not release of host-side backend references.
  // Keep unresolved children and their graph-owned parents alive on a failed attempt.
  for (auto it = m_items.begin(); it != m_items.end();)
  {
    const bool ready = it->token
                           ? it->item->PrepareForDestructionAfterCompletion(*it->token)
                           : it->item->PrepareForDestruction();
    if (ready)
      it = m_items.erase(it);
    else
      ++it;
  }
  return m_items.empty();
}
} // namespace KODI::RENDERING::VULKAN
