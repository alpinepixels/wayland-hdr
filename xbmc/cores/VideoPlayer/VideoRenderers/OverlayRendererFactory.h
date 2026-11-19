/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

#include <functional>
#include <memory>

typedef struct ass_image ASS_Image;

class CDVDOverlayImage;
class CDVDOverlaySpu;

namespace OVERLAY
{

class COverlay;

/*!
 * \brief Overlay constructors of the render system that draws the GUI.
 *
 * A render system whose GUI is not drawn by the compiled-in overlay backend
 * (GL, GLES or DX) registers these, in the same way it registers its
 * CGUITexture and CGUIFontTTF implementations. COverlay::Create uses the
 * registered constructors when they are complete, otherwise the compiled-in
 * backend.
 */
struct COverlayFactory
{
  std::function<std::shared_ptr<COverlay>(const CDVDOverlayImage&, CRect&)> image;
  std::function<std::shared_ptr<COverlay>(const CDVDOverlaySpu&)> spu;
  std::function<std::shared_ptr<COverlay>(ASS_Image*, float, float)> libass;

  [[nodiscard]] bool IsComplete() const noexcept
  {
    return static_cast<bool>(image) && static_cast<bool>(spu) && static_cast<bool>(libass);
  }
};

} // namespace OVERLAY
