#include "PresentationTargetAuthority.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
PresentationTargetOutputProjection SdrProjection()
{
  return {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
          OutputColorRange::FULL, OutputEncoding::SDR_BT709};
}

PresentationTargetFormatAlphaRequirements Requirements()
{
  return {PresentationTargetComponentModel::RGB,
          PresentationTargetPrecisionRequirement::UNKNOWN,
          PresentationTargetAlphaRequirement::UNKNOWN};
}

PresentationTargetIdentity Identity(uint64_t value)
{
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{value},
      KODI::WINDOWING::PresentationDrawableGeneration{value}, SdrProjection(), Requirements());
}
} // namespace

TEST(TestPresentationTargetAuthority, ExistsBeforeRenderManagerParticipation)
{
  PresentationTargetAuthority authority;
  EXPECT_TRUE(authority.Snapshot().IsUnavailable());

  const auto generation = authority.BeginPreparing(Identity(1));
  ASSERT_TRUE(generation);
  EXPECT_EQ(authority.Snapshot().preparing->generation, *generation);
}

TEST(TestPresentationTargetAuthority, GenerationContinuesAcrossOwnerParticipation)
{
  PresentationTargetAuthority authority;
  const auto first = authority.BeginPreparing(Identity(1));
  ASSERT_TRUE(first);
  ASSERT_EQ(authority.Activate(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(authority.BeginRetirement(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(authority.MarkTerminal(*first), PresentationTargetCoordinatorResult::ACCEPTED);

  const auto successor = authority.BeginPreparing(Identity(2));
  ASSERT_TRUE(successor);
  EXPECT_GT(successor->value, first->value);
}

TEST(TestPresentationTargetAuthority, DestructionOfParticipantDoesNotResetAuthority)
{
  PresentationTargetAuthority authority;
  const auto generation = authority.BeginPreparing(Identity(1));
  ASSERT_TRUE(generation);
  {
    // Models a RenderManager lifetime borrowing, rather than owning, the authority.
    auto snapshot = authority.Snapshot();
    ASSERT_TRUE(snapshot.preparing);
  }
  EXPECT_TRUE(authority.Snapshot().preparing);
  EXPECT_EQ(authority.Snapshot().preparing->generation, *generation);
}
