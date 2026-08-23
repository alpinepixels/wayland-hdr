/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoManager.h"
#include "guilib/guiinfo/GUIInfoLabels.h"

#include <gtest/gtest.h>

using namespace KODI::GUILIB::GUIINFO;

TEST(TestSystemGUIInfo, TranslatesHDRGUICompositeCondition)
{
  CGUIInfoManager infoManager;

  EXPECT_EQ(infoManager.TranslateString("System.IsHDRGUIComposite"),
            SYSTEM_IS_HDR_GUI_COMPOSITE);
}
