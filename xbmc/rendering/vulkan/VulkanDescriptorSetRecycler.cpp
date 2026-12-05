/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanDescriptorSetRecycler.h"

#include "VulkanCompletionAuthority.h"
#include "utils/log.h"

#include <array>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
namespace DETAIL
{
struct VulkanDescriptorSetRecyclerState
{
  struct RetiringSet
  {
    VkDescriptorSet set{};
    //! Completion authority value allocated at release; 0 means nothing was ever issued.
    uint64_t releaseValue{};
  };

  VulkanDescriptorSetRecyclerState(VkDevice device,
                                   VkDescriptorSetLayout layout,
                                   const VulkanCompletionAuthority* completion,
                                   VulkanDescriptorSetRecyclerConfig config,
                                   VulkanDescriptorNativeApi api) noexcept
    : device(device), layout(layout), completion(completion), config(config), api(api)
  {
  }

  ~VulkanDescriptorSetRecyclerState()
  {
    // Reached only when the owner and every lease are gone: no set can still be referenced
    // by work its holder has not retired.
    for (auto& sampler : samplers)
    {
      if (sampler != VK_NULL_HANDLE && api.destroySampler)
        api.destroySampler(device, sampler, nullptr);
      sampler = VK_NULL_HANDLE;
    }
    for (auto pool : pools)
    {
      if (pool != VK_NULL_HANDLE && api.destroyDescriptorPool)
        api.destroyDescriptorPool(device, pool, nullptr);
    }
  }

  [[nodiscard]] bool IsValid() const noexcept
  {
    return device != VK_NULL_HANDLE && layout != VK_NULL_HANDLE &&
           config.combinedImageSamplersPerSet != 0 && config.setsPerChunk != 0 &&
           config.maxChunks != 0 && api.createDescriptorPool && api.destroyDescriptorPool &&
           api.allocateDescriptorSets;
  }

  //! Moves retiring sets whose release value has been observed complete to the free list.
  //! Query failures leave every set retiring (fail-closed).
  void ReclaimLocked() noexcept
  {
    while (!retiring.empty() && retiring.front().releaseValue == 0)
    {
      free.push_back(retiring.front().set);
      retiring.pop_front();
    }
    if (retiring.empty() || !completion)
      return;

    const VulkanCompletionToken token{completion->ExecutionContext(),
                                      completion->QueueCoordinate(), completion->Semaphore(),
                                      retiring.front().releaseValue, 0};
    uint64_t observed{};
    const auto status = completion->Poll(token, observed);
    if (status != VulkanCompletionPollStatus::COMPLETE &&
        status != VulkanCompletionPollStatus::PENDING)
      return;
    // Release values are monotonic in FIFO order; stop at the first one not yet reached.
    while (!retiring.empty() && retiring.front().releaseValue <= observed)
    {
      free.push_back(retiring.front().set);
      retiring.pop_front();
    }
  }

