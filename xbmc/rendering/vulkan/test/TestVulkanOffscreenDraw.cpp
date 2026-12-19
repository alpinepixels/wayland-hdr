#include "VulkanTestFixtureHelpers.h"

#include "rendering/vulkan/VulkanOffscreenDraw.h"
#include "rendering/vulkan/VulkanQualificationShaders.h"

#include <iterator>
#include <memory>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace
{
class VulkanOffscreenDrawTest : public testing::Test
{
public:
  DrawFixtureState state;
  void SetUp() override { g_state = &state; }
  void TearDown() override { g_state = nullptr; }
};

std::unique_ptr<VulkanOffscreenTarget> MakeTarget(VulkanCommandPool& pool,
                                                  VulkanCompletionAuthority& completion)
{
  auto image = CreateVulkanOwnedImage(ImageApi(), reinterpret_cast<VkPhysicalDevice>(0x11),
                                      Device, {Identity(), VK_FORMAT_R8G8B8A8_UNORM, {640, 360},
                                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT});
  EXPECT_TRUE(image.image);
  return std::make_unique<VulkanOffscreenTarget>(std::move(image.image), pool, completion,
                                                 Identity(), OffscreenApi());
}

std::unique_ptr<VulkanGraphicsPipeline> MakePipeline(
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM)
{
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10), reinterpret_cast<VkPhysicalDevice>(0x11),
                      Device, nullptr, 3, 3, Queue, Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME},
                      UINT64_MAX, {BeginRendering, EndRendering});
  VulkanGraphicsPipelineRequest request{Identity(), format,
                                       QualificationVertexShaderWords, QualificationFragmentShaderWords,
                                       {}, {}, {}, {}, {}, false};
  auto result = CreateVulkanGraphicsPipeline(device, request, PipelineApi());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::SUCCESS);
  return std::move(result.pipeline);
}

std::unique_ptr<VulkanOffscreenDraw> MakeDraw(VulkanCommandPool& pool,
                                              VulkanCompletionAuthority& completion,
                                              VkFormat pipelineFormat = VK_FORMAT_R8G8B8A8_UNORM)
{
  // Bootstrap is deliberately isolated from every G3C scenario.  It must
  // exercise the real G2B2 transition with an entirely successful fixture.
  g_state->beginResult = VK_SUCCESS;
  g_state->endResult = VK_SUCCESS;
  g_state->submitResult = VK_SUCCESS;
  g_state->markerResult = VK_SUCCESS;
  g_state->counterResult = VK_SUCCESS;
  g_state->counter = completion.LastAllocatedValue();
  auto target = MakeTarget(pool, completion);
  VulkanOffscreenTransaction transition;
  EXPECT_EQ(target->BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transition),
            VulkanOffscreenTransitionStatus::SUCCESS);
  g_state->counter = completion.LastAllocatedValue();
  EXPECT_EQ(target->Poll(transition), VulkanOffscreenPollStatus::COMPLETE);
  EXPECT_EQ(target->State(), VulkanOffscreenTargetState::READY);
  EXPECT_EQ(target->Image()->Layout(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  g_state->events.clear();
  return std::make_unique<VulkanOffscreenDraw>(std::move(target), MakePipeline(pipelineFormat),
                                               pool, completion, Identity(), DrawApi());
}
} // namespace

