#include "rendering/vulkan/VulkanImageLayout.h"
#include "rendering/vulkan/VulkanOffscreenTarget.h"

#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);
const VkDevice Device = reinterpret_cast<VkDevice>(0x21);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x31);
const VkCommandPool Pool = reinterpret_cast<VkCommandPool>(0x41);
const VkCommandBuffer Buffer = reinterpret_cast<VkCommandBuffer>(0x51);
const VkSemaphore Semaphore = reinterpret_cast<VkSemaphore>(0x61);
const VkImage Image = reinterpret_cast<VkImage>(0x71);
const VkDeviceMemory Memory = reinterpret_cast<VkDeviceMemory>(0x81);
const VkImageView View = reinterpret_cast<VkImageView>(0x91);

GraphicsExecutionContextIdentity Identity()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, 19};
}

TEST(VulkanImageLayoutTest, SupportsShaderReadTransferReadbackRoundTrip)
{
  VulkanImageLayoutBarrierIntent intent{};
  ASSERT_TRUE(GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, intent));
  EXPECT_EQ(intent.srcStage, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  EXPECT_EQ(intent.srcAccess, VK_ACCESS_SHADER_READ_BIT);
  EXPECT_EQ(intent.dstStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
  EXPECT_EQ(intent.dstAccess, VK_ACCESS_TRANSFER_READ_BIT);

  ASSERT_TRUE(GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, intent));
  EXPECT_EQ(intent.srcStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
  EXPECT_EQ(intent.srcAccess, VK_ACCESS_TRANSFER_READ_BIT);
  EXPECT_EQ(intent.dstStage, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  EXPECT_EQ(intent.dstAccess, VK_ACCESS_SHADER_READ_BIT);
}

TEST(VulkanImageLayoutTest, SupportsTransferClearToColorAttachmentUse)
{
  VulkanImageLayoutBarrierIntent intent{};
  ASSERT_TRUE(GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, intent));
  EXPECT_EQ(intent.srcStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
  EXPECT_EQ(intent.srcAccess, VK_ACCESS_TRANSFER_WRITE_BIT);
  EXPECT_EQ(intent.dstStage, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  EXPECT_EQ(intent.dstAccess,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
}

TEST(VulkanImageLayoutTest, AcquiredImageCopyBarrierChainsTransferSemaphoreWait)
{
  for (const auto oldLayout : {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR})
  {
    VulkanImageLayoutBarrierIntent intent{};
    ASSERT_TRUE(GetVulkanAcquiredImageCopyBarrierIntent(oldLayout, intent));
    EXPECT_EQ(intent.srcStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
    EXPECT_EQ(intent.srcStage, VULKAN_WSI_COPY_ACQUIRE_WAIT_STAGE);
    EXPECT_EQ(intent.srcAccess, 0U);
    EXPECT_EQ(intent.dstStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
    EXPECT_EQ(intent.dstAccess, VK_ACCESS_TRANSFER_WRITE_BIT);
  }
  VulkanImageLayoutBarrierIntent invalid{};
  EXPECT_FALSE(GetVulkanAcquiredImageCopyBarrierIntent(
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, invalid));
}

struct State
{
  VkImageMemoryBarrier barrier{};
  VkPipelineStageFlags srcStage{};
  VkPipelineStageFlags dstStage{};
  VkImageFormatProperties formatProperties{{640, 360, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  VkMemoryRequirements requirements{4096, 256, 1};
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  VkResult commandSubmitResult{VK_SUCCESS};
  VkResult markerSubmitResult{VK_SUCCESS};
  VkResult counterResult{VK_SUCCESS};
  VkResult waitResult{VK_SUCCESS};
  VkResult beginResult{VK_SUCCESS};
  VkResult endResult{VK_SUCCESS};
  uint64_t counter{};
  VkSemaphore waitedSemaphore{};
  uint64_t waitedValue{};
  uint64_t waitTimeout{};
  int barrierCalls{};
  int commandSubmitCalls{};
  int markerSubmitCalls{};
  int imageDestroyCalls{};
  int memoryFreeCalls{};
  int viewDestroyCalls{};
};

State* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL GetFormatProperties(VkPhysicalDevice,
                                                   VkFormat,
                                                   VkImageType,
                                                   VkImageTiling,
                                                   VkImageUsageFlags,
                                                   VkImageCreateFlags,
                                                   VkImageFormatProperties* p)
{
  *p = g_state->formatProperties;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL GetMemoryProperties(VkPhysicalDevice,
                                               VkPhysicalDeviceMemoryProperties* p)
{
  *p = g_state->memoryProperties;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice,
                                           const VkImageCreateInfo*,
                                           const VkAllocationCallbacks*,
                                           VkImage* image)
{
  *image = Image;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage, const VkAllocationCallbacks*)
{
  ++g_state->imageDestroyCalls;
}
VKAPI_ATTR void VKAPI_CALL GetRequirements(VkDevice, VkImage, VkMemoryRequirements* p)
{
  *p = g_state->requirements;
}
VKAPI_ATTR VkResult VKAPI_CALL AllocateMemory(VkDevice,
                                              const VkMemoryAllocateInfo*,
                                              const VkAllocationCallbacks*,
                                              VkDeviceMemory* memory)
{
  *memory = Memory;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL FreeMemory(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*)
{
  ++g_state->memoryFreeCalls;
}
VKAPI_ATTR VkResult VKAPI_CALL BindMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice,
                                          const VkImageViewCreateInfo*,
                                          const VkAllocationCallbacks*,
                                          VkImageView* view)
{
  *view = View;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*)
{
  ++g_state->viewDestroyCalls;
}

VulkanOwnedImageNativeApi ImageApi()
{
  return {GetFormatProperties, GetMemoryProperties, CreateImage, DestroyImage, GetRequirements,
          AllocateMemory,      FreeMemory,          BindMemory,  CreateView,   DestroyView};
}

VKAPI_ATTR VkResult VKAPI_CALL CreatePool(VkDevice,
                                          const VkCommandPoolCreateInfo*,
                                          const VkAllocationCallbacks*,
                                          VkCommandPool* pool)
{
  *pool = Pool;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*)
{
}
VKAPI_ATTR VkResult VKAPI_CALL AllocateBuffers(VkDevice,
                                               const VkCommandBufferAllocateInfo*,
                                               VkCommandBuffer* buffers)
{
  *buffers = Buffer;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL ResetBuffer(VkCommandBuffer, VkCommandBufferResetFlags)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL BeginBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*)
{
  return g_state->beginResult;
}
VKAPI_ATTR VkResult VKAPI_CALL EndBuffer(VkCommandBuffer)
{
  return g_state->endResult;
}
VKAPI_ATTR VkResult VKAPI_CALL CommandSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence)
{
  ++g_state->commandSubmitCalls;
  return g_state->commandSubmitResult;
}

VulkanCommandNativeApi CommandApi()
{
  return {CreatePool,  DestroyPool, AllocateBuffers, ResetBuffer,
          BeginBuffer, EndBuffer,   CommandSubmit};
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice,
                                               const VkSemaphoreCreateInfo* info,
                                               const VkAllocationCallbacks*,
                                               VkSemaphore* semaphore)
{
  auto* timeline = static_cast<const VkSemaphoreTypeCreateInfo*>(info->pNext);
  EXPECT_EQ(timeline->semaphoreType, VK_SEMAPHORE_TYPE_TIMELINE);
  *semaphore = Semaphore;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*)
{
}
VKAPI_ATTR VkResult VKAPI_CALL MarkerSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence)
{
  ++g_state->markerSubmitCalls;
  return g_state->markerSubmitResult;
}
VKAPI_ATTR VkResult VKAPI_CALL GetCounter(VkDevice, VkSemaphore, uint64_t* value)
{
  *value = g_state->counter;
  return g_state->counterResult;
}

VKAPI_ATTR VkResult VKAPI_CALL WaitSemaphores(VkDevice,
                                              const VkSemaphoreWaitInfo* info,
                                              uint64_t timeout)
{
  g_state->waitedSemaphore = info->semaphoreCount == 1 ? info->pSemaphores[0] : VK_NULL_HANDLE;
  g_state->waitedValue = info->semaphoreCount == 1 ? info->pValues[0] : 0;
  g_state->waitTimeout = timeout;
  return g_state->waitResult;
}

VulkanCompletionApi CompletionApi()
{
  return {CreateSemaphore, DestroySemaphore, MarkerSubmit, GetCounter, WaitSemaphores};
}

VKAPI_ATTR void VKAPI_CALL FakeBarrier(VkCommandBuffer,
                                       VkPipelineStageFlags src,
                                       VkPipelineStageFlags dst,
                                       VkDependencyFlags,
                                       uint32_t,
                                       const VkMemoryBarrier*,
                                       uint32_t,
                                       const VkBufferMemoryBarrier*,
                                       uint32_t count,
                                       const VkImageMemoryBarrier* barrier)
{
  ++g_state->barrierCalls;
  g_state->srcStage = src;
  g_state->dstStage = dst;
  if (count == 1)
    g_state->barrier = *barrier;
}

VulkanOffscreenNativeApi BarrierApi()
{
  return {FakeBarrier};
}

std::unique_ptr<VulkanOwnedImage> MakeImage()
{
  VulkanOwnedImageRequest request{Identity(),
                                  VK_FORMAT_R8G8B8A8_UNORM,
                                  {640, 360},
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
  auto result = CreateVulkanOwnedImage(ImageApi(), Physical, Device, request);
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::SUCCESS);
  return std::move(result.image);
}

class VulkanOffscreenTargetTest : public testing::Test
{
protected:
  State state;
  std::unique_ptr<VulkanQueueAuthority> queue;
  std::unique_ptr<VulkanCommandPool> pool;
  std::unique_ptr<VulkanCompletionAuthority> completion;

  void SetUp() override
  {
    g_state = &state;
    state.memoryProperties.memoryTypeCount = 1;
    state.memoryProperties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    queue = std::make_unique<VulkanQueueAuthority>(
        Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{3, 0}, Queue}}});
    pool = std::make_unique<VulkanCommandPool>(Device, *queue, Identity(),
                                               VulkanQueueCoordinate{3, 0}, 1, CommandApi());
    ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    completion = std::make_unique<VulkanCompletionAuthority>(
        Device, *queue, Identity(), VulkanQueueCoordinate{3, 0}, UINT64_MAX, CompletionApi());
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  }
  void TearDown() override { g_state = nullptr; }
};
} // namespace

TEST_F(VulkanOffscreenTargetTest, OwnsImageAndStartsReady)
{
  auto target = std::make_unique<VulkanOffscreenTarget>(MakeImage(), *pool, *completion, Identity(),
                                                        VulkanOffscreenNativeApi{});
  ASSERT_EQ(target->State(), VulkanOffscreenTargetState::READY);
  ASSERT_NE(target->Image(), nullptr);
  EXPECT_EQ(target->ImageGeneration(), target->Image()->Generation());
  EXPECT_EQ(target->Image()->Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
}

TEST_F(VulkanOffscreenTargetTest, RecordsExactUndefinedToColorBarrier)
{
  VulkanOffscreenNativeApi api;
  api.cmdPipelineBarrier = [](VkCommandBuffer, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                              VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
                              const VkBufferMemoryBarrier*, uint32_t count,
                              const VkImageMemoryBarrier* barrier)
  {
    ++g_state->barrierCalls;
    g_state->srcStage = src;
    g_state->dstStage = dst;
    ASSERT_EQ(count, 1U);
    g_state->barrier = *barrier;
  };
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), api);
  VulkanOffscreenTransaction transaction;
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  EXPECT_EQ(g_state->barrierCalls, 1);
  EXPECT_EQ(g_state->barrier.image, Image);
  EXPECT_EQ(g_state->barrier.oldLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(g_state->barrier.newLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(g_state->barrier.srcQueueFamilyIndex, VK_QUEUE_FAMILY_IGNORED);
  EXPECT_EQ(g_state->barrier.dstQueueFamilyIndex, VK_QUEUE_FAMILY_IGNORED);
  EXPECT_EQ(g_state->barrier.subresourceRange.aspectMask, VK_IMAGE_ASPECT_COLOR_BIT);
  EXPECT_EQ(g_state->barrier.subresourceRange.levelCount, 1U);
  EXPECT_EQ(g_state->barrier.subresourceRange.layerCount, 1U);
  EXPECT_EQ(g_state->srcStage, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
  EXPECT_EQ(g_state->dstStage, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  EXPECT_EQ(g_state->barrier.srcAccessMask, 0U);
  EXPECT_EQ(g_state->barrier.dstAccessMask,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
}

TEST_F(VulkanOffscreenTargetTest, SubmitMakesPendingWithoutCommitting)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::TRANSITION_PENDING);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(g_state->commandSubmitCalls, 1);
  EXPECT_EQ(g_state->markerSubmitCalls, 0);
}

TEST_F(VulkanOffscreenTargetTest, PendingPollDoesNotCommit)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  EXPECT_EQ(target.Poll(transaction), VulkanOffscreenPollStatus::PENDING);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
}

TEST_F(VulkanOffscreenTargetTest, WaitCompleteCommitsTheExactTargetLayout)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  state.waitResult = VK_SUCCESS;

  EXPECT_EQ(target.Wait(transaction, 123), VulkanOffscreenWaitStatus::COMPLETE);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::READY);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(pool->State(transaction.recording.slot), VulkanCommandSlotState::FREE);
  EXPECT_EQ(state.waitedSemaphore, Semaphore);
  EXPECT_EQ(state.waitedValue, 1U);
  EXPECT_EQ(state.waitTimeout, 123U);
  EXPECT_EQ(target.Wait(transaction, 123), VulkanOffscreenWaitStatus::INVALID_TRANSACTION);
}

TEST_F(VulkanOffscreenTargetTest, WaitTimeoutPreservesPendingTransitionAndOldLayout)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  state.waitResult = VK_TIMEOUT;

  EXPECT_EQ(target.Wait(transaction, 456), VulkanOffscreenWaitStatus::PENDING);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::TRANSITION_PENDING);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(pool->State(transaction.recording.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  EXPECT_EQ(state.waitedSemaphore, Semaphore);
  EXPECT_EQ(state.waitedValue, 1U);
  EXPECT_EQ(state.waitTimeout, 456U);
}

TEST_F(VulkanOffscreenTargetTest, WaitRejectsStaleTransactionWithoutWaiting)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  auto stale = transaction;
  ++stale.sequence;

  EXPECT_EQ(target.Wait(stale, 1), VulkanOffscreenWaitStatus::INVALID_TRANSACTION);
  EXPECT_EQ(state.waitedValue, 0U);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::TRANSITION_PENDING);
}

