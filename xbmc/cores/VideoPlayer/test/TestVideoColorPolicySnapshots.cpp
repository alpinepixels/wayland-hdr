/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "utils/HDRCapabilities.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoColorPolicySnapshots Candidate()
{
  VideoColorPolicySnapshots candidate;
  candidate.renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  candidate.display.pqBt2020 = true;
  candidate.settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  candidate.settings.toneMapParameter = 0.75F;
  return candidate;
}
} // namespace

TEST(TestVideoColorPolicySnapshots, InitialAndUnchangedPublicationPreserveGenerations)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());
  EXPECT_EQ(initial.renderer.generation, 1U);
  EXPECT_EQ(initial.display.generation, 1U);
  EXPECT_EQ(initial.settings.generation, 1U);
  EXPECT_TRUE(initial.HasValidGenerations());

  auto identical = Candidate();
  identical.renderer.generation = 99;
  identical.display.generation = 98;
  identical.settings.generation = 97;
  const auto repeated = owner.Publish(identical);
  EXPECT_EQ(repeated.renderer.generation, 1U);
  EXPECT_EQ(repeated.display.generation, 1U);
  EXPECT_EQ(repeated.settings.generation, 1U);
}

TEST(TestVideoColorPolicySnapshots, ConservativePqDisplayPublishesNamedTargetPeak)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  const auto display = MakeConservativeDisplayColorCapabilities(capabilities, true);
  ASSERT_TRUE(display.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*display.peakLuminanceNits, CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS);
  EXPECT_FALSE(display.minimumLuminanceNits);
  EXPECT_EQ(display.luminanceSource, HdrOutputLuminanceSource::PLATFORM_FALLBACK);
}

TEST(TestVideoColorPolicySnapshots, DisplayLuminanceChangeAdvancesOnlyDisplayGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  auto candidate = Candidate();
  candidate.display.hdrEnabled = true;
  candidate.display.peakLuminanceNits = 750.0F;
  candidate.display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  const auto initial = owner.Publish(candidate);

  candidate.display.peakLuminanceNits = 1000.0F;
  const auto changed = owner.Publish(candidate);
  EXPECT_EQ(changed.renderer.generation, initial.renderer.generation);
  EXPECT_EQ(changed.display.generation, initial.display.generation + 1);
  EXPECT_EQ(changed.settings.generation, initial.settings.generation);
}

TEST(TestVideoColorPolicySnapshots, ComponentsAdvanceIndependentlyAndAtomically)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());

  auto rendererChange = Candidate();
  rendererChange.renderer.pqToneMapping = true;
  const auto renderer = owner.Publish(rendererChange);
  EXPECT_EQ(renderer.renderer.generation, 2U);
  EXPECT_EQ(renderer.display.generation, initial.display.generation);
  EXPECT_EQ(renderer.settings.generation, initial.settings.generation);

  auto displayChange = rendererChange;
  displayChange.display.hdrEnabled = true;
  const auto display = owner.Publish(displayChange);
  EXPECT_EQ(display.renderer.generation, renderer.renderer.generation);
  EXPECT_EQ(display.display.generation, 2U);
  EXPECT_EQ(display.settings.generation, renderer.settings.generation);

  auto settingsChange = displayChange;
  settingsChange.settings.toneMapParameter = 1.25F;
  const auto settings = owner.Publish(settingsChange);
  EXPECT_EQ(settings.renderer.generation, display.renderer.generation);
  EXPECT_EQ(settings.display.generation, display.display.generation);
  EXPECT_EQ(settings.settings.generation, 2U);

  auto allChange = settingsChange;
  allChange.renderer.hlg = HlgProcessingCapability::CONVERT_TO_SDR;
  allChange.display.pqBt2020 = false;
  allChange.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;
  const auto all = owner.Publish(allChange);
  EXPECT_EQ(all.renderer.generation, 3U);
  EXPECT_EQ(all.display.generation, 3U);
  EXPECT_EQ(all.settings.generation, 3U);
}

TEST(TestVideoColorPolicySnapshots, NormalizationAvoidsMeaninglessSettingsGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  auto first = Candidate();
  first.settings.toneMapMethod = VideoToneMapMethod::OFF;
  first.settings.toneMapParameter = 0.5F;
  const auto initial = owner.Publish(first);

  auto equivalent = first;
  equivalent.settings.toneMapParameter = 4.0F;
  const auto repeated = owner.Publish(equivalent);
  EXPECT_EQ(repeated.settings.generation, initial.settings.generation);
  EXPECT_FLOAT_EQ(repeated.settings.toneMapParameter, 1.0F);
}

TEST(TestVideoColorPolicySnapshots, GenerationOverflowCannotPublishZeroOrDuplicate)
{
  EXPECT_EQ(NextSemanticGeneration(0), 1U);
  EXPECT_EQ(NextSemanticGeneration(41), 42U);
  EXPECT_THROW((void)NextSemanticGeneration(std::numeric_limits<uint64_t>::max()),
               std::overflow_error);
}

TEST(TestVideoColorPolicySnapshots, SemanticEqualityIgnoresGeneration)
{
  auto left = Candidate();
  auto right = left;
  left.renderer.generation = 1;
  right.renderer.generation = 99;
  left.display.generation = 2;
  right.display.generation = 98;
  left.settings.generation = 3;
  right.settings.generation = 97;
  EXPECT_TRUE(HasSameRendererColorCapabilities(left.renderer, right.renderer));
  EXPECT_TRUE(HasSameDisplayColorCapabilities(left.display, right.display));
  EXPECT_TRUE(HasSameVideoColorPolicySettings(left.settings, right.settings));
}

TEST(TestVideoColorPolicySnapshots, ConservativeDisplayAdapterDoesNotOverclaimNativeOutput)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  capabilities.SetHLG();
  capabilities.SetHDR10Plus();
  capabilities.SetDolbyVision();

  const auto display = MakeConservativeDisplayColorCapabilities(capabilities, true);
  EXPECT_TRUE(display.hdrEnabled);
  EXPECT_TRUE(display.pqBt2020);
  EXPECT_EQ(display.hlg, HlgOutputCapability::NONE);
  EXPECT_FALSE(display.hdr10Plus);
  EXPECT_FALSE(display.nativeDolbyVision);
  ASSERT_TRUE(display.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*display.peakLuminanceNits, CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS);
  EXPECT_EQ(display.luminanceSource, HdrOutputLuminanceSource::PLATFORM_FALLBACK);
}

TEST(TestVideoColorPolicySnapshots, HdrPolicyCanPrecedeSurfaceActivation)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  EXPECT_TRUE(IsHdrPolicyOutputEnabled(capabilities, false, true));
  EXPECT_TRUE(IsHdrPolicyOutputEnabled(capabilities, true, false));
  EXPECT_FALSE(IsHdrPolicyOutputEnabled(capabilities, false, false));

  CHDRCapabilities sdrCapabilities;
  EXPECT_FALSE(IsHdrPolicyOutputEnabled(sdrCapabilities, false, true));
}
