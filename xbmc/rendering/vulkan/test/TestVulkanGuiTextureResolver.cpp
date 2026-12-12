#include "VulkanGuiTextureResolverTestHelpers.h"
#include "VulkanGuiTextureResolverTestAccess.h"
#include "../VulkanGuiResourceRetirement.h"
#include "../VulkanDeferredRetirement.h"

#include <algorithm>
#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST::RESOLVER;

TEST(VulkanGuiTextureResolverTest, DefaultSourceIsRejectedBeforeNativeAccess)
{
  const VulkanGuiTextureSourceSnapshot source;
  EXPECT_FALSE(source.IsValid());
  EXPECT_EQ(source.Identity(), 0U);
}

TEST(VulkanGuiTextureResolverTest, CacheMissStartsOnePendingUpload)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_TRUE(source.IsValid());
  const auto result = fixture.resolver->Resolve(source);
  EXPECT_EQ(result.status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->EntryCount(), 1U);
  EXPECT_EQ(fixture.state.imageCreates, 1);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
}

TEST(VulkanGuiTextureResolverTest, NativeBgraSurvivesResolverPublication)
{
  Fixture fixture;
  const auto source = fixture.Source(2, 2, XB_FMT_A8R8G8B8);
  ASSERT_TRUE(source.IsValid());
  ASSERT_EQ(source.Format(), VK_FORMAT_B8G8R8A8_UNORM);
  auto pending = fixture.resolver->ResolveForDraw(source);
  ASSERT_EQ(pending.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(pending.dependencyLease.IsValid());
  EXPECT_EQ(pending.dependencyLease.Format(), source.Format());
  pending.dependencyLease = {};
  fixture.Complete();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  const auto ready = fixture.resolver->Resolve(source);
  ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(ready.lease.IsValid());
  EXPECT_EQ(ready.lease.Format(), source.Format());
}

TEST(VulkanGuiTextureResolverTest, PendingResolveReusesUpload)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.state.imageCreates, 1);
  EXPECT_EQ(fixture.state.bufferCreates, 1);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
}

TEST(VulkanGuiTextureResolverTest, AcceptedPendingUploadHasDistinctExactDependencyLease)
{
  Fixture fixture;
  const auto source = fixture.Source();

  auto pending = fixture.resolver->ResolveForDraw(source);
  ASSERT_EQ(pending.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(pending.dependencyLease.IsValid());
  EXPECT_FALSE(pending.lease.IsValid());
  EXPECT_EQ(pending.dependencyLease.SourceIdentity(), source.Identity());
  EXPECT_NE(pending.dependencyLease.UploadGeneration(), 0U);
  EXPECT_NE(pending.dependencyLease.ImageGeneration(), 0U);
  EXPECT_EQ(pending.dependencyLease.ImageLayout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(pending.dependencyLease.Dependency().Token().executionContext,
            KODI::RENDERING::VULKAN::TEST::Identity());
  EXPECT_EQ(pending.dependencyLease.Dependency().Token().queue,
            fixture.completion->QueueCoordinate());
  EXPECT_GT(pending.dependencyLease.Dependency().Token().timelineValue, 0U);

  // The compatibility resolver remains host-READY-only; a submitted dependency
  // is not mislabeled as a completed texture binding.
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  EXPECT_EQ(fixture.state.uploadCopies, 1);
  EXPECT_EQ(fixture.state.uploadBarriers, 2);

  auto secondReader = pending.dependencyLease.Clone();
  ASSERT_TRUE(secondReader.IsValid());
  fixture.state.command.counter = 0;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(source.Identity()),
            VulkanGuiTextureResolverEntryState::UPLOAD_PENDING);
  EXPECT_EQ(fixture.state.imageDestroys, 0);

  fixture.state.command.counter = fixture.completion->LastAllocatedValue();
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(source.Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(fixture.state.bufferDestroys, 1);
  EXPECT_EQ(fixture.state.imageDestroys, 0);
  EXPECT_EQ(fixture.state.descriptorFrees, 0);

  secondReader = {};
  pending.dependencyLease = {};
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(source.Identity()), VulkanGuiTextureResolverEntryState::READY);
  const auto ready = fixture.resolver->Resolve(source);
  ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_TRUE(ready.lease.IsValid());
  EXPECT_EQ(fixture.state.imageDestroys, 0);
}

TEST(VulkanGuiTextureResolverTest, PendingDependencyAdmissionReportsExactDescriptorExhaustion)
{
  Fixture fixture(1);
  const auto residentSource = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(residentSource).status,
            VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = fixture.completion->LastAllocatedValue();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  const auto resident = fixture.resolver->Resolve(residentSource);
  ASSERT_EQ(resident.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(resident.lease.IsValid());
  ASSERT_EQ(fixture.descriptors->Outstanding(), 1U);

  const auto pendingSource = fixture.Source();
  VulkanGuiTextureUploadRequest request{
      TEST::Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), TEST::Device,
      pendingSource.Extent(), pendingSource.Pixels().data(), pendingSource.Pixels().size(),
      static_cast<std::size_t>(pendingSource.Extent().width) * 4, 256};
  VulkanGuiTextureUpload upload(request, *fixture.commandPool, *fixture.completion,
                                UploadApi());
  ASSERT_EQ(upload.Initialize(), VulkanGuiTextureUploadStatus::SUCCESS);
  ASSERT_EQ(upload.Begin(), VulkanGuiTextureUploadStatus::SUCCESS);

  VulkanGuiTexturePendingBindingCreateFailure failure{};
  VkResult nativeResult{VK_ERROR_UNKNOWN};
  const auto binding = CreateVulkanGuiTexturePendingBinding(
      upload.PendingImage(), TEST::Identity(), pendingSource.Identity(),
      upload.GuiResourceGeneration(), upload.SubmittedDependency(), *fixture.samplers,
      *fixture.descriptors, pendingSource.SamplingPolicy(), &failure, &nativeResult);
  EXPECT_FALSE(binding);
  EXPECT_EQ(failure, VulkanGuiTexturePendingBindingCreateFailure::DESCRIPTOR_POOL_EXHAUSTED);
  EXPECT_EQ(nativeResult, VK_SUCCESS);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

  fixture.state.command.counter = upload.SubmittedDependency().Token().timelineValue;
  EXPECT_EQ(upload.Poll(), VulkanGuiTextureUploadStatus::COMPLETE);
  EXPECT_TRUE(resident.lease.IsValid());
}

TEST(VulkanGuiTextureResolverTest, RevocationBlocksPendingLeaseButRetainsImageUntilUploadCompletion)
{
  Fixture fixture;
  const auto source = fixture.Source();
  auto result = fixture.resolver->ResolveForDraw(source);
  ASSERT_EQ(result.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(result.dependencyLease.IsValid());
  const auto imageView = result.dependencyLease.ImageView();

  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));
  EXPECT_FALSE(result.dependencyLease.IsValid());
  EXPECT_EQ(result.dependencyLease.ImageView(), imageView);
  EXPECT_EQ(fixture.state.imageDestroys, 0);
  EXPECT_EQ(fixture.state.descriptorFrees, 0);

  fixture.state.command.counter = fixture.completion->LastAllocatedValue();
  static_cast<void>(fixture.resolver->Poll());
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_EQ(fixture.state.imageDestroys, 0);
  EXPECT_EQ(fixture.state.descriptorFrees, 0);

  result.dependencyLease = {};
  EXPECT_EQ(fixture.state.imageDestroys, 1);
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
}