TEST_F(VulkanOffscreenDrawTest, ProductionSuccessPendingCompleteAndExactCommands)
{
  VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
  VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
  ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto draw = MakeDraw(pool, completion);
  ASSERT_EQ(draw->State(), VulkanOffscreenDrawState::READY);
  VulkanOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(transaction), VulkanOffscreenDrawStatus::SUCCESS);
  ASSERT_EQ(draw->State(), VulkanOffscreenDrawState::DRAW_PENDING);
  EXPECT_TRUE(transaction.IsValid());
  EXPECT_NE(transaction.targetGeneration, 0U);
  EXPECT_EQ(transaction.executionContext, Identity());
  EXPECT_EQ(state.events, (std::vector<std::string>{"CommandPool::Begin", "BeginRendering",
                                                     "BindPipeline", "SetViewport", "SetScissor",
                                                     "Draw", "EndRendering", "CommandPool::End",
                                                     "CommandPool::Submit"}));
  EXPECT_EQ(state.attachment.imageView, View);
  EXPECT_EQ(state.attachment.imageLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(state.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
  EXPECT_EQ(state.attachment.storeOp, VK_ATTACHMENT_STORE_OP_STORE);
  EXPECT_FLOAT_EQ(state.attachment.clearValue.color.float32[0], 0.02F);
  EXPECT_FLOAT_EQ(state.attachment.clearValue.color.float32[1], 0.02F);
  EXPECT_EQ(state.rendering.colorAttachmentCount, 1U);
  EXPECT_EQ(state.rendering.renderArea.extent.width, 640U);
  EXPECT_EQ(state.rendering.renderArea.extent.height, 360U);
  EXPECT_EQ(state.bindPoint, VK_PIPELINE_BIND_POINT_GRAPHICS);
  EXPECT_EQ(state.pipeline, Pipeline);
  EXPECT_FLOAT_EQ(state.viewport.y, 360.0F);
  EXPECT_FLOAT_EQ(state.viewport.height, -360.0F);
  EXPECT_EQ(state.scissor.extent.width, 640U);
  EXPECT_EQ(state.scissor.extent.height, 360U);
  EXPECT_EQ(state.draw[0], 3U); EXPECT_EQ(state.draw[1], 1U);
  EXPECT_EQ(state.draw[2], 0U); EXPECT_EQ(state.draw[3], 0U);
  auto repeatedTransaction = transaction;
  EXPECT_EQ(draw->Draw(repeatedTransaction), VulkanOffscreenDrawStatus::TARGET_NOT_READY);
  state.counter = completion.LastAllocatedValue() - 1;
  EXPECT_EQ(draw->Poll(transaction), VulkanOffscreenDrawPollStatus::PENDING);
  EXPECT_EQ(state.counterResult, VK_SUCCESS);
  EXPECT_EQ(state.lastCounterValue, completion.LastAllocatedValue() - 1);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::DRAW_PENDING);
  state.counter = completion.LastAllocatedValue();
  EXPECT_EQ(draw->Poll(transaction), VulkanOffscreenDrawPollStatus::COMPLETE);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::READY);
}

TEST_F(VulkanOffscreenDrawTest, UncertainSubmissionContainsAndAbandonsResources)
{
  VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
  VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
  ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto draw = MakeDraw(pool, completion);
  // The marker is part of the command submission; an ambiguous queue error
  // leaves the issue uncertain and must contain.
  state.submitResult = VK_ERROR_DEVICE_LOST;
  VulkanOffscreenDrawTransaction transaction;
  EXPECT_EQ(draw->Draw(transaction), VulkanOffscreenDrawStatus::SUBMISSION_FAILED);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::CONTAINED);
  EXPECT_EQ(state.pipelineDestroy, 0);
  EXPECT_EQ(state.layoutDestroy, 0);
}

TEST_F(VulkanOffscreenDrawTest, CommandAndFormatFailuresRemainSafe)
{
  for (const auto failure : {VulkanOffscreenDrawStatus::COMMAND_BEGIN_FAILED,
                             VulkanOffscreenDrawStatus::COMMAND_END_FAILED})
  {
    VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
    VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
    ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
    ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
    auto draw = MakeDraw(pool, completion);
    state.beginResult = failure == VulkanOffscreenDrawStatus::COMMAND_BEGIN_FAILED
                            ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    state.endResult = failure == VulkanOffscreenDrawStatus::COMMAND_END_FAILED
                          ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    VulkanOffscreenDrawTransaction transaction;
    EXPECT_EQ(draw->Draw(transaction), failure);
    EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::READY);
  }

  VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
  VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
  ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto formatMismatch = MakeDraw(pool, completion, VK_FORMAT_B8G8R8A8_UNORM);
  VulkanOffscreenDrawTransaction transaction;
  EXPECT_EQ(formatMismatch->Draw(transaction), VulkanOffscreenDrawStatus::FORMAT_MISMATCH);
  EXPECT_TRUE(state.events.empty());
}

TEST_F(VulkanOffscreenDrawTest, TransactionAndCompletionFailuresContain)
{
  VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
  VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
  ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto draw = MakeDraw(pool, completion);
  VulkanOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(transaction), VulkanOffscreenDrawStatus::SUCCESS);

  auto wrong = transaction;
  ++wrong.sequence;
  EXPECT_EQ(draw->Poll(wrong), VulkanOffscreenDrawPollStatus::INVALID_TRANSACTION);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::DRAW_PENDING);

  state.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(draw->Poll(transaction), VulkanOffscreenDrawPollStatus::CONTAINED);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::CONTAINED);
  EXPECT_EQ(state.pipelineDestroy, 0);
  EXPECT_EQ(state.imageDestroy, 0);
}

