/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoPlayerVideo.h"

#include <gtest/gtest.h>

namespace
{
struct OutputStages
{
  bool configured{false};
  bool policyResolved{false};
  bool reserved{false};
  bool submitted{false};
};

OutputStages ApplyRecoveryOrdering(bool forceNextPicture,
                                   double recoveryBoundaryPts,
                                   double picturePts)
{
  OutputStages stages;
  if (IsStaleRecoveryPicture(forceNextPicture, recoveryBoundaryPts, picturePts))
    return stages;

  stages.configured = true;
  stages.policyResolved = true;
  stages.reserved = true;
  stages.submitted = true;
  return stages;
}
} // namespace

TEST(TestVideoPlayerVideoRecovery, StaleForceNextStopsBeforeConfigurationAndSubmission)
{
  const auto stages = ApplyRecoveryOrdering(true, 100.0, 99.0);

  EXPECT_FALSE(stages.configured);
  EXPECT_FALSE(stages.policyResolved);
  EXPECT_FALSE(stages.reserved);
  EXPECT_FALSE(stages.submitted);
}

TEST(TestVideoPlayerVideoRecovery, BoundaryFrameMayConfigureAndSubmit)
{
  const auto stages = ApplyRecoveryOrdering(true, 100.0, 100.0);

  EXPECT_TRUE(stages.configured);
  EXPECT_TRUE(stages.policyResolved);
  EXPECT_TRUE(stages.reserved);
  EXPECT_TRUE(stages.submitted);
}

TEST(TestVideoPlayerVideoRecovery, LaterRecoveryFrameMayConfigureAndSubmit)
{
  const auto stages = ApplyRecoveryOrdering(true, 100.0, 101.0);

  EXPECT_TRUE(stages.configured);
  EXPECT_TRUE(stages.submitted);
}

TEST(TestVideoPlayerVideoRecovery, NormalOutputOrderingIsUnchanged)
{
  const auto stages = ApplyRecoveryOrdering(false, 100.0, 99.0);

  EXPECT_TRUE(stages.configured);
  EXPECT_TRUE(stages.policyResolved);
  EXPECT_TRUE(stages.reserved);
  EXPECT_TRUE(stages.submitted);
}
