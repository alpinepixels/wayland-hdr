/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDSubtitles/DVDSubtitlesLibass.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <gtest/gtest.h>

using namespace KODI::SUBTITLES::STYLE;

struct DVDSubtitlesLibassTestAccess
{
  static bool Initialize(CDVDSubtitlesLibass& renderer)
  {
    // These tests render outside all cue intervals. No system fonts or GUI
    // services are needed, but libass still requires a font selector.
    ass_set_fonts(renderer.m_renderer, nullptr, "sans-serif", ASS_FONTPROVIDER_NONE, nullptr, 0);
    renderer.SetSubtitleType(ADAPTED);
    return renderer.CreateTrack() && renderer.CreateStyle();
  }

  static int Add(CDVDSubtitlesLibass& renderer, double start, double stop)
  {
    return renderer.AddEvent("Test", start, stop);
  }

  static bool Reusable(const CDVDSubtitlesLibass& renderer,
                       double pts,
                       const renderOpts& options,
                       const std::shared_ptr<style>& style,
                       bool updateStyle = false)
  {
    return renderer.CanReuseEmptyRender(pts, options, updateStyle, style);
  }

  static void Append(CDVDSubtitlesLibass& renderer, int id)
  {
    renderer.AppendTextToEvent(id, " more");
  }

  static void ChangeStop(CDVDSubtitlesLibass& renderer, int id, double stop)
  {
    renderer.ChangeEventStopTime(id, stop);
  }

  static void SetNative(CDVDSubtitlesLibass& renderer) { renderer.SetSubtitleType(NATIVE); }
};

namespace
{
using Access = DVDSubtitlesLibassTestAccess;
constexpr double PTS = DVD_SEC_TO_TIME(1.0);

renderOpts Options()
{
  renderOpts options{};
  options.frameWidth = options.videoWidth = options.sourceWidth = 1920;
  options.frameHeight = options.videoHeight = options.sourceHeight = 1080;
  options.m_par = 1.0f;
  return options;
}

std::shared_ptr<style> Style()
{
  auto result = std::make_shared<style>();
  result->fontName = "sans-serif";
  result->fontSize = 36;
  return result;
}

void ObserveEmpty(CDVDSubtitlesLibass& renderer,
                  const renderOpts& options,
                  const std::shared_ptr<style>& style)
{
  int changes = -1;
  ASSERT_EQ(renderer.RenderImage(PTS, options, false, style, &changes), nullptr);
  ASSERT_EQ(renderer.RenderImage(PTS, options, false, style, &changes), nullptr);
  ASSERT_EQ(changes, 0);
  ASSERT_TRUE(Access::Reusable(renderer, PTS, options, style));
}
} // namespace

TEST(TestDVDSubtitlesLibass, StableEmptyRenderRequiresIdenticalInputs)
{
  CDVDSubtitlesLibass renderer;
  ASSERT_TRUE(Access::Initialize(renderer));
  ASSERT_GE(Access::Add(renderer, DVD_SEC_TO_TIME(2), DVD_SEC_TO_TIME(4)), 0);
  const auto options = Options();
  const auto style = Style();
  ASSERT_NO_FATAL_FAILURE(ObserveEmpty(renderer, options, style));

  int changes = 99;
  EXPECT_EQ(renderer.RenderImage(PTS, options, false, style, &changes), nullptr);
  EXPECT_EQ(changes, 0);
  EXPECT_FALSE(Access::Reusable(renderer, PTS + 1, options, style));
  EXPECT_FALSE(Access::Reusable(renderer, PTS, options, style, true));
  EXPECT_FALSE(Access::Reusable(renderer, PTS, options, Style()));
  auto resized = options;
  resized.frameWidth += 1;
  EXPECT_FALSE(Access::Reusable(renderer, PTS, resized, style));
  renderer.RenderImage(PTS, resized, false, style, &changes);
  EXPECT_FALSE(Access::Reusable(renderer, PTS, options, style));
  renderer.RenderImage(PTS, resized, false, style, nullptr);
  EXPECT_FALSE(Access::Reusable(renderer, PTS, resized, style));
  Access::SetNative(renderer);
  EXPECT_FALSE(Access::Reusable(renderer, PTS, resized, style));
}

TEST(TestDVDSubtitlesLibass, CueMutationsRevokeStableEmptyRender)
{
  CDVDSubtitlesLibass renderer;
  ASSERT_TRUE(Access::Initialize(renderer));
  const auto options = Options();
  const auto style = Style();
  const int first = Access::Add(renderer, DVD_SEC_TO_TIME(2), DVD_SEC_TO_TIME(4));
  ASSERT_GE(first, 0);
  ASSERT_NO_FATAL_FAILURE(ObserveEmpty(renderer, options, style));
  const int second = Access::Add(renderer, DVD_SEC_TO_TIME(5), DVD_SEC_TO_TIME(6));
  ASSERT_GE(second, 0);
  EXPECT_FALSE(Access::Reusable(renderer, PTS, options, style));
  ASSERT_NO_FATAL_FAILURE(ObserveEmpty(renderer, options, style));
  Access::Append(renderer, second);
  EXPECT_FALSE(Access::Reusable(renderer, PTS, options, style));
  ASSERT_NO_FATAL_FAILURE(ObserveEmpty(renderer, options, style));
  Access::ChangeStop(renderer, first, DVD_SEC_TO_TIME(5));
  EXPECT_FALSE(Access::Reusable(renderer, PTS, options, style));
  ASSERT_NO_FATAL_FAILURE(ObserveEmpty(renderer, options, style));
  renderer.FlushEvents();
  EXPECT_FALSE(Access::Reusable(renderer, PTS, options, style));
  EXPECT_EQ(renderer.GetNrOfEvents(), 0);
}
