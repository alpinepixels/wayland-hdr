#pragma once

#include "VulkanGraphicsPipeline.h"

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiPipelineSetRequest
{
  GraphicsExecutionContextIdentity executionContext;
  VkFormat colorFormat{VK_FORMAT_UNDEFINED};
  VkDescriptorSetLayout descriptorSetLayout{};
  std::span<const uint32_t> vertexShader;
  std::span<const uint32_t> fragmentShader;
  VulkanGraphicsPipelineNativeApi api{};
};

enum class VulkanGuiPipelineSetStatus
{
  SUCCESS,
  INVALID_REQUEST,
  OPAQUE_PIPELINE_FAILED,
  ACCUMULATOR_PIPELINE_FAILED,
};

class VulkanGuiPipelineSet
{
public:
  ~VulkanGuiPipelineSet() = default;
  VulkanGuiPipelineSet(const VulkanGuiPipelineSet&) = delete;
  VulkanGuiPipelineSet& operator=(const VulkanGuiPipelineSet&) = delete;
  VulkanGuiPipelineSet(VulkanGuiPipelineSet&&) noexcept = default;
  VulkanGuiPipelineSet& operator=(VulkanGuiPipelineSet&&) noexcept = default;

  [[nodiscard]] bool IsValid() const noexcept { return m_opaque && m_accumulator; }
  [[nodiscard]] const VulkanGraphicsPipeline& Opaque() const noexcept { return *m_opaque; }
  [[nodiscard]] const VulkanGraphicsPipeline& Accumulator() const noexcept { return *m_accumulator; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  void AbandonForDeviceTeardown() noexcept;

private:
  friend VulkanGuiPipelineSetStatus CreateVulkanGuiPipelineSet(
      const VulkanDevice&, const VulkanGuiPipelineSetRequest&, std::unique_ptr<VulkanGuiPipelineSet>&) noexcept;
  VulkanGuiPipelineSet(GraphicsExecutionContextIdentity identity,
                       std::unique_ptr<VulkanGraphicsPipeline> opaque,
                       std::unique_ptr<VulkanGraphicsPipeline> accumulator) noexcept
    : m_identity(identity), m_opaque(std::move(opaque)), m_accumulator(std::move(accumulator)) {}
  GraphicsExecutionContextIdentity m_identity;
  std::unique_ptr<VulkanGraphicsPipeline> m_opaque;
  std::unique_ptr<VulkanGraphicsPipeline> m_accumulator;
};

[[nodiscard]] VulkanGuiPipelineSetStatus CreateProductionVulkanGuiPipelineSet(
    const VulkanDevice& device,
    VkDescriptorSetLayout descriptorSetLayout,
    const VulkanGraphicsPipelineNativeApi& api,
    std::unique_ptr<VulkanGuiPipelineSet>& result) noexcept;

VulkanGuiPipelineSetStatus CreateVulkanGuiPipelineSet(
    const VulkanDevice&, const VulkanGuiPipelineSetRequest&,
    std::unique_ptr<VulkanGuiPipelineSet>&) noexcept;
} // namespace KODI::RENDERING::VULKAN
