/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "application/ApplicationPresentationPolicy.h"

#include <gtest/gtest.h>

using KODI::WINDOWING::RuntimeContentRequirement;
using KODI::WINDOWING::RuntimeOutputDomain;
using KODI::WINDOWING::RuntimeOutputParticipants;

TEST(TestApplicationPresentationPolicy, ResolvesGuiAndContentPreferences)
{
  struct Case
  {
    GuiOutputMode gui;
    RuntimeContentRequirement content;
    RuntimeOutputDomain domain;
    RuntimeOutputParticipants participants;
  };
  const Case cases[]{
      {GuiOutputMode::SDR, RuntimeContentRequirement::NONE, RuntimeOutputDomain::SDR,
       RuntimeOutputParticipants::GUI_ONLY},
      {GuiOutputMode::SDR, RuntimeContentRequirement::SDR, RuntimeOutputDomain::SDR,
       RuntimeOutputParticipants::VIDEO_GUI},
      {GuiOutputMode::SDR, RuntimeContentRequirement::HDR, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::VIDEO_GUI},
      {GuiOutputMode::HDR, RuntimeContentRequirement::NONE, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::GUI_ONLY},
      {GuiOutputMode::HDR, RuntimeContentRequirement::SDR, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::VIDEO_GUI},
      {GuiOutputMode::HDR, RuntimeContentRequirement::HDR, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::VIDEO_GUI},
  };

  for (const auto& test : cases)
  {
    const auto request = CApplicationPresentationPolicy::Resolve(test.gui, test.content, 7);
    EXPECT_TRUE(request.IsValid());
    EXPECT_EQ(request.generation, 7);
    EXPECT_EQ(request.domain, test.domain);
    EXPECT_EQ(request.participants, test.participants);
  }
}

TEST(TestApplicationPresentationPolicy, ProcessGuiOverrideTakesPrecedenceWithoutChangingSavedInput)
{
  EXPECT_EQ(CApplicationPresentationPolicy::ResolveStartupPreference(
                StartupGuiOverride::HDR, GuiOutputMode::SDR),
            GuiOutputMode::HDR);
  EXPECT_EQ(CApplicationPresentationPolicy::ResolveStartupPreference(
                StartupGuiOverride::SDR, GuiOutputMode::HDR),
            GuiOutputMode::SDR);
  EXPECT_EQ(CApplicationPresentationPolicy::ResolveStartupPreference(
                StartupGuiOverride::UNSPECIFIED, GuiOutputMode::HDR),
            GuiOutputMode::HDR);
}

TEST(TestApplicationPresentationPolicy, UnsupportedBackendNormalizesHdrPreferenceToSdr)
{
  CApplicationPresentationPolicy policy;

  const auto rejected = policy.SetGuiOutputMode(GuiOutputMode::HDR, false);
  EXPECT_EQ(rejected.normalizedGuiMode, GuiOutputMode::SDR);
  EXPECT_EQ(rejected.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_EQ(rejected.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_TRUE(rejected.changed);

  const auto repeated = policy.SetGuiOutputMode(GuiOutputMode::SDR, false);
  EXPECT_FALSE(repeated.changed);
  EXPECT_EQ(repeated.request.generation, rejected.request.generation);
}

TEST(TestApplicationPresentationPolicy, UnknownCapabilityPreservesEarlyHdrPreference)
{
  CApplicationPresentationPolicy policy;

  const auto pending = policy.SetGuiOutputMode(
      GuiOutputMode::HDR, KODI::WINDOWING::HDRGuiOutputCapability::UNKNOWN);
  EXPECT_EQ(pending.normalizedGuiMode, GuiOutputMode::HDR);
  EXPECT_EQ(pending.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(pending.request.participants, RuntimeOutputParticipants::GUI_ONLY);

  const auto unsupported = policy.SetGuiOutputMode(
      GuiOutputMode::HDR, KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED);
  EXPECT_EQ(unsupported.normalizedGuiMode, GuiOutputMode::SDR);
  EXPECT_EQ(unsupported.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_GT(unsupported.request.generation, pending.request.generation);
}

TEST(TestApplicationPresentationPolicy, NewPreferenceAndContentProduceExactNewGenerations)
{
  CApplicationPresentationPolicy policy;

  const auto initial = policy.SetGuiOutputMode(GuiOutputMode::SDR, true);
  const auto guiHdr = policy.SetGuiOutputMode(GuiOutputMode::HDR, true);
  const auto video = policy.SetContentRequirement(RuntimeContentRequirement::HDR);

  EXPECT_EQ(guiHdr.request.generation, initial.request.generation + 1);
  EXPECT_EQ(guiHdr.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(guiHdr.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(video.request.generation, guiHdr.request.generation + 1);
  EXPECT_EQ(video.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(video.request.participants, RuntimeOutputParticipants::VIDEO_GUI);
}

TEST(TestApplicationPresentationPolicy, VideoRemovalReResolvesPersistentGuiPreference)
{
  CApplicationPresentationPolicy policy;

  const auto guiSdr = policy.SetGuiOutputMode(GuiOutputMode::SDR, true);
  EXPECT_TRUE(policy.HasCurrentGuiOnlyRequest());
  const auto hdrVideo = policy.SetContentRequirement(RuntimeContentRequirement::HDR);
  EXPECT_FALSE(policy.HasCurrentGuiOnlyRequest());
  const auto stoppedWithSdrGui = policy.SetContentRequirement(RuntimeContentRequirement::NONE);
  EXPECT_TRUE(policy.HasCurrentGuiOnlyRequest());

  EXPECT_EQ(guiSdr.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_EQ(guiSdr.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideo.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(hdrVideo.request.participants, RuntimeOutputParticipants::VIDEO_GUI);
  EXPECT_EQ(stoppedWithSdrGui.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_EQ(stoppedWithSdrGui.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideo.request.generation + 1, stoppedWithSdrGui.request.generation);

  const auto guiHdr = policy.SetGuiOutputMode(GuiOutputMode::HDR, true);
  const auto hdrVideoWithGuiHdr = policy.SetContentRequirement(RuntimeContentRequirement::HDR);
  EXPECT_FALSE(policy.HasCurrentGuiOnlyRequest());
  const auto stoppedWithHdrGui = policy.SetContentRequirement(RuntimeContentRequirement::NONE);
  EXPECT_TRUE(policy.HasCurrentGuiOnlyRequest());

  EXPECT_EQ(guiHdr.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(guiHdr.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideoWithGuiHdr.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(hdrVideoWithGuiHdr.request.participants, RuntimeOutputParticipants::VIDEO_GUI);
  EXPECT_EQ(stoppedWithHdrGui.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(stoppedWithHdrGui.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideoWithGuiHdr.request.generation + 1, stoppedWithHdrGui.request.generation);
}
