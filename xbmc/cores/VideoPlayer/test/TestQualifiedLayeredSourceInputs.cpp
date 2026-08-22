/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/QualifiedLayeredSourceInputs.h"

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"

extern "C"
{
#include <libavutil/buffer.h>
}

#include <gtest/gtest.h>

#include <memory>
#include <vector>

namespace
{
enum class ReleaseEvent
{
  ENHANCEMENT,
  PRIMARY,
};

class CTrackingPool final : public IVideoBufferPool
{
public:
  explicit CTrackingPool(std::vector<ReleaseEvent>& events) : m_events(events) {}

  CVideoBuffer* Get() override { return nullptr; }
  void Return(int) override { m_events.emplace_back(ReleaseEvent::PRIMARY); }

private:
  std::vector<ReleaseEvent>& m_events;
};

class CTrackingVideoBuffer final : public CVideoBuffer
{
public:
  explicit CTrackingVideoBuffer(std::shared_ptr<CTrackingPool> pool) : CVideoBuffer(1)
  {
    Acquire(std::move(pool));
  }
};

void ReleaseEnhancement(void* opaque, uint8_t* data)
{
  static_cast<std::vector<ReleaseEvent>*>(opaque)->emplace_back(ReleaseEvent::ENHANCEMENT);
  delete[] data;
}

std::shared_ptr<const SecondaryVideoContributorFrame> MakeEnhancement(
    SourceContributorIdentity identity,
    std::vector<ReleaseEvent>& events,
    uint32_t decoderEpoch = 0)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  EXPECT_NE(frame, nullptr);
  if (!frame)
    return {};

  frame->buf[0] = av_buffer_create(new uint8_t[1], 1, ReleaseEnhancement, &events, 0);
  EXPECT_NE(frame->buf[0], nullptr);
  if (!frame->buf[0])
    return {};

  auto result = SecondaryVideoContributorFrame::Create(identity, std::move(frame), {}, std::nullopt,
                                                        decoderEpoch);
  EXPECT_TRUE(result.IsCreated());
  if (!result.IsCreated())
    return {};

  return std::make_shared<SecondaryVideoContributorFrame>(std::move(*result.contributor));
}

void PopulatePrimary(VideoPicture& picture,
                     CVideoBuffer& resource,
                     SourceContributorIdentity identity)
{
  picture.videoBuffer = &resource;
  picture.sourceContributorIdentity = identity;
  picture.identity = {3, 5, identity.timelineGeneration};
}
} // unnamed namespace

TEST(TestQualifiedLayeredSourceInputs, BaseLayerOnlyRetainsExactPrimaryResource)
{
  std::vector<ReleaseEvent> events;
  auto pool = std::make_shared<CTrackingPool>(events);
  auto resource = std::make_unique<CTrackingVideoBuffer>(pool);
  VideoPicture primary;
  PopulatePrimary(primary, *resource, {101, 7});

  auto result = KODI::VIDEO::QualifiedLayeredSourceInputs::Create(primary, 7);
  ASSERT_TRUE(result.IsCreated());
  ASSERT_TRUE(result.inputs);
  EXPECT_EQ(result.status, KODI::VIDEO::QualifiedLayeredSourceInputsStatus::CREATED_PRIMARY_ONLY);
  EXPECT_EQ(result.inputs->PrimaryIdentity(), (SourceContributorIdentity{101, 7}));
  EXPECT_FALSE(result.inputs->EnhancementIdentity());
  EXPECT_TRUE(result.inputs->IsPrimaryOnly());
  EXPECT_TRUE(result.inputs->RetainsPrimaryResource());
  EXPECT_FALSE(result.inputs->RetainsEnhancementResource());
}