  [[nodiscard]] bool AddChunkLocked() noexcept
  {
    if (pools.size() >= config.maxChunks)
    {
      if (!exhaustionReported)
      {
        exhaustionReported = true;
        CLog::Log(LOGWARNING,
                  "VULKAN-DESCRIPTOR-RECYCLER high-water reached layout={} chunks={} "
                  "setsPerChunk={} outstanding={} retiring={}",
                  static_cast<const void*>(layout), pools.size(), config.setsPerChunk,
                  outstanding, retiring.size());
      }
      return false;
    }
    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                        config.combinedImageSamplersPerSet * config.setsPerChunk};
    const VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                              nullptr, 0, config.setsPerChunk, 1, &poolSize};
    VkDescriptorPool pool{};
    if (api.createDescriptorPool(device, &poolInfo, nullptr, &pool) != VK_SUCCESS ||
        pool == VK_NULL_HANDLE)
      return false;
    try
    {
      pools.push_back(pool);
    }
    catch (...)
    {
      api.destroyDescriptorPool(device, pool, nullptr);
      return false;
    }
    remainingInChunk = config.setsPerChunk;
    if (config.maxChunks > 1)
      CLog::Log(LOGDEBUG,
                "VULKAN-DESCRIPTOR-RECYCLER chunk-created layout={} chunks={} setsPerChunk={}",
                static_cast<const void*>(layout), pools.size(), config.setsPerChunk);
    return true;
  }

  [[nodiscard]] VkDescriptorSet AcquireLocked() noexcept
  {
    ReclaimLocked();
    if (!free.empty())
    {
      const VkDescriptorSet set = free.back();
      free.pop_back();
      ++reuses;
      return set;
    }
    if (remainingInChunk == 0 && !AddChunkLocked())
      return VK_NULL_HANDLE;

    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                               nullptr, pools.back(), 1, &layout};
    VkDescriptorSet set{};
    if (api.allocateDescriptorSets(device, &allocate, &set) != VK_SUCCESS ||
        set == VK_NULL_HANDLE)
    {
      // Do not retry into the same chunk; a later acquisition opens a new one.
      remainingInChunk = 0;
      return VK_NULL_HANDLE;
    }
    --remainingInChunk;
    ++allocated;
    return set;
  }

  void ReleaseLocked(VkDescriptorSet set) noexcept
  {
    if (outstanding > 0)
      --outstanding;
    // Without a completion authority there is no proof of retirement; the set stays allocated
    // until its pool is destroyed with the last owner of this state.
    if (!completion)
      return;
    try
    {
      retiring.push_back({set, completion->LastAllocatedValue()});
    }
    catch (...)
    {
      // Losing a set to its pool is safe; it is reclaimed when the pool is destroyed.
    }
  }

  VkDevice device{};
  VkDescriptorSetLayout layout{};
  const VulkanCompletionAuthority* completion{};
  VulkanDescriptorSetRecyclerConfig config;
  VulkanDescriptorNativeApi api;

  mutable std::mutex mutex;
  std::vector<VkDescriptorPool> pools;
  uint32_t remainingInChunk{};
  std::vector<VkDescriptorSet> free;
  std::deque<RetiringSet> retiring;
  std::array<VkSampler, 2> samplers{};
  std::size_t allocated{};
  std::size_t outstanding{};
  uint64_t reuses{};
  bool exhaustionReported{};
};
} // namespace DETAIL

using DETAIL::VulkanDescriptorSetRecyclerState;

VulkanDescriptorSetLease::VulkanDescriptorSetLease(
    std::shared_ptr<VulkanDescriptorSetRecyclerState> state, VkDescriptorSet set) noexcept
  : m_state(std::move(state)), m_set(set)
{
}

VulkanDescriptorSetLease::~VulkanDescriptorSetLease()
{
  Release();
}

VulkanDescriptorSetLease::VulkanDescriptorSetLease(VulkanDescriptorSetLease&& other) noexcept
  : m_state(std::move(other.m_state)), m_set(std::exchange(other.m_set, VK_NULL_HANDLE))
{
}

VulkanDescriptorSetLease& VulkanDescriptorSetLease::operator=(
    VulkanDescriptorSetLease&& other) noexcept
{
  if (this != &other)
  {
    Release();
    m_state = std::move(other.m_state);
    m_set = std::exchange(other.m_set, VK_NULL_HANDLE);
  }
  return *this;
}

void VulkanDescriptorSetLease::Release() noexcept
{
  if (m_state && m_set != VK_NULL_HANDLE)
  {
    std::lock_guard lock(m_state->mutex);
    m_state->ReleaseLocked(m_set);
  }
  m_set = VK_NULL_HANDLE;
  m_state.reset();
}

