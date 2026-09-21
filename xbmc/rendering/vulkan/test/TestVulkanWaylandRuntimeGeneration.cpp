#include "../VulkanRuntimeGenerationState.h"

#include <gtest/gtest.h>

#include <vector>

using KODI::RENDERING::VULKAN::VulkanRuntimeGenerationState;
using State = VulkanRuntimeGenerationState::State;
using Observation = VulkanRuntimeGenerationState::Observation;

TEST(VulkanWaylandRuntimeGenerationTest, InitialPublicationOpensAdmissionAtomically)
{
  VulkanRuntimeGenerationState owner;
  EXPECT_EQ(owner.CurrentState(), State::NO_RUNTIME);
  ASSERT_TRUE(owner.BeginInitialRealization());
  EXPECT_FALSE(owner.CanBeginRender(1));
  ASSERT_TRUE(owner.PublishInitial(1));
  EXPECT_TRUE(owner.CanBeginRender(1));
  EXPECT_EQ(owner.RuntimeInstanceGeneration(), 1u);
}

TEST(VulkanWaylandRuntimeGenerationTest, InvalidInitialGenerationFailsClosed)
{
  VulkanRuntimeGenerationState owner;
  EXPECT_TRUE(owner.BeginInitialRealization());
  EXPECT_FALSE(owner.PublishInitial(0));
  owner.Fail();
  EXPECT_EQ(owner.CurrentState(), State::UNAVAILABLE);
}

TEST(VulkanWaylandRuntimeGenerationTest, IdleReplacementTransitionsThroughQuiescence)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(10));
  EXPECT_EQ(owner.Observe(10), Observation::CURRENT);
  EXPECT_EQ(owner.Observe(11), Observation::QUIESCE_REQUIRED);
  EXPECT_EQ(owner.CurrentState(), State::QUIESCING);
  ASSERT_TRUE(owner.MarkQuiescent());
  EXPECT_EQ(owner.CurrentState(), State::REALIZING);
  ASSERT_TRUE(owner.CandidateIsCurrent(11));
  ASSERT_TRUE(owner.PublishReplacement(11));
  EXPECT_EQ(owner.CurrentState(), State::ACTIVE);
  EXPECT_EQ(owner.AdmittedGeneration(), 11u);
  EXPECT_EQ(owner.RuntimeInstanceGeneration(), 2u);
}

TEST(VulkanWaylandRuntimeGenerationTest, StaleGenerationClosesFrameAdmission)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(20));
  EXPECT_EQ(owner.Observe(21), Observation::QUIESCE_REQUIRED);
  EXPECT_FALSE(owner.CanBeginRender(20));
  EXPECT_FALSE(owner.CanBeginRender(21));
}

TEST(VulkanWaylandRuntimeGenerationTest, LatestGenerationCoalescesWhileDraining)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(30));
  EXPECT_EQ(owner.Observe(31), Observation::QUIESCE_REQUIRED);
  EXPECT_EQ(owner.Observe(32), Observation::PROGRESS_REQUIRED);
  ASSERT_TRUE(owner.MarkQuiescent());
  EXPECT_FALSE(owner.CandidateIsCurrent(31));
  EXPECT_TRUE(owner.CandidateIsCurrent(32));
  ASSERT_TRUE(owner.PublishReplacement(32));
  EXPECT_EQ(owner.AdmittedGeneration(), 32u);
}

TEST(VulkanWaylandRuntimeGenerationTest, StaleCandidateIsNeverPublished)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(40));
  EXPECT_EQ(owner.Observe(41), Observation::QUIESCE_REQUIRED);
  ASSERT_TRUE(owner.MarkQuiescent());
  owner.CandidateBecameStale(42);
  EXPECT_FALSE(owner.CandidateIsCurrent(41));
  EXPECT_FALSE(owner.PublishReplacement(41));
  EXPECT_EQ(owner.CurrentState(), State::REALIZING);
  EXPECT_TRUE(owner.CandidateIsCurrent(42));
  ASSERT_TRUE(owner.PublishReplacement(42));
}

TEST(VulkanWaylandRuntimeGenerationTest, RepeatedStalenessDoesNotSpinOrPublish)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(50));
  EXPECT_EQ(owner.Observe(51), Observation::QUIESCE_REQUIRED);
  ASSERT_TRUE(owner.MarkQuiescent());
  unsigned int attempts = 0;
  for (const uint64_t generation : {51u, 52u})
  {
    ++attempts;
    owner.CandidateBecameStale(generation + 1);
    EXPECT_FALSE(owner.PublishReplacement(generation));
  }
  EXPECT_EQ(attempts, 2u); // Each attempt is one caller-driven progression step.
  EXPECT_TRUE(owner.PublishReplacement(53));
  EXPECT_EQ(owner.AdmittedGeneration(), 53u);
}

TEST(VulkanWaylandRuntimeGenerationTest, FailedReplacementCannotResurrectOldGeneration)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(60));
  EXPECT_EQ(owner.Observe(61), Observation::QUIESCE_REQUIRED);
  ASSERT_TRUE(owner.MarkQuiescent());
  owner.Fail();
  EXPECT_EQ(owner.CurrentState(), State::UNAVAILABLE);
  EXPECT_FALSE(owner.CanBeginRender(60));
  EXPECT_FALSE(owner.PublishReplacement(61));
}

TEST(VulkanWaylandRuntimeGenerationTest, CandidatePublicationRequiresExactCurrentGeneration)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(70));
  EXPECT_EQ(owner.Observe(71), Observation::QUIESCE_REQUIRED);
  ASSERT_TRUE(owner.MarkQuiescent());
  EXPECT_FALSE(owner.PublishReplacement(70));
  EXPECT_FALSE(owner.PublishReplacement(72));
  EXPECT_TRUE(owner.PublishReplacement(71));
}

