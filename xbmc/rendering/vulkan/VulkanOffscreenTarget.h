#pragma once

#include "VulkanCommandPool.h"
#include "VulkanOwnedImage.h"

#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
class VulkanLibplaceboBackend;
class VulkanLibplaceboGuiImage;
class VulkanOffscreenTargetRetirement;
class VulkanGuiFrameRetirement;
class VulkanLibplaceboBackendTestAccess;

enum class VulkanOffscreenTargetState
{
  READY,
  TRANSITION_PENDING,
  CONTAINED,
};

enum class VulkanOffscreenTransitionStatus
{
  SUCCESS,
  INVALID_TARGET,
  INVALID_EXECUTION_DOMAIN,
  TRANSITION_NOT_SUPPORTED,
  COMMAND_BEGIN_FAILED,
  BARRIER_RECORDING_FAILED,
  COMMAND_END_FAILED,
  SUBMISSION_FAILED,
};

enum class VulkanOffscreenPollStatus
{
  PENDING,
  COMPLETE,
  INVALID_TRANSACTION,
  WRONG_EXECUTION_DOMAIN,
  CONTAINED,
};

enum class VulkanOffscreenWaitStatus
{
  PENDING,
  COMPLETE,
  INVALID_TRANSACTION,
  WRONG_EXECUTION_DOMAIN,
  DEVICE_LOST,
  WAIT_FAILED,
  CONTAINED,
};

struct VulkanOffscreenNativeApi
{
  PFN_vkCmdPipelineBarrier cmdPipelineBarrier{vkCmdPipelineBarrier};
};

struct VulkanOffscreenTransaction
{
  uint64_t targetGeneration{};
  uint64_t sequence{};
  VkImageLayout oldLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageLayout newLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanCommandRecording recording;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return targetGeneration != 0 && sequence != 0 && recording.IsValid();
  }
};

class VulkanOffscreenTarget
{
public:
  VulkanOffscreenTarget() = delete;
  VulkanOffscreenTarget(std::unique_ptr<VulkanOwnedImage> image,
                        VulkanCommandPool& commandPool,
                        VulkanCompletionAuthority& completion,
                        GraphicsExecutionContextIdentity executionContext,
                        VulkanOffscreenNativeApi api = {});
  ~VulkanOffscreenTarget();

  VulkanOffscreenTarget(const VulkanOffscreenTarget&) = delete;
  VulkanOffscreenTarget& operator=(const VulkanOffscreenTarget&) = delete;
  VulkanOffscreenTarget(VulkanOffscreenTarget&& other) noexcept;
  VulkanOffscreenTarget& operator=(VulkanOffscreenTarget&& other) noexcept;

  [[nodiscard]] VulkanOffscreenTargetState State() const noexcept { return m_state; }
  [[nodiscard]] VulkanOwnedImage* Image() noexcept { return m_image; }
  [[nodiscard]] const VulkanOwnedImage* Image() const noexcept { return m_image; }
  [[nodiscard]] uint64_t ImageGeneration() const noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] const VulkanCommandOrigin& CommandOrigin() const noexcept
  {
    return m_commandOrigin;
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }

  [[nodiscard]] VulkanOffscreenTransitionStatus BeginTransition(
      VkImageLayout newLayout, VulkanOffscreenTransaction& transaction) noexcept;
  [[nodiscard]] VulkanOffscreenPollStatus Poll(
      const VulkanOffscreenTransaction& transaction) noexcept;
  [[nodiscard]] VulkanOffscreenWaitStatus Wait(
      const VulkanOffscreenTransaction& transaction,
      uint64_t timeoutNanoseconds) noexcept;
  void AbandonForDeviceTeardown() noexcept;

private:
  friend class VulkanCompositionTargetPool;
  friend class VulkanOutputTargetPool;
  friend class VulkanGuiTargetPool;
  friend class VulkanOffscreenDraw;
  friend class VulkanGuiOffscreenDraw;
  friend class VulkanGuiFrameExecutor;
  friend class VulkanGuiPixelProbe;
  friend class VulkanOffscreenTargetRetirement;
  friend class VulkanGuiFrameRetirement;
  friend class VulkanLibplaceboBackendTestAccess;
  [[nodiscard]] bool PrepareForPermanentRetirement(
      const VulkanCompletionToken* completed = nullptr,
      bool waitForFinalShutdown = false) noexcept;
  [[nodiscard]] bool RecordLayoutBarrier(VkCommandBuffer commandBuffer,
                                          VkImageLayout oldLayout,
                                          VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool RecordQueuedLayoutBarrier(VkCommandBuffer commandBuffer,
                                                VkImageLayout oldLayout,
                                                VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitRecordedLayout(VkImageLayout expectedOld,
                                           VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool IsSupportedTransition(VkImageLayout oldLayout,
                                            VkImageLayout newLayout) const noexcept;
  [[nodiscard]] bool ValidatePendingTransaction(
      const VulkanOffscreenTransaction& transaction,
      VulkanOffscreenPollStatus& failureStatus) const noexcept;
  [[nodiscard]] VulkanOffscreenPollStatus ApplyCompletion(
      VulkanCommandPollStatus status) noexcept;
  void Contain() noexcept;

  //! Only the GUI pool may register an already completed, native-held image.
  [[nodiscard]] bool RegisterLibplaceboOutputImage(VulkanLibplaceboBackend& backend) noexcept;
  [[nodiscard]] bool RegisterLibplaceboGuiImage(VulkanLibplaceboBackend& backend,
                                                bool allowNewRegistration) noexcept;

  // Exactly one of these owns the allocation. The stable non-owning image
  // pointer follows that owner across promotion and target moves. The native
  // rendering path retains its direct image access; no second image is made.
  std::unique_ptr<VulkanOwnedImage> m_nativeImage;
  std::shared_ptr<VulkanLibplaceboGuiImage> m_guiImage;
  VulkanOwnedImage* m_image{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanCommandOrigin m_commandOrigin;
  VulkanOffscreenNativeApi m_api;
  VulkanOffscreenTargetState m_state{VulkanOffscreenTargetState::CONTAINED};
  uint64_t m_sequence{};
  VulkanOffscreenTransaction m_pending;
};

} // namespace KODI::RENDERING::VULKAN