TEST(VulkanGuiTextureResolverTest,
     AcceptedPendingUploadDrawRetiresBeforeDescriptorPoolOwnerOnTerminalIdle)
{
  Fixture fixture;
  const auto source = fixture.Source();
  auto pending = fixture.resolver->ResolveForDraw(source);
  ASSERT_EQ(pending.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(pending.dependencyLease.IsValid());

  // Model the accepted draw submission with the exact upload timeline dependency. Its
  // completion remains unobserved when terminal device-idle authority is applied.
  VulkanCommandRecording draw;
  ASSERT_EQ(fixture.commandPool->Begin(draw, TEST::Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(fixture.commandPool->End(draw, TEST::Identity()), VulkanCommandEndStatus::SUCCESS);
  const VulkanTimelineSemaphoreWait uploadWait{
      &pending.dependencyLease.Dependency(), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
  VulkanCommandSubmitSynchronization synchronization;
  synchronization.timelineWaits = &uploadWait;
  synchronization.timelineWaitCount = 1;
  VulkanCompletionToken drawToken;
  ASSERT_EQ(fixture.commandPool->Submit(draw, TEST::Identity(), *fixture.completion,
                                        synchronization, drawToken),
            VulkanCommandSubmitStatus::SUCCESS);

  VulkanDeferredRetirement retirement(*fixture.completion);
  std::vector<VulkanGuiTexturePendingDependencyLease> pendingLeases;
  pendingLeases.emplace_back(pending.dependencyLease.Clone());
  pendingLeases.emplace_back(pending.dependencyLease.Clone());
  auto frame = MakeVulkanGuiFrameRetirement({}, {}, {}, {}, std::move(pendingLeases));
  ASSERT_TRUE(frame);
  ASSERT_TRUE(retirement.Retire(drawToken, std::move(frame)));
  pending.dependencyLease = {};

  // Match runtime graph destruction order: resolver drops its reference first, while the
  // deferred GUI-frame item still owns the final binding and its descriptor set.
  fixture.resolver.reset();
  EXPECT_EQ(fixture.state.descriptorFrees, 0);
  ASSERT_TRUE(fixture.state.descriptorPoolValid);
  EXPECT_EQ(retirement.PendingCount(), 1U);

  ASSERT_TRUE(VulkanGuiTextureResolverTestAccess::DestroyAfterTerminalAuthority(retirement));
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
  EXPECT_EQ(fixture.state.invalidDescriptorFrees, 0);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 0U);

  // The owning pool can now be destroyed while its logical device is still valid.
  fixture.descriptors.reset();
  EXPECT_FALSE(fixture.state.descriptorPoolValid);
  fixture.samplers.reset();
  fixture.completion.reset();
  fixture.commandPool.reset();
  fixture.queue.reset();
  fixture.state.logicalDeviceValid = false;
  EXPECT_EQ(fixture.state.invalidDescriptorFrees, 0);
  EXPECT_EQ(fixture.state.invalidNativeDestructions, 0);
}

TEST(VulkanGuiTextureResolverTest,
     DeviceLostTerminalContainmentDisarmsPendingDescriptorWithoutNativeFree)
{
  Fixture fixture;
  const auto source = fixture.Source();
  auto pending = fixture.resolver->ResolveForDraw(source);
  ASSERT_EQ(pending.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(pending.dependencyLease.IsValid());
  auto postShutdownLease = pending.dependencyLease.Clone();

  VulkanDeferredRetirement retirement(*fixture.completion);
  std::vector<VulkanGuiTexturePendingDependencyLease> pendingLeases;
  pendingLeases.emplace_back(pending.dependencyLease.Clone());
  auto frame = MakeVulkanGuiFrameRetirement({}, {}, {}, {}, std::move(pendingLeases));
  ASSERT_TRUE(frame);
  ASSERT_TRUE(retirement.RetainWithoutCompletion(std::move(frame)));
  pending.dependencyLease = {};
  fixture.resolver.reset();

  retirement.AbandonForDeviceTeardown();
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(fixture.state.descriptorFrees, 0);
  EXPECT_EQ(fixture.state.invalidDescriptorFrees, 0);
  EXPECT_FALSE(postShutdownLease.IsValid());

  // Reset leaves the native pool to device destruction while its descriptor remains allocated.
  // A late shared binding destructor must be Vulkan-silent after terminal containment.
  fixture.descriptors.reset();
  fixture.state.descriptorPoolValid = false;
  fixture.samplers.reset();
  fixture.completion.reset();
  fixture.commandPool.reset();
  fixture.queue.reset();
  fixture.state.logicalDeviceValid = false;
  postShutdownLease = {};
  EXPECT_EQ(fixture.state.invalidDescriptorFrees, 0);
  EXPECT_EQ(fixture.state.invalidNativeDestructions, 0);
}

TEST(VulkanGuiTextureResolverTest,
     ExactCompletedGuiFrameRetirementReleasesItsPendingBindingOnce)
{
  Fixture fixture;
  const auto source = fixture.Source();
  auto pending = fixture.resolver->ResolveForDraw(source);
  ASSERT_EQ(pending.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);

  VulkanCommandRecording draw;
  ASSERT_EQ(fixture.commandPool->Begin(draw, TEST::Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(fixture.commandPool->End(draw, TEST::Identity()), VulkanCommandEndStatus::SUCCESS);
  const VulkanTimelineSemaphoreWait uploadWait{
      &pending.dependencyLease.Dependency(), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
  VulkanCommandSubmitSynchronization synchronization;
  synchronization.timelineWaits = &uploadWait;
  synchronization.timelineWaitCount = 1;
  VulkanCompletionToken drawToken;
  ASSERT_EQ(fixture.commandPool->Submit(draw, TEST::Identity(), *fixture.completion,
                                        synchronization, drawToken),
            VulkanCommandSubmitStatus::SUCCESS);

  VulkanDeferredRetirement retirement(*fixture.completion);
  std::vector<VulkanGuiTexturePendingDependencyLease> leases;
  leases.emplace_back(pending.dependencyLease.Clone());
  auto frame = MakeVulkanGuiFrameRetirement({}, {}, {}, {}, std::move(leases));
  ASSERT_TRUE(frame);
  ASSERT_TRUE(retirement.Retire(drawToken, std::move(frame)));
  pending.dependencyLease = {};
  fixture.resolver.reset();

  EXPECT_EQ(fixture.state.descriptorFrees, 0);
  fixture.state.command.counter = drawToken.timelineValue;
  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
  EXPECT_EQ(fixture.state.invalidDescriptorFrees, 0);
  EXPECT_EQ(fixture.state.invalidNativeDestructions, 0);
}

TEST(VulkanGuiTextureResolverTest, RapidSourceReplacementRetiresExactUploadAndPublishesSuccessor)
{
  Fixture fixture;
  const auto obsolete = fixture.Source();
  const auto current = fixture.Source();
  ASSERT_NE(obsolete.Identity(), current.Identity());

  EXPECT_EQ(fixture.resolver->Resolve(obsolete).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Resolve(obsolete).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(std::count(fixture.state.command.events.begin(), fixture.state.command.events.end(),
                       "CommandPool::Submit"), 1);
  ASSERT_TRUE(fixture.resolver->RetireSource(obsolete.Identity()));

  EXPECT_EQ(fixture.resolver->Resolve(current).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(std::count(fixture.state.command.events.begin(), fixture.state.command.events.end(),
                       "CommandPool::Submit"), 2);
  EXPECT_EQ(fixture.state.command.counter, 0U);

  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Resolve(obsolete).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.resolver->Resolve(current).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.state.bufferDestroys, 1);

  fixture.state.command.counter = 2;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  const auto published = fixture.resolver->Resolve(current);
  ASSERT_EQ(published.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(published.lease.IsValid());
  EXPECT_EQ(fixture.state.uploadCopies, 2);
  EXPECT_EQ(fixture.state.uploadBarriers, 4);
  EXPECT_EQ(fixture.state.bufferDestroys, 2);
  EXPECT_EQ(fixture.state.descriptorAllocations, 1);
}

TEST(VulkanGuiTextureResolverTest, CompletePublishesAtomicReadyBinding)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(source.Identity()), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::READY);
}

TEST(VulkanGuiTextureResolverTest, PendingRetirementDoesNotPublishBinding)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::IDLE);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiTextureResolverTest, RetiredCompletionAndPendingRemainAggregatePending)
{
  Fixture fixture;
  const auto retired = fixture.Source();
  const auto pending = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_EQ(fixture.resolver->Resolve(pending).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(retired.Identity()));
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->EntryCount(), 1U);
  EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  EXPECT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.resolver->Resolve(pending).status, VulkanGuiTextureResolveStatus::READY);
}

TEST(VulkanGuiTextureResolverTest, RetiredCompletionDoesNotMaskRealReadyPublication)
{
  Fixture fixture;
  const auto retired = fixture.Source();
  const auto ready = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_EQ(fixture.resolver->Resolve(ready).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(retired.Identity()));
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  EXPECT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  const auto result = fixture.resolver->Resolve(ready);
  EXPECT_EQ(result.status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_TRUE(result.lease.IsValid());
}

TEST(VulkanGuiTextureResolverTest, RetiredCompletionUncertaintyRemainsContained)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));
  fixture.state.command.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::CONTAINED);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiTextureResolverTest, NormalCompletionStillPublishesReady)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::READY);
}

