/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "guilib/GUISliderControl.h"
#include "guilib/GUITexture.h"
#include "rendering/RenderSystem.h"
#include "windowing/WinSystem.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace
{
// Geometry-only texture: Process/CalculateSize use the frame size, not GPU pixels.
class CSliderTestTexture : public CGUITexture
{
public:
  CSliderTestTexture(
      float x, float y, float width, float height, const CTextureInfo& info, float fw, float fh)
    : CGUITexture(x, y, width, height, info)
  {
    m_texture.Reset();
    m_texture.m_textures.emplace_back();
    m_texture.m_width = m_texture.m_texWidth = static_cast<int>(fw);
    m_texture.m_height = m_texture.m_texHeight = static_cast<int>(fh);
    m_frameWidth = fw;
    m_frameHeight = fh;
    m_isAllocated = NORMAL;
    m_invalid = true;
  }

  CGUITexture* Clone() const override { return new CSliderTestTexture(*this); }

protected:
  void Begin(KODI::UTILS::COLOR::Color) override {}
  void Draw(float*, float*, float*, const CRect&, const CRect&, int) override {}
  void End() override {}
};

// Project() is the base identity projection; nothing here draws.
class CTestRenderSystem : public CRenderSystemBase
{
public:
  bool InitRenderSystem() override { return true; }
  bool DestroyRenderSystem() override { return true; }
  bool ResetRenderSystem(int, int) override { return true; }
  bool BeginRender() override { return true; }
  bool EndRender() override { return true; }
  void PresentRender(bool, bool) override {}
  bool ClearBuffers(KODI::UTILS::COLOR::Color) override { return true; }
  bool IsExtSupported(const char*) const override { return false; }
  void SetViewPort(const CRect&) override {}
  void GetViewPort(CRect&) override {}
  void SetScissors(const CRect&) override {}
  void ResetScissors() override {}
  void CaptureStateBlock() override {}
  void ApplyStateBlock() override {}
  void SetCameraPosition(const CPoint&, int, int, float) override {}
};

class CTestWinSystem : public CWinSystemBase
{
public:
  CRenderSystemBase* GetRenderSystem() override { return &m_renderSystem; }
  CTestWinSystem() : m_previousWinSystem(CServiceBroker::GetWinSystem())
  {
    CServiceBroker::RegisterWinSystem(this);
  }
  ~CTestWinSystem() override
  {
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  DisplayCapabilityQuery QueryDisplayCapabilities() const override
  {
    return {DisplayCapabilityQueryStatus::UNSUPPORTED};
  }
  bool CreateNewWindow(const std::string&, bool, RESOLUTION_INFO&) override { return true; }
  bool ResizeWindow(int, int, int, int) override { return true; }
  bool SetFullScreen(bool, RESOLUTION_INFO&, bool) override { return true; }
  void Register(IDispResource*) override {}
  void Unregister(IDispResource*) override {}

private:
  CTestRenderSystem m_renderSystem;
  CWinSystemBase* m_previousWinSystem;
};

class CTestSlider : public CGUISliderControl
{
public:
  using CGUISliderControl::CGUISliderControl;
  const CGUITexture& Nib() const { return *m_guiSelectorLower; }
};

struct SliderGeometry
{
  ORIENTATION orientation;
  float width;
  float height;
  float textureWidth; // nib and bar texture frame size
  float textureHeight;
};

class TestGUISliderControl : public testing::TestWithParam<SliderGeometry>
{
protected:
  void SetUp() override
  {
    const SliderGeometry geometry = GetParam();
    CGUITexture::Register(
        [geometry](float x, float y, float width, float height, const CTextureInfo& info)
        {
          return new CSliderTestTexture(x, y, width, height, info, geometry.textureWidth,
                                        geometry.textureHeight);
        },
        {});
    m_slider = std::make_unique<CTestSlider>(
        0, 0, 0.0f, 0.0f, geometry.width, geometry.height, CTextureInfo("bar.png"),
        CTextureInfo("bar.png"), CTextureInfo("nib.png"), CTextureInfo("nib.png"),
        CTextureInfo("nib.png"), SLIDER_CONTROL_TYPE_PERCENTAGE, geometry.orientation);
  }

  void TearDown() override
  {
    m_slider.reset();
    CGUITexture::Register({}, {});
  }

  // One GUI pass; true when the slider reports a dirty region.
  bool ProcessPass()
  {
    CDirtyRegionList dirty;
    m_slider->DoProcess(m_time += 16, dirty);
    return !dirty.empty();
  }

  // Applies a value: the pass that lays it out must report it, and the nib must already be at
  // its final position. CGUIControl::DoProcess also reports a mark made during Process on the
  // following pass, so that pass may be dirty but must not move the nib; every later pass must
  // be clean.
  void ExpectSettlesInOnePass(int value)
  {
    m_slider->SetIntValue(value);
    EXPECT_TRUE(ProcessPass()) << "a progress change must mark the slider dirty";
    const float settled = NibPosition();
    (void)ProcessPass();
    EXPECT_EQ(settled, NibPosition()) << "nib moved after the pass that applied the value";
    for (int pass = 0; pass < 4; ++pass)
    {
      EXPECT_FALSE(ProcessPass()) << "unchanged progress redrew on pass " << pass;
      EXPECT_EQ(settled, NibPosition());
    }
  }

  float NibPosition() const
  {
    const CRect& rect = m_slider->Nib().GetRenderRect();
    return GetParam().orientation == HORIZONTAL ? rect.x1 : rect.y1;
  }

  CTestWinSystem m_winSystem;
  std::unique_ptr<CTestSlider> m_slider;
  unsigned int m_time{0};
};

// The nib offset used the render rect's Width()/Height(), stored as position + size, so the
// size varied by a float ULP with the position: the nib took an extra pass to settle, and at
// some values (e.g. 13% and 26% on Estuary's 1920x26 seek bar) moved on every pass, keeping the
// window dirty while nothing changed.
TEST_P(TestGUISliderControl, NibSettlesInOnePassAtEveryValue)
{
  ASSERT_TRUE(ProcessPass()); // first layout
  ASSERT_GT(m_slider->Nib().GetRenderWidth(), 0.0f);
  ASSERT_GT(m_slider->Nib().GetRenderHeight(), 0.0f);

  for (int value = 0; value <= 100; ++value)
  {
    SCOPED_TRACE(value);
    ExpectSettlesInOnePass(value);
  }
}

TEST_P(TestGUISliderControl, ProgressChangeMovesTheNibAndMarksDirty)
{
  ExpectSettlesInOnePass(25);
  const float before = NibPosition();

  ExpectSettlesInOnePass(26);
  EXPECT_NE(before, NibPosition());

  // Same value again is not a change.
  m_slider->SetIntValue(26);
  EXPECT_FALSE(ProcessPass());
}

TEST_P(TestGUISliderControl, RenderSizeMatchesRenderRectExtent)
{
  for (int value : {0, 13, 19, 26, 27, 50, 100})
  {
    SCOPED_TRACE(value);
    m_slider->SetIntValue(value);
    ProcessPass();
    const CGUITexture& nib = m_slider->Nib();
    // Equal up to the rounding of the rect's far edge at the nib's position.
    EXPECT_NEAR(nib.GetRenderRect().Width(), nib.GetRenderWidth(), 1e-3f);
    EXPECT_NEAR(nib.GetRenderRect().Height(), nib.GetRenderHeight(), 1e-3f);
  }
}

INSTANTIATE_TEST_SUITE_P(
    Orientations,
    TestGUISliderControl,
    testing::Values(
        // Estuary's video OSD seek bar (VideoOSD.xml) with osd/progress/nub_leftright.png.
        SliderGeometry{HORIZONTAL, 1920.0f, 26.0f, 54.0f, 36.0f},
        // A vertical bar whose nib height (49 * 48 / 36) is not exact in float; before the fix
        // the nib never settled at 19, 21, 23 and 27%.
        SliderGeometry{VERTICAL, 49.0f, 189.0f, 36.0f, 48.0f}),
    [](const testing::TestParamInfo<SliderGeometry>& info)
    { return info.param.orientation == HORIZONTAL ? "Horizontal" : "Vertical"; });
} // namespace
