/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderFactory.h"

#include "ServiceBroker.h"
#include "rendering/GraphicsSessionAuthority.h"

#include <mutex>


using namespace VIDEOPLAYER;

namespace
{
constexpr std::string_view DEFAULT_RENDERER_ID{"default"};
constexpr std::string_view STANDALONE_LIBPLACEBO_RENDERER_ID{"standalone-libplacebo"};
constexpr std::string_view NATIVE_VULKAN_RENDERER_ID{"vulkan-native"};

std::optional<std::string_view> CommittedRendererId()
{
  const auto authority = CServiceBroker::GetGraphicsSessionAuthority();
  if (!authority)
    return std::nullopt;

  const auto session = authority->Snapshot();
  if (!session || !session->IsActive() || !authority->IsCurrent(*session))
    return std::string_view{};

  switch (session->Backend())
  {
    case RenderBackend::OPENGL:
      return STANDALONE_LIBPLACEBO_RENDERER_ID;
    case RenderBackend::VULKAN:
      return NATIVE_VULKAN_RENDERER_ID;
    case RenderBackend::UNKNOWN:
      return std::string_view{};
  }
  return std::string_view{};
}

bool HasUsableCreationContext(std::string_view rendererId,
                              const RendererCreationContext& context)
{
  if (rendererId == NATIVE_VULKAN_RENDERER_ID)
  {
    return context.vulkanVideoGraph && context.vulkanVideoRuntimeValid &&
           context.vulkanVideoRuntimeValid->load(std::memory_order_acquire);
  }

  return rendererId == STANDALONE_LIBPLACEBO_RENDERER_ID && !context.vulkanVideoGraph &&
         !context.vulkanVideoRuntimeValid && !context.vulkanRuntimeExecutionAuthority;
}
} // unnamed namespace

CCriticalSection renderSection;
std::map<std::string, VIDEOPLAYER::CreateRenderer> CRendererFactory::m_renderers;
std::map<std::string, VIDEOPLAYER::CreateRendererWithContext>
    CRendererFactory::m_contextRenderers;

RendererFactorySelectionRequest VIDEOPLAYER::ResolveRendererFactorySelection(
    bool standaloneLibplaceboOptIn)
{
  return standaloneLibplaceboOptIn
             ? RendererFactorySelectionRequest{RendererFactorySelection::STANDALONE_LIBPLACEBO,
                                               RendererFactorySelectionOrigin::ADVANCED_SETTING}
             : RendererFactorySelectionRequest{RendererFactorySelection::DEFAULT_REFERENCE,
                                               RendererFactorySelectionOrigin::DEFAULT};
}

RendererFactorySelectionRequest VIDEOPLAYER::ResolveRendererFactorySelection(
    int renderMethod, bool standaloneLibplaceboOptIn)
{
  // Explicit player choices always win over the historical advancedsettings
  // opt-in so the GUI can act as a deterministic A/B selector.
  switch (renderMethod)
  {
    case RENDER_METHOD_STANDALONE_LIBPLACEBO:
      return {RendererFactorySelection::STANDALONE_LIBPLACEBO,
              RendererFactorySelectionOrigin::PLAYER_SETTING};

    case RENDER_METHOD_GLSL:
    case RENDER_METHOD_LIBPLACEBO:
    case RENDER_METHOD_SOFTWARE:
      return {RendererFactorySelection::DEFAULT_REFERENCE,
              RendererFactorySelectionOrigin::PLAYER_SETTING};

    case RENDER_METHOD_AUTO:
    default:
      break;
  }

  // Preserve old advancedsettings semantics for Auto while that entry exists.
  // Removing <standalonelibplacebo>true> activates the new Auto preference.
  if (standaloneLibplaceboOptIn)
  {
    return {RendererFactorySelection::STANDALONE_LIBPLACEBO,
            RendererFactorySelectionOrigin::ADVANCED_SETTING};
  }

  return {RendererFactorySelection::AUTO_PREFER_STANDALONE,
          RendererFactorySelectionOrigin::PLAYER_SETTING};
}

