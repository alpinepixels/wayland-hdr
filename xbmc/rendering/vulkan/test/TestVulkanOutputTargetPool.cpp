#include "rendering/vulkan/VulkanOutputTargetPool.h"
#include "rendering/vulkan/VulkanCompletedSdrOutput.h"
#include "rendering/vulkan/VulkanCompletedPqOutput.h"

#include "VulkanTestFixtureHelpers.h"

#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);

VulkanOwnedImageRequest Request(VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
                                VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
{
  return {TEST::Identity(), format, {640, 360}, usage};
}
} // namespace

class VulkanOutputTargetPoolTest : public testing::Test
{
protected:
  TEST::DrawFixtureState state;
  std::unique_ptr<VulkanQueueAuthority> queues;
  std::unique_ptr<VulkanCompletionAuthority> completion;
  std::unique_ptr<VulkanCommandPool> commands;

  void SetUp() override
  {
    TEST::g_state = &state;
    queues = std::make_unique<VulkanQueueAuthority>(
        TEST::Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{2, 0}, TEST::Queue}}});
    completion = std::make_unique<VulkanCompletionAuthority>(
        TEST::Device, *queues, TEST::Identity(), VulkanQueueCoordinate{2, 0}, UINT64_MAX,
        TEST::CompletionApi());
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
    commands = std::make_unique<VulkanCommandPool>(
        TEST::Device, *queues, TEST::Identity(), VulkanQueueCoordinate{2, 0}, 2,
        TEST::CommandApi());
    ASSERT_EQ(commands->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  }

  void TearDown() override
  {
    commands.reset();
    completion.reset();
    queues.reset();
    TEST::g_state = nullptr;
  }

  std::unique_ptr<VulkanOffscreenTarget> MakeTarget(
      VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
      VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
          VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
  {
    auto image = CreateVulkanOwnedImage(TEST::ImageApi(), Physical, TEST::Device, Request(format, usage));
    if (!image.image)
      return {};
    return std::make_unique<VulkanOffscreenTarget>(std::move(image.image), *commands, *completion,
                                                   TEST::Identity(), TEST::OffscreenApi());
  }

  std::unique_ptr<VulkanOutputTargetPool> MakePool(
      VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
      VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
          VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      std::size_t targetCount = 1)
  {
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
    for (std::size_t i = 0; i < targetCount; ++i)
      targets.emplace_back(MakeTarget(format, usage));
    return std::make_unique<VulkanOutputTargetPool>(std::move(targets), *completion, TEST::Identity(),
                                                    VkExtent2D{640, 360}, format, 9);
  }

  void SubmitPendingProducer(VulkanOutputTargetLease& lease,
                             VulkanCommandRecording& recording,
                             VulkanGpuCompletionDependency& dependency)
  {
    // A fresh authority has not issued any timeline signals yet.
    state.counter = 0;
    ASSERT_EQ(commands->Begin(recording, TEST::Identity()), VulkanCommandBeginStatus::SUCCESS);
    ASSERT_TRUE(lease.RecordLayoutBarrier(recording.commandBuffer, lease.View().layout,
                                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
    ASSERT_TRUE(lease.RecordLayoutBarrier(recording.commandBuffer,
                                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
    ASSERT_EQ(commands->End(recording, TEST::Identity()), VulkanCommandEndStatus::SUCCESS);
    VulkanCompletionToken token;
    ASSERT_EQ(commands->Submit(recording, TEST::Identity(), *completion, token, dependency),
              VulkanCommandSubmitStatus::SUCCESS);
    ASSERT_EQ(lease.MarkSubmitted(dependency, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
              VulkanOutputTargetPoolStatus::PENDING);
  }

  VulkanCompletionToken Marker()
  {
    state.counter = 0;
    VulkanCompletionToken token;
    EXPECT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
    return token;
  }
};

TEST_F(VulkanOutputTargetPoolTest, ValidPoolPublishesExactPhysicalConfiguration)
{
  auto pool = MakePool();
  ASSERT_TRUE(pool->IsValid());
  EXPECT_EQ(pool->TargetCount(), 1U);
  EXPECT_EQ(pool->Format(), VK_FORMAT_R8G8B8A8_UNORM);
  EXPECT_EQ(pool->Extent().width, 640U);
  EXPECT_EQ(pool->Extent().height, 360U);
}

TEST_F(VulkanOutputTargetPoolTest, ApprovedBgraFormatIsAccepted)
{
  auto pool = MakePool(VK_FORMAT_B8G8R8A8_UNORM);
  EXPECT_TRUE(pool->IsValid());
}

TEST_F(VulkanOutputTargetPoolTest, ApprovedBgraFormatPublishesExactViewFormat)
{
  auto pool = MakePool(VK_FORMAT_B8G8R8A8_UNORM);
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease.IsValid());
  EXPECT_EQ(lease.View().format, VK_FORMAT_B8G8R8A8_UNORM);
}

TEST_F(VulkanOutputTargetPoolTest, SrgbAndUnsupportedFormatAreRejected)
{
  auto srgb = MakePool(VK_FORMAT_R8G8B8A8_SRGB);
  EXPECT_FALSE(srgb->IsValid());
  auto unsupported = MakePool(VK_FORMAT_R32G32B32A32_SFLOAT);
  EXPECT_FALSE(unsupported->IsValid());
}

TEST_F(VulkanOutputTargetPoolTest, LinearFp16StorageAcceptedWithoutNonlinearSdrAuthority)
{
  auto pool = MakePool(VK_FORMAT_R16G16B16A16_SFLOAT);
  ASSERT_TRUE(pool->IsValid());
  EXPECT_FALSE(IsVulkanSdrOutputTargetFormat(pool->Format()));
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(lease.View().IsValid());
  EXPECT_EQ(lease.View().format, VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(lease.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
}

TEST_F(VulkanOutputTargetPoolTest, PackedTenBitFormatsAreAcceptedWithExactViewIdentity)
{
  for (const auto format : {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                            VK_FORMAT_A2R10G10B10_UNORM_PACK32})
  {
    auto pool = MakePool(format);
    ASSERT_TRUE(pool->IsValid());
    EXPECT_EQ(pool->Format(), format);
    VulkanOutputTargetLease lease;
    ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
    EXPECT_TRUE(lease.View().IsValid());
    EXPECT_EQ(lease.View().format, format);
  }
}

TEST(VulkanOutputTargetPoolFormatTest, TenBitRepresentationDoesNotImplySdrOrPqSemantics)
{
  for (const auto format : {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                            VK_FORMAT_A2R10G10B10_UNORM_PACK32})
  {
    EXPECT_TRUE(IsVulkanOutputTargetFormat(format));
    EXPECT_FALSE(IsVulkanSdrOutputTargetFormat(format));
  }
  EXPECT_TRUE(IsVulkanSdrOutputTargetFormat(VK_FORMAT_B8G8R8A8_UNORM));
  EXPECT_TRUE(IsVulkanSdrOutputTargetFormat(VK_FORMAT_R8G8B8A8_UNORM));
}

TEST_F(VulkanOutputTargetPoolTest, TargetViewRejectsUnsupportedFormat)
{
  VulkanOutputTargetView view;
  view.image = TEST::Image;
  view.imageView = TEST::View;
  view.format = VK_FORMAT_R32G32B32A32_SFLOAT;
  view.extent = {640, 360};
  view.handle = {9, 0, 1, 2, 3, TEST::Identity()};
  EXPECT_FALSE(view.IsValid());
}

TEST_F(VulkanOutputTargetPoolTest, SeparatePoolsNeverReuseAnAllocationAcrossFormats)
{
  auto sdrPool = MakePool(VK_FORMAT_R8G8B8A8_UNORM);
  auto pqPool = MakePool(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  ASSERT_TRUE(sdrPool->IsValid());
  ASSERT_TRUE(pqPool->IsValid());

  VulkanOutputTargetLease sdrLease;
  ASSERT_EQ(sdrPool->Acquire(sdrLease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto sdrHandle = sdrLease.Handle();
  ASSERT_EQ(sdrLease.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  VulkanOutputTargetLease pqLease;
  ASSERT_EQ(pqPool->Acquire(pqLease), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(pqLease.View().format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_NE(pqLease.Handle(), sdrHandle);

  ASSERT_EQ(pqLease.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  VulkanOutputTargetLease sdrAgain;
  ASSERT_EQ(sdrPool->Acquire(sdrAgain), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(sdrAgain.View().format, VK_FORMAT_R8G8B8A8_UNORM);
}

TEST_F(VulkanOutputTargetPoolTest, PackedTenBitTargetCannotBePublishedAsCompletedSdrOutput)
{
  auto pool = MakePool(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  ASSERT_TRUE(pool->IsValid());
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  auto view = lease.View();
  view.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VulkanCompositionTargetIdentity source{1, 2, 3, 4, 5, TEST::Identity()};
  VulkanCompletedSdrOutput output{std::move(lease), view, source, std::nullopt,
                                  TEST::Identity(), 1, 1, Marker(), std::nullopt,
                                  std::nullopt, std::nullopt, std::nullopt};
  EXPECT_FALSE(output.IsValid());
  VulkanCompletedSdrOutputPublication publication;
  EXPECT_FALSE(publication.Publish(std::move(output)));
  EXPECT_FALSE(publication.Current().has_value());
}

TEST_F(VulkanOutputTargetPoolTest, MissingTransferUsageIsRejected)
{
  auto pool = MakePool(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  EXPECT_FALSE(pool->IsValid());
}

TEST_F(VulkanOutputTargetPoolTest, MissingColorAttachmentUsageIsRejected)
{
  auto pool = MakePool(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  EXPECT_FALSE(pool->IsValid());
}

TEST_F(VulkanOutputTargetPoolTest, AcquireReturnsExactHandleAndUndefinedLayout)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease.IsValid());
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::ACQUIRED);
  EXPECT_EQ(lease.View().layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(lease.View().extent.width, 640U);
  EXPECT_EQ(lease.View().format, VK_FORMAT_R8G8B8A8_UNORM);
}

TEST_F(VulkanOutputTargetPoolTest, OwnerLocalSlotObservationDoesNotPollOrChangeOwnership)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto token = Marker();
  ASSERT_EQ(lease.MarkSubmitted(token), VulkanOutputTargetPoolStatus::PENDING);
  state.counterQueries = 0;

  const auto observation = pool->ObserveSlot(0);
  ASSERT_TRUE(observation);
  EXPECT_EQ(observation->handle, lease.Handle());
  EXPECT_EQ(observation->state, VulkanOutputTargetState::PENDING);
  EXPECT_TRUE(observation->targetPresent);
  EXPECT_TRUE(observation->targetValid);
  EXPECT_EQ(observation->completion, token);
  EXPECT_EQ(state.counterQueries, 0U);
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::PENDING);
}

TEST_F(VulkanOutputTargetPoolTest, ExhaustionIsNonblocking)
{
  auto pool = MakePool();
  EXPECT_TRUE(pool->HasFreeTarget());
  VulkanOutputTargetLease first;
  ASSERT_EQ(pool->Acquire(first), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(pool->HasFreeTarget());
  VulkanOutputTargetLease second;
  EXPECT_EQ(pool->Acquire(second), VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE);
  EXPECT_FALSE(second.IsValid());
  ASSERT_EQ(first.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  EXPECT_TRUE(pool->HasFreeTarget());
}

TEST_F(VulkanOutputTargetPoolTest, AcquiredTargetCanBeReleasedAndGenerationAdvances)
{
  auto pool = MakePool();
  VulkanOutputTargetLease first;
  ASSERT_EQ(pool->Acquire(first), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto old = first.Handle();
  ASSERT_EQ(first.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  VulkanOutputTargetLease second;
  ASSERT_EQ(pool->Acquire(second), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_NE(second.Handle(), old);
  EXPECT_EQ(pool->Poll(old), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
}

TEST_F(VulkanOutputTargetPoolTest, InvalidMarkerCannotEnterPending)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(lease.MarkSubmitted({}), VulkanOutputTargetPoolStatus::INVALID_MARKER);
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::ACQUIRED);
}

TEST_F(VulkanOutputTargetPoolTest, PendingMarkerCannotBeReplaced)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto token = Marker();
  ASSERT_EQ(lease.MarkSubmitted(token), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(lease.MarkSubmitted(token), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::PENDING);
}

TEST_F(VulkanOutputTargetPoolTest, UncertainPostIssueMarkerFailureContainsExactTarget)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto identity = lease.Handle();

  // The lease owner has evidence that queue work may have been issued, but cannot commit a
  // usable completion token. It must quarantine this exact image instead of freeing/reusing it.
  EXPECT_EQ(lease.ContainAfterIssue(), VulkanOutputTargetPoolStatus::CONTAINED);
  EXPECT_FALSE(lease.IsValid());
  EXPECT_EQ(pool->State(identity.slot), VulkanOutputTargetState::RETIRING);
  const auto observation = pool->ObserveSlot(identity.slot);
  ASSERT_TRUE(observation);
  EXPECT_EQ(observation->handle, identity);
  EXPECT_FALSE(observation->targetValid);

  VulkanOutputTargetLease replacement;
  EXPECT_EQ(pool->Acquire(replacement), VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE);
  EXPECT_FALSE(replacement.IsValid());
}

TEST_F(VulkanOutputTargetPoolTest, PendingRemainsPendingUntilCanonicalCompletion)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto token = Marker();
  ASSERT_EQ(lease.MarkSubmitted(token), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = 0;
  EXPECT_EQ(pool->Poll(lease.Handle()), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::PENDING);
  EXPECT_GT(state.counterQueries, 0);
}

TEST_F(VulkanOutputTargetPoolTest, CompleteIsNotAutomaticallyRecycled)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto token = Marker();
  ASSERT_EQ(lease.MarkSubmitted(token), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = token.timelineValue;
  EXPECT_EQ(pool->Poll(lease.Handle()), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::COMPLETE);
  VulkanOutputTargetLease unavailable;
  EXPECT_EQ(pool->Acquire(unavailable), VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE);
}

TEST_F(VulkanOutputTargetPoolTest, CompleteRequiresExplicitRetirementAndInvalidatesHandle)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto old = lease.Handle();
  const auto token = Marker();
  ASSERT_EQ(lease.MarkSubmitted(token), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = token.timelineValue;
  ASSERT_EQ(pool->Poll(old), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  VulkanOutputTargetLease next;
  ASSERT_EQ(pool->Acquire(next), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_NE(next.Handle(), old);
}

TEST_F(VulkanOutputTargetPoolTest, PendingDependentReadRetiresOnlyAfterConsumerCompletion)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto original = lease.Handle();
  VulkanCommandRecording producer;
  VulkanGpuCompletionDependency dependency;
  ASSERT_NO_FATAL_FAILURE(SubmitPendingProducer(lease, producer, dependency));
  ASSERT_TRUE(dependency.IsValid());
  EXPECT_FALSE(lease.ReserveDependentRead({}));
  ASSERT_TRUE(lease.ReserveDependentRead(dependency));
  EXPECT_FALSE(lease.ReserveDependentRead(dependency));
  EXPECT_EQ(lease.View().layout, VK_IMAGE_LAYOUT_UNDEFINED);
  VulkanCommandRecording consumer;
  ASSERT_EQ(commands->Begin(consumer, TEST::Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_FALSE(lease.RecordDependentReadLayoutBarrier(consumer,
      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  ASSERT_TRUE(lease.RecordDependentReadLayoutBarrier(consumer,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  EXPECT_FALSE(lease.RecordDependentReadLayoutBarrier(producer,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  ASSERT_TRUE(lease.RecordDependentReadLayoutBarrier(consumer,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  EXPECT_FALSE(lease.RecordDependentReadLayoutBarrier(consumer,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  ASSERT_EQ(commands->End(consumer, TEST::Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(state.counter, 0U);
  VulkanAcceptedTransferContinuation accepted;
  ASSERT_EQ(commands->SubmitTransferContinuation(consumer, TEST::Identity(), *completion,
                                                 dependency, {}, accepted),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(accepted.IsValid());
  EXPECT_EQ(accepted.Producer(), dependency);
  EXPECT_EQ(accepted.Recording().instance, consumer.instance);
  const auto consumerToken = accepted.Consumer().Token();
  ASSERT_EQ(lease.MarkDependentReadSubmitted(accepted),
            VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_FALSE(lease.CancelUnsubmittedDependentRead());
  EXPECT_EQ(pool->ObserveSlot(original.slot)->completion, consumerToken);
  state.counter = dependency.Token().timelineValue;
  EXPECT_EQ(commands->Poll(producer, TEST::Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  VulkanOutputTargetLease unavailable;
  EXPECT_EQ(pool->Acquire(unavailable), VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE);
  state.counter = consumerToken.timelineValue;
  EXPECT_EQ(commands->Poll(consumer, TEST::Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  ASSERT_EQ(pool->Acquire(unavailable), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_NE(unavailable.Handle(), original);
  EXPECT_EQ(unavailable.View().layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_FALSE(unavailable.ReserveDependentRead(dependency));
  EXPECT_EQ(unavailable.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
}

TEST_F(VulkanOutputTargetPoolTest, PendingDependentReadCancellationPreservesProducerAuthority)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  VulkanCommandRecording producer;
  VulkanGpuCompletionDependency dependency;
  ASSERT_NO_FATAL_FAILURE(SubmitPendingProducer(lease, producer, dependency));
  ASSERT_TRUE(lease.ReserveDependentRead(dependency));
  state.counter = dependency.Token().timelineValue;
  EXPECT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  ASSERT_TRUE(lease.CancelUnsubmittedDependentRead());
  EXPECT_EQ(commands->Poll(producer, TEST::Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_TRUE(lease.CommitLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  EXPECT_FALSE(lease.ReserveDependentRead(dependency));
  EXPECT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
}

TEST_F(VulkanOutputTargetPoolTest, PendingDependentReadInvalidIssuedMarkerContainsImage)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto original = lease.Handle();
  VulkanCommandRecording producer;
  VulkanGpuCompletionDependency dependency;
  ASSERT_NO_FATAL_FAILURE(SubmitPendingProducer(lease, producer, dependency));
  ASSERT_TRUE(lease.ReserveDependentRead(dependency));
  // Simulate post-issue ownership failure. No accepted transfer proof is available.
  EXPECT_EQ(lease.MarkDependentReadSubmitted({}),
            VulkanOutputTargetPoolStatus::CONTAINED);
  EXPECT_FALSE(lease.IsValid());
  EXPECT_EQ(pool->State(original.slot), VulkanOutputTargetState::RETIRING);
  state.counter = dependency.Token().timelineValue;
  EXPECT_EQ(commands->Poll(producer, TEST::Identity()), VulkanCommandPollStatus::COMPLETE);
  VulkanOutputTargetLease unavailable;
  EXPECT_EQ(pool->Acquire(unavailable), VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE);
}

TEST_F(VulkanOutputTargetPoolTest, PendingPresentationReadOnAAllowsIndependentTargetB)
{
  auto pool = MakePool(VK_FORMAT_R8G8B8A8_UNORM,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                       2);
  ASSERT_TRUE(pool->IsValid());
  ASSERT_EQ(pool->TargetCount(), 2U);

  VulkanOutputTargetLease a;
  ASSERT_EQ(pool->Acquire(a), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto aHandle = a.Handle();
  const auto aProducer = Marker();
  ASSERT_EQ(a.MarkSubmitted(aProducer), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = aProducer.timelineValue;
  ASSERT_EQ(a.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  const auto aRead = Marker();
  ASSERT_EQ(a.MarkCompletedReadSubmitted(aRead), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(a.Poll(), VulkanOutputTargetPoolStatus::PENDING);

  VulkanOutputTargetLease b;
  ASSERT_EQ(pool->Acquire(b), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_NE(aHandle.slot, b.Handle().slot);
  EXPECT_NE(aHandle.targetGeneration, b.Handle().targetGeneration);
  EXPECT_EQ(aHandle.poolGeneration, b.Handle().poolGeneration);
  const auto bHandle = b.Handle();
  const auto bProducer = Marker();
  ASSERT_EQ(b.MarkSubmitted(bProducer), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(pool->State(aHandle.slot), VulkanOutputTargetState::PENDING);
  EXPECT_EQ(pool->State(bHandle.slot), VulkanOutputTargetState::PENDING);

  VulkanOutputTargetLease exhausted;
  EXPECT_EQ(pool->Acquire(exhausted), VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE);
  EXPECT_FALSE(exhausted.IsValid());

  // The queue timeline orders A's read before B's producer. Observing A's exact read completion
  // therefore frees A but cannot imply completion of the later B producer.
  state.counter = aRead.timelineValue;
  EXPECT_EQ(a.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(pool->Poll(bHandle), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(pool->State(bHandle.slot), VulkanOutputTargetState::PENDING);
  EXPECT_EQ(pool->State(aHandle.slot), VulkanOutputTargetState::COMPLETE);
  EXPECT_EQ(a.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(a.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  EXPECT_EQ(a.Poll(), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  VulkanOutputTargetLease reused;
  ASSERT_EQ(pool->Acquire(reused), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(reused.Handle().slot, aHandle.slot);
  EXPECT_NE(reused.Handle().slotGeneration, aHandle.slotGeneration);
  EXPECT_NE(reused.Handle().targetGeneration, aHandle.targetGeneration);
  EXPECT_EQ(pool->Poll(aHandle), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  EXPECT_EQ(reused.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  state.counter = bProducer.timelineValue;
  EXPECT_EQ(pool->Poll(bHandle), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(b.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
}

TEST_F(VulkanOutputTargetPoolTest, TwoPendingTargetsRemainFailClosedUntilTheirOwnCompletions)
{
  auto pool = MakePool(VK_FORMAT_R8G8B8A8_UNORM,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                       2);
  VulkanOutputTargetLease a;
  VulkanOutputTargetLease b;
  ASSERT_EQ(pool->Acquire(a), VulkanOutputTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(pool->Acquire(b), VulkanOutputTargetPoolStatus::ACQUIRED);
  ASSERT_NE(a.Handle().slot, b.Handle().slot);
  const auto aToken = Marker();
  const auto bToken = Marker();
  const auto aSlot = a.Handle().slot;
  const auto bSlot = b.Handle().slot;
  ASSERT_EQ(a.MarkSubmitted(aToken), VulkanOutputTargetPoolStatus::PENDING);
  ASSERT_EQ(b.MarkSubmitted(bToken), VulkanOutputTargetPoolStatus::PENDING);

  VulkanOutputTargetLease unavailable;
  EXPECT_EQ(pool->Acquire(unavailable), VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE);
  EXPECT_EQ(pool->Poll(a.Handle()), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(pool->Poll(b.Handle()), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = aToken.timelineValue;
  EXPECT_EQ(pool->Poll(a.Handle()), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(pool->Poll(b.Handle()), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(a.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  VulkanOutputTargetLease onlyAReusable;
  ASSERT_EQ(pool->Acquire(onlyAReusable), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(onlyAReusable.Handle().slot, aSlot);
  EXPECT_EQ(pool->State(bSlot), VulkanOutputTargetState::PENDING);
  EXPECT_EQ(onlyAReusable.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);

  state.counter = bToken.timelineValue;
  EXPECT_EQ(pool->Poll(b.Handle()), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(b.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
}

TEST_F(VulkanOutputTargetPoolTest, WrongGenerationCannotMutateTarget)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  auto stale = lease.Handle();
  stale.targetGeneration++;
  EXPECT_EQ(pool->Poll(stale), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::ACQUIRED);
}

TEST_F(VulkanOutputTargetPoolTest, HeldVideoOutputObservationRejectsReplacement)
{
  VulkanCompletedSdrOutput sdr;
  sdr.videoSourceIdentity = VideoPictureIdentity{1, 2, 3};
  sdr.view.handle = {9, 0, 1, 2, 3, TEST::Identity()};
  sdr.completion = Marker();
  sdr.outputTransformGeneration = 1;
  const auto held = ObserveHeldVideoOutput(&sdr);
  ASSERT_TRUE(held);
  EXPECT_EQ(ObserveHeldVideoOutput(&sdr), held);
  EXPECT_FALSE(ObserveHeldVideoOutput(static_cast<const VulkanCompletedSdrOutput*>(nullptr)));

  // A different output for the same selected source is not the held output.
  ++sdr.view.handle.slotGeneration;
  EXPECT_NE(ObserveHeldVideoOutput(&sdr), held);
  --sdr.view.handle.slotGeneration;
  ++sdr.completion.timelineValue;
  EXPECT_NE(ObserveHeldVideoOutput(&sdr), held);
  --sdr.completion.timelineValue;
  ++sdr.outputTransformGeneration;
  EXPECT_NE(ObserveHeldVideoOutput(&sdr), held);
  --sdr.outputTransformGeneration;
  EXPECT_EQ(ObserveHeldVideoOutput(&sdr), held);
  ++sdr.videoSourceIdentity->timelineGeneration;
  EXPECT_NE(ObserveHeldVideoOutput(&sdr), held);
  sdr.videoSourceIdentity.reset();
  EXPECT_FALSE(ObserveHeldVideoOutput(&sdr));

  // The PQ output uses the same exact storage and execution identity contract.
  VulkanCompletedPqOutput pq;
  pq.videoSourceIdentity = held->source;
  pq.view.handle = held->target;
  pq.completion = held->completion;
  pq.outputTransformGeneration = held->outputTransformGeneration;
  EXPECT_EQ(ObserveHeldVideoOutput(&pq), held);
  ++pq.view.handle.imageGeneration;
  EXPECT_NE(ObserveHeldVideoOutput(&pq), held);
  pq.completion = {};
  EXPECT_FALSE(ObserveHeldVideoOutput(&pq));
}


TEST_F(VulkanOutputTargetPoolTest, ExternalWriteUsesExactExistingAllocationAndCompletes)
{
  constexpr auto usage = VULKAN_OUTPUT_TARGET_REQUIRED_USAGE | VK_IMAGE_USAGE_SAMPLED_BIT;
  auto pool = MakePool(VK_FORMAT_A2B10G10R10_UNORM_PACK32, usage);
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto native = lease.View();
  state.counterQueries = 0;
  const auto external = lease.ObserveExternalWriteTarget();
  ASSERT_TRUE(external);
  EXPECT_EQ(external->target.handle, native.handle);
  EXPECT_EQ(external->target.image, native.image);
  EXPECT_EQ(external->target.imageView, native.imageView);
  EXPECT_EQ(external->target.format, native.format);
  EXPECT_EQ(external->target.layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(external->usage, usage);
  ASSERT_TRUE(lease.BeginExternalWrite());
  EXPECT_EQ(state.counterQueries, 0U);
  EXPECT_FALSE(lease.BeginExternalWrite());
  EXPECT_FALSE(lease.ObserveExternalWriteTarget());
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::EXTERNAL_WRITE);
  EXPECT_EQ(lease.ReleaseAcquired(), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  EXPECT_FALSE(lease.CommitLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  EXPECT_EQ(lease.MarkSubmitted({}), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
  EXPECT_FALSE(pool->HasFreeTarget());
  state.counter = 0;
  VulkanGpuCompletionDependency dependency;
  ASSERT_EQ(completion->IssueMarkerWithDependency(dependency), VulkanCompletionIssueStatus::SUCCESS);
  const auto queries = state.counterQueries;
  ASSERT_EQ(lease.MarkExternalWriteSubmitted(dependency), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(state.counterQueries, queries);
  EXPECT_EQ(lease.View().layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_FALSE(lease.CommitLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  state.counter = 0;
  EXPECT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = dependency.Token().timelineValue;
  ASSERT_EQ(pool->Poll(lease.Handle()), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  EXPECT_EQ(lease.View().layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(lease.View().image, native.image);
  EXPECT_EQ(lease.View().handle, native.handle);
  ASSERT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_NE(lease.Handle(), native.handle);
  EXPECT_EQ(lease.View().image, native.image);
  EXPECT_EQ(lease.View().layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_TRUE(lease.ObserveExternalWriteTarget());
}

TEST_F(VulkanOutputTargetPoolTest, ExternalWriteRequiresSampledUsageAndExactLiveLease)
{
  auto pool = MakePool();
  VulkanOutputTargetLease lease;
  EXPECT_FALSE(lease.ObserveExternalWriteTarget());
  EXPECT_FALSE(lease.BeginExternalWrite());
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(lease.ObserveExternalWriteTarget());
  EXPECT_FALSE(lease.BeginExternalWrite());
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::ACQUIRED);
  EXPECT_EQ(lease.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);

  auto eligible = MakePool(VK_FORMAT_R8G8B8A8_UNORM,
                           VULKAN_OUTPUT_TARGET_REQUIRED_USAGE | VK_IMAGE_USAGE_SAMPLED_BIT);
  ASSERT_EQ(eligible->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  VulkanOutputTargetLease moved(std::move(lease));
  EXPECT_FALSE(lease.BeginExternalWrite());
  EXPECT_TRUE(moved.ObserveExternalWriteTarget());
  EXPECT_EQ(moved.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  EXPECT_FALSE(moved.ObserveExternalWriteTarget());
  EXPECT_TRUE(eligible->HasFreeTarget());
}

TEST_F(VulkanOutputTargetPoolTest, ExternalWriteRejectsOldAcceptedMarkerAndContainsOutput)
{
  auto pool = MakePool(VK_FORMAT_R8G8B8A8_UNORM,
                       VULKAN_OUTPUT_TARGET_REQUIRED_USAGE | VK_IMAGE_USAGE_SAMPLED_BIT);
  state.counter = 0;
  VulkanGpuCompletionDependency old;
  ASSERT_EQ(completion->IssueMarkerWithDependency(old), VulkanCompletionIssueStatus::SUCCESS);
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto identity = lease.Handle();
  ASSERT_TRUE(lease.BeginExternalWrite());
  EXPECT_EQ(lease.MarkExternalWriteSubmitted(old), VulkanOutputTargetPoolStatus::CONTAINED);
  EXPECT_FALSE(lease.IsValid());
  EXPECT_EQ(pool->State(identity.slot), VulkanOutputTargetState::RETIRING);
  EXPECT_FALSE(pool->HasFreeTarget());
}

TEST_F(VulkanOutputTargetPoolTest, ExternalWriteAbandonmentNeverReturnsIssuedImageToFree)
{
  constexpr auto usage = VULKAN_OUTPUT_TARGET_REQUIRED_USAGE | VK_IMAGE_USAGE_SAMPLED_BIT;
  auto pool = MakePool(VK_FORMAT_R8G8B8A8_UNORM, usage);
  {
    VulkanOutputTargetLease lease;
    ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
    ASSERT_TRUE(lease.BeginExternalWrite());
  }
  EXPECT_EQ(pool->State(0), VulkanOutputTargetState::RETIRING);
  EXPECT_FALSE(pool->HasFreeTarget());
  auto second = MakePool(VK_FORMAT_R8G8B8A8_UNORM, usage);
  VulkanOutputTargetLease lease;
  ASSERT_EQ(second->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease.BeginExternalWrite());
  EXPECT_EQ(lease.MarkExternalWriteSubmitted({}), VulkanOutputTargetPoolStatus::CONTAINED);
  EXPECT_FALSE(lease.IsValid());
  EXPECT_FALSE(second->HasFreeTarget());
}
