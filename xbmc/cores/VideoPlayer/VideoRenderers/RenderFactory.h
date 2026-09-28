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
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeVideoGraph;
class VulkanRuntimeExecutionAuthority;
}

namespace VIDEOPLAYER
{

struct RendererCreationContext
{
  RendererCreationContext() = default;
  RendererCreationContext(
      KODI::RENDERING::VULKAN::VulkanRuntimeVideoGraph* videoGraph,
      std::shared_ptr<std::atomic_bool> runtimeValid,
      std::shared_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeExecutionAuthority> executionAuthority = {})
    : vulkanVideoGraph{videoGraph},
      vulkanVideoRuntimeValid{std::move(runtimeValid)},
      vulkanRuntimeExecutionAuthority{std::move(executionAuthority)}
  {
  }

  KODI::RENDERING::VULKAN::VulkanRuntimeVideoGraph* vulkanVideoGraph{};
  std::shared_ptr<std::atomic_bool> vulkanVideoRuntimeValid;
  std::shared_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeExecutionAuthority>
      vulkanRuntimeExecutionAuthority;
};

typedef CBaseRenderer* (*CreateRenderer)(CVideoBuffer *buffer);
typedef CBaseRenderer* (*CreateRendererWithContext)(CVideoBuffer* buffer,
                                                     const RendererCreationContext& context);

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
  static CBaseRenderer* CreateRenderer(const std::string& id,
                                       CVideoBuffer* buffer,
                                       const RendererCreationContext& context);
  static CBaseRenderer* CreateRenderer(const RendererFactorySelectionRequest& selection,
                                       CVideoBuffer* buffer,
                                       std::string* selectedRendererId = nullptr);
  static CBaseRenderer* CreateRenderer(const RendererFactorySelectionRequest& selection,
                                       CVideoBuffer* buffer,
                                       const RendererCreationContext& context,
                                       std::string* selectedRendererId = nullptr);

  [[nodiscard]] static std::string_view RendererId(RendererFactorySelection selection);

  static void RegisterRenderer(const std::string& id, VIDEOPLAYER::CreateRenderer createFunc);
  static void RegisterRendererWithContext(const std::string& id,
                                          VIDEOPLAYER::CreateRendererWithContext createFunc);
  static std::vector<std::string> GetRenderers();
  static void ClearRenderer();

protected:

  static std::map<std::string, VIDEOPLAYER::CreateRenderer> m_renderers;
  static std::map<std::string, VIDEOPLAYER::CreateRendererWithContext> m_contextRenderers;
};

}