TEST_F(VulkanOffscreenTargetTest, WaitDeviceLostIsDistinctAndContainsTarget)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  state.waitResult = VK_ERROR_DEVICE_LOST;

  EXPECT_EQ(target.Wait(transaction, 1), VulkanOffscreenWaitStatus::DEVICE_LOST);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::CONTAINED);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_FALSE(target.Image()->IsValid());
}

TEST_F(VulkanOffscreenTargetTest, CompleteCommitsAndAllowsNextSupportedTransition)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction first;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, first),
            VulkanOffscreenTransitionStatus::SUCCESS);
  state.counter = 1;
  EXPECT_EQ(target.Poll(first), VulkanOffscreenPollStatus::COMPLETE);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::READY);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VulkanOffscreenTransaction second;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, second),
            VulkanOffscreenTransitionStatus::SUCCESS);
  state.counter = 2;
  EXPECT_EQ(target.Poll(second), VulkanOffscreenPollStatus::COMPLETE);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
}

TEST_F(VulkanOffscreenTargetTest, TransferRoundTripIsSupported)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction t;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, t),
            VulkanOffscreenTransitionStatus::SUCCESS);
  state.counter = 1;
  ASSERT_EQ(target.Poll(t), VulkanOffscreenPollStatus::COMPLETE);
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t),
            VulkanOffscreenTransitionStatus::SUCCESS);
}

