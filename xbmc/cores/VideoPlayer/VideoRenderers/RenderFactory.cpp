/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderFactory.h"

#include <mutex>


using namespace VIDEOPLAYER;

namespace
{
constexpr std::string_view DEFAULT_RENDERER_ID{"default"};
constexpr std::string_view STANDALONE_LIBPLACEBO_RENDERER_ID{"standalone-libplacebo"};
} // unnamed namespace

CCriticalSection renderSection;
std::map<std::string, VIDEOPLAYER::CreateRenderer> CRendererFactory::m_renderers;

RendererFactorySelectionRequest VIDEOPLAYER::ResolveRendererFactorySelection(
    bool standaloneLibplaceboOptIn)
{
  return standaloneLibplaceboOptIn
             ? RendererFactorySelectionRequest{RendererFactorySelection::STANDALONE_LIBPLACEBO,
                                               RendererFactorySelectionOrigin::ADVANCED_SETTING}
             : RendererFactorySelectionRequest{RendererFactorySelection::DEFAULT_REFERENCE,
                                               RendererFactorySelectionOrigin::DEFAULT};
}

std::string_view VIDEOPLAYER::ToString(RendererFactorySelection selection)
{
  switch (selection)
  {
    case RendererFactorySelection::DEFAULT_REFERENCE:
      return "DEFAULT_REFERENCE";
    case RendererFactorySelection::STANDALONE_LIBPLACEBO:
      return "STANDALONE_LIBPLACEBO";
  }
  return "INVALID";
}

std::string_view VIDEOPLAYER::ToString(RendererFactorySelectionOrigin origin)
{
  switch (origin)
  {
    case RendererFactorySelectionOrigin::DEFAULT:
      return "DEFAULT";
    case RendererFactorySelectionOrigin::ADVANCED_SETTING:
      return "ADVANCED_SETTING";
  }
  return "INVALID";
}

CBaseRenderer* CRendererFactory::CreateRenderer(const std::string& id, CVideoBuffer* buffer)
{
  std::unique_lock lock(renderSection);

  auto it = m_renderers.find(id);
  if (it != m_renderers.end())
  {
    return it->second(buffer);
  }

  return nullptr;
}

CBaseRenderer* CRendererFactory::CreateRenderer(const RendererFactorySelectionRequest& selection,
                                                CVideoBuffer* buffer)
{
  return CreateRenderer(std::string(RendererId(selection.selection)), buffer);
}

std::string_view CRendererFactory::RendererId(RendererFactorySelection selection)
{
  switch (selection)
  {
    case RendererFactorySelection::DEFAULT_REFERENCE:
      return DEFAULT_RENDERER_ID;
    case RendererFactorySelection::STANDALONE_LIBPLACEBO:
      return STANDALONE_LIBPLACEBO_RENDERER_ID;
  }
  return {};
}

std::vector<std::string> CRendererFactory::GetRenderers()
{
  std::unique_lock lock(renderSection);

  std::vector<std::string> ret;
  ret.reserve(m_renderers.size());
  for (auto &renderer : m_renderers)
  {
    ret.push_back(renderer.first);
  }
  return ret;
}

void CRendererFactory::RegisterRenderer(const std::string& id, ::CreateRenderer createFunc)
{
  std::unique_lock lock(renderSection);

  m_renderers[id] = createFunc;
}

void CRendererFactory::ClearRenderer()
{
  std::unique_lock lock(renderSection);

  m_renderers.clear();
}
