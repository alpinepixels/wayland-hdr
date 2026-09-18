#pragma once

#include "rendering/vulkan/VulkanCompletedSdrOutput.h"
#include "rendering/vulkan/VulkanCommandPool.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanCompositionTargetPool.h"
#include "rendering/vulkan/VulkanGraphicsPipeline.h"
#include "rendering/vulkan/VulkanOutputTargetPool.h"
#include "rendering/vulkan/VulkanSdrOutputPipeline.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"

#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{

//! Real O1B2 host-qualification resources, reusable by native presentation qualifiers.
class VulkanSdrOutputHostFixture final
{
public:
  static std::unique_ptr<VulkanSdrOutputHostFixture> Create(
      const VulkanDevice& device,
      VulkanCommandPool& commandPool,
      VulkanCompletionAuthority& completion,
      VkExtent2D extent,
      uint64_t realizationGeneration = 1,
      VkFormat outputFormat = VK_FORMAT_R8G8B8A8_UNORM);

  ~VulkanSdrOutputHostFixture();

  VulkanSdrOutputHostFixture(const VulkanSdrOutputHostFixture&) = delete;
  VulkanSdrOutputHostFixture& operator=(const VulkanSdrOutputHostFixture&) = delete;

  [[nodiscard]] bool IsValid() const noexcept { return m_valid; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] VulkanCompletedSdrOutputPublication& Publication() noexcept
  {
    return m_publication;
  }
  [[nodiscard]] const VulkanCompletedSdrOutputPublication& Publication() const noexcept
  {
    return m_publication;
  }
  [[nodiscard]] const VulkanOutputTransformContract& Transform() const noexcept
  {
    return m_transform;
  }

private:
  VulkanSdrOutputHostFixture(const VulkanDevice& device,
                            VulkanCommandPool& commandPool,
                            VulkanCompletionAuthority& completion,
                            VkExtent2D extent,
                            VkFormat outputFormat) noexcept;
  bool Build(uint64_t realizationGeneration);

  const VulkanDevice* m_device{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  VkExtent2D m_extent{};
  VkFormat m_outputFormat{VK_FORMAT_UNDEFINED};
  std::unique_ptr<VulkanCompositionTargetPool> m_sourcePool;
  std::unique_ptr<VulkanOutputTargetPool> m_outputPool;
  std::unique_ptr<VulkanGraphicsPipeline> m_pipeline;
  VkDevice m_nativeDevice{};
  VkDescriptorPool m_descriptorPool{};
  VkDescriptorSet m_descriptorSet{};
  VkSampler m_sampler{};
  VulkanOutputTransformContract m_transform;
  VulkanCompletedSdrOutputPublication m_publication;
  bool m_valid{};
};
} // namespace KODI::RENDERING::VULKAN
