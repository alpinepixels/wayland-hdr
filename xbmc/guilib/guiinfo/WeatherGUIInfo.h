/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/guiinfo/GUIInfoProvider.h"

#include <chrono>
#include <optional>

namespace KODI::GUILIB::GUIINFO
{

class CGUIInfo;

class CWeatherGUIInfo : public CGUIInfoProvider
{
public:
  CWeatherGUIInfo() = default;
  ~CWeatherGUIInfo() override = default;

  bool GetDataLabel(std::string& value,
                    const CGUIInfo& info,
                    std::optional<std::chrono::steady_clock::time_point>* refreshDeadline) const;

  // KODI::GUILIB::GUIINFO::IGUIInfoProvider implementation
  bool InitCurrentItem(CFileItem* item) override;
  bool GetLabel(std::string& value,
                const CFileItem* item,
                int contextWindow,
                const CGUIInfo& info,
                std::string* fallback) const override;
  bool GetInt(int& value,
              const CGUIListItem* item,
              int contextWindow,
              const CGUIInfo& info) const override;
  bool GetBool(bool& value,
               const CGUIListItem* item,
               int contextWindow,
               const CGUIInfo& info) const override;
};

} // namespace KODI::GUILIB::GUIINFO
