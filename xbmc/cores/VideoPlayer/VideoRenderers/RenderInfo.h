/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <vector>
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"

extern "C" {
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

struct CRenderInfo
{
  CRenderInfo()
  {
    Reset();
  }
  void Reset()
  {
    max_buffer_size = 0;
    max_past_frames = 0;
    max_future_frames = 0;
    opaque_pointer = nullptr;
    m_deintMethods.clear();
    formats.clear();
      sourceImport = KODI::VIDEO::SourceImportCapability::UNSUPPORTED;
  }
  unsigned int max_buffer_size;

  // Temporal presentation history consists of ordered, distinct presentation
  // frames around the current frame. Each history record represents a
  // different immutable decoded-frame identity and its own generation-qualified
  // render handle; history is not multiple generations of one frame identity.
  //
  // Maximum number of prior presentation frames the renderer may require
  // concurrently with the current frame. Zero means no past-frame requirement.
  unsigned int max_past_frames;

  // Maximum number of future presentation frames the renderer may require
  // concurrently with the current frame. Zero means no future-frame requirement.
  unsigned int max_future_frames;

  // Supported pixel formats, can be called before configure
  std::vector<AVPixelFormat> formats;
  std::vector<EINTERLACEMETHOD> m_deintMethods;
    // Exact configured-renderer import shape. This is copied
    // capability evidence for decoder/output routing, not policy authority.
    KODI::VIDEO::SourceImportCapability sourceImport{
        KODI::VIDEO::SourceImportCapability::UNSUPPORTED};
  // Can be used for initialising video codec with information from renderer (e.g. a shared image pool)
  void *opaque_pointer;
};
