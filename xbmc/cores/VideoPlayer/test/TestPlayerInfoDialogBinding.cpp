/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItemList.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogPlayerProcessInfo.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

class PlayerInfoDialogBindingTestAccess
{
public:
  static void SetVideo(CGUIDialogPlayerProcessInfo& dialog,
                       std::vector<PlayerInfoVideoRow> source,
                       std::vector<PlayerInfoVideoRow> output)
  {
    dialog.m_videoRefresh.viewModel.normalSource = std::move(source);
    dialog.m_videoRefresh.viewModel.normalOutput = std::move(output);
  }

  static void RefreshVideo(CGUIDialogPlayerProcessInfo& dialog,
                           KODI::VIDEO::VideoPresentationInfo presentation)
  {
    dialog.RefreshVideoState(std::move(presentation));
  }

  static void SetAudio(CGUIDialogPlayerProcessInfo& dialog,
                       std::vector<PlayerInfoAudioRow> source,
                       std::vector<PlayerInfoAudioRow> output)
  {
    dialog.m_audioRefresh.viewModel.normalSource = std::move(source);
    dialog.m_audioRefresh.viewModel.normalOutput = std::move(output);
  }

  static bool BindPresentationRows(CGUIDialogPlayerProcessInfo& dialog)
  {
    return dialog.BindPresentationRows();
  }

  static void BindVideo(CGUIDialogPlayerProcessInfo& dialog)
  {
    dialog.BindVideoSource();
    dialog.BindVideoOutput();
  }

  static void SetTechnical(CGUIDialogPlayerProcessInfo& dialog,
                           std::vector<PlayerInfoVideoSectionModel> technical)
  {
    dialog.m_videoRefresh.viewModel.technical = std::move(technical);
  }

  static void BindTechnical(CGUIDialogPlayerProcessInfo& dialog)
  {
    dialog.BindVideoTechnical();
  }

  static void SetGpuTelemetryRows(CGUIDialogPlayerProcessInfo& dialog,
                                  std::vector<std::pair<int, std::string>> rows,
                                  std::uint64_t authorityGeneration)
  {
    dialog.m_gpuTelemetryRows = std::move(rows);
    dialog.m_gpuTelemetryAuthorityGeneration = authorityGeneration;
  }

  static void BindAudio(CGUIDialogPlayerProcessInfo& dialog)
  {
    dialog.BindAudioSource();
    dialog.BindAudioOutput();
  }

  static void Reopen(CGUIDialogPlayerProcessInfo& dialog)
  {
    // The base window init needs the live GUI service; this seam exercises the
    // dialog's persistent-binding state change without constructing a GUI.
    dialog.ResetPresentationBindingFingerprints();
  }

  static bool FingerprintsInvalid(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return !dialog.m_videoSourceFingerprint && !dialog.m_videoOutputFingerprint &&
           !dialog.m_videoTechnicalFingerprint && !dialog.m_audioSourceFingerprint &&
           !dialog.m_audioOutputFingerprint;
  }

  static const CFileItemList& VideoSource(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return *dialog.m_videoSourceItems;
  }

  static const CFileItemList& VideoOutput(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return *dialog.m_videoOutputItems;
  }

  static const CFileItemList& VideoTechnical(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return *dialog.m_videoTechnicalItems;
  }

  static const CFileItemList& AudioSource(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return *dialog.m_audioSourceItems;
  }

  static const CFileItemList& AudioOutput(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return *dialog.m_audioOutputItems;
  }
};

namespace
{
std::string Localized(std::uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

template<typename List>
std::vector<std::string> Values(const List& list)
{
  std::vector<std::string> values;
  for (int i = 0; i < list.Size(); ++i)
    values.emplace_back(list.Get(i)->GetLabel2());
  return values;
}
} // unnamed namespace

TEST(TestPlayerInfoDialogBinding, VideoRowsPreserveOrderAndValues)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetVideo(
      dialog,
      {{PlayerInfoVideoField::CODEC, {}, "hevc"}, {PlayerInfoVideoField::PICTURE, {}, "3840×2160"}},
      {{PlayerInfoVideoField::RENDERER, {}, "libplacebo"}});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);

  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoSource(dialog)),
            (std::vector<std::string>{"hevc", "3840×2160"}));
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog)),
            (std::vector<std::string>{"libplacebo"}));
}

