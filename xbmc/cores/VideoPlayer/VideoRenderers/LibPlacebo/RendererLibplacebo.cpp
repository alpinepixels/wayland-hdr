/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "RendererLibplacebo.h"

#include "LibplaceboRenderExecutor.h"
#include "OpenGLLibplaceboBackend.h"
#include "OpenGLLibplaceboCompletionProvider.h"
#include "OpenGLLibplaceboDmaBufImporter.h"
#include "OpenGLLibplaceboPresenter.h"
#include "OpenGLLibplaceboRenderTargetProvider.h"
#include "SoftwareFrameImporter.h"
#include "WaylandOpenGLLibplaceboContextAdapter.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "utils/log.h"
#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"

#include <utility>

using KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderCore;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboRendererSlots;
using KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend;
using KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi;
using KODI::VIDEO::LIBPLACEBO::RendererSlotShutdownStatus;

namespace
{
constexpr uint32_t COMPLETION_CAPACITY{NUM_BUFFERS + 3};
using KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL;
using KODI::WINDOWING::WAYLAND::IOpenGLContextRetirementObserver;
using KODI::WINDOWING::WAYLAND::OpenGLContextLifetimeLease;
using KODI::WINDOWING::WAYLAND::OpenGLContextRetirementDisposition;
using KODI::WINDOWING::WAYLAND::OpenGLContextRetirementResult;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboPresentationCoordinator;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderExecutor;
using KODI::VIDEO::LIBPLACEBO::COpenGLLibplaceboBackend;
using KODI::VIDEO::LIBPLACEBO::COpenGLLibplaceboCompletionProvider;
using KODI::VIDEO::LIBPLACEBO::COpenGLLibplaceboDmaBufImporter;
using KODI::VIDEO::LIBPLACEBO::COpenGLLibplaceboPresenter;
using KODI::VIDEO::LIBPLACEBO::COpenGLLibplaceboRenderTargetProvider;
using KODI::VIDEO::LIBPLACEBO::CSoftwareFrameImporter;
using KODI::VIDEO::LIBPLACEBO::CWaylandOpenGLLibplaceboContextAdapter;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetRequest;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus;
using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
}

struct CRendererLibplacebo::StandaloneGraph
{
  CWinSystemWaylandEGLContextGL* windowSystem{};
  uint64_t contextGeneration{};
  std::unique_ptr<COpenGLLibplaceboBackend> backend;
  std::unique_ptr<CLibplaceboRenderCore> core;
  std::unique_ptr<CLibplaceboRendererSlots> slots;
  std::unique_ptr<COpenGLLibplaceboRenderTargetProvider> targetProvider;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource> target;
  std::unique_ptr<COpenGLLibplaceboCompletionProvider> completionProvider;
  std::unique_ptr<CLibplaceboRenderExecutor> executor;
  std::unique_ptr<CLibplaceboPresentationCoordinator> presentationCoordinator;
  std::unique_ptr<COpenGLLibplaceboPresenter> presenter;
  std::unique_ptr<CSoftwareFrameImporter> softwareImporter;
  std::unique_ptr<COpenGLLibplaceboDmaBufImporter> dmaBufImporter;
  std::shared_ptr<IOpenGLContextRetirementObserver> retirementObserver;
  KODI::WINDOWING::WAYLAND::OpenGLContextRetirementObserverRegistration observerRegistration;
  bool admissionClosed{true};
  bool executionQualified{};
  bool nativeResourcesRetired{};

  [[nodiscard]] bool IsExactCurrent() const
  {
    return windowSystem != nullptr && contextGeneration != 0 && backend != nullptr &&
           backend->Snapshot().IsReady() &&
           backend->Snapshot().executionContext.contextGeneration == contextGeneration &&
           CWaylandOpenGLLibplaceboContextAdapter::AcquireCurrent(*windowSystem, contextGeneration)
               .has_value();
  }