std::string_view VIDEOPLAYER::ToString(RendererFactorySelection selection)
{
  switch (selection)
  {
    case RendererFactorySelection::AUTO_PREFER_STANDALONE:
      return "AUTO_PREFER_STANDALONE";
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
    case RendererFactorySelectionOrigin::PLAYER_SETTING:
      return "PLAYER_SETTING";
    case RendererFactorySelectionOrigin::ADVANCED_SETTING:
      return "ADVANCED_SETTING";
  }
  return "INVALID";
}

CBaseRenderer* CRendererFactory::CreateRenderer(const std::string& id, CVideoBuffer* buffer)
{
  const auto committed = CommittedRendererId();
  if (committed && (*committed == std::string_view{} || id != *committed))
    return nullptr;

  std::unique_lock lock(renderSection);

  auto it = m_renderers.find(id);
  if (it != m_renderers.end())
  {
    return it->second(buffer);
  }

  return nullptr;
}

CBaseRenderer* CRendererFactory::CreateRenderer(const std::string& id,
                                                CVideoBuffer* buffer,
                                                const RendererCreationContext& context)
{
  const auto committed = CommittedRendererId();
  if (committed && (*committed == std::string_view{} || id != *committed ||
                    !HasUsableCreationContext(*committed, context)))
    return nullptr;

  std::unique_lock lock(renderSection);
  if (const auto it = m_contextRenderers.find(id); it != m_contextRenderers.end())
    return it->second(buffer, context);
  if (const auto it = m_renderers.find(id); it != m_renderers.end())
    return it->second(buffer);
  return nullptr;
}

CBaseRenderer* CRendererFactory::CreateRenderer(
    const RendererFactorySelectionRequest& selection,
    CVideoBuffer* buffer,
    std::string* selectedRendererId)
{
  if (selectedRendererId)
    selectedRendererId->clear();

  if (const auto committed = CommittedRendererId())
  {
    // The Vulkan renderer requires its exact runtime graph context. This overload carries none,
    // so fail closed instead of choosing OpenGL or a legacy default renderer.
    if (*committed != STANDALONE_LIBPLACEBO_RENDERER_ID)
      return nullptr;
    const std::string rendererId{*committed};
    CBaseRenderer* renderer = CreateRenderer(rendererId, buffer);
    if (renderer && selectedRendererId)
      *selectedRendererId = rendererId;
    return renderer;
  }

  if (selection.selection == RendererFactorySelection::STANDALONE_LIBPLACEBO)
  {
    const std::string rendererId{STANDALONE_LIBPLACEBO_RENDERER_ID};
    CBaseRenderer* renderer = CreateRenderer(rendererId, buffer);
    if (renderer && selectedRendererId)
      *selectedRendererId = rendererId;
    return renderer;
  }

  if (selection.selection == RendererFactorySelection::AUTO_PREFER_STANDALONE)
  {
    const std::string rendererId{STANDALONE_LIBPLACEBO_RENDERER_ID};
    if (CBaseRenderer* renderer = CreateRenderer(rendererId, buffer))
    {
      if (selectedRendererId)
        *selectedRendererId = rendererId;
      return renderer;
    }

    // Auto preference is selection policy, not an architectural fallback
    // dependency of the standalone renderer itself.
  }
  else if (selection.selection != RendererFactorySelection::DEFAULT_REFERENCE)
  {
    return nullptr;
  }

  // DEFAULT_REFERENCE preserves Kodi's buffer-qualified reference dispatch.
  // The standalone libplacebo shell is an explicit opt-in renderer and must
  // never participate in this compatibility probe.
  const auto renderers = GetRenderers();
  for (const auto& rendererId : renderers)
  {
    if (rendererId == DEFAULT_RENDERER_ID ||
        rendererId == STANDALONE_LIBPLACEBO_RENDERER_ID)
    {
      continue;
    }

    CBaseRenderer* renderer = CreateRenderer(rendererId, buffer);
    if (!renderer)
      continue;

    if (selectedRendererId)
      *selectedRendererId = rendererId;
    return renderer;
  }

  const std::string defaultRendererId{DEFAULT_RENDERER_ID};
  CBaseRenderer* renderer = CreateRenderer(defaultRendererId, buffer);
  if (renderer && selectedRendererId)
    *selectedRendererId = defaultRendererId;
  return renderer;
}