TEST(TestQualifiedLayeredSourceInputs, ExactPackedEnhancementRetainsBothSourceResources)
{
  std::vector<ReleaseEvent> events;
  auto pool = std::make_shared<CTrackingPool>(events);
  auto resource = std::make_unique<CTrackingVideoBuffer>(pool);
  VideoPicture primary;
  PopulatePrimary(primary, *resource, {102, 8});
  primary.enhancementContributor = MakeEnhancement({102, 8}, events, 3);
  ASSERT_TRUE(primary.enhancementContributor);

  auto result = KODI::VIDEO::QualifiedLayeredSourceInputs::Create(primary, 8);
  ASSERT_TRUE(result.IsCreated());
  ASSERT_TRUE(result.inputs);
  EXPECT_EQ(result.status, KODI::VIDEO::QualifiedLayeredSourceInputsStatus::CREATED_LAYERED);
  EXPECT_EQ(result.inputs->PrimaryIdentity(), (SourceContributorIdentity{102, 8}));
  EXPECT_EQ(result.inputs->EnhancementIdentity(),
            (std::optional<SourceContributorIdentity>{SourceContributorIdentity{102, 8}}));
  EXPECT_TRUE(result.inputs->HasEnhancement());
  EXPECT_TRUE(result.inputs->RetainsPrimaryResource());
  EXPECT_TRUE(result.inputs->RetainsEnhancementResource());
  EXPECT_EQ(result.inputs->EnhancementImportOwner(), primary.enhancementContributor);
  EXPECT_EQ(result.inputs->EnhancementDecoderEpoch(), 3U);
}

TEST(TestQualifiedLayeredSourceInputs, MismatchedEnhancementIsRejectedWithoutCapturingResources)
{
  std::vector<ReleaseEvent> events;
  auto pool = std::make_shared<CTrackingPool>(events);
  auto resource = std::make_unique<CTrackingVideoBuffer>(pool);
  VideoPicture primary;
  PopulatePrimary(primary, *resource, {103, 9});
  primary.enhancementContributor = MakeEnhancement({104, 9}, events);
  ASSERT_TRUE(primary.enhancementContributor);

  const auto result = KODI::VIDEO::QualifiedLayeredSourceInputs::Create(primary, 9);
  EXPECT_EQ(result.status, KODI::VIDEO::QualifiedLayeredSourceInputsStatus::MISMATCHED_ENHANCEMENT);
  EXPECT_FALSE(result.inputs);
}

TEST(TestQualifiedLayeredSourceInputs, StaleTimelineIsRejectedWithoutCapturingResources)
{
  std::vector<ReleaseEvent> events;
  auto pool = std::make_shared<CTrackingPool>(events);
  auto resource = std::make_unique<CTrackingVideoBuffer>(pool);
  VideoPicture primary;
  PopulatePrimary(primary, *resource, {105, 10});

  const auto result = KODI::VIDEO::QualifiedLayeredSourceInputs::Create(primary, 11);
  EXPECT_EQ(result.status, KODI::VIDEO::QualifiedLayeredSourceInputsStatus::STALE_TIMELINE);
  EXPECT_FALSE(result.inputs);
}

TEST(TestQualifiedLayeredSourceInputs, RetainedEnhancementReleasesBeforePrimaryResource)
{
  std::vector<ReleaseEvent> events;
  auto pool = std::make_shared<CTrackingPool>(events);
  auto resource = std::make_unique<CTrackingVideoBuffer>(pool);
  VideoPicture primary;
  PopulatePrimary(primary, *resource, {106, 12});
  auto enhancement = MakeEnhancement({106, 12}, events);
  ASSERT_TRUE(enhancement);
  primary.enhancementContributor = enhancement;

  auto result = KODI::VIDEO::QualifiedLayeredSourceInputs::Create(primary, 12);
  ASSERT_TRUE(result.IsCreated());
  {
    auto inputs = std::move(*result.inputs);
    primary.Reset();
    enhancement.reset();
    EXPECT_TRUE(events.empty());
  }
  ASSERT_EQ(events.size(), 2U);
  EXPECT_EQ(events[0], ReleaseEvent::ENHANCEMENT);
  EXPECT_EQ(events[1], ReleaseEvent::PRIMARY);
}