TEST(TestPlayerInfoDialogBinding, ConfiguredVideoRouteBindsConciseConsistentProviderValues)
{
  auto makePresentation = [](KODI::VIDEO::VideoSourceClassification classification)
  {
    KODI::VIDEO::VideoPresentationInfo presentation;
    presentation.valid = true;
    presentation.current = true;
    presentation.identity = {1, 2, 3};
    presentation.handle = {1, 4};
    presentation.source.color.classification = classification;
    presentation.decoderRoute = KODI::VIDEO::VideoDecoderRoute::VULKAN_VIDEO;
    presentation.rendererCapabilities.rendererExecutionGeneration = 7;
    presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
    return presentation;
  };

  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::RefreshVideo(
      dialog, makePresentation(KODI::VIDEO::VideoSourceClassification::HDR10));
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  const auto hdrValues = Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog));
  ASSERT_GE(hdrValues.size(), 2U);
  EXPECT_EQ(hdrValues[0], "Vulkan / Vulkan Video · configured");
  EXPECT_EQ(hdrValues[1], "libplacebo · configured");

  PlayerInfoDialogBindingTestAccess::RefreshVideo(
      dialog, makePresentation(KODI::VIDEO::VideoSourceClassification::SDR));
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  const auto sdrValues = Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog));
  ASSERT_GE(sdrValues.size(), 2U);
  EXPECT_EQ(sdrValues[0], hdrValues[0]);
  EXPECT_EQ(sdrValues[1], hdrValues[1]);
  EXPECT_LE(sdrValues[0].size(), 40U);

  PlayerInfoDialogBindingTestAccess::RefreshVideo(
      dialog, makePresentation(KODI::VIDEO::VideoSourceClassification::HDR10));
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  const auto nextHdrValues = Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog));
  ASSERT_GE(nextHdrValues.size(), 2U);
  EXPECT_EQ(nextHdrValues[0], hdrValues[0]);
  EXPECT_EQ(nextHdrValues[1], hdrValues[1]);
}

TEST(TestPlayerInfoDialogBinding, AudioRowsPreserveOrderAndValues)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetAudio(
      dialog, {{PlayerInfoAudioField::FORMAT, "FLAC"}, {PlayerInfoAudioField::CHANNELS, "stereo"}},
      {{PlayerInfoAudioField::ROUTE, "PCM"}, {PlayerInfoAudioField::BITRATE, "640 kb/s"}});
  PlayerInfoDialogBindingTestAccess::BindAudio(dialog);

  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioSource(dialog)),
            (std::vector<std::string>{"FLAC", "stereo"}));
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioOutput(dialog)),
            (std::vector<std::string>{"PCM", "640 kb/s"}));
}

TEST(TestPlayerInfoDialogBinding, EmptyModelClearsPriorRows)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetVideo(dialog, {{PlayerInfoVideoField::CODEC, {}, "hevc"}},
                                              {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  PlayerInfoDialogBindingTestAccess::SetVideo(dialog, {}, {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);

  EXPECT_TRUE(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).IsEmpty());
  EXPECT_TRUE(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog).IsEmpty());
}

TEST(TestPlayerInfoDialogBinding, SuccessiveModelsReplaceAllRows)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetAudio(
      dialog, {{PlayerInfoAudioField::FORMAT, "old"}},
      {{PlayerInfoAudioField::ROUTE, "RAW"}, {PlayerInfoAudioField::DEVICE, "old"}});
  PlayerInfoDialogBindingTestAccess::BindAudio(dialog);
  PlayerInfoDialogBindingTestAccess::SetAudio(dialog, {{PlayerInfoAudioField::FORMAT, "new"}},
                                              {{PlayerInfoAudioField::ROUTE, "PCM"}});
  PlayerInfoDialogBindingTestAccess::BindAudio(dialog);

  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioSource(dialog)),
            (std::vector<std::string>{"new"}));
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioOutput(dialog)),
            (std::vector<std::string>{"PCM"}));
}

TEST(TestPlayerInfoDialogBinding, UnchangedModelsAreNotRebound)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetVideo(dialog, {{PlayerInfoVideoField::CODEC, {}, "hevc"}},
                                              {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  const auto firstItem = PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0);
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);

  EXPECT_EQ(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0), firstItem);
}

