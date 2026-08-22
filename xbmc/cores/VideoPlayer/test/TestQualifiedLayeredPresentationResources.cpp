/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/QualifiedLayeredPresentationResources.h"

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"

extern "C"
{
#include <libavutil/frame.h>
}

#include <gtest/gtest.h>

#include <memory>
#include <type_traits>
#include <utility>

namespace
{
class CTestVideoBufferPool final : public IVideoBufferPool
{
public:
  CVideoBuffer* Get() override { return nullptr; }
  void Return(int) override {}
};

class CTestVideoBuffer final : public CVideoBuffer
{
public:
  explicit CTestVideoBuffer(std::shared_ptr<CTestVideoBufferPool> pool) : CVideoBuffer(1)
  {
    Acquire(std::move(pool));
  }
};

std::shared_ptr<const SecondaryVideoContributorFrame> MakeEnhancement(
    SourceContributorIdentity identity)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  EXPECT_NE(frame, nullptr);
  if (!frame)
    return {};

  auto result = SecondaryVideoContributorFrame::Create(identity, std::move(frame), {}, std::nullopt);
  EXPECT_TRUE(result.IsCreated());
  if (!result.IsCreated())
    return {};

  return std::make_shared<SecondaryVideoContributorFrame>(std::move(*result.contributor));
}

void PopulatePrimary(VideoPicture& picture,
                     CVideoBuffer& resource,
                     SourceContributorIdentity sourceIdentity,
                     VideoPictureIdentity presentationIdentity)
{
  picture.videoBuffer = &resource;
  picture.sourceContributorIdentity = sourceIdentity;
  picture.identity = presentationIdentity;
}

KODI::VIDEO::QualifiedLayeredSourceInputs MakeQualifiedInputs(
    VideoPicture& primary, uint64_t activeTimelineGeneration)
{
  auto result = KODI::VIDEO::QualifiedLayeredSourceInputs::Create(primary,
                                                                    activeTimelineGeneration);
  EXPECT_TRUE(result.IsCreated());
  return std::move(*result.inputs);
}

static_assert(
    std::is_same_v<decltype(std::declval<
                                 const KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources&>()
                                 .SourceInputs()),
                   const KODI::VIDEO::QualifiedLayeredSourceInputs&>);
static_assert(std::is_same_v<decltype(std::declval<
                                           const KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources&>()
                                           .Resources()),
                             const KODI::VIDEO::LIBPLACEBO::PresentationResourceSet&>);
static_assert(!std::is_convertible_v<const KODI::VIDEO::QualifiedLayeredSourceInputs&, const AVFrame*>);
static_assert(!std::is_convertible_v<
              const KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources&, const AVFrame*>);
} // unnamed namespace

TEST(TestQualifiedLayeredPresentationResources, ExactPackedEnhancementSurvivesAsAnOpaqueLease)
{
  auto pool = std::make_shared<CTestVideoBufferPool>();
  CTestVideoBuffer primaryResource{pool};
  VideoPicture primary;
  const SourceContributorIdentity sourceIdentity{301, 17};
  const VideoPictureIdentity presentationIdentity{9, 23, 17};
  PopulatePrimary(primary, primaryResource, sourceIdentity, presentationIdentity);
  primary.enhancementContributor = MakeEnhancement(sourceIdentity);
  ASSERT_TRUE(primary.enhancementContributor);

  auto prepared = KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources::Create(
      MakeQualifiedInputs(primary, 17), presentationIdentity, {2, 41}, {{501, 8}});

  ASSERT_TRUE(prepared.IsCreated());
  ASSERT_TRUE(prepared.prepared);
  EXPECT_EQ(prepared.status,
            KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResourcesStatus::CREATED_LAYERED);
  EXPECT_EQ(prepared.prepared->SourceInputs().PrimaryIdentity(), sourceIdentity);
  EXPECT_EQ(prepared.prepared->SourceInputs().EnhancementIdentity(),
            (std::optional<SourceContributorIdentity>{sourceIdentity}));
  ASSERT_EQ(prepared.prepared->Resources().auxiliaryResources.size(), 1U);
  const auto& enhancement = prepared.prepared->Resources().auxiliaryResources.front();
  EXPECT_EQ(enhancement.role,
            KODI::VIDEO::LIBPLACEBO::PresentationResourceRole::ENHANCEMENT_LAYER);
  EXPECT_FALSE(enhancement.primaryHandle);
  EXPECT_EQ(enhancement.auxiliaryIdentity,
            (std::optional<KODI::VIDEO::LIBPLACEBO::PresentationResourceLeaseIdentity>{{501, 8}}));
}

TEST(TestQualifiedLayeredPresentationResources, MissingEnhancementLeaseFailsClosed)
{
  auto pool = std::make_shared<CTestVideoBufferPool>();
  CTestVideoBuffer primaryResource{pool};
  VideoPicture primary;
  const SourceContributorIdentity sourceIdentity{302, 18};
  const VideoPictureIdentity presentationIdentity{9, 24, 18};
  PopulatePrimary(primary, primaryResource, sourceIdentity, presentationIdentity);
  primary.enhancementContributor = MakeEnhancement(sourceIdentity);
  ASSERT_TRUE(primary.enhancementContributor);

  const auto prepared = KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources::Create(
      MakeQualifiedInputs(primary, 18), presentationIdentity, {2, 42}, std::nullopt);

  EXPECT_EQ(prepared.status, KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResourcesStatus::MISSING_ENHANCEMENT_LEASE);
  EXPECT_FALSE(prepared.prepared);
}

TEST(TestQualifiedLayeredPresentationResources, StalePresentationTimelineFailsClosed)
{
  auto pool = std::make_shared<CTestVideoBufferPool>();
  CTestVideoBuffer primaryResource{pool};
  VideoPicture primary;
  const SourceContributorIdentity sourceIdentity{303, 19};
  PopulatePrimary(primary, primaryResource, sourceIdentity, {9, 25, 19});

  const auto prepared = KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources::Create(
      MakeQualifiedInputs(primary, 19), {9, 25, 20}, {2, 43}, std::nullopt);

  EXPECT_EQ(prepared.status,
            KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResourcesStatus::STALE_TIMELINE);
  EXPECT_FALSE(prepared.prepared);
}

TEST(TestQualifiedLayeredPresentationResources, PrimaryOnlyRetainsNoAuxiliaryFrameAccess)
{
  auto pool = std::make_shared<CTestVideoBufferPool>();
  CTestVideoBuffer primaryResource{pool};
  VideoPicture primary;
  const SourceContributorIdentity sourceIdentity{304, 20};
  const VideoPictureIdentity presentationIdentity{9, 26, 20};
  PopulatePrimary(primary, primaryResource, sourceIdentity, presentationIdentity);

  const auto prepared = KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources::Create(
      MakeQualifiedInputs(primary, 20), presentationIdentity, {2, 44}, std::nullopt);

  ASSERT_TRUE(prepared.IsCreated());
  ASSERT_TRUE(prepared.prepared);
  EXPECT_EQ(prepared.status, KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResourcesStatus::CREATED_PRIMARY_ONLY);
  EXPECT_TRUE(prepared.prepared->Resources().auxiliaryResources.empty());
  // The public bridge exposes provenance and opaque lease identities only;
  // neither it nor PresentationResourceSet exposes an AVFrame ownership API.
  EXPECT_EQ(prepared.prepared->SourceInputs().PrimaryIdentity(), sourceIdentity);
}