  [[nodiscard]] OpenGLContextRetirementDisposition Retire(
      const OpenGLContextLifetimeLease& lease)
  {
    admissionClosed = true;
    if (!lease.IsValid() || lease.Generation() != contextGeneration)
      return OpenGLContextRetirementDisposition::STALE;

    if (backend != nullptr)
    {
      const auto snapshot = backend->Snapshot();
      const auto backendLease = backend->AcquireExecutionLease(snapshot.executionContext,
                                                                snapshot.executionDomain);
      if (!snapshot.IsReady() || snapshot.executionContext.contextGeneration != contextGeneration ||
          !backendLease.IsAccepted())
      {
        return OpenGLContextRetirementDisposition::STALE;
      }

      if (executor != nullptr && completionProvider != nullptr && slots != nullptr && target != nullptr)
      {
        const auto completion =
            executor->MaintainCompletions(*backend, *completionProvider, *slots, *target);
        if (completion.status == RendererCompletionReconcileStatus::CONTAINED)
          return OpenGLContextRetirementDisposition::CONTAINED;
        if (completion.status != RendererCompletionReconcileStatus::SUCCESS ||
            completionProvider->Snapshot().HasUnresolved())
        {
          return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
        }
      }

      if (slots != nullptr && slots->Shutdown() != RendererSlotShutdownStatus::QUIESCENT)
        return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
      if (targetProvider != nullptr && target != nullptr &&
          targetProvider->Retire(*target, snapshot) != LibplaceboRenderTargetStatus::SUCCESS)
      {
        return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
      }
    }

    presenter.reset();
    executor.reset();
    completionProvider.reset();
    dmaBufImporter.reset();
    softwareImporter.reset();
    target.reset();
    presentationCoordinator.reset();
    targetProvider.reset();
    slots.reset();
    if (core != nullptr)
    {
      core->Shutdown();
      core.reset();
    }
    if (backend != nullptr)
    {
      backend->Shutdown();
      backend.reset();
    }
    executionQualified = false;
    nativeResourcesRetired = true;
    return OpenGLContextRetirementDisposition::QUIESCENT;
  }
};

namespace
{
class CStandaloneGraphRetirementObserver final : public IOpenGLContextRetirementObserver
{
public:
  explicit CStandaloneGraphRetirementObserver(
      std::weak_ptr<CRendererLibplacebo::StandaloneGraph> graph)
    : m_graph(std::move(graph))
  {
  }

  OpenGLContextRetirementResult OnOpenGLContextRetiring(
      const OpenGLContextLifetimeLease& lease) override
  {
    const auto graph = m_graph.lock();
    if (!graph)
      return {lease.Generation(), OpenGLContextRetirementDisposition::STALE};
    return {lease.Generation(), graph->Retire(lease)};
  }

private:
  std::weak_ptr<CRendererLibplacebo::StandaloneGraph> m_graph;
};
} // namespace

CBaseRenderer* CRendererLibplacebo::Create(CVideoBuffer*)
{
  // S11.1 registers only a fail-closed shell. S11.2 owns construction of the
  // exact current-context backend and the runtime composition.
  return new CRendererLibplacebo(nullptr);
}

bool CRendererLibplacebo::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CRendererLibplacebo::Create);
  return true;
}

CRendererLibplacebo::CRendererLibplacebo(std::unique_ptr<ILibplaceboBackend> backend,
                                         LibplaceboRendererApi rendererApi)
  : m_backend(std::move(backend)),
    m_rendererApi(rendererApi)
{
}

CRendererLibplacebo::~CRendererLibplacebo()
{
  UnInit();
}

RendererExecutionBindStatus CRendererLibplacebo::OnRendererExecutionGenerationBound(
    uint64_t generation) noexcept
{
  m_boundRendererExecutionGeneration = generation;
  return PromotePreparedGraph(generation);
}

bool CRendererLibplacebo::InitializeLibplacebo()
{
  if (m_backend == nullptr || m_backendShutdown)
    return false;

  if (m_core != nullptr)
  {
    m_initialized = m_slots != nullptr && m_core->IsExactFor(m_backend->Snapshot());
    return m_initialized;
  }

  const LibplaceboBackendSnapshot snapshot = m_backend->Snapshot();
  if (!snapshot.IsReady())
    return false;

  auto core = std::make_unique<CLibplaceboRenderCore>(m_rendererApi);
  if (!core->Initialize(snapshot))
    return false;

  if (!core->IsExactFor(m_backend->Snapshot()))
  {
    core->Shutdown();
    return false;
  }

  auto slots = std::make_unique<CLibplaceboRendererSlots>(NUM_BUFFERS);
  m_core = std::move(core);
  m_slots = std::move(slots);
  m_initialized = true;
  return true;
}

