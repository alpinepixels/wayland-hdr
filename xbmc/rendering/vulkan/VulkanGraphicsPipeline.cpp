#include "VulkanGraphicsPipeline.h"

#include <array>
#include <limits>
#include <memory>
#include <utility>

namespace KODI::RENDERING::VULKAN
{

VulkanGraphicsPipeline::VulkanGraphicsPipeline(VkDevice device,
                                               GraphicsExecutionContextIdentity executionContext,
                                               VkFormat colorFormat,
                                               VkPipelineLayout layout,
                                               VkPipeline pipeline,
                                               VulkanGraphicsPipelineNativeApi api) noexcept
  : m_device(device),
    m_executionContext(executionContext),
    m_colorFormat(colorFormat),
    m_layout(layout),
    m_pipeline(pipeline),
    m_api(api)
{
}

VulkanGraphicsPipeline::~VulkanGraphicsPipeline()
{
  Reset();
}

VulkanGraphicsPipeline::VulkanGraphicsPipeline(VulkanGraphicsPipeline&& other) noexcept
  : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_executionContext(other.m_executionContext),
    m_colorFormat(other.m_colorFormat),
    m_layout(std::exchange(other.m_layout, VK_NULL_HANDLE)),
    m_pipeline(std::exchange(other.m_pipeline, VK_NULL_HANDLE)),
    m_api(other.m_api)
{
  other.m_executionContext = {};
  other.m_colorFormat = VK_FORMAT_UNDEFINED;
}

VulkanGraphicsPipeline& VulkanGraphicsPipeline::operator=(VulkanGraphicsPipeline&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_executionContext = other.m_executionContext;
    m_colorFormat = other.m_colorFormat;
    m_layout = std::exchange(other.m_layout, VK_NULL_HANDLE);
    m_pipeline = std::exchange(other.m_pipeline, VK_NULL_HANDLE);
    m_api = other.m_api;
    other.m_executionContext = {};
    other.m_colorFormat = VK_FORMAT_UNDEFINED;
  }
  return *this;
}

void VulkanGraphicsPipeline::Reset() noexcept
{
  if (m_pipeline != VK_NULL_HANDLE && m_api.destroyPipeline != nullptr)
    m_api.destroyPipeline(m_device, m_pipeline, nullptr);
  if (m_layout != VK_NULL_HANDLE && m_api.destroyPipelineLayout != nullptr)
    m_api.destroyPipelineLayout(m_device, m_layout, nullptr);
  m_pipeline = VK_NULL_HANDLE;
  m_layout = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
}

void VulkanGraphicsPipeline::AbandonForDeviceTeardown() noexcept
{
  m_pipeline = VK_NULL_HANDLE;
  m_layout = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
  m_executionContext = {};
  m_colorFormat = VK_FORMAT_UNDEFINED;
}

