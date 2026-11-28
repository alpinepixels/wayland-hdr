/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/OverlayContentState.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRenderer.h"
#include "windowing/Resolution.h"

#include <ass/ass.h>

#include <initializer_list>

#include <gtest/gtest.h>

namespace
{
using OVERLAY::COverlayContentState;

bool Observe(COverlayContentState& state,
             std::initializer_list<std::shared_ptr<CDVDOverlay>> visible,
             bool pixelsChanged = false)
{
  state.BeginObservation();
  for (const auto& overlay : visible)
    state.ObserveVisible(overlay);
  return state.FinishObservation(pixelsChanged);
}
} // namespace

TEST(TestOverlayContentState, StableBitmapIgnoresConvertedTextureIdentity)
{
  COverlayContentState state;
  auto image = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
  EXPECT_FALSE(Observe(state, {}));
  EXPECT_TRUE(Observe(state, {image}));
  const auto revision = state.Revision();
  image->m_textureid = 17;
  EXPECT_FALSE(Observe(state, {image}));
  EXPECT_EQ(state.Revision(), revision);
  EXPECT_TRUE(Observe(state, {}));
  EXPECT_EQ(state.Revision(), revision + 1);
  EXPECT_FALSE(Observe(state, {}));
}

TEST(TestOverlayContentState, CachedReplacementPartialRemovalAndOrderChange)
{
  COverlayContentState state;
  auto a = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
  auto b = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
  auto c = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_SPU);
  a->m_textureid = 1;
  b->m_textureid = 2;
  c->m_textureid = 3;
  EXPECT_TRUE(Observe(state, {a, c}));
  EXPECT_TRUE(Observe(state, {b, c}));
  EXPECT_TRUE(Observe(state, {c, b}));
  EXPECT_TRUE(Observe(state, {b}));
  EXPECT_FALSE(Observe(state, {b}));
  EXPECT_EQ(state.Revision(), 4u);
}

TEST(TestOverlayContentState, LibassChangeAndDisappearanceWithoutChangeSignal)
{
  COverlayContentState state;
  auto text = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_TEXT);
  EXPECT_TRUE(Observe(state, {text}, true));
  EXPECT_FALSE(Observe(state, {text}));
  EXPECT_TRUE(Observe(state, {text}, true));
  EXPECT_FALSE(Observe(state, {text}));
  // Container removal or an invalid current video slot can result in no
  // ass_render_frame invocation, so there is no libass detect_change signal.
  EXPECT_TRUE(Observe(state, {}));
  EXPECT_FALSE(Observe(state, {}));
  EXPECT_EQ(state.Revision(), 3u);
}

TEST(TestOverlayContentState, InvalidationAndStereoChangesAdvanceRevision)
{
  COverlayContentState state;
  auto text = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_SSA);
  EXPECT_TRUE(Observe(state, {text}));
  state.Invalidate();
  EXPECT_TRUE(Observe(state, {text}, true));
  EXPECT_FALSE(Observe(state, {text}));
  text->m_stereoView = DVDOverlayStereoView::LEFT;
  EXPECT_TRUE(Observe(state, {text}));
  EXPECT_FALSE(Observe(state, {text}));
  EXPECT_EQ(state.Revision(), 3u);
}

TEST(TestOverlayContentState, ObservationDoesNotExtendOverlayLifetime)
{
  COverlayContentState state;
  auto image = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
  std::weak_ptr<CDVDOverlay> witness = image;
  EXPECT_TRUE(Observe(state, {image}));
  image.reset();
  EXPECT_TRUE(witness.expired());
  EXPECT_TRUE(Observe(state, {}));
  EXPECT_FALSE(Observe(state, {}));
}

TEST(TestOverlayContentState, ProducerWitnessRequiresCompleteCurrentObservation)
{
  COverlayContentState state;
  EXPECT_FALSE(state.StampIfComplete(true));
  EXPECT_FALSE(Observe(state, {}));
  auto empty = state.StampIfComplete(true);
  ASSERT_TRUE(empty);
  EXPECT_NE(empty->epoch, 0u);
  EXPECT_EQ(empty->revision, 0u);
  EXPECT_FALSE(state.StampIfComplete(false));
  state.BeginObservation();
  EXPECT_FALSE(state.StampIfComplete(true));
  auto image = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
  state.ObserveVisible(image);
  EXPECT_TRUE(state.FinishObservation());
  auto visible = state.StampIfComplete(true);
  ASSERT_TRUE(visible);
  EXPECT_EQ(visible->epoch, empty->epoch);
  EXPECT_GT(visible->revision, empty->revision);
  state.Invalidate();
  EXPECT_FALSE(state.StampIfComplete(true));
  EXPECT_TRUE(Observe(state, {}));
  EXPECT_TRUE(state.StampIfComplete(true));
}

