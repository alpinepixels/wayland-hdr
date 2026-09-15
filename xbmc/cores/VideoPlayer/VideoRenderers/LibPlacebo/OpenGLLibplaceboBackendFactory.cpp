/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLLibplaceboBackendFactory.h"

#include "LibplaceboGpuStageFences.h"
#include "LibplaceboRendererCapability.h"
#include "OpenGLLibplaceboBackend.h"
#include "OpenGLLibplaceboCompletionProvider.h"
#include "OpenGLLibplaceboDmaBufImporter.h"
#include "OpenGLLibplaceboPresenter.h"
#include "OpenGLLibplaceboRenderTargetProvider.h"
#include "SoftwareFrameImporter.h"
#include "VaapiDmaBufExportAdapter.h"
#include "VaapiDmaBufFrameImporter.h"
#include "WaylandOpenGLLibplaceboContextAdapter.h"

#include <atomic>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
std::atomic<uint64_t> nextExecutionDomainGeneration{0};

uint64_t IssueExecutionDomainGeneration()
{
  auto generation = nextExecutionDomainGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
  if (generation == 0)
    generation = nextExecutionDomainGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
  return generation;
}
} // namespace

std::optional<LibplaceboBackendBundle> CreateOpenGLLibplaceboBackendBundle(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& windowSystem,
    OpenGLLibplaceboContext backendContext,
    CLibplaceboPresentationCoordinator& presentationCoordinator,
    CLibplaceboGpuStageFenceTrace* gpuStageFences,
    IVaapiDmaBufExportAdapter& vaapiExporter,
    uint32_t completionCapacity,
    std::size_t softwareTextureCapacity)
{
  auto backend = std::make_unique<COpenGLLibplaceboBackend>(backendContext);
  if (!backend->Initialize())
    return std::nullopt;

  const auto discovered = backend->Snapshot();
  if (!discovered.executionContext.IsValid())
  {
    backend->Shutdown();
    return std::nullopt;
  }

  const LibplaceboExecutionDomain executionDomain{LibplaceboExecutionDomainKind::CONTEXT_AFFINE,
                                                  IssueExecutionDomainGeneration()};
  if (!backend->BindExecutionDomain(executionDomain))
  {
    backend->Shutdown();
    return std::nullopt;
  }

  const auto snapshot = backend->Snapshot();
  if (!snapshot.IsReady() || !snapshot.capabilities.renderTargetProvider ||
      !snapshot.capabilities.explicitCompletionEvidence)
  {
    backend->Shutdown();
    return std::nullopt;
  }

  const auto capabilitySnapshot = BuildRendererCapabilitySnapshot(
      snapshot.gpu, snapshot.executionContext, KODI::RENDERING::GraphicsBackendType::OPENGL);
  if (!capabilitySnapshot)
  {
    backend->Shutdown();
    return std::nullopt;
  }

  auto contextObserver = std::make_unique<CWaylandOpenGLLibplaceboContextAdapter>(
      windowSystem, snapshot.executionContext);
  auto targetRealizer = std::make_unique<COpenGLLibplaceboRenderTargetProvider>();
  auto completionProvider =
      std::make_unique<COpenGLLibplaceboCompletionProvider>(*backend, completionCapacity);
  auto presenter = std::make_unique<COpenGLLibplaceboPresenter>(
      presentationCoordinator, *backend, *completionProvider, OpenGLLibplaceboPresenterApi{},
      gpuStageFences);
  auto softwareImporter = std::make_unique<CSoftwareFrameImporter>(softwareTextureCapacity);
  auto vaapiImporter = std::make_unique<CVaapiDmaBufFrameImporter>(
      *backend, *backend, vaapiExporter, std::make_unique<COpenGLLibplaceboDmaBufImporter>(),
      *contextObserver);

  LibplaceboBackendBundle bundle;
  bundle.backend = std::move(backend);
  bundle.contextObserver = std::move(contextObserver);
  bundle.targetRealizer = std::move(targetRealizer);
  bundle.completionProvider = std::move(completionProvider);
  bundle.presenter = std::move(presenter);
  bundle.softwareImporter = std::move(softwareImporter);
  bundle.vaapiImporter = std::move(vaapiImporter);
  bundle.executionContext = snapshot.executionContext;
  bundle.executionDomain = snapshot.executionDomain;
  bundle.capabilitySnapshot = *capabilitySnapshot;
  return bundle;
}
} // namespace KODI::VIDEO::LIBPLACEBO
