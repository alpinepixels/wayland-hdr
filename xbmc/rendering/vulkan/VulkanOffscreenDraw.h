#pragma once

#include "VulkanGraphicsPipeline.h"
#include "VulkanOffscreenTarget.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanOffscreenDrawState
{
  READY,
  DRAW_PENDING,
  TARGET_UNAVAILABLE,
  CONTAINED,
};

enum class VulkanOffscreenDrawStatus
{
  SUCCESS,
  INVALID_DRAWER,
  TARGET_NOT_READY,
  INVALID_EXECUTION_DOMAIN,
  FORMAT_MISMATCH,
  COMMAND_BEGIN_FAILED,
  COMMAND_END_FAILED,
  SUBMISSION_FAILED,
};

enum class VulkanOffscreenDrawPollStatus
{
  PENDING,
  COMPLETE,
  INVALID_TRANSACTION,
  CONTAINED,
};

struct VulkanOffscreenDrawNativeApi
{
  PFN_vkCmdBeginRendering beginRendering{vkCmdBeginRendering};
  PFN_vkCmdEndRendering endRendering{vkCmdEndRendering};
  PFN_vkCmdBindPipeline bindPipeline{vkCmdBindPipeline};
  PFN_vkCmdSetViewport setViewport{vkCmdSetViewport};
  PFN_vkCmdSetScissor setScissor{vkCmdSetScissor};
  PFN_vkCmdDraw draw{vkCmdDraw};
};

struct VulkanOffscreenDrawTransaction
{
  uint64_t targetGeneration{};
  GraphicsExecutionContextIdentity executionContext;
  uint64_t sequence{};
  VulkanCommandRecording recording;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return targetGeneration != 0 && sequence != 0 && executionContext.IsValid() &&
           recording.IsValid();
  }
};

//! Semantic subtitle content rendered into a GUI target. Epoch zero is not a
//! valid playback owner; revision zero is a valid (initial empty) observation.
struct VulkanGuiSubtitleContentStamp
{
  uint64_t playbackEpoch{};
  uint64_t revision{};

  [[nodiscard]] bool IsValid() const noexcept { return playbackEpoch != 0; }
  friend bool operator==(const VulkanGuiSubtitleContentStamp&,
                         const VulkanGuiSubtitleContentStamp&) = default;
};

struct VulkanCompletedDrawTarget
{
  std::unique_ptr<VulkanOffscreenTarget> target;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};
  uint64_t drawSequence{};
  std::optional<VulkanGuiSubtitleContentStamp> subtitleContent{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return target != nullptr && executionContext.IsValid() && targetGeneration != 0 &&
           drawSequence != 0;
  }
};

class VulkanOffscreenDraw final
{
public:
  VulkanOffscreenDraw(std::unique_ptr<VulkanOffscreenTarget> target,
                     std::unique_ptr<VulkanGraphicsPipeline> pipeline,
                     VulkanCommandPool& commandPool,
                     VulkanCompletionAuthority& completion,
                     GraphicsExecutionContextIdentity executionContext,
                     VulkanOffscreenDrawNativeApi api = {});
  ~VulkanOffscreenDraw();

  VulkanOffscreenDraw(const VulkanOffscreenDraw&) = delete;
  VulkanOffscreenDraw& operator=(const VulkanOffscreenDraw&) = delete;
  VulkanOffscreenDraw(VulkanOffscreenDraw&&) = delete;
  VulkanOffscreenDraw& operator=(VulkanOffscreenDraw&&) = delete;

  [[nodiscard]] VulkanOffscreenDrawState State() const noexcept { return m_state; }
  [[nodiscard]] VulkanOffscreenDrawStatus Draw(
      VulkanOffscreenDrawTransaction& transaction) noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_commandOrigin = origin;
    if (m_target)
      m_target->SetCommandOrigin(origin);
  }
  [[nodiscard]] VulkanOffscreenDrawPollStatus Poll(
      const VulkanOffscreenDrawTransaction& transaction) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedDrawTarget> TakeCompletedTarget() noexcept;
  [[nodiscard]] bool InstallTarget(std::unique_ptr<VulkanOffscreenTarget>& target) noexcept;

private:
  void Contain() noexcept;

  std::unique_ptr<VulkanOffscreenTarget> m_target;
  std::unique_ptr<VulkanGraphicsPipeline> m_pipeline;
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanCommandOrigin m_commandOrigin;
  VulkanOffscreenDrawNativeApi m_api;
  VulkanOffscreenDrawState m_state{VulkanOffscreenDrawState::CONTAINED};
  uint64_t m_sequence{};
  VulkanOffscreenDrawTransaction m_pending;
};
} // namespace KODI::RENDERING::VULKAN