TEST_F(VulkanOffscreenTargetTest, UnsupportedAndSecondPendingTransitionsHaveNoNewSideEffects)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction first;
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, first),
            VulkanOffscreenTransitionStatus::TRANSITION_NOT_SUPPORTED);
  EXPECT_EQ(g_state->commandSubmitCalls, 0);
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, first),
            VulkanOffscreenTransitionStatus::SUCCESS);
  const int begins = static_cast<int>(pool->FreeSlots());
  VulkanOffscreenTransaction second;
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, second),
            VulkanOffscreenTransitionStatus::INVALID_TARGET);
  EXPECT_EQ(static_cast<int>(pool->FreeSlots()), begins);
}

TEST_F(VulkanOffscreenTargetTest, StaleTransactionIsRejected)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  auto stale = transaction;
  stale.sequence++;
  EXPECT_EQ(target.Poll(stale), VulkanOffscreenPollStatus::INVALID_TRANSACTION);
}

TEST_F(VulkanOffscreenTargetTest, BeginAndEndFailuresLeaveTargetReusable)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  state.beginResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::COMMAND_BEGIN_FAILED);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::READY);
  state.beginResult = VK_SUCCESS;
  state.endResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::COMMAND_END_FAILED);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::READY);
}

TEST_F(VulkanOffscreenTargetTest, SubmissionFailureContainsAndAbandonsImage)
{
  state.commandSubmitResult = VK_ERROR_DEVICE_LOST;
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUBMISSION_FAILED);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::CONTAINED);
  EXPECT_FALSE(target.Image()->IsValid());
  EXPECT_EQ(state.imageDestroyCalls, 0);
  EXPECT_EQ(state.memoryFreeCalls, 0);
  EXPECT_EQ(state.viewDestroyCalls, 0);
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::INVALID_TARGET);
}

