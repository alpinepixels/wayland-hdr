/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "../RendererCapabilitySnapshot.h"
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
  KODI::RENDERING::GraphicsExecutionContextIdentity executionContext;
  LibplaceboExecutionDomain executionDomain;
  KODI::VIDEO::RendererCapabilitySnapshot capabilitySnapshot;

  [[nodiscard]] bool IsComplete() const
  {
    if (backend == nullptr || contextObserver == nullptr || targetRealizer == nullptr ||
        completionProvider == nullptr || presenter == nullptr || softwareImporter == nullptr ||
        vaapiImporter == nullptr || !executionContext.IsValid() || !executionDomain.IsValid() ||
        !capabilitySnapshot.executionContext ||
        capabilitySnapshot.backend != executionContext.backendType ||
        *capabilitySnapshot.executionContext != executionContext)
      return false;

    const auto snapshot = backend->Snapshot();
    return snapshot.IsReady() && snapshot.executionContext == executionContext &&
           snapshot.executionDomain == executionDomain &&
           contextObserver->Observe().IsCurrentFor(executionContext);
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