CBaseRenderer* CRendererFactory::CreateRenderer(
    const RendererFactorySelectionRequest& selection,
    CVideoBuffer* buffer,
    const RendererCreationContext& context,
    std::string* selectedRendererId)
{
  if (selectedRendererId)
    selectedRendererId->clear();

  // Once the application has committed its graphics session, renderer factory registration
  // order and historical render-method settings no longer choose the video renderer. The
  // actual graphics backend owns the exact libplacebo implementation for this session.
  if (const auto committed = CommittedRendererId())
  {
    if (*committed == std::string_view{} || !HasUsableCreationContext(*committed, context))
      return nullptr;
    const std::string rendererId{*committed};
    CBaseRenderer* renderer = CreateRenderer(rendererId, buffer, context);
    if (renderer && selectedRendererId)
      *selectedRendererId = rendererId;
    return renderer;
  }

  if (context.vulkanVideoGraph)
  {
    constexpr std::string_view nativeId{"vulkan-native"};
    if (CBaseRenderer* renderer = CreateRenderer(std::string{nativeId}, buffer, context))
    {
      if (selectedRendererId)
        *selectedRendererId = nativeId;
      return renderer;
    }
  }

  if (selection.selection == RendererFactorySelection::STANDALONE_LIBPLACEBO)
  {
    const std::string rendererId{STANDALONE_LIBPLACEBO_RENDERER_ID};
    CBaseRenderer* renderer = CreateRenderer(rendererId, buffer, context);
    if (renderer && selectedRendererId)
      *selectedRendererId = rendererId;
    return renderer;
  }

  if (selection.selection == RendererFactorySelection::AUTO_PREFER_STANDALONE)
  {
    const std::string rendererId{STANDALONE_LIBPLACEBO_RENDERER_ID};
    if (CBaseRenderer* renderer = CreateRenderer(rendererId, buffer, context))
    {
      if (selectedRendererId)
        *selectedRendererId = rendererId;
      return renderer;
    }
  }
  else if (selection.selection != RendererFactorySelection::DEFAULT_REFERENCE)
  {
    return nullptr;
  }

  const auto renderers = GetRenderers();
  for (const auto& rendererId : renderers)
  {
    if (rendererId == DEFAULT_RENDERER_ID ||
        rendererId == STANDALONE_LIBPLACEBO_RENDERER_ID)
      continue;
    if (CBaseRenderer* renderer = CreateRenderer(rendererId, buffer, context))
    {
      if (selectedRendererId)
        *selectedRendererId = rendererId;
      return renderer;
    }
  }

  const std::string defaultRendererId{DEFAULT_RENDERER_ID};
  CBaseRenderer* renderer = CreateRenderer(defaultRendererId, buffer, context);
  if (renderer && selectedRendererId)
    *selectedRendererId = defaultRendererId;
  return renderer;
}

std::string_view CRendererFactory::RendererId(RendererFactorySelection selection)
{
  switch (selection)
  {
    case RendererFactorySelection::AUTO_PREFER_STANDALONE:
      return STANDALONE_LIBPLACEBO_RENDERER_ID;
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

void CRendererFactory::RegisterRendererWithContext(
    const std::string& id, VIDEOPLAYER::CreateRendererWithContext createFunc)
{
  std::unique_lock lock(renderSection);
  m_contextRenderers[id] = createFunc;
}

void CRendererFactory::ClearRenderer()
{
  std::unique_lock lock(renderSection);

  m_renderers.clear();
  m_contextRenderers.clear();
}