void VulkanDescriptorSetLease::AbandonForDeviceTeardown() noexcept
{
  if (m_state)
  {
    std::lock_guard lock(m_state->mutex);
    // Sets and cached samplers share the native pool owner. Do not destroy a pool
    // while a contained command might still reference any of its sets.
    m_state->device = VK_NULL_HANDLE;
    m_state->completion = nullptr;
    m_state->pools.clear();
    m_state->samplers.fill(VK_NULL_HANDLE);
    m_state->free.clear();
    m_state->retiring.clear();
    m_state->remainingInChunk = 0;
    if (m_set != VK_NULL_HANDLE && m_state->outstanding > 0)
      --m_state->outstanding;
  }
  m_set = VK_NULL_HANDLE;
  m_state.reset();
}

VkSampler VulkanDescriptorSetLease::Sampler(VulkanDescriptorSamplerKind kind) const noexcept
{
  if (!m_state)
    return VK_NULL_HANDLE;
  std::lock_guard lock(m_state->mutex);
  return m_state->samplers[static_cast<std::size_t>(kind)];
}

VulkanDescriptorSetRecycler::VulkanDescriptorSetRecycler(VkDevice device,
                                                         VkDescriptorSetLayout layout,
                                                         const VulkanCompletionAuthority* completion,
                                                         VulkanDescriptorSetRecyclerConfig config,
                                                         VulkanDescriptorNativeApi api) noexcept
{
  try
  {
    m_state = std::make_shared<VulkanDescriptorSetRecyclerState>(device, layout, completion,
                                                                 config, api);
  }
  catch (...)
  {
    m_state.reset();
  }
}

VulkanDescriptorSetRecycler::~VulkanDescriptorSetRecycler()
{
  if (!m_state)
    return;
  // Close the reuse authority: the completion authority may not outlive this owner, and no
  // new acquisition can happen. Outstanding leases keep pools and samplers alive and free
  // them when the last one is released.
  std::lock_guard lock(m_state->mutex);
  m_state->completion = nullptr;
  m_state->free.clear();
  m_state->retiring.clear();
}

VkDevice VulkanDescriptorSetRecycler::Device() const noexcept
{
  return m_state ? m_state->device : VK_NULL_HANDLE;
}

VkDescriptorSetLayout VulkanDescriptorSetRecycler::Layout() const noexcept
{
  return m_state ? m_state->layout : VK_NULL_HANDLE;
}

bool VulkanDescriptorSetRecycler::IsValid() const noexcept
{
  return m_state && m_state->IsValid();
}

VulkanDescriptorSetLease VulkanDescriptorSetRecycler::Acquire() noexcept
{
  if (!m_state)
    return {};
  std::lock_guard lock(m_state->mutex);
  if (!m_state->IsValid())
    return {};
  const VkDescriptorSet set = m_state->AcquireLocked();
  if (set == VK_NULL_HANDLE)
    return {};
  ++m_state->outstanding;
  return VulkanDescriptorSetLease{m_state, set};
}

VkSampler VulkanDescriptorSetRecycler::Sampler(VulkanDescriptorSamplerKind kind) noexcept
{
  if (!m_state)
    return VK_NULL_HANDLE;
  std::lock_guard lock(m_state->mutex);
  if (m_state->device == VK_NULL_HANDLE || !m_state->api.createSampler ||
      !m_state->api.destroySampler)
    return VK_NULL_HANDLE;
  auto& sampler = m_state->samplers[static_cast<std::size_t>(kind)];
  if (sampler != VK_NULL_HANDLE)
    return sampler;

  const VkFilter filter =
      kind == VulkanDescriptorSamplerKind::LINEAR_CLAMP ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  VkSamplerCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  info.magFilter = filter;
  info.minFilter = filter;
  info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  VkSampler created{};
  if (m_state->api.createSampler(m_state->device, &info, nullptr, &created) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  sampler = created;
  return sampler;
}

VulkanDescriptorSetRecyclerStats VulkanDescriptorSetRecycler::Stats() const noexcept
{
  if (!m_state)
    return {};
  std::lock_guard lock(m_state->mutex);
  return {m_state->pools.size(), m_state->allocated,  m_state->free.size(),
          m_state->retiring.size(), m_state->outstanding, m_state->reuses};
}
} // namespace KODI::RENDERING::VULKAN