TEST(TestOverlayContentState, PlaybackEpochCannotAliasAnotherProducerOrFlush)
{
  COverlayContentState first;
  COverlayContentState second;
  Observe(first, {});
  Observe(second, {});
  const auto a = first.StampIfComplete(true);
  const auto b = second.StampIfComplete(true);
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  EXPECT_NE(a->epoch, b->epoch);
  first.BeginEpoch();
  EXPECT_FALSE(first.StampIfComplete(true));
  Observe(first, {});
  const auto afterFlush = first.StampIfComplete(true);
  ASSERT_TRUE(afterFlush);
  EXPECT_NE(afterFlush->epoch, a->epoch);
  EXPECT_NE(afterFlush->epoch, b->epoch);
}

TEST(TestOverlayContentState, SlotMutationRequiresFreshObservationWithoutInventingContentChange)
{
  COverlayContentState state;
  auto image = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
  ASSERT_TRUE(Observe(state, {image}));
  const auto published = state.StampIfComplete(true);
  ASSERT_TRUE(published);
  state.InvalidateObservation();
  EXPECT_FALSE(state.StampIfComplete(true));
  EXPECT_FALSE(Observe(state, {image}));
  EXPECT_EQ(state.StampIfComplete(true), published);
  state.InvalidateObservation();
  EXPECT_TRUE(Observe(state, {}));
  const auto expired = state.StampIfComplete(true);
  ASSERT_TRUE(expired);
  EXPECT_EQ(expired->epoch, published->epoch);
  EXPECT_GT(expired->revision, published->revision);
  EXPECT_NE(expired, published);
}

namespace
{
class COverlayPreparationProbe : public OVERLAY::CRenderer
{
public:
  void SeedPreparedPointer(int idx, ASS_Image* image)
  {
    AddOverlay({}, 0.0, idx);
    m_buffers[idx].back().renderedImages = image;
  }

  ASS_Image* LastPointer(int idx) const { return m_buffers[idx].back().renderedImages; }
  int PreparedSlot() const { return m_preparedIdx; }
};
} // namespace

TEST(TestOverlayContentState, PreparationClearsPreviousImageListsOnSlotChangeAndLoss)
{
  COverlayPreparationProbe renderer;
  ASS_Image image{};
  renderer.PrepareOverlays(1);
  renderer.SeedPreparedPointer(1, &image);
  renderer.PrepareOverlays(2);
  EXPECT_EQ(renderer.LastPointer(1), nullptr);
  EXPECT_EQ(renderer.PreparedSlot(), 2);

  renderer.SeedPreparedPointer(2, &image);
  renderer.PrepareOverlays(2);
  EXPECT_EQ(renderer.LastPointer(2), nullptr);
  renderer.SeedPreparedPointer(2, &image);
  renderer.PrepareOverlays(-1);
  EXPECT_EQ(renderer.LastPointer(2), nullptr);
  EXPECT_EQ(renderer.PreparedSlot(), -1);
}

TEST(TestOverlayContentState, EmptySlotPreparationPreservesExactObservationAcrossSelection)
{
  COverlayPreparationProbe renderer;
  const CRect empty;
  renderer.PrepareOverlays(1);
  const auto first = renderer.ObservedGuiContent(1, empty, empty, empty);
  ASSERT_TRUE(first);
  renderer.PrepareOverlays(2);
  EXPECT_EQ(renderer.PreparedSlot(), 2);
  EXPECT_FALSE(renderer.ObservedGuiContent(1, empty, empty, empty));
  EXPECT_EQ(renderer.ObservedGuiContent(2, empty, empty, empty), first);
  renderer.Release(2);
  EXPECT_FALSE(renderer.ObservedGuiContent(2, empty, empty, empty));
  renderer.PrepareOverlays(2);
  EXPECT_EQ(renderer.ObservedGuiContent(2, empty, empty, empty), first);
}