VulkanGraphicsPipelineResult CreateVulkanGraphicsPipeline(
    const VulkanDevice& device,
    const VulkanGraphicsPipelineRequest& request,
    const VulkanGraphicsPipelineNativeApi& api)
{
  VulkanGraphicsPipelineResult result;
  if (device.Get() == VK_NULL_HANDLE || !device.ExecutionContext().IsValid() ||
      request.executionContext != device.ExecutionContext())
  {
    result.status = VulkanGraphicsPipelineStatus::INVALID_EXECUTION_DOMAIN;
    return result;
  }
  if (!device.Capabilities().DynamicRenderingEnabled() ||
      !device.DynamicRenderingCommands().IsValid())
  {
    result.status = VulkanGraphicsPipelineStatus::DYNAMIC_RENDERING_NOT_ENABLED;
    return result;
  }
  if (request.colorFormat == VK_FORMAT_UNDEFINED)
  {
    result.status = VulkanGraphicsPipelineStatus::INVALID_TARGET_FORMAT;
    return result;
  }
  if (request.vertexShader.empty() || request.fragmentShader.empty() ||
      request.vertexShader.size() > std::numeric_limits<std::size_t>::max() / sizeof(uint32_t) ||
      request.fragmentShader.size() > std::numeric_limits<std::size_t>::max() / sizeof(uint32_t) ||
      api.createShaderModule == nullptr || api.destroyShaderModule == nullptr ||
      api.createPipelineLayout == nullptr || api.destroyPipelineLayout == nullptr ||
      api.createGraphicsPipelines == nullptr || api.destroyPipeline == nullptr)
  {
    result.status = VulkanGraphicsPipelineStatus::INVALID_SHADER_CODE;
    return result;
  }

  VkShaderModuleCreateInfo vertexInfo{};
  vertexInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  vertexInfo.codeSize = request.vertexShader.size_bytes();
  vertexInfo.pCode = request.vertexShader.data();
  VkShaderModule vertex{};
  if (api.createShaderModule(device.Get(), &vertexInfo, nullptr, &vertex) != VK_SUCCESS ||
      vertex == VK_NULL_HANDLE)
  {
    result.status = VulkanGraphicsPipelineStatus::SHADER_MODULE_CREATION_FAILED;
    return result;
  }

  VkShaderModuleCreateInfo fragmentInfo{};
  fragmentInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  fragmentInfo.codeSize = request.fragmentShader.size_bytes();
  fragmentInfo.pCode = request.fragmentShader.data();
  VkShaderModule fragment{};
  if (api.createShaderModule(device.Get(), &fragmentInfo, nullptr, &fragment) != VK_SUCCESS ||
      fragment == VK_NULL_HANDLE)
  {
    api.destroyShaderModule(device.Get(), vertex, nullptr);
    result.status = VulkanGraphicsPipelineStatus::SHADER_MODULE_CREATION_FAILED;
    return result;
  }

  VkPipelineLayoutCreateInfo layoutInfo{};
  layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  layoutInfo.setLayoutCount = static_cast<uint32_t>(request.descriptorSetLayouts.size());
  layoutInfo.pSetLayouts = request.descriptorSetLayouts.data();
  layoutInfo.pushConstantRangeCount = static_cast<uint32_t>(request.pushConstantRanges.size());
  layoutInfo.pPushConstantRanges = request.pushConstantRanges.data();
  VkPipelineLayout layout{};
  if (api.createPipelineLayout(device.Get(), &layoutInfo, nullptr, &layout) != VK_SUCCESS ||
      layout == VK_NULL_HANDLE)
  {
    api.destroyShaderModule(device.Get(), fragment, nullptr);
    api.destroyShaderModule(device.Get(), vertex, nullptr);
    result.status = VulkanGraphicsPipelineStatus::PIPELINE_LAYOUT_CREATION_FAILED;
    return result;
  }

  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vertex;
  stages[0].pName = "main";
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = fragment;
  stages[1].pName = "main";
  VkPipelineVertexInputStateCreateInfo vertexInput{};
  vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  vertexInput.vertexBindingDescriptionCount = static_cast<uint32_t>(request.vertexBindings.size());
  vertexInput.pVertexBindingDescriptions = request.vertexBindings.data();
  vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(request.vertexAttributes.size());
  vertexInput.pVertexAttributeDescriptions = request.vertexAttributes.data();
  VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
  inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport{};
  viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  viewport.viewportCount = 1;
  viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{};
  raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  raster.cullMode = VK_CULL_MODE_NONE;
  raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.lineWidth = 1.0F;
  VkPipelineMultisampleStateCreateInfo multisample{};
  multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blendAttachment = request.hasBlendAttachment
                                                           ? request.blendAttachment
                                                           : VkPipelineColorBlendAttachmentState{};
  if (!request.hasBlendAttachment)
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend{};
  blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  blend.attachmentCount = 1;
  blend.pAttachments = &blendAttachment;
  std::array<VkDynamicState, 2> dynamicStates{VK_DYNAMIC_STATE_VIEWPORT,
                                               VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{};
  dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dynamic.dynamicStateCount = dynamicStates.size();
  dynamic.pDynamicStates = dynamicStates.data();
  VkPipelineRenderingCreateInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachmentFormats = &request.colorFormat;
  rendering.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
  rendering.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
  VkGraphicsPipelineCreateInfo pipelineInfo{};
  pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  pipelineInfo.pNext = &rendering;
  pipelineInfo.stageCount = 2;
  pipelineInfo.pStages = stages;
  pipelineInfo.pVertexInputState = &vertexInput;
  pipelineInfo.pInputAssemblyState = &inputAssembly;
  pipelineInfo.pViewportState = &viewport;
  pipelineInfo.pRasterizationState = &raster;
  pipelineInfo.pMultisampleState = &multisample;
  pipelineInfo.pColorBlendState = &blend;
  pipelineInfo.pDynamicState = &dynamic;
  pipelineInfo.layout = layout;
  pipelineInfo.renderPass = VK_NULL_HANDLE;
  VkPipeline pipeline{};
  const VkResult pipelineResult = api.createGraphicsPipelines(device.Get(), VK_NULL_HANDLE, 1,
                                                               &pipelineInfo, nullptr, &pipeline);
  api.destroyShaderModule(device.Get(), fragment, nullptr);
  api.destroyShaderModule(device.Get(), vertex, nullptr);
  if (pipelineResult != VK_SUCCESS || pipeline == VK_NULL_HANDLE)
  {
    api.destroyPipelineLayout(device.Get(), layout, nullptr);
    result.status = VulkanGraphicsPipelineStatus::GRAPHICS_PIPELINE_CREATION_FAILED;
    return result;
  }
  result.status = VulkanGraphicsPipelineStatus::SUCCESS;
  result.pipeline = std::unique_ptr<VulkanGraphicsPipeline>(new VulkanGraphicsPipeline(
      device.Get(), device.ExecutionContext(), request.colorFormat, layout, pipeline, api));
  return result;
}

} // namespace KODI::RENDERING::VULKAN
