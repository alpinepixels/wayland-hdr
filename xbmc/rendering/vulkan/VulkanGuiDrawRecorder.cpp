#include "VulkanGuiDrawRecorder.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiDrawRecordStatus RecordVulkanGuiDraw(
    VkPhysicalDevice physicalDevice, VkDevice device, VkCommandBuffer commandBuffer, VkExtent2D extent,
    const VulkanGuiDrawRequest& request, const VulkanGuiTextureBindingLease& lease,
    const VulkanGuiPipelineSet& pipelines, const VulkanGuiGeometryNativeApi& geometryApi,
    const VulkanGuiOffscreenDrawNativeApi& api, std::unique_ptr<VulkanGuiGeometryBuffer>& geometry) noexcept
{
  if (!lease.IsValid() || !api.bindPipeline || !api.setViewport || !api.setScissor ||
      !api.bindVertexBuffers || !api.bindIndexBuffer || !api.bindDescriptorSets || !api.pushConstants ||
      !api.drawIndexed)
  {
    return VulkanGuiDrawRecordStatus::INVALID_REQUEST;
  }
  // The single-draw geometry-buffer path has no diffuse lease to bind.
  if (request.hasDiffuse || !request.batchVertices.empty())
    return VulkanGuiDrawRecordStatus::INVALID_REQUEST;
  if (request.hasClip && (request.clip.x2 <= request.clip.x1 || request.clip.y2 <= request.clip.y1))
  {
    return VulkanGuiDrawRecordStatus::EMPTY_CLIP;
  }

  VulkanGuiGeometryRequest geometryRequest{pipelines.ExecutionContext()};
  for (size_t i = 0; i < request.vertices.size(); ++i)
    geometryRequest.vertices[i] = {request.vertices[i].x, request.vertices[i].y,
                                   request.vertices[i].u, request.vertices[i].v};
  if (CreateVulkanGuiGeometryBuffer(physicalDevice, device, geometryRequest, geometryApi, geometry) !=
      VulkanGuiGeometryStatus::SUCCESS)
  {
    return VulkanGuiDrawRecordStatus::GEOMETRY_CREATION_FAILED;
  }

  VkRect2D scissor{{0, 0}, extent};
  if (request.hasClip)
  {
    const int32_t x1 = std::max(0, static_cast<int32_t>(request.clip.x1 + 0.5F));
    const int32_t y1 = std::max(0, static_cast<int32_t>(request.clip.y1 + 0.5F));
    const int32_t x2 = std::min(static_cast<int32_t>(extent.width), static_cast<int32_t>(request.clip.x2 + 0.5F));
    const int32_t y2 = std::min(static_cast<int32_t>(extent.height), static_cast<int32_t>(request.clip.y2 + 0.5F));
    if (x2 <= x1 || y2 <= y1)
    {
      return VulkanGuiDrawRecordStatus::EMPTY_CLIP;
    }
    scissor = {{x1, y1}, {static_cast<uint32_t>(x2 - x1), static_cast<uint32_t>(y2 - y1)}};
  }

  const auto& pipeline = request.blendPolicy == GUITextureBlendPolicy::OPAQUE
                             ? pipelines.Opaque()
                         : request.blendPolicy == GUITextureBlendPolicy::HDR_SOURCE_OVER
                             ? pipelines.HdrAccumulator()
                             : pipelines.Accumulator();
  api.bindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Pipeline());
  const VkViewport viewport{0.0F, static_cast<float>(extent.height), static_cast<float>(extent.width),
                            -static_cast<float>(extent.height), 0.0F, 1.0F};
  api.setViewport(commandBuffer, 0, 1, &viewport);
  api.setScissor(commandBuffer, 0, 1, &scissor);
  const VkDeviceSize offsets[] = {0};
  const VkBuffer buffer = geometry->Buffer();
  api.bindVertexBuffers(commandBuffer, 0, 1, &buffer, offsets);
  api.bindIndexBuffer(commandBuffer, buffer, geometry->IndexOffset(), VK_INDEX_TYPE_UINT16);
  const VkDescriptorSet descriptor = lease.DescriptorSet();
  api.bindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Layout(), 0, 1,
                         &descriptor, 0, nullptr);
  const auto color = request.color;
  const VulkanGuiPushConstants push{{static_cast<float>((color >> 16) & 0xff) / 255.0F,
                                     static_cast<float>((color >> 8) & 0xff) / 255.0F,
                                     static_cast<float>(color & 0xff) / 255.0F,
                                     static_cast<float>((color >> 24) & 0xff) / 255.0F},
                                    {1.0F / extent.width, 1.0F / extent.height}, request.depth, 0.0F};
  api.pushConstants(commandBuffer, pipeline.Layout(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                    0, sizeof(push), &push);
  api.drawIndexed(commandBuffer, 6, 1, 0, 0, 0);
  return VulkanGuiDrawRecordStatus::SUCCESS;
}