TEST_F(VulkanOffscreenDrawTest, PendingAndCompleteControlDestruction)
{
  {
    VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
    VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
    ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
    ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
    auto pending = MakeDraw(pool, completion);
    VulkanOffscreenDrawTransaction transaction;
    ASSERT_EQ(pending->Draw(transaction), VulkanOffscreenDrawStatus::SUCCESS);
  }
  EXPECT_EQ(state.pipelineDestroy, 0);
  EXPECT_EQ(state.layoutDestroy, 0);
  EXPECT_EQ(state.imageDestroy, 0);
  EXPECT_EQ(state.viewDestroy, 0);
  EXPECT_EQ(state.memoryFree, 0);

  VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
  VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
  ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto complete = MakeDraw(pool, completion);
  VulkanOffscreenDrawTransaction transaction;
  ASSERT_EQ(complete->Draw(transaction), VulkanOffscreenDrawStatus::SUCCESS);
  state.counter = completion.LastAllocatedValue();
  ASSERT_EQ(complete->Poll(transaction), VulkanOffscreenDrawPollStatus::COMPLETE);
  complete.reset();
  EXPECT_EQ(state.pipelineDestroy, 1);
  EXPECT_EQ(state.layoutDestroy, 1);
  EXPECT_EQ(state.imageDestroy, 1);
  EXPECT_EQ(state.viewDestroy, 1);
  EXPECT_EQ(state.memoryFree, 1);
}

TEST_F(VulkanOffscreenDrawTest, CompletedTargetHandoffAndReinstallRecycle)
{
  VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
  VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 3, CommandApi());
  ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto draw = MakeDraw(pool, completion);
  VulkanOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(transaction), VulkanOffscreenDrawStatus::SUCCESS);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
  state.counter = completion.LastAllocatedValue();
  ASSERT_EQ(draw->Poll(transaction), VulkanOffscreenDrawPollStatus::COMPLETE);

  auto completed = draw->TakeCompletedTarget();
  ASSERT_TRUE(completed.has_value());
  ASSERT_TRUE(completed->IsValid());
  const auto generation = completed->targetGeneration;
  EXPECT_EQ(completed->executionContext, Identity());
  EXPECT_EQ(completed->target->ImageGeneration(), generation);
  EXPECT_EQ(completed->target->State(), VulkanOffscreenTargetState::READY);
  EXPECT_EQ(completed->target->Image()->Layout(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::TARGET_UNAVAILABLE);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
  EXPECT_EQ(draw->Draw(transaction), VulkanOffscreenDrawStatus::INVALID_DRAWER);

  auto recycled = std::move(completed->target);
  ASSERT_TRUE(draw->InstallTarget(recycled));
  EXPECT_FALSE(recycled);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::READY);
  ASSERT_EQ(draw->Draw(transaction), VulkanOffscreenDrawStatus::SUCCESS);
  state.counter = completion.LastAllocatedValue();
  ASSERT_EQ(draw->Poll(transaction), VulkanOffscreenDrawPollStatus::COMPLETE);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::READY);
}

TEST_F(VulkanOffscreenDrawTest, ContainedTargetCannotBePublished)
{
  VulkanQueueAuthority queues(Identity(), {{{3, 0}, Queue}});
  VulkanCommandPool pool(Device, queues, Identity(), {3, 0}, 2, CommandApi());
  ASSERT_EQ(pool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCompletionAuthority completion(Device, queues, Identity(), {3, 0}, UINT64_MAX, CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto draw = MakeDraw(pool, completion);
  // The marker is part of the command submission; an ambiguous queue error
  // leaves the issue uncertain and must contain.
  state.submitResult = VK_ERROR_DEVICE_LOST;
  VulkanOffscreenDrawTransaction transaction;
  EXPECT_EQ(draw->Draw(transaction), VulkanOffscreenDrawStatus::SUBMISSION_FAILED);
  EXPECT_EQ(draw->State(), VulkanOffscreenDrawState::CONTAINED);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
}
