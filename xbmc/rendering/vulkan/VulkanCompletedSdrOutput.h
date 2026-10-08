#pragma once

#include "VulkanOutputTargetPool.h"
#include "VulkanCompositionTargetPool.h"

#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
struct VulkanCompletedSdrOutput
{
  VulkanOutputTargetLease lease;
  VulkanOutputTargetView view;
  VulkanCompositionTargetIdentity source;
  std::optional<::VideoPictureIdentity> videoSourceIdentity;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VulkanCompletionToken completion;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return lease.IsValid() && view.IsValid() && IsVulkanSdrOutputTargetFormat(view.format) &&
           executionContext.IsValid() &&
           view.handle.executionContext == executionContext && source.IsValid() &&
           (!videoSourceIdentity || videoSourceIdentity->IsPresentationAdmissible()) &&
           source.executionContext == executionContext && outputTransformGeneration != 0 &&
           realizationGeneration != 0 && completion.IsValid() &&
           completion.executionContext == executionContext &&
           view.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
};

class VulkanCompletedSdrOutputPublication;

class VulkanCompletedSdrOutputReadLease final
{
public:
  VulkanCompletedSdrOutputReadLease() = default;
  ~VulkanCompletedSdrOutputReadLease();
  VulkanCompletedSdrOutputReadLease(const VulkanCompletedSdrOutputReadLease&) = delete;
  VulkanCompletedSdrOutputReadLease& operator=(const VulkanCompletedSdrOutputReadLease&) = delete;
  VulkanCompletedSdrOutputReadLease(VulkanCompletedSdrOutputReadLease&&) noexcept;
  VulkanCompletedSdrOutputReadLease& operator=(VulkanCompletedSdrOutputReadLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_owner != nullptr && m_active; }
  [[nodiscard]] VulkanOutputTargetView View() const noexcept { return m_view; }
  [[nodiscard]] const VulkanOutputTargetHandle& Handle() const noexcept { return m_handle; }
  void Release() noexcept;

private:
  friend class VulkanCompletedSdrOutputPublication;
  VulkanCompletedSdrOutputReadLease(VulkanCompletedSdrOutputPublication* owner,
                                    VulkanOutputTargetHandle handle,
                                    VulkanOutputTargetView view) noexcept;
  VulkanCompletedSdrOutputPublication* m_owner{};
  VulkanOutputTargetHandle m_handle;
  VulkanOutputTargetView m_view;
  bool m_active{};
};

class VulkanCompletedSdrOutputPublication final
{
public:
  [[nodiscard]] bool Publish(VulkanCompletedSdrOutput output) noexcept;
  [[nodiscard]] bool AcquireRead(VulkanCompletedSdrOutputReadLease& lease) noexcept;
  [[nodiscard]] bool RecordReadLayoutBarrier(const VulkanCompletedSdrOutputReadLease& lease,
                                             VkCommandBuffer commandBuffer,
                                             VkImageLayout oldLayout,
                                             VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitReadLayout(const VulkanCompletedSdrOutputReadLease& lease,
                                      VkImageLayout expectedOld,
                                      VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool Retire() noexcept;
  [[nodiscard]] const std::optional<VulkanCompletedSdrOutput>& Current() const noexcept
  {
    return m_current;
  }

private:
  friend class VulkanCompletedSdrOutputReadLease;
  void ReleaseRead(VulkanCompletedSdrOutputReadLease& lease) noexcept;
  std::optional<VulkanCompletedSdrOutput> m_current;
  uint32_t m_readers{};
};
} // namespace KODI::RENDERING::VULKAN
