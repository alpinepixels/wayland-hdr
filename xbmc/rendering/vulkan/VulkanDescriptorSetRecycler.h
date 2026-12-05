/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VulkanDescriptorNativeApi.h"

#include <cstddef>
#include <cstdint>
#include <memory>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
class VulkanCompletionAuthority;

namespace DETAIL
{
struct VulkanDescriptorSetRecyclerState;
}

enum class VulkanDescriptorSamplerKind
{
  NEAREST_CLAMP,
  LINEAR_CLAMP,
};

struct VulkanDescriptorSetRecyclerConfig
{
  //! Combined image samplers consumed by one set of the recycler's single layout.
  uint32_t combinedImageSamplersPerSet{1};
  uint32_t setsPerChunk{8};
  //! Hard high-water bound: at most setsPerChunk * maxChunks sets ever exist.
  uint32_t maxChunks{8};
};

struct VulkanDescriptorSetRecyclerStats
{
  std::size_t chunks{};
  std::size_t allocatedSets{};
  std::size_t freeSets{};
  std::size_t retiringSets{};
  std::size_t outstandingSets{};
  uint64_t reuses{};
};

//! Exclusive ownership of one descriptor set allocated by a recycler.
//!
//! The lease is the in-flight ownership record: its holder must keep it alive until every
//! submission that references the set has been accepted or abandoned. Releasing it never makes
//! the set immediately reusable; the recycler stamps the release with the completion
//! authority's last allocated timeline value and reuses the set only after that value has
//! been observed complete. The lease also keeps the backing pools and cached samplers alive.
class VulkanDescriptorSetLease final
{
public:
  VulkanDescriptorSetLease() = default;
  ~VulkanDescriptorSetLease();
  VulkanDescriptorSetLease(const VulkanDescriptorSetLease&) = delete;
  VulkanDescriptorSetLease& operator=(const VulkanDescriptorSetLease&) = delete;
  VulkanDescriptorSetLease(VulkanDescriptorSetLease&& other) noexcept;
  VulkanDescriptorSetLease& operator=(VulkanDescriptorSetLease&& other) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_set != VK_NULL_HANDLE; }
  [[nodiscard]] VkDescriptorSet Set() const noexcept { return m_set; }
  //! Cached immutable sampler owned by the same recycler state as this set.
  [[nodiscard]] VkSampler Sampler(VulkanDescriptorSamplerKind kind) const noexcept;

  void Release() noexcept;
  //! Terminal containment: disarm the shared native pool/sampler owner, not just this set.
  //! No future allocation or recycling is permitted from that owner.
  void AbandonForDeviceTeardown() noexcept;

private:
  friend class VulkanDescriptorSetRecycler;
  VulkanDescriptorSetLease(std::shared_ptr<DETAIL::VulkanDescriptorSetRecyclerState> state,
                           VkDescriptorSet set) noexcept;

  std::shared_ptr<DETAIL::VulkanDescriptorSetRecyclerState> m_state;
  VkDescriptorSet m_set{};
};

//! Bounded per-owner descriptor-set recycler for one descriptor set layout.
//!
//! Pools are created in fixed-size chunks and are never destroyed while the recycler or any
//! lease is alive, so steady-state reuse performs no GPU memory allocation or unmapping.
//! Reuse is gated exclusively by the supplied completion authority. Without an authority
//! (standalone construction) or after the recycler is destroyed, released sets are never
//! reused and are freed together with their pools when the last lease is released.
class VulkanDescriptorSetRecycler final
{
public:
  VulkanDescriptorSetRecycler(VkDevice device,
                              VkDescriptorSetLayout layout,
                              const VulkanCompletionAuthority* completion,
                              VulkanDescriptorSetRecyclerConfig config,
                              VulkanDescriptorNativeApi api) noexcept;
  ~VulkanDescriptorSetRecycler();
  VulkanDescriptorSetRecycler(const VulkanDescriptorSetRecycler&) = delete;
  VulkanDescriptorSetRecycler& operator=(const VulkanDescriptorSetRecycler&) = delete;

  //! Configuration for a single non-recycled set, preserving one-pool-per-set behaviour.
  [[nodiscard]] static VulkanDescriptorSetRecyclerConfig StandaloneConfig(
      uint32_t combinedImageSamplersPerSet) noexcept
  {
    return {combinedImageSamplersPerSet, 1, 1};
  }

  [[nodiscard]] VkDevice Device() const noexcept;
  [[nodiscard]] VkDescriptorSetLayout Layout() const noexcept;
  [[nodiscard]] bool IsValid() const noexcept;

  //! Returns an invalid lease on failure or when the high-water bound is reached.
  [[nodiscard]] VulkanDescriptorSetLease Acquire() noexcept;
  //! Lazily creates the sampler once per recycler state. Returns VK_NULL_HANDLE on failure.
  [[nodiscard]] VkSampler Sampler(VulkanDescriptorSamplerKind kind) noexcept;
  [[nodiscard]] VulkanDescriptorSetRecyclerStats Stats() const noexcept;

private:
  std::shared_ptr<DETAIL::VulkanDescriptorSetRecyclerState> m_state;
};
} // namespace KODI::RENDERING::VULKAN
