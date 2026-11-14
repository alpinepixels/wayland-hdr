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
  //! Optional diffuse (mask) shader pair. When both are present the set also
  //! owns diffuse variants of every blend pipeline, whose layout binds the same
  //! per-texture descriptor set layout at set 0 (primary) and set 1 (diffuse).
  std::span<const uint32_t> diffuseVertexShader{};
  std::span<const uint32_t> diffuseFragmentShader{};
};

enum class VulkanGuiPipelineSetStatus
{
  SUCCESS,
  INVALID_REQUEST,
  OPAQUE_PIPELINE_FAILED,
  ACCUMULATOR_PIPELINE_FAILED,
  HDR_ACCUMULATOR_PIPELINE_FAILED,
  DIFFUSE_PIPELINE_FAILED,
};

class VulkanGuiPipelineSet
{
public:
  ~VulkanGuiPipelineSet() = default;
  VulkanGuiPipelineSet(const VulkanGuiPipelineSet&) = delete;
  VulkanGuiPipelineSet& operator=(const VulkanGuiPipelineSet&) = delete;
  VulkanGuiPipelineSet(VulkanGuiPipelineSet&&) noexcept = default;
  VulkanGuiPipelineSet& operator=(VulkanGuiPipelineSet&&) noexcept = default;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_opaque && m_accumulator && m_hdrAccumulator;
  }
  [[nodiscard]] const VulkanGraphicsPipeline& Opaque() const noexcept { return *m_opaque; }
  [[nodiscard]] const VulkanGraphicsPipeline& Accumulator() const noexcept { return *m_accumulator; }
  [[nodiscard]] const VulkanGraphicsPipeline& HdrAccumulator() const noexcept
  {
    return *m_hdrAccumulator;
  }
  [[nodiscard]] bool SupportsDiffuse() const noexcept
  {
    return m_diffuseOpaque && m_diffuseAccumulator && m_diffuseHdrAccumulator;
  }
  [[nodiscard]] const VulkanGraphicsPipeline& DiffuseOpaque() const noexcept
  {
    return *m_diffuseOpaque;
  }
  [[nodiscard]] const VulkanGraphicsPipeline& DiffuseAccumulator() const noexcept
  {
    return *m_diffuseAccumulator;
  }
  [[nodiscard]] const VulkanGraphicsPipeline& DiffuseHdrAccumulator() const noexcept
  {
    return *m_diffuseHdrAccumulator;
  }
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
                       std::unique_ptr<VulkanGraphicsPipeline> accumulator,
                       std::unique_ptr<VulkanGraphicsPipeline> hdrAccumulator,
                       std::unique_ptr<VulkanGraphicsPipeline> diffuseOpaque,
                       std::unique_ptr<VulkanGraphicsPipeline> diffuseAccumulator,
                       std::unique_ptr<VulkanGraphicsPipeline> diffuseHdrAccumulator) noexcept
    : m_identity(identity),
      m_opaque(std::move(opaque)),
      m_accumulator(std::move(accumulator)),
      m_hdrAccumulator(std::move(hdrAccumulator)),
      m_diffuseOpaque(std::move(diffuseOpaque)),
      m_diffuseAccumulator(std::move(diffuseAccumulator)),
      m_diffuseHdrAccumulator(std::move(diffuseHdrAccumulator))
  {
  }
  GraphicsExecutionContextIdentity m_identity;
  std::unique_ptr<VulkanGraphicsPipeline> m_opaque;
  std::unique_ptr<VulkanGraphicsPipeline> m_accumulator;
  std::unique_ptr<VulkanGraphicsPipeline> m_hdrAccumulator;
  std::unique_ptr<VulkanGraphicsPipeline> m_diffuseOpaque;
  std::unique_ptr<VulkanGraphicsPipeline> m_diffuseAccumulator;
  std::unique_ptr<VulkanGraphicsPipeline> m_diffuseHdrAccumulator;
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
