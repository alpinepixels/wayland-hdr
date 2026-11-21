/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoSettings.h"

namespace KODI::VIDEO::LIBPLACEBO
{
//! The Kodi per-file scaling methods that name a qualified libplacebo scaler
//! preset. RenderManager maps exactly these and renderers advertise exactly
//! these, so the menu never offers a method that would not execute.
[[nodiscard]] constexpr VideoScalerPreset ScalerPresetForScalingMethod(
    ESCALINGMETHOD method) noexcept
{
  // VS_SCALINGMETHOD_LINEAR is Kodi's stored per-file default for every file,
  // so it cannot mean "the user chose bilinear". On a preset renderer it keeps
  // the qualified default; bilinear is not offered.
  switch (method)
  {
    case VS_SCALINGMETHOD_CUBIC_MITCHELL:
      return VideoScalerPreset::MITCHELL;
    case VS_SCALINGMETHOD_CUBIC_CATMULL:
      return VideoScalerPreset::CATMULL_ROM;
    case VS_SCALINGMETHOD_SPLINE36:
      return VideoScalerPreset::SPLINE36;
    case VS_SCALINGMETHOD_LANCZOS3:
      return VideoScalerPreset::LANCZOS;
    default:
      return VideoScalerPreset::DEFAULT;
  }
}

[[nodiscard]] constexpr bool IsLibplaceboScalerPresetMethod(ESCALINGMETHOD method) noexcept
{
  return method == VS_SCALINGMETHOD_AUTO ||
         method == VS_SCALINGMETHOD_CUBIC_MITCHELL || method == VS_SCALINGMETHOD_CUBIC_CATMULL ||
         method == VS_SCALINGMETHOD_SPLINE36 || method == VS_SCALINGMETHOD_LANCZOS3;
}
} // namespace KODI::VIDEO::LIBPLACEBO
