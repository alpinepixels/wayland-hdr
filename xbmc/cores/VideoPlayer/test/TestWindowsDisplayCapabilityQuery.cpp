/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/windows/DisplayCapabilityQuery.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WINDOWS;

TEST(TestWindowsDisplayCapabilityQuery, CurrentSdrOutputIsAnAvailableFalseResult)
{
  const auto query = MakeDxgiDisplayCapabilityQuery({});
  EXPECT_EQ(query.status, DisplayCapabilityQueryStatus::AVAILABLE);
  EXPECT_FALSE(query.capabilities.SupportsHDR10());
  ASSERT_TRUE(query.minimumLuminanceNits);
  EXPECT_FLOAT_EQ(*query.minimumLuminanceNits, 0.0F);
  EXPECT_FALSE(query.peakLuminanceNits);
}

TEST(TestWindowsDisplayCapabilityQuery, CurrentPqBt2020MapsOnlyCurrentOutputFacts)
{
  DxgiCurrentOutputCapabilityFacts facts;
  facts.colorSpace = DxgiCurrentOutputColorSpace::PQ_BT2020;
  facts.minimumLuminanceNits = 0.005F;
  facts.maximumLuminanceNits = 1000.0F;
  facts.maximumFullFrameLuminanceNits = 400.0F;

  const auto query = MakeDxgiDisplayCapabilityQuery(facts);
  EXPECT_EQ(query.status, DisplayCapabilityQueryStatus::AVAILABLE);
  EXPECT_TRUE(query.capabilities.SupportsHDR10());
  ASSERT_TRUE(query.minimumLuminanceNits);
  EXPECT_FLOAT_EQ(*query.minimumLuminanceNits, 0.005F);
  ASSERT_TRUE(query.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*query.peakLuminanceNits, 1000.0F);
}

TEST(TestWindowsDisplayCapabilityQuery, QueryAuthorityIsNotInferredFromFacts)
{
  const DisplayCapabilityQuery notQueried{DisplayCapabilityQueryStatus::NOT_QUERIED};
  const DisplayCapabilityQuery unsupported{DisplayCapabilityQueryStatus::UNSUPPORTED};

  EXPECT_FALSE(notQueried.capabilities.SupportsHDR10());
  EXPECT_FALSE(unsupported.capabilities.SupportsHDR10());
  EXPECT_NE(notQueried.status, unsupported.status);
}

TEST(TestWindowsDisplayCapabilityQuery, DxgiQueryFailureIsExplicitlyReported)
{
  const auto query = MakeDxgiDisplayCapabilityQueryFailure();
  EXPECT_EQ(query.status, DisplayCapabilityQueryStatus::QUERY_FAILED);
  EXPECT_FALSE(query.capabilities.SupportsHDR10());
}
