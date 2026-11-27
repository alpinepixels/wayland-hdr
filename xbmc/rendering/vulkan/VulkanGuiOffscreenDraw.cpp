#include "VulkanGuiOffscreenDraw.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiOffscreenDraw::VulkanGuiOffscreenDraw(
    std::unique_ptr<VulkanOffscreenTarget> target, std::unique_ptr<VulkanGuiPipelineSet> pipelines,
    VkPhysicalDevice physicalDevice, VkDevice device,
    VulkanCommandPool& commandPool, VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity identity, VulkanGuiGeometryNativeApi geometryApi,
    VulkanGuiOffscreenDrawNativeApi api)
  : m_target(std::move(target)),
    m_pipelines(std::move(pipelines)),
    m_physicalDevice(physicalDevice),
    m_device(device),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_identity(identity),
    m_geometryApi(geometryApi),
    m_api(api)
{
  if (m_target && m_pipelines && m_pipelines->IsValid() &&
      m_physicalDevice != VK_NULL_HANDLE && m_device != VK_NULL_HANDLE && m_commandPool &&
      m_completion && m_target->State() == VulkanOffscreenTargetState::READY &&
      m_target->ExecutionContext() == m_identity && m_pipelines->ExecutionContext() == m_identity &&
      m_completion->ExecutionContext() == m_identity &&
      m_target->Image() &&
      (m_target->Image()->Layout() == VK_IMAGE_LAYOUT_UNDEFINED ||
       m_target->Image()->Layout() == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
       m_target->Image()->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
    m_state = VulkanGuiOffscreenDrawState::READY;
}

VulkanGuiOffscreenDraw::~VulkanGuiOffscreenDraw()
{
  if (m_state != VulkanGuiOffscreenDrawState::READY && m_state != VulkanGuiOffscreenDrawState::TARGET_UNAVAILABLE)
    Contain();
}

VulkanGuiOffscreenDrawStatus VulkanGuiOffscreenDraw::Draw(
    const VulkanGuiDrawRequest& request, VulkanGuiTextureBindingLease lease,
    VulkanGuiOffscreenDrawTransaction& transaction) noexcept
{
  transaction = {};
  if (!m_target || !m_pipelines || !m_commandPool || !m_completion || !m_target->Image() ||
      !lease.IsValid() || !request.batchVertices.empty())
    return VulkanGuiOffscreenDrawStatus::INVALID_DRAWER;
  if (m_state != VulkanGuiOffscreenDrawState::READY ||
      m_target->State() != VulkanOffscreenTargetState::READY ||
      (m_target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
       m_target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       m_target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
    return VulkanGuiOffscreenDrawStatus::TARGET_NOT_READY;
  if (m_target->ExecutionContext() != m_identity || lease.ExecutionContext() != m_identity)
    return VulkanGuiOffscreenDrawStatus::INVALID_EXECUTION_DOMAIN;
  if (request.hasClip && (request.clip.x2 <= request.clip.x1 || request.clip.y2 <= request.clip.y1))
    return VulkanGuiOffscreenDrawStatus::EMPTY_CLIP;
  if (!m_api.beginRendering || !m_api.endRendering || !m_api.bindPipeline || !m_api.setViewport ||
      !m_api.setScissor || !m_api.bindVertexBuffers || !m_api.bindIndexBuffer ||
      !m_api.bindDescriptorSets || !m_api.pushConstants || !m_api.drawIndexed)
    return VulkanGuiOffscreenDrawStatus::INVALID_DRAWER;

  VulkanGuiGeometryRequest geometryRequest{m_identity};
  for (size_t i = 0; i < request.vertices.size(); ++i)
    geometryRequest.vertices[i] = {request.vertices[i].x, request.vertices[i].y,
                                   request.vertices[i].u, request.vertices[i].v};
  auto geometry = std::unique_ptr<VulkanGuiGeometryBuffer>{};
  if (CreateVulkanGuiGeometryBuffer(m_physicalDevice, m_device, geometryRequest, m_geometryApi,
                                    geometry) != VulkanGuiGeometryStatus::SUCCESS)
    return VulkanGuiOffscreenDrawStatus::GEOMETRY_CREATION_FAILED;

  const auto extent = m_target->Image()->Extent();
  VkRect2D scissor{{0, 0}, extent};
  if (request.hasClip)
  {
    const int32_t x1 = std::max(0, static_cast<int32_t>(request.clip.x1 + 0.5F));
    const int32_t y1 = std::max(0, static_cast<int32_t>(request.clip.y1 + 0.5F));
    const int32_t x2 = std::min(static_cast<int32_t>(extent.width), static_cast<int32_t>(request.clip.x2 + 0.5F));
    const int32_t y2 = std::min(static_cast<int32_t>(extent.height), static_cast<int32_t>(request.clip.y2 + 0.5F));
    if (x2 <= x1 || y2 <= y1)
      return VulkanGuiOffscreenDrawStatus::EMPTY_CLIP;
    scissor = {{x1, y1}, {static_cast<uint32_t>(x2 - x1), static_cast<uint32_t>(y2 - y1)}};
  }

  VulkanCommandRecording recording;
  if (m_commandPool->Begin(recording, m_identity, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::GUI_OFFSCREEN_DRAW) !=
      VulkanCommandBeginStatus::SUCCESS)
    return VulkanGuiOffscreenDrawStatus::COMMAND_BEGIN_FAILED;
  const auto initialLayout = m_target->Image()->Layout();
  if (initialLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
      !m_target->RecordLayoutBarrier(recording.commandBuffer, initialLayout,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    Contain();
    return VulkanGuiOffscreenDrawStatus::LAYOUT_TRANSITION_FAILED;
  }
  VkRenderingAttachmentInfo attachment{};
  attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  attachment.imageView = m_target->Image()->View();
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attachment.clearValue.color = {{0.02F, 0.02F, 0.02F, 1.0F}};
  VkRenderingInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  rendering.renderArea.extent = extent;
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  m_api.beginRendering(recording.commandBuffer, &rendering);
  const auto& pipeline = request.blendPolicy == GUITextureBlendPolicy::OPAQUE
                             ? m_pipelines->Opaque()
                         : request.blendPolicy == GUITextureBlendPolicy::HDR_SOURCE_OVER
                             ? m_pipelines->HdrAccumulator()
                             : m_pipelines->Accumulator();
  m_api.bindPipeline(recording.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Pipeline());
  VkViewport viewport{0.0F, static_cast<float>(extent.height), static_cast<float>(extent.width),
                      -static_cast<float>(extent.height), 0.0F, 1.0F};
  m_api.setViewport(recording.commandBuffer, 0, 1, &viewport);
  m_api.setScissor(recording.commandBuffer, 0, 1, &scissor);
  const VkDeviceSize offsets[] = {0};
  const VkBuffer geometryBuffer = geometry->Buffer();
  m_api.bindVertexBuffers(recording.commandBuffer, 0, 1, &geometryBuffer, offsets);
  m_api.bindIndexBuffer(recording.commandBuffer, geometry->Buffer(), geometry->IndexOffset(), VK_INDEX_TYPE_UINT16);
  const VkDescriptorSet descriptorSet = lease.DescriptorSet();
  m_api.bindDescriptorSets(recording.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Layout(), 0, 1,
                           &descriptorSet, 0, nullptr);
  const auto color = request.color;
  VulkanGuiPushConstants push{{static_cast<float>((color >> 16) & 0xff) / 255.0F,
                               static_cast<float>((color >> 8) & 0xff) / 255.0F,
                               static_cast<float>(color & 0xff) / 255.0F,
                               static_cast<float>((color >> 24) & 0xff) / 255.0F},
                              {1.0F / extent.width, 1.0F / extent.height}, request.depth, 0.0F};
  m_api.pushConstants(recording.commandBuffer, pipeline.Layout(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(push), &push);
  m_api.drawIndexed(recording.commandBuffer, 6, 1, 0, 0, 0);
  m_api.endRendering(recording.commandBuffer);
  if (!m_target->RecordLayoutBarrier(recording.commandBuffer,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
  {
    Contain();
    return VulkanGuiOffscreenDrawStatus::LAYOUT_TRANSITION_FAILED;
  }
  if (m_commandPool->End(recording, m_identity) != VulkanCommandEndStatus::SUCCESS)
    return VulkanGuiOffscreenDrawStatus::COMMAND_END_FAILED;
  if (m_commandPool->Submit(recording, m_identity, *m_completion) != VulkanCommandSubmitStatus::SUCCESS)
  {
    m_pendingGeometry = std::move(geometry);
    m_pending.binding = std::move(lease);
    Contain();
    return VulkanGuiOffscreenDrawStatus::SUBMISSION_FAILED;
  }
  ++m_sequence;
  m_pending = {{{m_target->ImageGeneration(), m_identity, m_sequence, recording},
                m_target->ImageGeneration(), initialLayout},
               std::move(lease)};
  m_pendingGeometry = std::move(geometry);
  transaction = m_pending.transaction;
  m_state = VulkanGuiOffscreenDrawState::DRAW_PENDING;
  return VulkanGuiOffscreenDrawStatus::SUCCESS;
}

VulkanGuiOffscreenPollStatus VulkanGuiOffscreenDraw::Poll(
    const VulkanGuiOffscreenDrawTransaction& transaction) noexcept
{
  if (m_state != VulkanGuiOffscreenDrawState::DRAW_PENDING ||
      transaction.targetGeneration != m_pending.transaction.targetGeneration ||
      transaction.base.sequence != m_pending.transaction.base.sequence ||
      transaction.base.recording.commandBuffer != m_pending.transaction.base.recording.commandBuffer)
    return VulkanGuiOffscreenPollStatus::INVALID_TRANSACTION;
  const auto status = m_commandPool->Poll(m_pending.transaction.base.recording, m_identity);
  if (status == VulkanCommandPollStatus::PENDING)
    return VulkanGuiOffscreenPollStatus::PENDING;
  if (status == VulkanCommandPollStatus::COMPLETE)
  {
    if (!m_target || !m_target->CommitRecordedLayout(m_pending.transaction.initialLayout,
                                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
    {
      Contain();
      return VulkanGuiOffscreenPollStatus::CONTAINED;
    }
    m_pending = {};
    m_pendingGeometry.reset();
    m_state = VulkanGuiOffscreenDrawState::READY;
    return VulkanGuiOffscreenPollStatus::COMPLETE;
  }
  Contain();
  return VulkanGuiOffscreenPollStatus::CONTAINED;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiOffscreenDraw::TakeCompletedTarget() noexcept
{
  if (m_state != VulkanGuiOffscreenDrawState::READY || !m_target || !m_target->Image() ||
      m_target->State() != VulkanOffscreenTargetState::READY ||
      m_target->ExecutionContext() != m_identity ||
      m_target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    return std::nullopt;
  const auto generation = m_target->ImageGeneration();
  VulkanCompletedDrawTarget result{std::move(m_target), m_identity, generation, m_sequence};
  m_state = VulkanGuiOffscreenDrawState::TARGET_UNAVAILABLE;
  return result;
}

bool VulkanGuiOffscreenDraw::InstallTarget(std::unique_ptr<VulkanOffscreenTarget>& target) noexcept
{
  if (m_state != VulkanGuiOffscreenDrawState::TARGET_UNAVAILABLE || !target || !target->Image() ||
      target->State() != VulkanOffscreenTargetState::READY || target->ExecutionContext() != m_identity ||
      (target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
       target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      target->Image()->Format() != m_pipelines->Opaque().ColorFormat())
    return false;
  m_target = std::move(target);
  m_state = VulkanGuiOffscreenDrawState::READY;
  return true;
}

void VulkanGuiOffscreenDraw::Contain() noexcept
{
  if (m_target && m_target->m_image)
    m_target->m_image->AbandonForDeviceTeardown();
  if (m_pipelines)
    m_pipelines->AbandonForDeviceTeardown();
  if (m_pendingGeometry)
    m_pendingGeometry->AbandonForDeviceTeardown();
  m_state = VulkanGuiOffscreenDrawState::CONTAINED;
}
} // namespace KODI::RENDERING::VULKAN