bool CRendererLibplacebo::PrepareStandaloneGraph()
{
  if (m_boundRendererExecutionGeneration != 0 || m_graph != nullptr)
    return false;

  auto* windowSystem = dynamic_cast<CWinSystemWaylandEGLContextGL*>(CServiceBroker::GetWinSystem());
  if (windowSystem == nullptr)
    return false;
  const auto context = windowSystem->GetOpenGLContextLifetimeSnapshot();
  if (!context.IsCurrent())
    return false;
  const auto backendContext = CWaylandOpenGLLibplaceboContextAdapter::AcquireCurrent(
      *windowSystem, context.generation);
  if (!backendContext)
    return false;

  const CSizeInt extent = windowSystem->GetAttachedBufferSize();
  if (extent.Width() <= 0 || extent.Height() <= 0)
    return false;

  auto graph = std::make_shared<StandaloneGraph>();
  graph->windowSystem = windowSystem;
  graph->contextGeneration = context.generation;
  // Register before native construction so context retirement can unwind even
  // a partial candidate only through its exact old context.
  graph->retirementObserver = std::make_shared<CStandaloneGraphRetirementObserver>(graph);
  graph->observerRegistration =
      windowSystem->RegisterOpenGLContextRetirementObserver(graph->retirementObserver);
  if (!graph->observerRegistration.IsRegistered())
    return false;

  const auto discard = [&graph, windowSystem, generation = context.generation]()
  {
    if (const auto lease = windowSystem->AcquireOpenGLContextLease(generation))
      static_cast<void>(graph->Retire(*lease));
    graph->observerRegistration.Reset();
  };

  graph->backend = std::make_unique<COpenGLLibplaceboBackend>(*backendContext);
  if (!graph->backend->Initialize())
  {
    graph->observerRegistration.Reset();
    return false;
  }
  const auto snapshot = graph->backend->Snapshot();
  if (!snapshot.IsReady() || snapshot.executionContext.contextGeneration != context.generation ||
      !snapshot.capabilities.renderTargetProvider || !snapshot.capabilities.explicitCompletionEvidence)
  {
    discard();
    return false;
  }

  graph->core = std::make_unique<CLibplaceboRenderCore>(m_rendererApi);
  if (!graph->core->Initialize(snapshot) || !graph->core->IsExactFor(graph->backend->Snapshot()))
  {
    discard();
    return false;
  }

  graph->slots = std::make_unique<CLibplaceboRendererSlots>(NUM_BUFFERS);
  graph->targetProvider = std::make_unique<COpenGLLibplaceboRenderTargetProvider>();
  auto target = graph->targetProvider->Create(
      snapshot, {snapshot.executionContext, static_cast<uint32_t>(extent.Width()),
                 static_cast<uint32_t>(extent.Height())});
  if (target.status != LibplaceboRenderTargetStatus::SUCCESS || !target.target)
  {
    discard();
    return false;
  }
  graph->target = std::move(target.target);
  graph->completionProvider =
      std::make_unique<COpenGLLibplaceboCompletionProvider>(*graph->backend, COMPLETION_CAPACITY);
  graph->executor = std::make_unique<CLibplaceboRenderExecutor>();
  graph->presentationCoordinator = std::make_unique<CLibplaceboPresentationCoordinator>();
  graph->presenter = std::make_unique<COpenGLLibplaceboPresenter>(
      *graph->presentationCoordinator, *graph->backend, *graph->completionProvider);
  // Ownership-only S11.3 dispatch seam. No importer call is made in S11.2.
  graph->softwareImporter = std::make_unique<CSoftwareFrameImporter>();
  graph->dmaBufImporter = std::make_unique<COpenGLLibplaceboDmaBufImporter>();

  if (!graph->IsExactCurrent())
  {
    discard();
    return false;
  }

  m_graph = std::move(graph);
  m_lifecycle = StandaloneLibplaceboLifecycle::PREPARED_CONTEXT;
  return true;
}