TEST(TestPlayerInfoDialogBinding, VideoValueStatesRenderLocalizedValues)
{
  CGUIDialogPlayerProcessInfo dialog;
  const auto verify = [&](PlayerInfoVideoValueState state, std::uint32_t localizationId)
  {
    PlayerInfoDialogBindingTestAccess::SetVideo(
        dialog, {{PlayerInfoVideoField::TONE_MAPPING, state, {}}}, {});
    PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
    ASSERT_EQ(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Size(), 1);
    EXPECT_EQ(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0)->GetLabel2(),
              Localized(localizationId));
  };

  verify(PlayerInfoVideoValueState::PRESENT, 39237);
  verify(PlayerInfoVideoValueState::ACTIVE, 19074);
  verify(PlayerInfoVideoValueState::DISABLED, 1223);
  verify(PlayerInfoVideoValueState::NOT_REQUIRED, 39238);
}

TEST(TestPlayerInfoDialogBinding, VideoValueStateChangeRebinds)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetVideo(
      dialog, {{PlayerInfoVideoField::TONE_MAPPING, PlayerInfoVideoValueState::VALUE, "first"}},
      {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  const auto firstItem = PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0);

  PlayerInfoDialogBindingTestAccess::SetVideo(
      dialog, {{PlayerInfoVideoField::TONE_MAPPING, PlayerInfoVideoValueState::NOT_REQUIRED, {}}},
      {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  EXPECT_NE(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0), firstItem);
  EXPECT_EQ(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0)->GetLabel2(),
            Localized(39238));
}

TEST(TestPlayerInfoDialogBinding, VideoFingerprintTracksFieldValueOrderAndCount)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetVideo(
      dialog,
      {{PlayerInfoVideoField::CODEC, {}, "hevc"}, {PlayerInfoVideoField::PICTURE, {}, "one"}}, {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  const auto firstItem = PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0);

  PlayerInfoDialogBindingTestAccess::SetVideo(
      dialog,
      {{PlayerInfoVideoField::PICTURE, {}, "one"}, {PlayerInfoVideoField::CODEC, {}, "hevc"}}, {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  EXPECT_NE(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0), firstItem);

  const auto reorderedItem = PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0);
  PlayerInfoDialogBindingTestAccess::SetVideo(
      dialog,
      {{PlayerInfoVideoField::PICTURE, {}, "two"}, {PlayerInfoVideoField::CODEC, {}, "hevc"}}, {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  EXPECT_NE(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0), reorderedItem);

  const auto valueChangedItem = PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0);
  PlayerInfoDialogBindingTestAccess::SetVideo(dialog, {{PlayerInfoVideoField::PICTURE, {}, "two"}},
                                              {});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  EXPECT_NE(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Get(0), valueChangedItem);
}

TEST(TestPlayerInfoDialogBinding, SevenVideoRowsAreRetained)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetVideo(dialog,
                                              {{PlayerInfoVideoField::FORMAT, {}, "format"},
                                               {PlayerInfoVideoField::CODEC, {}, "codec"},
                                               {PlayerInfoVideoField::PICTURE, {}, "picture"},
                                               {PlayerInfoVideoField::COLOUR, {}, "colour"},
                                               {PlayerInfoVideoField::STRUCTURE, {}, "structure"},
                                               {PlayerInfoVideoField::BIT_DEPTH, {}, "10-bit"},
                                               {PlayerInfoVideoField::METADATA, {}, "metadata"}},
                                              {{PlayerInfoVideoField::DECODE, {}, "decode"},
                                               {PlayerInfoVideoField::RENDERER, {}, "renderer"},
                                               {PlayerInfoVideoField::PROCESSING, {}, "processing"},
                                               {PlayerInfoVideoField::TONE_MAPPING, {}, "tone"},
                                               {PlayerInfoVideoField::VIDEO_OUTPUT, {}, "output"},
                                               {PlayerInfoVideoField::SCALING, {}, "scaling"}});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);

  EXPECT_EQ(PlayerInfoDialogBindingTestAccess::VideoSource(dialog).Size(), 7);
  EXPECT_EQ(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog).Size(), 6);
}

