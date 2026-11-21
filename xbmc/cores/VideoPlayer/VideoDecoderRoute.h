/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

namespace KODI::VIDEO
{
// Immutable provenance of the primary picture returned by a decoder.
// This is not the requested decode mode, imported surface layout, or renderer.
enum class VideoDecoderRoute
{
  UNKNOWN,
  SOFTWARE,
  VAAPI,
  VULKAN_VIDEO,
  OTHER_HARDWARE,
};
} // namespace KODI::VIDEO
