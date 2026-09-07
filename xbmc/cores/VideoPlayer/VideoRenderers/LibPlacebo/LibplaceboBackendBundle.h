/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ExternalImageRealization.h"
#include "GraphicsExecutionContext.h"
#include "LibplaceboBackend.h"
#include "LibplaceboCompletion.h"
#include "LibplaceboFrameImporter.h"
#include "LibplaceboPresenter.h"
#include "LibplaceboRenderTarget.h"

#include <memory>

namespace KODI::VIDEO::LIBPLACEBO
{

struct LibplaceboBackendBundle
{
  std::unique_ptr<ILibplaceboBackend> backend;
  std::unique_ptr<IGraphicsExecutionContextObserver> contextObserver;
  std::unique_ptr<IBackendRenderTargetRealizer> targetRealizer;
  std::unique_ptr<IRendererCompletionProvider> completionProvider;
  std::unique_ptr<ILibplaceboPresenter> presenter;
  std::unique_ptr<ILibplaceboFrameImporter> softwareImporter;
  std::unique_ptr<ILibplaceboFrameImporter> vaapiImporter;

  [[nodiscard]] bool IsComplete() const
  {
    return backend != nullptr && contextObserver != nullptr && targetRealizer != nullptr &&
           completionProvider != nullptr && presenter != nullptr && softwareImporter != nullptr &&
           vaapiImporter != nullptr;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