TEST(VulkanGuiTextureResolverTest, PreIssueFailureLeavesNoEntry)
{
  Fixture fixture;
  fixture.state.imageResult = VK_ERROR_INITIALIZATION_FAILED;
  const auto result = fixture.resolver->Resolve(fixture.Source());
  EXPECT_EQ(result.status, VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
}

TEST(VulkanGuiTextureResolverTest, ReadyLeaseRetainsBindingUntilReleased)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 1;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);

  auto ready = fixture.resolver->Resolve(source);
  ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(ready.lease.IsValid());
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_EQ(fixture.state.descriptorFrees, 0);

  ready.lease = {};
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
}

TEST(VulkanGuiTextureResolverTest, IndependentLeasesDelayFinalBindingDestruction)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 1;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);

  auto first = fixture.resolver->Resolve(source);
  auto second = fixture.resolver->Resolve(source);
  ASSERT_TRUE(first.lease.IsValid());
  ASSERT_TRUE(second.lease.IsValid());
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));

  first.lease = {};
  EXPECT_EQ(fixture.state.descriptorFrees, 0);
  second.lease = {};
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
}

TEST(VulkanGuiTextureResolverTest, BindingFailureRollsBackAndRetryReachesReady)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.descriptorResult = VK_ERROR_OUT_OF_POOL_MEMORY;
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::FAILED);
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);

  fixture.state.descriptorResult = VK_SUCCESS;
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 2;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(source.Identity()), VulkanGuiTextureResolverEntryState::READY);
}

