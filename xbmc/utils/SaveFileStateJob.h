/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string>

class CBookmark;
class CFileItem;

class CSaveFileState
{
public:
  static bool DoWork(CFileItem& item, CBookmark& bookmark, bool updatePlayCount,
                     uint64_t pendingGeneration = 0);

  static std::string GetProgressTrackingFile(const CFileItem& item);
  static bool PublishPendingResume(const CFileItem& item,
                                   const CBookmark& bookmark,
                                   uint64_t& generation);
  // Only in-flight intent can override a database observation. Failed intent is retained for
  // explicit inspection, never used as a resume point and never replayed as a whole save job.
  static bool GetPendingResume(const std::string& path, CBookmark& bookmark);
  static void ClearPendingResumes();
  static bool GetFailedResume(const std::string& path, CBookmark& bookmark);
  static void CompletePendingResume(const std::string& path,
                                   uint64_t generation,
                                   bool persisted);
};

