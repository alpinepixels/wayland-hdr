/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/GuiSdrPeakLuminance.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;

TEST(TestGuiSdrPeakLuminance, UsesRequestedValidSystemValue)
{
  const auto result = ResolveGuiSdrPeakLuminance(true, 250.0F, 40);
  EXPECT_EQ(result.source, GuiSdrPeakSource::SYSTEM);
  EXPECT_FLOAT_EQ(result.nits, 250.0F);
  EXPECT_FLOAT_EQ(result.normalizedPq, 0.025F);
}

TEST(TestGuiSdrPeakLuminance, UsesDesktopHdrUserScaleWhenSystemValueIsUnavailable)
{
  const auto result = ResolveGuiSdrPeakLuminance(true, std::nullopt, 40);
  EXPECT_EQ(result.source, GuiSdrPeakSource::USER_SETTING);
  EXPECT_FLOAT_EQ(result.nits, 80.0F * std::exp(0.025257F * 40));
  EXPECT_FLOAT_EQ(result.normalizedPq, result.nits / 10000.0F);
}

TEST(TestGuiSdrPeakLuminance, UserSelectionOverridesAvailableSystemValue)
{
  const auto result = ResolveGuiSdrPeakLuminance(false, 250.0F, 20);
  EXPECT_EQ(result.source, GuiSdrPeakSource::USER_SETTING);
  EXPECT_FLOAT_EQ(result.nits, 80.0F * std::exp(0.025257F * 20));
}

TEST(TestGuiSdrPeakLuminance, IntegerSettingPercentagesResolveToCanonicalReferenceWhite)
{
  const auto initial = ResolveGuiSdrPeakLuminance(false, std::nullopt, 37);
  const auto changed = ResolveGuiSdrPeakLuminance(false, std::nullopt, 45);

  EXPECT_EQ(initial.source, GuiSdrPeakSource::USER_SETTING);
  EXPECT_NEAR(initial.nits, 203.6770466F, 0.0001F);
  EXPECT_EQ(changed.source, GuiSdrPeakSource::USER_SETTING);
  EXPECT_NEAR(changed.nits, 249.2837073F, 0.0001F);
  EXPECT_NE(initial.nits, changed.nits);
}

TEST(TestGuiSdrPeakLuminance, InvalidInputsUseBt2408Fallback)
{
  const auto result = ResolveGuiSdrPeakLuminance(true, -1.0F, 101);
  EXPECT_EQ(result.source, GuiSdrPeakSource::FALLBACK);
  EXPECT_FLOAT_EQ(result.nits, 203.0F);
  EXPECT_FLOAT_EQ(result.normalizedPq, 203.0F / 10000.0F);
}