TEST_F(VulkanOffscreenTargetTest, MarkerFailureContainsAndDoesNotDestroyNativeImage)
{
  // The marker is reserved before the transition is issued; a failed reservation
  // still contains the target without destroying the native image.
  state.counterResult = VK_ERROR_DEVICE_LOST;
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  EXPECT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUBMISSION_FAILED);
  EXPECT_EQ(target.State(), VulkanOffscreenTargetState::CONTAINED);
  EXPECT_EQ(state.imageDestroyCalls, 0);
  EXPECT_EQ(state.memoryFreeCalls, 0);
  EXPECT_EQ(state.viewDestroyCalls, 0);
}

TEST_F(VulkanOffscreenTargetTest, CompletionFailureContainsAndKeepsOldLayout)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  state.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(target.Poll(transaction), VulkanOffscreenPollStatus::CONTAINED);
  EXPECT_EQ(target.Image()->Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
}

TEST_F(VulkanOffscreenTargetTest, ReadyDestructionDestroysImageNormally)
{
  {
    VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity());
  }
  EXPECT_EQ(state.viewDestroyCalls, 1);
  EXPECT_EQ(state.imageDestroyCalls, 1);
  EXPECT_EQ(state.memoryFreeCalls, 1);
}

TEST_F(VulkanOffscreenTargetTest, NoDirectQueueOrCompletionObjectsAreCreated)
{
  VulkanOffscreenTarget target(MakeImage(), *pool, *completion, Identity(), BarrierApi());
  VulkanOffscreenTransaction transaction;
  ASSERT_EQ(target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction),
            VulkanOffscreenTransitionStatus::SUCCESS);
  EXPECT_EQ(g_state->commandSubmitCalls, 1);
  EXPECT_EQ(g_state->markerSubmitCalls, 0);
}
