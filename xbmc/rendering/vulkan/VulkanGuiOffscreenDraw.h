#pragma once

#include "VulkanGuiGeometryBuffer.h"
#include "VulkanGuiPipelineSet.h"
#include "VulkanGuiTextureBindingLease.h"
#include "VulkanOffscreenDraw.h"
#include "cores/VideoPlayer/GuiCompositionColorDomain.h"

#include "threads/CriticalSection.h"
#include "guilib/GUITexture.h"

#include <array>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiDrawVertex
{
  float x{};
  float y{};
  float u{};
  float v{};
  float diffuseU{};
  float diffuseV{};
};

struct VulkanGuiDrawRequest
{
  std::array<VulkanGuiDrawVertex, 4> vertices{};
  KODI::UTILS::COLOR::Color color{0xffffffff};
  KODI::VIDEO::GuiSourceColorDomain sourceColorDomain{
      KODI::VIDEO::GuiSourceColorDomain::Unknown()};
  float depth{};
  bool hasClip{false};
  CRect clip;
  GUITextureBlendPolicy blendPolicy{GUITextureBlendPolicy::OPAQUE};
  //! The draw samples a second (diffuse/mask) texture at diffuseU/diffuseV and
  //! must be recorded with a diffuse descriptor set on the diffuse pipelines.
  bool hasDiffuse{false};
  //! Optional arena-only batch, borrowed until RecordDraw returns.
  std::span<const VulkanGuiVertex> batchVertices{};
};

enum class VulkanGuiOffscreenDrawState
{
  READY,
  DRAW_PENDING,
  TARGET_UNAVAILABLE,
  CONTAINED,
};

enum class VulkanGuiOffscreenDrawStatus
{
  SUCCESS,
  INVALID_DRAWER,
  INVALID_EXECUTION_DOMAIN,
  TARGET_NOT_READY,
  INVALID_BINDING,
  UNSUPPORTED_BLEND_POLICY,
  EMPTY_CLIP,
  GEOMETRY_CREATION_FAILED,
  COMMAND_BEGIN_FAILED,
  COMMAND_END_FAILED,
  SUBMISSION_FAILED,
  LAYOUT_TRANSITION_FAILED,
};

enum class VulkanGuiOffscreenPollStatus { PENDING, COMPLETE, INVALID_TRANSACTION, CONTAINED };

struct VulkanGuiOffscreenDrawNativeApi
{
  PFN_vkCmdBeginRendering beginRendering{vkCmdBeginRendering};
  PFN_vkCmdEndRendering endRendering{vkCmdEndRendering};
  PFN_vkCmdBindPipeline bindPipeline{vkCmdBindPipeline};
  PFN_vkCmdSetViewport setViewport{vkCmdSetViewport};
  PFN_vkCmdSetScissor setScissor{vkCmdSetScissor};
  PFN_vkCmdBindVertexBuffers bindVertexBuffers{vkCmdBindVertexBuffers};
  PFN_vkCmdBindIndexBuffer bindIndexBuffer{vkCmdBindIndexBuffer};
  PFN_vkCmdBindDescriptorSets bindDescriptorSets{vkCmdBindDescriptorSets};
  PFN_vkCmdPushConstants pushConstants{vkCmdPushConstants};
  PFN_vkCmdDrawIndexed drawIndexed{vkCmdDrawIndexed};
  PFN_vkCmdClearAttachments clearAttachments{vkCmdClearAttachments};
};

struct VulkanGuiPushConstants
{
  float color[4]{};
  float invExtent[2]{};
  float depth{};
  float padding{};
};

struct VulkanGuiOffscreenDrawTransaction
{
  VulkanOffscreenDrawTransaction base;
  uint64_t targetGeneration{};
  VkImageLayout initialLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  [[nodiscard]] bool IsValid() const noexcept
  {
    return base.IsValid() && targetGeneration == base.targetGeneration;
  }
};

class VulkanGuiOffscreenDraw final
{
public:
  VulkanGuiOffscreenDraw(std::unique_ptr<VulkanOffscreenTarget> target,
                         std::unique_ptr<VulkanGuiPipelineSet> pipelines,
                         VkPhysicalDevice physicalDevice, VkDevice device,
                         VulkanCommandPool& commandPool, VulkanCompletionAuthority& completion,
                         GraphicsExecutionContextIdentity identity,
                         VulkanGuiGeometryNativeApi geometryApi = {},
                         VulkanGuiOffscreenDrawNativeApi api = {});
  ~VulkanGuiOffscreenDraw();

  VulkanGuiOffscreenDraw(const VulkanGuiOffscreenDraw&) = delete;
  VulkanGuiOffscreenDraw& operator=(const VulkanGuiOffscreenDraw&) = delete;
  VulkanGuiOffscreenDraw(VulkanGuiOffscreenDraw&&) = delete;
  VulkanGuiOffscreenDraw& operator=(VulkanGuiOffscreenDraw&&) = delete;

  [[nodiscard]] VulkanGuiOffscreenDrawState State() const noexcept { return m_state; }
  [[nodiscard]] VulkanGuiOffscreenDrawStatus Draw(
      const VulkanGuiDrawRequest&, VulkanGuiTextureBindingLease,
      VulkanGuiOffscreenDrawTransaction&) noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanGuiOffscreenPollStatus Poll(
      const VulkanGuiOffscreenDrawTransaction&) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedDrawTarget> TakeCompletedTarget() noexcept;
  [[nodiscard]] bool InstallTarget(std::unique_ptr<VulkanOffscreenTarget>&) noexcept;

private:
  void Contain() noexcept;
  std::unique_ptr<VulkanOffscreenTarget> m_target;
  std::unique_ptr<VulkanGuiPipelineSet> m_pipelines;
  VkPhysicalDevice m_physicalDevice{};
  VkDevice m_device{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanCommandOrigin m_commandOrigin;
  VulkanGuiGeometryNativeApi m_geometryApi;
  VulkanGuiOffscreenDrawNativeApi m_api;
  VulkanGuiOffscreenDrawState m_state{VulkanGuiOffscreenDrawState::CONTAINED};
  uint64_t m_sequence{};
  struct PendingTransaction
  {
    VulkanGuiOffscreenDrawTransaction transaction;
    VulkanGuiTextureBindingLease binding;
  } m_pending;
  std::unique_ptr<VulkanGuiGeometryBuffer> m_pendingGeometry;
};
} // namespace KODI::RENDERING::VULKAN