TEST(TestPlayerInfoDialogBinding, ReopenPreservesListsAndForcesNextBind)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetVideo(
      dialog, {{PlayerInfoVideoField::FORMAT, {}, "video format"}},
      {{PlayerInfoVideoField::VIDEO_OUTPUT, {}, "video output"}});
  PlayerInfoDialogBindingTestAccess::SetAudio(
      dialog, {{PlayerInfoAudioField::FORMAT, "audio format"}},
      {{PlayerInfoAudioField::ROUTE, "PCM"}});
  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  PlayerInfoDialogBindingTestAccess::BindAudio(dialog);

  const auto videoSourceBefore = Values(PlayerInfoDialogBindingTestAccess::VideoSource(dialog));
  const auto videoOutputBefore = Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog));
  const auto audioSourceBefore = Values(PlayerInfoDialogBindingTestAccess::AudioSource(dialog));
  const auto audioOutputBefore = Values(PlayerInfoDialogBindingTestAccess::AudioOutput(dialog));

  PlayerInfoDialogBindingTestAccess::Reopen(dialog);

  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoSource(dialog)), videoSourceBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog)), videoOutputBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioSource(dialog)), audioSourceBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioOutput(dialog)), audioOutputBefore);
  EXPECT_TRUE(PlayerInfoDialogBindingTestAccess::FingerprintsInvalid(dialog));

  PlayerInfoDialogBindingTestAccess::BindVideo(dialog);
  PlayerInfoDialogBindingTestAccess::BindAudio(dialog);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoSource(dialog)), videoSourceBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog)), videoOutputBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioSource(dialog)), audioSourceBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioOutput(dialog)), audioOutputBefore);

  PlayerInfoDialogBindingTestAccess::Reopen(dialog);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoSource(dialog)), videoSourceBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::VideoOutput(dialog)), videoOutputBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioSource(dialog)), audioSourceBefore);
  EXPECT_EQ(Values(PlayerInfoDialogBindingTestAccess::AudioOutput(dialog)), audioOutputBefore);
  EXPECT_TRUE(PlayerInfoDialogBindingTestAccess::FingerprintsInvalid(dialog));
}

TEST(TestPlayerInfoDialogBinding, TechnicalSectionsFlattenWithHeaders)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetTechnical(
      dialog, {{PlayerInfoVideoSection::SOURCE,
                {{PlayerInfoVideoField::CODEC, {}, "hevc"},
                 {PlayerInfoVideoField::PROFILE, {}, "main-10"}}},
               {PlayerInfoVideoSection::PRESENTATION,
                {{PlayerInfoVideoField::VIDEO_OUTPUT, {}, "PQ"}}}});
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);

  const auto& items = PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog);
  ASSERT_EQ(items.Size(), 5);
  EXPECT_TRUE(items.Get(0)->GetProperty("PlayerInfo.SectionHeader").asBoolean());
  EXPECT_EQ(items.Get(0)->GetLabel2(), "");
  EXPECT_EQ(items.Get(1)->GetLabel2(), "hevc");
  EXPECT_FALSE(items.Get(1)->GetProperty("PlayerInfo.SectionHeader").asBoolean());
  EXPECT_EQ(items.Get(3)->GetLabel2(), "");
  EXPECT_TRUE(items.Get(4)->GetProperty("PlayerInfo.SectionHeader").asBoolean() == false);
  EXPECT_EQ(items.Get(4)->GetLabel2(), "PQ");
}

TEST(TestPlayerInfoDialogBinding, GpuTelemetryRowsRefreshAndReplaceOnValueChange)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetGpuTelemetryRows(dialog, {{39297, "0%"}}, 4);
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);
  auto first = PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).Get(0);
  ASSERT_TRUE(first);
  EXPECT_EQ(first->GetLabel(), Localized(39297));
  EXPECT_EQ(first->GetLabel2(), "0%");

  PlayerInfoDialogBindingTestAccess::SetGpuTelemetryRows(dialog, {{39297, "12%"}}, 4);
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);
  auto updated = PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).Get(0);
  EXPECT_NE(updated, first);
  EXPECT_EQ(updated->GetLabel2(), "12%");

  PlayerInfoDialogBindingTestAccess::SetGpuTelemetryRows(dialog, {}, 5);
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);
  EXPECT_TRUE(PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).IsEmpty());
}