VulkanGuiDrawRecordStatus RecordVulkanGuiDrawDescriptor(
    VkCommandBuffer commandBuffer, VkExtent2D extent, const VulkanGuiDrawRequest& request,
    VkDescriptorSet descriptorSet, bool validLease, const VulkanGuiPipelineSet& pipelines,
    VulkanGuiGeometryAllocation& geometry, const VulkanGuiOffscreenDrawNativeApi& api,
    VkDescriptorSet diffuseDescriptorSet) noexcept
{
  if (!geometry.IsValid() || geometry.arenaGeneration == 0 || !validLease ||
      descriptorSet == VK_NULL_HANDLE || !api.bindPipeline || !api.setViewport || !api.setScissor ||
      !api.bindVertexBuffers || !api.bindIndexBuffer || !api.bindDescriptorSets ||
      !api.pushConstants || !api.drawIndexed)
    return VulkanGuiDrawRecordStatus::INVALID_REQUEST;
  if (request.hasDiffuse != (diffuseDescriptorSet != VK_NULL_HANDLE) ||
      (request.hasDiffuse && !pipelines.SupportsDiffuse()))
    return VulkanGuiDrawRecordStatus::INVALID_REQUEST;
  if (request.hasClip && (request.clip.x2 <= request.clip.x1 || request.clip.y2 <= request.clip.y1))
    return VulkanGuiDrawRecordStatus::EMPTY_CLIP;
  const auto width = static_cast<int32_t>(extent.width);
  const auto height = static_cast<int32_t>(extent.height);
  VkRect2D scissor{{0, 0}, extent};
  if (request.hasClip)
  {
    const int32_t x1 = std::max(0, static_cast<int32_t>(request.clip.x1 + 0.5F));
    const int32_t y1 = std::max(0, static_cast<int32_t>(request.clip.y1 + 0.5F));
    const int32_t x2 = std::min(width, static_cast<int32_t>(request.clip.x2 + 0.5F));
    const int32_t y2 = std::min(height, static_cast<int32_t>(request.clip.y2 + 0.5F));
    if (x2 <= x1 || y2 <= y1)
      return VulkanGuiDrawRecordStatus::EMPTY_CLIP;
    scissor = {{x1, y1}, {static_cast<uint32_t>(x2 - x1), static_cast<uint32_t>(y2 - y1)}};
  }
  const bool hdr = request.blendPolicy == GUITextureBlendPolicy::HDR_SOURCE_OVER;
  const bool opaque = request.blendPolicy == GUITextureBlendPolicy::OPAQUE;
  const auto& pipeline =
      request.hasDiffuse
          ? (opaque ? pipelines.DiffuseOpaque()
                    : hdr ? pipelines.DiffuseHdrAccumulator() : pipelines.DiffuseAccumulator())
          : (opaque ? pipelines.Opaque() : hdr ? pipelines.HdrAccumulator() : pipelines.Accumulator());
  api.bindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Pipeline());
  const VkViewport viewport{0.0F, static_cast<float>(extent.height), static_cast<float>(extent.width),
                            -static_cast<float>(extent.height), 0.0F, 1.0F};
  api.setViewport(commandBuffer, 0, 1, &viewport);
  api.setScissor(commandBuffer, 0, 1, &scissor);
  const VkDeviceSize vertexOffset = geometry.vertexOffset;
  api.bindVertexBuffers(commandBuffer, 0, 1, &geometry.buffer, &vertexOffset);
  api.bindIndexBuffer(commandBuffer, geometry.buffer, geometry.indexOffset, VK_INDEX_TYPE_UINT16);
  const VkDescriptorSet descriptors[] = {descriptorSet, diffuseDescriptorSet};
  api.bindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Layout(), 0,
                         request.hasDiffuse ? 2 : 1, descriptors, 0, nullptr);
  const auto color = request.color;
  const VulkanGuiPushConstants push{{static_cast<float>((color >> 16) & 0xff) / 255.0F,
                                     static_cast<float>((color >> 8) & 0xff) / 255.0F,
                                     static_cast<float>(color & 0xff) / 255.0F,
                                     static_cast<float>((color >> 24) & 0xff) / 255.0F},
                                    {1.0F / extent.width, 1.0F / extent.height}, request.depth, 0.0F};
  api.pushConstants(commandBuffer, pipeline.Layout(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                    0, sizeof(push), &push);
  api.drawIndexed(commandBuffer, geometry.indexCount, 1, 0, 0, 0);
  return VulkanGuiDrawRecordStatus::SUCCESS;
}

VulkanGuiDrawRecordStatus RecordVulkanGuiDraw(
    VkCommandBuffer commandBuffer, VkExtent2D extent, const VulkanGuiDrawRequest& request,
    const VulkanGuiTextureBindingLease& lease, const VulkanGuiPipelineSet& pipelines,
    VulkanGuiGeometryAllocation& geometry, const VulkanGuiOffscreenDrawNativeApi& api) noexcept
{
  return RecordVulkanGuiDrawDescriptor(commandBuffer, extent, request, lease.DescriptorSet(),
                                       lease.IsValid(), pipelines, geometry, api);
}

VulkanGuiDrawRecordStatus RecordVulkanGuiDraw(
    VkCommandBuffer commandBuffer, VkExtent2D extent, const VulkanGuiDrawRequest& request,
    const VulkanGuiTexturePendingDependencyLease& lease,
    const VulkanGuiPipelineSet& pipelines, VulkanGuiGeometryAllocation& geometry,
    const VulkanGuiOffscreenDrawNativeApi& api) noexcept
{
  return RecordVulkanGuiDrawDescriptor(commandBuffer, extent, request, lease.DescriptorSet(),
                                       lease.IsValid(), pipelines, geometry, api);
}
} // namespace KODI::RENDERING::VULKAN