TEST(VulkanGuiTextureResolverTest, DescriptorPoolSeparatesLocalExhaustionFromNativeFailure)
{
  {
    Fixture fixture(1);
    const auto source = fixture.Source();
    ASSERT_EQ(fixture.CompleteUpload(source), VulkanGuiTextureResolverPollStatus::READY);
    EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

    VkDescriptorSet unused{};
    const auto local = fixture.descriptors->Allocate(unused);
    EXPECT_EQ(local.status, VulkanGuiDescriptorAllocateStatus::EXHAUSTED);
    EXPECT_FALSE(local.nativeCallMade);
    EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  }

  {
    Fixture nativeFailure(1);
    nativeFailure.state.descriptorResult = VK_ERROR_OUT_OF_POOL_MEMORY;
    VkDescriptorSet failedSet{};
    const auto native = nativeFailure.descriptors->Allocate(failedSet);
    EXPECT_EQ(native.status, VulkanGuiDescriptorAllocateStatus::ALLOCATION_FAILED);
    EXPECT_TRUE(native.nativeCallMade);
    EXPECT_EQ(native.nativeResult, VK_ERROR_OUT_OF_POOL_MEMORY);
    EXPECT_EQ(nativeFailure.state.descriptorAllocations, 1);
    EXPECT_EQ(nativeFailure.descriptors->Outstanding(), 0U);
  }
}

TEST(VulkanGuiTextureResolverTest, SixtyFourReadyBindingsStayWithinDescriptorCapacity)
{
  Fixture fixture(64);
  std::vector<VulkanGuiTextureSourceSnapshot> sources;
  sources.reserve(64);
  for (std::size_t i = 0; i < 64; ++i)
  {
    sources.emplace_back(fixture.Source());
    ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY)
        << "source index=" << i;
  }
  EXPECT_EQ(fixture.descriptors->Capacity(), 64U);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.resolver->EntryCount(), 64U);
  EXPECT_EQ(fixture.state.imageCreates, 64);
}

TEST(VulkanGuiTextureResolverTest, LeaseFreeOldestReadyBindingIsEvictedForNewPublication)
{
  Fixture fixture(64);
  std::vector<VulkanGuiTextureSourceSnapshot> sources;
  sources.reserve(65);
  for (std::size_t i = 0; i < 64; ++i)
  {
    sources.emplace_back(fixture.Source());
    ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY)
        << "source index=" << i;
  }
  sources.emplace_back(fixture.Source());
  ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY);

  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.resolver->EntryCount(), 64U);
  EXPECT_EQ(fixture.resolver->State(sources.front().Identity()),
            VulkanGuiTextureResolverEntryState::CONTAINED);
  EXPECT_EQ(fixture.resolver->Resolve(sources.front()).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(sources.front().Identity()),
            VulkanGuiTextureResolverEntryState::UPLOAD_PENDING);
  EXPECT_EQ(fixture.state.imageCreates, 66);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
}