TEST(TestOverlayContentState, PreparationReportsPublicationDemandWithoutDirtyingGui)
{
  COverlayPreparationProbe renderer;
  const CRect empty;
  EXPECT_FALSE(renderer.PrepareOverlays(1));
  auto bitmap = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
  renderer.AddOverlay(bitmap, 0.0, 1);
  EXPECT_TRUE(renderer.PrepareOverlays(1));
  const auto visible = renderer.ObservedGuiContent(1, empty, empty, empty);
  ASSERT_TRUE(visible);
  // Unconverted bitmap work must continue to request a publication.
  EXPECT_TRUE(renderer.PrepareOverlays(1));
  bitmap->m_textureid = 17;
  EXPECT_FALSE(renderer.PrepareOverlays(1));
  EXPECT_EQ(renderer.ObservedGuiContent(1, empty, empty, empty), visible);
  EXPECT_TRUE(renderer.PrepareOverlays(2));
  const auto disappeared = renderer.ObservedGuiContent(2, empty, empty, empty);
  ASSERT_TRUE(disappeared);
  EXPECT_GT(disappeared->revision, visible->revision);
  EXPECT_FALSE(renderer.PrepareOverlays(2));
  EXPECT_FALSE(renderer.PrepareOverlays(-1));
}

namespace
{
class CSubtitlePositionProbe : public OVERLAY::CRenderer
{
public:
  void ObserveReference(const RESOLUTION_INFO& resInfo)
  {
    m_subtitlePositionReference = GetSubtitlePositionReference(resInfo);
  }

  void SetFrameHeight(float height) { m_rv = CRect(0, 0, 1920, height); }
  bool NeedsReset(const RESOLUTION_INFO& resInfo) const
  {
    return SubtitlePositionNeedsReset(resInfo);
  }
  void UpdatePosition(RESOLUTION_INFO& resInfo) { UpdateSubtitlePosition(resInfo); }
  int Position() const { return m_subtitlePosition; }
  void SetManualAlignment() { m_subtitleAlign = KODI::SUBTITLES::Align::MANUAL; }
  bool SavePending() const { return m_subtitlePositionSavePending; }
};
} // namespace

TEST(TestSubtitlePositionReference, StableCalibrationDoesNotResetSessionMovement)
{
  CSubtitlePositionProbe renderer;
  RESOLUTION_INFO info(1920, 1080);
  info.iSubtitles = 1000; // Intentionally different from frame height.
  renderer.SetFrameHeight(1080);
  EXPECT_TRUE(renderer.NeedsReset(info));
  renderer.ObserveReference(info);
  EXPECT_FALSE(renderer.NeedsReset(info));
  renderer.SetSubtitleVerticalPosition(900, false);
  // No player or window-system service is needed on the stable path.
  renderer.UpdatePosition(info);
  EXPECT_EQ(renderer.Position(), 900);
  EXPECT_EQ(info.iSubtitles, 1000);
  EXPECT_FALSE(renderer.SavePending());
}

TEST(TestSubtitlePositionReference, CalibrationAndGeometryChangesRevokeReference)
{
  CSubtitlePositionProbe renderer;
  RESOLUTION_INFO info(1920, 1080);
  info.iSubtitles = 1000;
  renderer.SetFrameHeight(1080);
  renderer.ObserveReference(info);
  auto changed = info;
  ++changed.iSubtitles;
  EXPECT_TRUE(renderer.NeedsReset(changed));
  changed = info;
  ++changed.iHeight;
  EXPECT_TRUE(renderer.NeedsReset(changed));
  changed = info;
  ++changed.Overscan.top;
  EXPECT_TRUE(renderer.NeedsReset(changed));
  renderer.SetFrameHeight(720);
  EXPECT_TRUE(renderer.NeedsReset(info));
  renderer.ObserveReference(info);
  EXPECT_FALSE(renderer.NeedsReset(info));
  renderer.Reset();
  EXPECT_TRUE(renderer.NeedsReset(info));
}

TEST(TestSubtitlePositionReference, ManualSaveIsIndependentOfCalibrationReference)
{
  CSubtitlePositionProbe renderer;
  RESOLUTION_INFO info(1920, 1080);
  info.iSubtitles = 1000;
  renderer.SetFrameHeight(1080);
  renderer.ObserveReference(info);
  renderer.SetSubtitleVerticalPosition(900, true);
  EXPECT_FALSE(renderer.SavePending());
  renderer.SetManualAlignment();
  renderer.SetSubtitleVerticalPosition(850, true);
  EXPECT_TRUE(renderer.SavePending());
  EXPECT_FALSE(renderer.NeedsReset(info));
  renderer.Reset();
  EXPECT_FALSE(renderer.SavePending());
  EXPECT_TRUE(renderer.NeedsReset(info));
}
