/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BaseRenderer.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace VIDEOPLAYER
{

typedef CBaseRenderer* (*CreateRenderer)(CVideoBuffer *buffer);

enum class RendererFactorySelection
{
  AUTO_PREFER_STANDALONE,
  DEFAULT_REFERENCE,
  STANDALONE_LIBPLACEBO,
};

enum class RendererFactorySelectionOrigin
{
  DEFAULT,
  PLAYER_SETTING,
  ADVANCED_SETTING,
};

struct RendererFactorySelectionRequest
{
  RendererFactorySelection selection{RendererFactorySelection::DEFAULT_REFERENCE};
  RendererFactorySelectionOrigin origin{RendererFactorySelectionOrigin::DEFAULT};
};

[[nodiscard]] RendererFactorySelectionRequest ResolveRendererFactorySelection(
    bool standaloneLibplaceboOptIn);
[[nodiscard]] RendererFactorySelectionRequest ResolveRendererFactorySelection(
    int renderMethod, bool standaloneLibplaceboOptIn);
[[nodiscard]] std::string_view ToString(RendererFactorySelection selection);
[[nodiscard]] std::string_view ToString(RendererFactorySelectionOrigin origin);

class CRendererFactory
{
public:
  static CBaseRenderer* CreateRenderer(const std::string& id, CVideoBuffer* buffer);
  static CBaseRenderer* CreateRenderer(const RendererFactorySelectionRequest& selection,
                                       CVideoBuffer* buffer,
                                       std::string* selectedRendererId = nullptr);

  [[nodiscard]] static std::string_view RendererId(RendererFactorySelection selection);

  static void RegisterRenderer(const std::string& id, VIDEOPLAYER::CreateRenderer createFunc);
  static std::vector<std::string> GetRenderers();
  static void ClearRenderer();

protected:

  static std::map<std::string, VIDEOPLAYER::CreateRenderer> m_renderers;
};

}