TEST(VulkanGuiTextureResolverTest, AllLeasedBindingsDeferCompletedResourceUntilLeaseRelease)
{
  Fixture fixture(64);
  std::vector<VulkanGuiTextureSourceSnapshot> sources;
  std::vector<VulkanGuiTextureBindingLease> leases;
  sources.reserve(65);
  leases.reserve(64);
  for (std::size_t i = 0; i < 64; ++i)
  {
    sources.emplace_back(fixture.Source());
    ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY)
        << "source index=" << i;
    auto ready = fixture.resolver->Resolve(sources.back());
    ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
    ASSERT_TRUE(ready.lease.IsValid());
    leases.emplace_back(std::move(ready.lease));
  }

  sources.emplace_back(fixture.Source());
  ASSERT_EQ(fixture.resolver->Resolve(sources.back()).status, VulkanGuiTextureResolveStatus::PENDING);
  for (int poll = 0; poll < 4 &&
                     fixture.resolver->State(sources.back().Identity()) ==
                         VulkanGuiTextureResolverEntryState::UPLOAD_PENDING;
       ++poll)
  {
    fixture.state.command.counter = fixture.completion->LastAllocatedValue();
    static_cast<void>(fixture.resolver->Poll());
  }
  ASSERT_EQ(fixture.resolver->State(sources.back().Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(fixture.resolver->Resolve(sources.back()).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(sources.back().Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.state.imageCreates, 65);
  EXPECT_EQ(fixture.state.uploadCopies, 65);
  EXPECT_EQ(fixture.state.descriptorAllocations, 64);

  const auto deferredSource = fixture.Source();
  EXPECT_EQ(fixture.resolver->Resolve(deferredSource).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->EntryCount(), 65U);
  EXPECT_EQ(fixture.state.imageCreates, 65);

  leases.front() = {};
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(sources.back().Identity()), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.state.imageCreates, 65);
  EXPECT_EQ(fixture.state.uploadCopies, 65);
  EXPECT_EQ(fixture.state.descriptorAllocations, 65);
  EXPECT_EQ(fixture.resolver->Resolve(deferredSource).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->EntryCount(), 65U);
  EXPECT_EQ(fixture.state.imageCreates, 66);
}

TEST(VulkanGuiTextureResolverTest,
     PendingDrawReclaimsOnlyLeaseFreeReadyDescriptorDuringNavigationPressure)
{
  Fixture fixture(1);
  const auto readySource = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(readySource), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.descriptors->Outstanding(), 1U);

  const auto pendingSource = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(pendingSource).status,
            VulkanGuiTextureResolveStatus::PENDING);
  auto pendingDraw = fixture.resolver->ResolveForDraw(pendingSource);
  ASSERT_EQ(pendingDraw.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(pendingDraw.dependencyLease.IsValid());
  EXPECT_EQ(pendingDraw.dependencyLease.SourceIdentity(), pendingSource.Identity());
  EXPECT_EQ(fixture.resolver->State(readySource.Identity()),
            VulkanGuiTextureResolverEntryState::CONTAINED);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

  // The accepted pending-draw lease keeps its descriptor until the upload is observed complete.
  fixture.Complete();
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);
  pendingDraw.dependencyLease = {};
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(pendingSource.Identity()),
            VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

  // Repeated source generations continue to make progress by evicting only resolver-owned READY
  // descriptors; no capacity growth or descriptor reuse across a live lease is involved.
  for (int i = 0; i < 8; ++i)
  {
    const auto next = fixture.Source();
    ASSERT_EQ(fixture.CompleteUpload(next), VulkanGuiTextureResolverPollStatus::READY);
    EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);
  }
}

TEST(VulkanGuiTextureResolverTest,
     PendingDrawDoesNotEvictReadyDescriptorWhileConsumerLeaseIsOutstanding)
{
  Fixture fixture(1);
  const auto readySource = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(readySource), VulkanGuiTextureResolverPollStatus::READY);
  auto ready = fixture.resolver->Resolve(readySource);
  ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);

  const auto pendingSource = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(pendingSource).status,
            VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->ResolveForDraw(pendingSource).status,
            VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(readySource.Identity()),
            VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

  ready.lease = {};
  auto retried = fixture.resolver->ResolveForDraw(pendingSource);
  ASSERT_EQ(retried.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(retried.dependencyLease.IsValid());
  EXPECT_EQ(retried.dependencyLease.SourceIdentity(), pendingSource.Identity());
  EXPECT_EQ(fixture.resolver->State(readySource.Identity()),
            VulkanGuiTextureResolverEntryState::CONTAINED);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);
}