RendererExecutionBindStatus CRendererLibplacebo::PromotePreparedGraph(uint64_t generation) noexcept
{
  if (generation == 0 || !m_graph ||
      m_lifecycle != StandaloneLibplaceboLifecycle::PREPARED_CONTEXT)
  {
    return RendererExecutionBindStatus::CONTAINED;
  }
  if (!m_graph->IsExactCurrent())
    return RendererExecutionBindStatus::STALE_CONTEXT;

  m_graph->executionQualified = true;
  m_graph->admissionClosed = true; // S11.3 alone may open frame admission.
  m_lifecycle = StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED;
  return RendererExecutionBindStatus::ACCEPTED;
}

bool CRendererLibplacebo::Configure(const VideoPicture&, float, unsigned int)
{
  if (m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED)
    return true;
  if (m_lifecycle == StandaloneLibplaceboLifecycle::PREPARED_CONTEXT && m_graph &&
      m_graph->IsExactCurrent())
  {
    return true;
  }
  return PrepareStandaloneGraph();
}

bool CRendererLibplacebo::IsConfigured()
{
  return m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED && m_graph &&
         m_graph->executionQualified;
}

void CRendererLibplacebo::AddVideoPicture(const VideoPicture&, int)
{
}

void CRendererLibplacebo::AddVideoPicture(const VideoPicture&, const RenderFrameHandle&)
{
}

RendererSubmissionResult CRendererLibplacebo::SubmitVideoPicture(const VideoPicture&,
                                                                 const RenderFrameHandle&)
{
  return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
          RendererSubmissionDisposition::CALLER_RETAINED};
}

RendererSubmissionResult CRendererLibplacebo::SubmitVideoPicture(
    const VideoPicture&, const RenderFrameHandle&, const KODI::VIDEO::VideoColorRenderRequest&)
{
  return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
          RendererSubmissionDisposition::CALLER_RETAINED};
}

KODI::VIDEO::RendererQualifiedExecutionCapability CRendererLibplacebo::
    GetQualifiedExecutionCapability() const
{
  return {};
}

KODI::VIDEO::RendererQualifiedExecutionClass CRendererLibplacebo::GetQualifiedExecutionClass() const
{
  return KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY;
}

