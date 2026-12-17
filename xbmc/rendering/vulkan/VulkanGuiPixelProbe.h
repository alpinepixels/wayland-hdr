#pragma once

#include "VulkanCommandPool.h"
#include "VulkanDeferredRetirement.h"
#include "VulkanGuiSamplerBank.h"
#include "VulkanOffscreenTarget.h"
#include "guilib/TextureSourceIdentity.h"

#include <array>
#include <cstdint>

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiPixelProbeSelection
{
  uint64_t frameSequence{};
  uint64_t targetFrameGeneration{};
  uint64_t targetGeneration{};
  std::size_t itemOrdinal{};
  int windowId{-1};
  int controlId{-1};
  int parentControlId{-1};
  int controlType{-1};
  GUITextureSourceIdentity source;
  uint64_t snapshotIdentity{};
  VkExtent2D sourceExtent{};
  uint32_t sourcePitch{};
  uint32_t sourceSampleX{};
  uint32_t sourceSampleY{};
  float sampleU{};
  float sampleV{};
  VulkanGuiSamplingPolicy sampling{VulkanGuiSamplingPolicy::LINEAR_CLAMP};
  std::array<float, 16> vertices{};
  std::array<uint8_t, 4> sourceRgba{};
  bool sourceRegionNonzero{};
  std::array<float, 4> bounds{};
  int sourceFormat{-1};
  int sourceSwizzle{-1};
  int sourceScaling{-1};
  VkExtent2D textureExtent{};
  VkExtent2D imageExtent{};
  uint32_t x{};
  uint32_t y{};
};

struct VulkanGuiPixelProbeNativeApi
{
  PFN_vkGetPhysicalDeviceMemoryProperties getMemoryProperties{vkGetPhysicalDeviceMemoryProperties};
  PFN_vkCreateBuffer createBuffer{vkCreateBuffer};
  PFN_vkDestroyBuffer destroyBuffer{vkDestroyBuffer};
  PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements{vkGetBufferMemoryRequirements};
  PFN_vkAllocateMemory allocateMemory{vkAllocateMemory};
  PFN_vkFreeMemory freeMemory{vkFreeMemory};
  PFN_vkBindBufferMemory bindBufferMemory{vkBindBufferMemory};
  PFN_vkMapMemory mapMemory{vkMapMemory};
  PFN_vkUnmapMemory unmapMemory{vkUnmapMemory};
  PFN_vkInvalidateMappedMemoryRanges invalidateMappedMemoryRanges{vkInvalidateMappedMemoryRanges};
  PFN_vkCmdCopyImageToBuffer cmdCopyImageToBuffer{vkCmdCopyImageToBuffer};
};

enum class VulkanGuiPixelProbeStatus
{
  PENDING,
  COMPLETE,
  PRE_SUBMIT_FAILED,
  SUBMISSION_UNCERTAIN,
  COMPLETION_FAILED,
  DEVICE_LOST,
};

struct VulkanGuiPixelProbeResult
{
  VulkanGuiPixelProbeStatus status{VulkanGuiPixelProbeStatus::PRE_SUBMIT_FAILED};
  VulkanCompletionToken token;
  std::array<float, 4> rgba{};
  std::array<uint16_t, 4> raw{};
  bool submissionAttempted{};
};

#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
[[nodiscard]] float VulkanGuiBinary16ToFloat(uint16_t bits) noexcept;
[[nodiscard]] bool VulkanGuiPixelProbeEnabled() noexcept;
class VulkanGuiPixelProbe final : public VulkanDeferredRetirementItem
{
public:
  VulkanGuiPixelProbe() = default;
  ~VulkanGuiPixelProbe() override;
  VulkanGuiPixelProbe(const VulkanGuiPixelProbe&) = delete;
  VulkanGuiPixelProbe& operator=(const VulkanGuiPixelProbe&) = delete;

  [[nodiscard]] VulkanGuiPixelProbeResult Read(VulkanOffscreenTarget& target,
                                               VulkanCommandPool& commands,
                                               VulkanCompletionAuthority& completion,
                                               const GraphicsExecutionContextIdentity& identity,
                                               uint32_t x,
                                               uint32_t y,
                                               uint64_t timeoutNanoseconds,
                                               VulkanGuiPixelProbeNativeApi api = {}) noexcept;
  [[nodiscard]] VulkanGuiPixelProbeResult Poll(
      VulkanOffscreenTarget& target,
      VulkanCommandPool& commands,
      const GraphicsExecutionContextIdentity& identity) noexcept;
  void AbandonForDeviceTeardown() noexcept override;

private:
  void Reset() noexcept;
  VkDevice m_device{};
  VkBuffer m_buffer{};
  VkDeviceMemory m_memory{};
  VkDeviceSize m_allocationSize{};
  bool m_coherent{};
  VulkanOffscreenTransaction m_transaction;
  VulkanCompletionToken m_token;
  VulkanGuiPixelProbeNativeApi m_api;
  [[nodiscard]] VulkanGuiPixelProbeResult ReadMapped(VulkanOffscreenTarget& target) noexcept;
};
#else
[[nodiscard]] inline bool VulkanGuiPixelProbeEnabled() noexcept
{
  return false;
}

// Keep the target-pool interface source-compatible while excluding readback and
// fault-observation code from ordinary builds.
class VulkanGuiPixelProbe final : public VulkanDeferredRetirementItem
{
public:
  VulkanGuiPixelProbe() = default;
  ~VulkanGuiPixelProbe() override = default;
  [[nodiscard]] VulkanGuiPixelProbeResult Read(
      VulkanOffscreenTarget&, VulkanCommandPool&, VulkanCompletionAuthority&,
      const GraphicsExecutionContextIdentity&, uint32_t, uint32_t, uint64_t,
      VulkanGuiPixelProbeNativeApi = {}) noexcept
  {
    return {};
  }
  [[nodiscard]] VulkanGuiPixelProbeResult Poll(
      VulkanOffscreenTarget&, VulkanCommandPool&,
      const GraphicsExecutionContextIdentity&) noexcept
  {
    return {};
  }
  void AbandonForDeviceTeardown() noexcept override {}
};
#endif
} // namespace KODI::RENDERING::VULKAN