TEST(VulkanGuiTextureResolverTest, RetiringDeferredPublicationDestroysResourceAndAllowsNewGeneration)
{
  Fixture fixture(1);
  const auto first = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(first), VulkanGuiTextureResolverPollStatus::READY);
  auto lease = fixture.resolver->Resolve(first);
  ASSERT_EQ(lease.status, VulkanGuiTextureResolveStatus::READY);

  const auto obsolete = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(obsolete).status, VulkanGuiTextureResolveStatus::PENDING);
  for (int poll = 0; poll < 4 && fixture.resolver->State(obsolete.Identity()) ==
                                     VulkanGuiTextureResolverEntryState::UPLOAD_PENDING;
       ++poll)
  {
    fixture.state.command.counter = fixture.completion->LastAllocatedValue();
    static_cast<void>(fixture.resolver->Poll());
  }
  ASSERT_EQ(fixture.resolver->State(obsolete.Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  const int destroyedBefore = fixture.state.imageDestroys;
  ASSERT_TRUE(fixture.resolver->RetireSource(obsolete.Identity()));
  EXPECT_EQ(fixture.resolver->State(obsolete.Identity()), VulkanGuiTextureResolverEntryState::CONTAINED);
  EXPECT_EQ(fixture.state.imageDestroys, destroyedBefore + 1);
  EXPECT_EQ(fixture.resolver->Resolve(obsolete).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);

  const auto replacement = fixture.Source();
  EXPECT_EQ(fixture.resolver->Resolve(replacement).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(replacement.Identity()), VulkanGuiTextureResolverEntryState::UPLOAD_PENDING);
}

TEST(VulkanGuiTextureResolverTest, ResolverDestructionReleasesReadyBindingsAndDeferredResources)
{
  Fixture fixture(1);
  const auto ready = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(ready), VulkanGuiTextureResolverPollStatus::READY);
  auto readyLease = fixture.resolver->Resolve(ready);
  ASSERT_EQ(readyLease.status, VulkanGuiTextureResolveStatus::READY);

  const auto deferred = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(deferred).status, VulkanGuiTextureResolveStatus::PENDING);
  for (int poll = 0; poll < 4 && fixture.resolver->State(deferred.Identity()) ==
                                     VulkanGuiTextureResolverEntryState::UPLOAD_PENDING;
       ++poll)
  {
    fixture.state.command.counter = fixture.completion->LastAllocatedValue();
    static_cast<void>(fixture.resolver->Poll());
  }
  ASSERT_EQ(fixture.resolver->State(deferred.Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

  readyLease.lease = {};
  fixture.resolver.reset();
  EXPECT_EQ(fixture.descriptors->Outstanding(), 0U);
  EXPECT_EQ(fixture.state.imageDestroys, 2);
}

TEST(VulkanGuiTextureResolverTest, ResidentImageRebindPreservesNativeGeneration)
{
  Fixture fixture(1, 4096);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  uint64_t generation{};
  {
    auto ready = fixture.resolver->Resolve(a);
    ASSERT_TRUE(ready.lease.IsValid());
    generation = ready.lease.ImageGeneration();
  }
  ASSERT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 4096U);
  EXPECT_FALSE(fixture.resolver->HasOutstandingWork());
  auto rebound = fixture.resolver->Resolve(a);
  ASSERT_EQ(rebound.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(rebound.lease.IsValid());
  EXPECT_EQ(rebound.lease.ImageGeneration(), generation);
  EXPECT_EQ(fixture.state.imageCreates, 2);
  EXPECT_EQ(fixture.state.uploadCopies, 2);
  EXPECT_EQ(fixture.state.imageDestroys, 0);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 4096U);
}

TEST(VulkanGuiTextureResolverTest, ResidentImageBudgetRejectsOversizedAllocation)
{
  Fixture fixture(1, 4095);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 0U);
  EXPECT_EQ(fixture.resolver->Resolve(a).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.state.imageCreates, 3);
  fixture.Complete();
  static_cast<void>(fixture.resolver->Poll());
}

TEST(VulkanGuiTextureResolverTest, ResidentImageBudgetEvictsOldestAndRetiresSource)
{
  Fixture fixture(1, 4096);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  const auto c = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.CompleteUpload(c), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 4096U);
  EXPECT_EQ(fixture.state.imageDestroys, 1);
  ASSERT_TRUE(fixture.resolver->RetireDestroyedSource(b.Identity()));
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 0U);
  EXPECT_EQ(fixture.state.imageDestroys, 2);
  EXPECT_EQ(fixture.resolver->Resolve(b).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.resolver->Resolve(a).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.state.imageCreates, 4);
  fixture.Complete();
  static_cast<void>(fixture.resolver->Poll());
}

TEST(VulkanGuiTextureResolverTest, ResidentImagesAreContainedOnDeviceLoss)
{
  Fixture fixture(1, 4096);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.resolver->ResidentImageBytes(), 4096U);
  const auto destroys = fixture.state.imageDestroys;
  const auto frees = fixture.state.memoryFrees;
  fixture.resolver->AbandonForDeviceTeardown();
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 0U);
  fixture.resolver.reset();
  EXPECT_EQ(fixture.state.imageDestroys, destroys);
  EXPECT_EQ(fixture.state.memoryFrees, frees);
}

TEST(VulkanGuiTextureResolverTest, ResidentImagePolicyCannotEvictLiveDrawLease)
{
  Fixture fixture(1, 4096);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  auto lease = fixture.resolver->Resolve(a);
  ASSERT_TRUE(lease.lease.IsValid());
  EXPECT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 0U);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);
  EXPECT_TRUE(lease.lease.IsValid());
  lease.lease = {};
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 4096U);
}


TEST(VulkanGuiTextureResolverTest, RecoveredUploadStagesExactBytesAndReleasesCpuLease)
{
  Fixture fixture;
  auto source = std::make_shared<const VulkanGuiTextureSourceSnapshot>(fixture.Source());
  auto storage = std::make_shared<std::vector<uint8_t>>(source->Pixels().begin(),
                                                        source->Pixels().end());
  std::weak_ptr<std::vector<uint8_t>> lifetime = storage;
  auto pixels = std::shared_ptr<const uint8_t>(storage, storage->data());
  storage.reset();
  ASSERT_EQ(fixture.resolver->ResolveRecovered(source, std::move(pixels),
                                               source->Pixels().size()).status,
            VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_TRUE(lifetime.expired());
  EXPECT_TRUE(std::equal(source->Pixels().begin(), source->Pixels().end(),
                         fixture.state.mapped.begin()));
  EXPECT_EQ(fixture.state.uploadCopies, 1);
  fixture.Complete();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.state.imageCreates, 1);
}

TEST(VulkanGuiTextureResolverTest, RecoveredUploadRejectsMismatchAndRetiredSource)
{
  Fixture fixture;
  auto source = std::make_shared<const VulkanGuiTextureSourceSnapshot>(fixture.Source());
  auto storage = std::make_shared<std::vector<uint8_t>>(source->Pixels().begin(),
                                                        source->Pixels().end());
  auto pixels = std::shared_ptr<const uint8_t>(storage, storage->data());
  (*storage)[0] ^= 1;
  EXPECT_EQ(fixture.resolver->ResolveRecovered(source, pixels, storage->size()).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageCreates, 0);
  (*storage)[0] ^= 1;
  EXPECT_EQ(fixture.resolver->ResolveRecovered(source, pixels, storage->size() - 1).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageCreates, 0);
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(source->Identity()));
  EXPECT_EQ(fixture.resolver->ResolveRecovered(source, pixels, storage->size()).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageCreates, 1);
  fixture.Complete();
  static_cast<void>(fixture.resolver->Poll());
}