KODI::VIDEO::RendererQualifiedExecutionAdmission CRendererLibplacebo::AdmitQualifiedExecution(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const
{
  return KODI::VIDEO::RejectRendererQualifiedExecution(
      colorRequest, KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
}

RendererSubmissionCapacity CRendererLibplacebo::GetSubmissionCapacity() const
{
  return RendererSubmissionCapacity::BLOCKED;
}

KODI::VIDEO::RendererColorCapabilities CRendererLibplacebo::GetColorCapabilities() const
{
  return {};
}

KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot CRendererLibplacebo::
    GetOutputPreparationRenderTargetSnapshot() const
{
  return {};
}

void CRendererLibplacebo::PrepareQualifiedOutputRenderTarget(const RenderFrameHandle&)
{
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus CRendererLibplacebo::SubmitColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState&)
{
  return KODI::VIDEO::ColorOutputSignalSubmissionStatus::UNSUPPORTED_COMPATIBILITY_PATH;
}

bool CRendererLibplacebo::IsPictureIdentityCurrent(int, const VideoPictureIdentity&) const
{
  return false;
}

void CRendererLibplacebo::RetireStandaloneGraph() noexcept
{
  if (!m_graph)
    return;

  m_graph->admissionClosed = true;
  if (m_graph->nativeResourcesRetired)
  {
    m_graph->observerRegistration.Reset();
    m_graph->retirementObserver.reset();
    m_graph.reset();
    m_lifecycle = StandaloneLibplaceboLifecycle::UNCONFIGURED;
    return;
  }

  const auto lease = m_graph->windowSystem
                         ? m_graph->windowSystem->AcquireOpenGLContextLease(m_graph->contextGeneration)
                         : std::nullopt;
  if (!lease)
  {
    m_lifecycle = StandaloneLibplaceboLifecycle::CONTAINED;
    return;
  }

  m_lifecycle = StandaloneLibplaceboLifecycle::RETIRING;
  m_graph->observerRegistration.Reset();
  const auto result = m_graph->Retire(*lease);
  if (result != OpenGLContextRetirementDisposition::QUIESCENT)
  {
    m_lifecycle = StandaloneLibplaceboLifecycle::CONTAINED;
    return;
  }
  m_graph->retirementObserver.reset();
  m_graph.reset();
  m_lifecycle = StandaloneLibplaceboLifecycle::UNCONFIGURED;
}

void CRendererLibplacebo::UnInit()
{
  RetireStandaloneGraph();
  m_initialized = false;

  if (m_slots != nullptr)
  {
    if (m_slots->Shutdown() != RendererSlotShutdownStatus::QUIESCENT)
      return;
    m_slots.reset();
  }

  if (m_core != nullptr)
  {
    m_core->Shutdown();
    m_core.reset();
  }

  if (m_backend != nullptr && !m_backendShutdown)
  {
    m_backend->Shutdown();
    m_backendShutdown = true;
  }
}

bool CRendererLibplacebo::Flush(bool)
{
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsExactCurrent())
  {
    return false;
  }

  const auto result = m_graph->executor->MaintainCompletions(
      *m_graph->backend, *m_graph->completionProvider, *m_graph->slots, *m_graph->target);
  return result.status == RendererCompletionReconcileStatus::SUCCESS;
}

RendererFlushResult CRendererLibplacebo::FlushWithDisposition(const RenderFlushRequest&)
{
  return {};
}

void CRendererLibplacebo::ReleaseBuffer(int)
{
}

bool CRendererLibplacebo::ReleaseBuffer(int, uint64_t)
{
  return false;
}

bool CRendererLibplacebo::ReleaseBuffer(const RenderFrameHandle&)
{
  return false;
}

bool CRendererLibplacebo::NeedBuffer(int)
{
  return false;
}

bool CRendererLibplacebo::HasBufferOwnership(int)
{
  return false;
}

bool CRendererLibplacebo::HasBufferOwnership(int, uint64_t)
{
  return false;
}

bool CRendererLibplacebo::HasBufferOwnership(const RenderFrameHandle&)
{
  return false;
}

void CRendererLibplacebo::RetireFrame(const RenderFrameHandle&, RendererRetirementReason)
{
}

RendererReleaseStatus CRendererLibplacebo::TryReleaseBuffer(const RenderFrameHandle&)
{
  return RendererReleaseStatus::BACKEND_ERROR;
}

bool CRendererLibplacebo::IsGuiLayer()
{
  return true;
}

bool CRendererLibplacebo::HasVideoPlane()
{
  return false;
}

CRenderInfo CRendererLibplacebo::GetRenderInfo()
{
  return {};
}

void CRendererLibplacebo::Update()
{
}

void CRendererLibplacebo::RenderUpdate(int, int, bool, unsigned int, unsigned int)
{
}

void CRendererLibplacebo::RenderUpdate(
    const RenderFrameHandle&, const RenderFrameHandle&, bool, unsigned int, unsigned int)
{
  // This is the normal graphics-context-serialized maintenance location. It
  // intentionally neither admits nor presents playback work before S11.3.
  static_cast<void>(Flush(false));
}

bool CRendererLibplacebo::RenderCapture(int, CRenderCapture*)
{
  return false;
}

bool CRendererLibplacebo::RenderCapture(const RenderFrameHandle&, CRenderCapture*)
{
  return false;
}

bool CRendererLibplacebo::ConfigChanged(const VideoPicture&)
{
  return false;
}

bool CRendererLibplacebo::SupportsMultiPassRendering()
{
  return false;
}

bool CRendererLibplacebo::Supports(ERENDERFEATURE) const
{
  return false;
}

bool CRendererLibplacebo::Supports(ESCALINGMETHOD) const
{
  return false;
}