TEST(VulkanWaylandRuntimeGenerationTest, ShutdownWinsWhileQuiescing)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(80));
  EXPECT_EQ(owner.Observe(81), Observation::QUIESCE_REQUIRED);
  owner.RequestShutdown();
  EXPECT_EQ(owner.Observe(82), Observation::REJECTED);
  ASSERT_TRUE(owner.MarkQuiescent());
  EXPECT_EQ(owner.CurrentState(), State::NO_RUNTIME);
  EXPECT_FALSE(owner.PublishReplacement(81));
  EXPECT_TRUE(owner.ShutdownRequested());
}

TEST(VulkanWaylandRuntimeGenerationTest, ShutdownCannotBuildAfterQuiescence)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(90));
  EXPECT_EQ(owner.Observe(91), Observation::QUIESCE_REQUIRED);
  ASSERT_TRUE(owner.MarkQuiescent());
  owner.RequestShutdown();
  EXPECT_FALSE(owner.CandidateIsCurrent(91));
  EXPECT_FALSE(owner.PublishReplacement(91));
}

TEST(VulkanWaylandRuntimeGenerationTest, ShutdownBeforeInitialPublicationIsTerminal)
{
  VulkanRuntimeGenerationState owner;
  owner.RequestShutdown();
  EXPECT_FALSE(owner.BeginInitialRealization());
  EXPECT_FALSE(owner.PublishInitial(1));
  EXPECT_EQ(owner.CurrentState(), State::NO_RUNTIME);
}

TEST(VulkanWaylandRuntimeGenerationTest, BeginRenderRequiresActiveAndLatestGeneration)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(100));
  EXPECT_TRUE(owner.CanBeginRender(100));
  EXPECT_FALSE(owner.CanBeginRender(101));
  EXPECT_EQ(owner.Observe(101), Observation::QUIESCE_REQUIRED);
  EXPECT_FALSE(owner.CanBeginRender(100));
}

TEST(VulkanWaylandRuntimeGenerationTest, ShutdownClosesAdmissionImmediately)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(110));
  owner.RequestShutdown();
  EXPECT_FALSE(owner.CanBeginRender(110));
  EXPECT_EQ(owner.Observe(110), Observation::REJECTED);
}

TEST(VulkanWaylandRuntimeGenerationTest, RuntimeAndDrawableGenerationsRemainDistinct)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(120));
  EXPECT_EQ(owner.AdmittedGeneration(), 120u);
  EXPECT_EQ(owner.RuntimeInstanceGeneration(), 1u);
  EXPECT_EQ(owner.Observe(121), Observation::QUIESCE_REQUIRED);
  ASSERT_TRUE(owner.MarkQuiescent());
  ASSERT_TRUE(owner.PublishReplacement(121));
  EXPECT_EQ(owner.AdmittedGeneration(), 121u);
  EXPECT_EQ(owner.RuntimeInstanceGeneration(), 2u);
}

TEST(VulkanWaylandRuntimeGenerationTest, InvalidObservationsNeverOpenAdmission)
{
  VulkanRuntimeGenerationState owner;
  EXPECT_EQ(owner.Observe(0), Observation::REJECTED);
  EXPECT_FALSE(owner.CanBeginRender(0));
  EXPECT_EQ(owner.CurrentState(), State::NO_RUNTIME);
}

TEST(VulkanWaylandRuntimeGenerationTest, QuiescenceCannotBeInventedFromActiveState)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(130));
  EXPECT_FALSE(owner.MarkQuiescent());
  EXPECT_EQ(owner.CurrentState(), State::ACTIVE);
}

TEST(VulkanWaylandRuntimeGenerationTest, CandidateStalenessOnlyUpdatesRealizingState)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(140));
  owner.CandidateBecameStale(141);
  EXPECT_EQ(owner.LatestRequestedGeneration(), 140u);
  EXPECT_EQ(owner.CurrentState(), State::ACTIVE);
}

TEST(VulkanWaylandRuntimeGenerationTest, UnavailableOwnerRejectsFurtherObservation)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(150));
  owner.Fail();
  EXPECT_EQ(owner.Observe(151), Observation::REJECTED);
  EXPECT_FALSE(owner.CanBeginRender(150));
}

TEST(VulkanWaylandRuntimeGenerationTest, ShutdownFlagResetsOnlyAtNoRuntimeBoundary)
{
  VulkanRuntimeGenerationState owner;
  owner.RequestShutdown();
  owner.ResetShutdown();
  EXPECT_FALSE(owner.ShutdownRequested());
  ASSERT_TRUE(owner.PublishInitial(1));
  owner.RequestShutdown();
  owner.ResetShutdown();
  EXPECT_TRUE(owner.ShutdownRequested());
  owner.FinishShutdown();
  owner.ResetShutdown();
  EXPECT_FALSE(owner.ShutdownRequested());
}

TEST(VulkanWaylandRuntimeGenerationTest, FullReplacementTwiceResetsNoGenerationState)
{
  VulkanRuntimeGenerationState owner;
  ASSERT_TRUE(owner.PublishInitial(160));
  for (uint64_t generation : {161u, 162u})
  {
    EXPECT_EQ(owner.Observe(generation), Observation::QUIESCE_REQUIRED);
    ASSERT_TRUE(owner.MarkQuiescent());
    ASSERT_TRUE(owner.CandidateIsCurrent(generation));
    ASSERT_TRUE(owner.PublishReplacement(generation));
  }
  EXPECT_EQ(owner.CurrentState(), State::ACTIVE);
  EXPECT_EQ(owner.AdmittedGeneration(), 162u);
  EXPECT_EQ(owner.RuntimeInstanceGeneration(), 3u);
}