TEST(VulkanGuiTextureResolverTest, ReadyUploadWitnessRequiresExactCompletionAndLiveSource)
{
  Fixture fixture;
  auto source = std::make_shared<const VulkanGuiTextureSourceSnapshot>(fixture.Source());
  const auto id = source->Identity();
  EXPECT_FALSE(fixture.resolver->HasReadyUploadWitness(id));
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_FALSE(fixture.resolver->HasReadyUploadWitness(id));
  fixture.Complete();
  EXPECT_FALSE(fixture.resolver->HasReadyUploadWitness(id));
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(id));
  ASSERT_TRUE(fixture.resolver->RetireSource(id));
  EXPECT_FALSE(fixture.resolver->HasReadyUploadWitness(id));
}

TEST(VulkanGuiTextureResolverTest, RetiredPendingUploadCannotEstablishReadyWitness)
{
  Fixture fixture;
  auto source = std::make_shared<const VulkanGuiTextureSourceSnapshot>(fixture.Source());
  const auto id = source->Identity();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(id));
  fixture.Complete();
  static_cast<void>(fixture.resolver->Poll());
  EXPECT_FALSE(fixture.resolver->HasReadyUploadWitness(id));
}

TEST(VulkanGuiTextureResolverTest, MetadataOnlySourceUsesExactPendingAndReadyGpuResource)
{
  Fixture fixture;
  const auto source = fixture.Source();
  const auto metadata = source.WithoutDecodedPixels();
  ASSERT_TRUE(metadata.HasValidMetadata());
  EXPECT_FALSE(metadata.HasDecodedPixels());
  EXPECT_TRUE(metadata.Pixels().empty());
  EXPECT_EQ(metadata.Identity(), source.Identity());
  EXPECT_EQ(metadata.ExpectedPixelBytes(), source.Pixels().size());
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Resolve(metadata).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.Complete();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  const auto ready = fixture.resolver->Resolve(metadata);
  ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_TRUE(ready.lease.IsValid());
  EXPECT_EQ(fixture.state.imageCreates, 1);
  EXPECT_EQ(fixture.state.uploadCopies, 1);
}

TEST(VulkanGuiTextureResolverTest, MetadataOnlySourceRebindsResidentImageWithoutUpload)
{
  Fixture fixture(1, 4096);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  uint64_t generation{};
  {
    auto ready = fixture.resolver->Resolve(a);
    ASSERT_TRUE(ready.lease.IsValid());
    generation = ready.lease.ImageGeneration();
  }
  ASSERT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.resolver->ResidentImageBytes(), 4096U);
  const auto rebound = fixture.resolver->Resolve(a.WithoutDecodedPixels());
  ASSERT_EQ(rebound.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(rebound.lease.IsValid());
  EXPECT_EQ(rebound.lease.ImageGeneration(), generation);
  EXPECT_EQ(fixture.state.imageCreates, 2);
  EXPECT_EQ(fixture.state.uploadCopies, 2);
}

TEST(VulkanGuiTextureResolverTest, MetadataOnlyMissDoesNotAllocateOrEvict)
{
  Fixture fixture(1);
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  const auto metadata = b.WithoutDecodedPixels();
  EXPECT_EQ(fixture.resolver->Resolve(metadata).status,
            VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);
  EXPECT_EQ(fixture.state.imageCreates, 1);
  EXPECT_EQ(fixture.state.uploadCopies, 1);
  EXPECT_EQ(fixture.resolver->EntryCount(), 1U);
  EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(a.Identity()));
  // A metadata-only view does not authenticate arbitrary recovered bytes.
  auto pixels = std::make_shared<std::vector<uint8_t>>(b.Pixels().begin(), b.Pixels().end());
  auto payload = std::shared_ptr<const uint8_t>(pixels, pixels->data());
  EXPECT_EQ(fixture.resolver->ResolveRecovered(
                std::make_shared<const VulkanGuiTextureSourceSnapshot>(metadata),
                payload, pixels->size()).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageCreates, 1);
  ASSERT_TRUE(fixture.resolver->RetireSource(b.Identity()));
  EXPECT_EQ(fixture.resolver->Resolve(metadata).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiTextureResolverTest, AuthenticatedMetadataUploadsWithoutOriginalPixels)
{
  Fixture fixture;
  auto source = fixture.Source();
  auto storage = std::make_shared<std::vector<uint8_t>>(source.Pixels().begin(),
                                                        source.Pixels().end());
  auto metadata = source.AuthenticatedMetadata();
  ASSERT_TRUE(metadata);
  EXPECT_FALSE(metadata->HasDecodedPixels());
  const auto id = source.Identity();
  source = {};
  auto payload = std::shared_ptr<const uint8_t>(storage, storage->data());
  auto snapshot = std::make_shared<const VulkanGuiTextureSourceSnapshot>(*metadata);
  EXPECT_EQ(fixture.resolver->Resolve(snapshot).status, VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);
  ASSERT_EQ(fixture.resolver->ResolveRecovered(snapshot, payload, storage->size()).status,
            VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.state.uploadCopies, 1);
  EXPECT_TRUE(std::equal(storage->begin(), storage->end(), fixture.state.mapped.begin()));
  fixture.Complete();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(id));
  EXPECT_EQ(fixture.resolver->Resolve(snapshot).status, VulkanGuiTextureResolveStatus::READY);
}

