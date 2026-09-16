#pragma once

#include "VulkanDevice.h"

#include <cstdint>
#include <memory>
#include <span>

namespace KODI::RENDERING::VULKAN
{

struct VulkanGraphicsPipelineRequest
{
  GraphicsExecutionContextIdentity executionContext;
  VkFormat colorFormat{VK_FORMAT_UNDEFINED};
  std::span<const uint32_t> vertexShader;
  std::span<const uint32_t> fragmentShader;
  std::span<const VkVertexInputBindingDescription> vertexBindings;
  std::span<const VkVertexInputAttributeDescription> vertexAttributes;
  std::span<const VkDescriptorSetLayout> descriptorSetLayouts;
  std::span<const VkPushConstantRange> pushConstantRanges;
  VkPipelineColorBlendAttachmentState blendAttachment{};
  bool hasBlendAttachment{false};
};

enum class VulkanGraphicsPipelineStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  INVALID_TARGET_FORMAT,
  DYNAMIC_RENDERING_NOT_ENABLED,
  INVALID_SHADER_CODE,
  SHADER_MODULE_CREATION_FAILED,
  PIPELINE_LAYOUT_CREATION_FAILED,
  GRAPHICS_PIPELINE_CREATION_FAILED,
};

struct VulkanGraphicsPipelineNativeApi
{
  PFN_vkCreateShaderModule createShaderModule{vkCreateShaderModule};
  PFN_vkDestroyShaderModule destroyShaderModule{vkDestroyShaderModule};
  PFN_vkCreatePipelineLayout createPipelineLayout{vkCreatePipelineLayout};
  PFN_vkDestroyPipelineLayout destroyPipelineLayout{vkDestroyPipelineLayout};
  PFN_vkCreateGraphicsPipelines createGraphicsPipelines{vkCreateGraphicsPipelines};
  PFN_vkDestroyPipeline destroyPipeline{vkDestroyPipeline};
};

struct VulkanGraphicsPipelineResult;

class VulkanGraphicsPipeline
{
public:
  ~VulkanGraphicsPipeline();
  VulkanGraphicsPipeline(const VulkanGraphicsPipeline&) = delete;
  VulkanGraphicsPipeline& operator=(const VulkanGraphicsPipeline&) = delete;
  VulkanGraphicsPipeline(VulkanGraphicsPipeline&& other) noexcept;
  VulkanGraphicsPipeline& operator=(VulkanGraphicsPipeline&& other) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_pipeline != VK_NULL_HANDLE; }
  [[nodiscard]] VkPipeline Pipeline() const noexcept { return m_pipeline; }
  [[nodiscard]] VkPipelineLayout Layout() const noexcept { return m_layout; }
  [[nodiscard]] VkDevice Device() const noexcept { return m_device; }
  [[nodiscard]] VkFormat ColorFormat() const noexcept { return m_colorFormat; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  void AbandonForDeviceTeardown() noexcept;

private:
  friend struct VulkanGraphicsPipelineResult;
  friend VulkanGraphicsPipelineResult CreateVulkanGraphicsPipeline(
      const VulkanDevice&, const VulkanGraphicsPipelineRequest&,
      const VulkanGraphicsPipelineNativeApi&);
  VulkanGraphicsPipeline(VkDevice device,
                         GraphicsExecutionContextIdentity executionContext,
                         VkFormat colorFormat,
                         VkPipelineLayout layout,
                         VkPipeline pipeline,
                         VulkanGraphicsPipelineNativeApi api) noexcept;
  void Reset() noexcept;

  VkDevice m_device{};
  GraphicsExecutionContextIdentity m_executionContext;
  VkFormat m_colorFormat{VK_FORMAT_UNDEFINED};
  VkPipelineLayout m_layout{};
  VkPipeline m_pipeline{};
  VulkanGraphicsPipelineNativeApi m_api;
};

struct VulkanGraphicsPipelineResult
{
  VulkanGraphicsPipelineStatus status{VulkanGraphicsPipelineStatus::INVALID_SHADER_CODE};
  std::unique_ptr<VulkanGraphicsPipeline> pipeline;
};

[[nodiscard]] VulkanGraphicsPipelineResult CreateVulkanGraphicsPipeline(
    const VulkanDevice& device,
    const VulkanGraphicsPipelineRequest& request,
    const VulkanGraphicsPipelineNativeApi& api = {});

} // namespace KODI::RENDERING::VULKAN
