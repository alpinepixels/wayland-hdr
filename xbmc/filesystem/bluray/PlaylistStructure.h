/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "MPLSParser.h"

#include <chrono>
#include <string>
#include <vector>

class CFileItem;
class CFileItemList;

namespace XFILE
{
using namespace std::chrono_literals;

struct BlurayPlaylistInformation
{
  unsigned int playlist{0};
  std::string version;
  std::chrono::milliseconds duration{0ms};
  BLURAY_PLAYBACK_TYPE playbackType{0};
  unsigned int playbackCount{0};
  std::vector<PlayItemInformation> playItems;
  std::vector<ClipInformation> clips;
  // Preserve subpath topology. Flattening loses the source-defined relation
  // between a stream's subpath_id and its SubPlayItem synchronization facts.
  std::vector<SubPathInformation> subPaths;
  std::vector<SubPathInformation> extensionSubPaths;
  // Legacy flattened views retained for existing playlist/M2TS consumers.
  // New relationship consumers must use the topology-preserving fields above.
  std::vector<SubPlayItemInformation> subPlayItems;
  std::vector<SubPlayItemInformation> extensionSubPlayItems;
  std::vector<PlaylistMarkInformation> playlistMarks;
  std::vector<ChapterInformation> chapters;
};
} // namespace XFILE