TEST(TestPlayerInfoDialogBinding, SurfaceBitDepthUsesDistinctTechnicalLabel)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetTechnical(
      dialog, {{PlayerInfoVideoSection::DECODE,
                {{PlayerInfoVideoField::BIT_DEPTH, {}, "10-bit"},
                 {PlayerInfoVideoField::SURFACE_DEPTH, {}, "10-bit / 16-bit storage"}}}});
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);

  const auto& items = PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog);
  ASSERT_EQ(items.Size(), 3);
  EXPECT_EQ(items.Get(1)->GetLabel2(), "10-bit");
  EXPECT_EQ(items.Get(2)->GetLabel(), Localized(39270));
  EXPECT_EQ(items.Get(2)->GetLabel2(), "10-bit / 16-bit storage");
  EXPECT_NE(items.Get(2)->GetLabel(), "Surface depth");
  EXPECT_NE(items.Get(2)->GetLabel(), "Colour depth");
}

TEST(TestPlayerInfoDialogBinding, TechnicalFingerprintRebindsOnFactChange)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetTechnical(
      dialog, {{PlayerInfoVideoSection::SOURCE, {{PlayerInfoVideoField::CODEC, {}, "hevc"}}}});
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);
  const auto first = PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).Get(1);

  PlayerInfoDialogBindingTestAccess::SetTechnical(
      dialog, {{PlayerInfoVideoSection::SOURCE, {{PlayerInfoVideoField::CODEC, {}, "av1"}}}});
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);
  EXPECT_NE(PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).Get(1), first);
  EXPECT_EQ(PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).Get(1)->GetLabel2(), "av1");
}

TEST(TestPlayerInfoDialogBinding, TechnicalEmptySectionsDoNotCreatePlaceholders)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetTechnical(
      dialog, {{PlayerInfoVideoSection::SOURCE, {}},
               {PlayerInfoVideoSection::HDR, {{PlayerInfoVideoField::FORMAT, {}, "HDR10"}}}});
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);

  const auto& items = PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog);
  ASSERT_EQ(items.Size(), 2);
  EXPECT_EQ(items.Get(1)->GetLabel2(), "HDR10");
}

TEST(TestPlayerInfoDialogBinding, MoreBackReturnsToVideoAndPreservesTechnicalItems)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoDialogBindingTestAccess::SetTechnical(
      dialog, {{PlayerInfoVideoSection::SOURCE, {{PlayerInfoVideoField::CODEC, {}, "hevc"}}}});
  PlayerInfoDialogBindingTestAccess::BindTechnical(dialog);
  const auto itemCount = PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).Size();

  dialog.SetProperty("PlayerInfoDialogFocus", 5566);
  EXPECT_TRUE(dialog.OnAction(CAction(ACTION_NAV_BACK)));
  EXPECT_EQ(dialog.GetProperty("PlayerInfoDialogFocus").asInteger(), 5552);
  EXPECT_EQ(PlayerInfoDialogBindingTestAccess::VideoTechnical(dialog).Size(), itemCount);
}


TEST(TestPlayerInfoDialogBinding, AllBindingsEvaluateBeforeInvalidationDecision)
{
  using Access = PlayerInfoDialogBindingTestAccess;
  CGUIDialogPlayerProcessInfo dialog;

  Access::SetVideo(
      dialog,
      {{PlayerInfoVideoField::CODEC, {}, "hevc"}},
      {{PlayerInfoVideoField::RENDERER, {}, "libplacebo"}});
  Access::SetAudio(
      dialog,
      {{PlayerInfoAudioField::FORMAT, "FLAC"}},
      {{PlayerInfoAudioField::ROUTE, "PCM"}});
  Access::SetTechnical(
      dialog,
      {{PlayerInfoVideoSection::SOURCE,
        {{PlayerInfoVideoField::CODEC, {}, "hevc"}}}});

  EXPECT_TRUE(Access::BindPresentationRows(dialog));

  ASSERT_EQ(Access::VideoSource(dialog).Size(), 1);
  ASSERT_EQ(Access::VideoOutput(dialog).Size(), 1);
  ASSERT_EQ(Access::VideoTechnical(dialog).Size(), 2);
  ASSERT_EQ(Access::AudioSource(dialog).Size(), 1);
  ASSERT_EQ(Access::AudioOutput(dialog).Size(), 1);

  EXPECT_EQ(Access::VideoSource(dialog).Get(0)->GetLabel2(), "hevc");
  EXPECT_EQ(Access::VideoOutput(dialog).Get(0)->GetLabel2(), "libplacebo");
  EXPECT_EQ(Access::VideoTechnical(dialog).Get(1)->GetLabel2(), "hevc");
  EXPECT_EQ(Access::AudioSource(dialog).Get(0)->GetLabel2(), "FLAC");
  EXPECT_EQ(Access::AudioOutput(dialog).Get(0)->GetLabel2(), "PCM");

  EXPECT_FALSE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));
}