TEST(VulkanGuiTextureResolverTest, AuthenticatedMetadataRejectsAlteredAndRetiredPayloads)
{
  Fixture fixture;
  auto source = fixture.Source();
  auto storage = std::make_shared<std::vector<uint8_t>>(source.Pixels().begin(),
                                                        source.Pixels().end());
  auto metadata = source.AuthenticatedMetadata();
  ASSERT_TRUE(metadata);
  source = {};
  auto snapshot = std::make_shared<const VulkanGuiTextureSourceSnapshot>(*metadata);
  auto payload = std::shared_ptr<const uint8_t>(storage, storage->data());
  (*storage)[0] ^= 1;
  EXPECT_EQ(fixture.resolver->ResolveRecovered(snapshot, payload, storage->size()).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  (*storage)[0] ^= 1;
  EXPECT_EQ(fixture.resolver->ResolveRecovered(snapshot, payload, storage->size() - 1).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageCreates, 0);
  ASSERT_TRUE(fixture.resolver->ResolveRecovered(snapshot, payload, storage->size()).status ==
              VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(snapshot->Identity()));
  EXPECT_EQ(fixture.resolver->ResolveRecovered(snapshot, payload, storage->size()).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  fixture.Complete();
  static_cast<void>(fixture.resolver->Poll());
  EXPECT_FALSE(fixture.resolver->HasReadyUploadWitness(snapshot->Identity()));
}

TEST(VulkanGuiTextureResolverTest, PendingAndReadyUploadDoNotRetainCpuSnapshot)
{
  Fixture fixture;
  auto source = std::make_shared<const VulkanGuiTextureSourceSnapshot>(fixture.Source());
  auto metadata = source->WithoutDecodedPixels();
  std::weak_ptr<const VulkanGuiTextureSourceSnapshot> lifetime = source;
  auto pending = fixture.resolver->ResolveForDraw(source);
  ASSERT_EQ(pending.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(pending.dependencyLease.IsValid());
  source.reset();
  EXPECT_TRUE(lifetime.expired());
  EXPECT_EQ(fixture.state.uploadCopies, 1);
  pending.dependencyLease = {};
  fixture.Complete();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(metadata.Identity()));
  EXPECT_EQ(fixture.resolver->Resolve(metadata).status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.state.uploadCopies, 1);
}

TEST(VulkanGuiTextureResolverTest, QualificationEvictionRespectsLeasesAndPreservesIdentity)
{
  Fixture fixture(2, 8192);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  auto metadata = a.AuthenticatedMetadata();
  ASSERT_TRUE(metadata);
  const auto id = a.Identity();
  ASSERT_EQ(fixture.resolver->Resolve(a).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_FALSE(fixture.resolver->EvictForRecoveryQualification(id));
  fixture.Complete();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::READY);
  {
    const auto leased = fixture.resolver->Resolve(a);
    ASSERT_TRUE(leased.lease.IsValid());
    EXPECT_FALSE(fixture.resolver->EvictForRecoveryQualification(id));
    EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(id));
  }
  ASSERT_TRUE(fixture.resolver->EvictForRecoveryQualification(id));
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 0U);
  EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(b.Identity()));
  EXPECT_EQ(fixture.resolver->Resolve(*metadata).status,
            VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);
  EXPECT_EQ(fixture.state.uploadCopies, 2);
  auto storage = std::make_shared<std::vector<uint8_t>>(a.Pixels().begin(), a.Pixels().end());
  auto pixels = std::shared_ptr<const uint8_t>(storage, storage->data());
  ASSERT_EQ(fixture.resolver->ResolveRecovered(
                std::make_shared<const VulkanGuiTextureSourceSnapshot>(*metadata),
                pixels, storage->size()).status,
            VulkanGuiTextureResolveStatus::PENDING);
  fixture.Complete();
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(id));
  EXPECT_EQ(fixture.state.uploadCopies, 3);
  ASSERT_TRUE(fixture.resolver->RetireSource(id));
  EXPECT_FALSE(fixture.resolver->EvictForRecoveryQualification(id));
  EXPECT_EQ(fixture.resolver->Resolve(*metadata).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiTextureResolverTest, QualificationEvictionDropsOnlyExactResidentImage)
{
  Fixture fixture(1, 8192);
  fixture.state.imageAllocationBytes = 4096;
  const auto a = fixture.Source();
  const auto b = fixture.Source();
  const auto c = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(a), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.CompleteUpload(b), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.CompleteUpload(c), VulkanGuiTextureResolverPollStatus::READY);
  ASSERT_EQ(fixture.resolver->ResidentImageBytes(), 8192U);
  ASSERT_TRUE(fixture.resolver->EvictForRecoveryQualification(a.Identity()));
  EXPECT_EQ(fixture.resolver->ResidentImageBytes(), 4096U);
  EXPECT_EQ(fixture.resolver->Resolve(a.WithoutDecodedPixels()).status,
            VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);
  EXPECT_FALSE(fixture.resolver->EvictForRecoveryQualification(a.Identity()));
  EXPECT_TRUE(fixture.resolver->HasReadyUploadWitness(c.Identity()));
  EXPECT_EQ(fixture.resolver->Resolve(b.WithoutDecodedPixels()).status,
            VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.state.uploadCopies, 3);
}