TEST(TestPlayerInfoDialogBinding, EveryBindingIndependentlyRequiresRefresh)
{
  using Access = PlayerInfoDialogBindingTestAccess;
  CGUIDialogPlayerProcessInfo dialog;

  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  Access::SetVideo(
      dialog, {{PlayerInfoVideoField::CODEC, {}, "hevc"}}, {});
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  Access::SetVideo(
      dialog,
      {{PlayerInfoVideoField::CODEC, {}, "hevc"}},
      {{PlayerInfoVideoField::RENDERER, {}, "libplacebo"}});
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  Access::SetTechnical(
      dialog,
      {{PlayerInfoVideoSection::SOURCE,
        {{PlayerInfoVideoField::CODEC, {}, "hevc"}}}});
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  Access::SetAudio(
      dialog, {{PlayerInfoAudioField::FORMAT, "FLAC"}}, {});
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  Access::SetAudio(
      dialog,
      {{PlayerInfoAudioField::FORMAT, "FLAC"}},
      {{PlayerInfoAudioField::ROUTE, "PCM"}});
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  // Loss of current information must still clear old rows.
  Access::SetVideo(dialog, {}, {});
  Access::SetAudio(dialog, {}, {});
  Access::SetTechnical(dialog, {});

  EXPECT_TRUE(Access::BindPresentationRows(dialog));

  EXPECT_TRUE(Access::VideoSource(dialog).IsEmpty());
  EXPECT_TRUE(Access::VideoOutput(dialog).IsEmpty());
  EXPECT_TRUE(Access::VideoTechnical(dialog).IsEmpty());
  EXPECT_TRUE(Access::AudioSource(dialog).IsEmpty());
  EXPECT_TRUE(Access::AudioOutput(dialog).IsEmpty());

  EXPECT_FALSE(Access::BindPresentationRows(dialog));
}

TEST(TestPlayerInfoDialogBinding, GpuTelemetryChangesStillRequireRefresh)
{
  using Access = PlayerInfoDialogBindingTestAccess;
  CGUIDialogPlayerProcessInfo dialog;

  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  Access::SetGpuTelemetryRows(dialog, {{39297, "0%"}}, 4);
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  ASSERT_EQ(Access::VideoTechnical(dialog).Size(), 1);
  const auto first = Access::VideoTechnical(dialog).Get(0);

  Access::SetGpuTelemetryRows(dialog, {{39297, "12%"}}, 4);
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  EXPECT_NE(Access::VideoTechnical(dialog).Get(0), first);
  EXPECT_EQ(
      Access::VideoTechnical(dialog).Get(0)->GetLabel2(), "12%");

  // Authority replacement must still refresh the binding.
  Access::SetGpuTelemetryRows(dialog, {{39297, "12%"}}, 5);
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  // Withdrawal or staleness clears the published telemetry rows.
  Access::SetGpuTelemetryRows(dialog, {}, 0);
  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_TRUE(Access::VideoTechnical(dialog).IsEmpty());
  EXPECT_FALSE(Access::BindPresentationRows(dialog));
}

TEST(TestPlayerInfoDialogBinding, ReopenRequiresRefreshThenSettles)
{
  using Access = PlayerInfoDialogBindingTestAccess;
  CGUIDialogPlayerProcessInfo dialog;

  Access::SetVideo(
      dialog, {{PlayerInfoVideoField::CODEC, {}, "hevc"}}, {});

  EXPECT_TRUE(Access::BindPresentationRows(dialog));
  EXPECT_FALSE(Access::BindPresentationRows(dialog));

  ASSERT_EQ(Access::VideoSource(dialog).Size(), 1);
  const auto first = Access::VideoSource(dialog).Get(0);

  Access::Reopen(dialog);

  EXPECT_TRUE(Access::FingerprintsInvalid(dialog));
  EXPECT_TRUE(Access::BindPresentationRows(dialog));

  ASSERT_EQ(Access::VideoSource(dialog).Size(), 1);
  EXPECT_NE(Access::VideoSource(dialog).Get(0), first);
  EXPECT_EQ(Access::VideoSource(dialog).Get(0)->GetLabel2(), "hevc");

  EXPECT_FALSE(Access::BindPresentationRows(dialog));
}
