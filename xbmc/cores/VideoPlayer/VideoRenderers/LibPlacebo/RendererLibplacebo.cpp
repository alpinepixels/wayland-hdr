/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "RendererLibplacebo.h"

#include "LibplaceboRenderExecutor.h"
#include "LibplaceboPresentationLayout.h"
#include "OpenGLLibplaceboBackend.h"
#include "OpenGLLibplaceboCompletionProvider.h"
#include "OpenGLLibplaceboDmaBufImporter.h"
#include "OpenGLLibplaceboPresenter.h"
#include "OpenGLLibplaceboRenderTargetProvider.h"
#include "SoftwareFrameImporter.h"
#include "VaapiDmaBufExportAdapter.h"
#include "VaapiDmaBufFrameImporter.h"
#include "WaylandOpenGLLibplaceboContextAdapter.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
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
using KODI::VIDEO::LIBPLACEBO::CVaapiDmaBufExportAdapter;
using KODI::VIDEO::LIBPLACEBO::CVaapiDmaBufFrameImporter;
using KODI::VIDEO::LIBPLACEBO::CWaylandOpenGLLibplaceboContextAdapter;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetRequest;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboPresentationLayoutOwner;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderSurfaceOwner;
using KODI::VIDEO::LIBPLACEBO::ILibplaceboPresentationAuthorizationValidator;
using KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationAuthorization;
using KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationLayoutSnapshot;
using KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationPoint;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderSurfaceIdentity;
using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
}

namespace
{
bool SamePresentation(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

std::optional<KODI::VIDEO::VideoColorImportedLayout> ToQualifiedImportedLayout(
    const KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceLayout& layout)
{
  if (!layout.IsStructurallyValid() || layout.planes.size() > 3)
    return std::nullopt;
  KODI::VIDEO::VideoColorImportedLayout result;
  result.importedTextureCount = static_cast<uint8_t>(layout.planes.size());
  result.libplaceboPlaneCount = result.importedTextureCount;
  result.packing = {layout.sampleDepth, layout.storageDepth, layout.bitShift};
  for (std::size_t index = 0; index < layout.planes.size(); ++index)
  {
    const auto& plane = layout.planes[index];
    if (plane.width == 0 || plane.height == 0)
      return std::nullopt;
    std::optional<uint8_t> widthShift;
    std::optional<uint8_t> heightShift;
    for (uint8_t shift = 0; shift <= 2; ++shift)
    {
      if (plane.width == ((layout.decodedWidth + (1U << shift) - 1U) >> shift))
        widthShift = shift;
      if (plane.height == ((layout.decodedHeight + (1U << shift) - 1U) >> shift))
        heightShift = shift;
    }
    if (!widthShift || !heightShift)
      return std::nullopt;
    result.planes[index] = {plane.componentCount, *widthShift, *heightShift};
  }
  return result.IsStructurallyValid() ? std::optional{result} : std::nullopt;
}
} // namespace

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
  std::unique_ptr<CLibplaceboRenderSurfaceOwner> renderSurfaceOwner;
  std::unique_ptr<CLibplaceboPresentationLayoutOwner> presentationLayoutOwner;
  uint64_t windowSurfaceGeneration{};
  std::optional<LibplaceboRenderSurfaceIdentity> renderSurface;
  std::unique_ptr<CSoftwareFrameImporter> softwareImporter;
  std::unique_ptr<CVaapiDmaBufExportAdapter> vaapiExporter;
  std::unique_ptr<CVaapiDmaBufFrameImporter> vaapiImporter;
  std::shared_ptr<IOpenGLContextRetirementObserver> retirementObserver;
  KODI::WINDOWING::WAYLAND::OpenGLContextRetirementObserverRegistration observerRegistration;
  bool admissionClosed{true};
  bool executionQualified{};
  bool nativeResourcesRetired{};
  std::optional<KODI::VIDEO::VideoOutputColorState> acknowledgedOutput;

  [[nodiscard]] bool IsExactCurrent() const
  {
    return windowSystem != nullptr && contextGeneration != 0 && backend != nullptr &&
           backend->Snapshot().IsReady() &&
           backend->Snapshot().executionContext.contextGeneration == contextGeneration &&
           CWaylandOpenGLLibplaceboContextAdapter::AcquireCurrent(*windowSystem, contextGeneration)
               .has_value();
  }

  // Control-plane staging runs on decoder/output threads. It validates the
  // authoritative context lifetime, but never acquires a native GL lease.
  [[nodiscard]] bool IsLifetimeCurrent() const
  {
    const auto context = windowSystem ? windowSystem->GetOpenGLContextLifetimeSnapshot()
                                      : KODI::WINDOWING::WAYLAND::OpenGLContextLifetimeSnapshot{};
    return context.IsCurrent() && context.generation == contextGeneration && backend != nullptr &&
           backend->Snapshot().IsReady() &&
           backend->Snapshot().executionContext.contextGeneration == contextGeneration;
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
    vaapiImporter.reset();
    vaapiExporter.reset();
    softwareImporter.reset();
    target.reset();
    presentationLayoutOwner.reset();
    renderSurfaceOwner.reset();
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

class CRenderManagerPresentationAuthorizationAdapter final
  : public ILibplaceboPresentationAuthorizationValidator
{
public:
  explicit CRenderManagerPresentationAuthorizationAdapter(
      const IRendererPresentationAuthorizationValidator& validator)
    : m_validator(validator)
  {
  }

  bool IsCurrent(const LibplaceboPresentationAuthorization& authorization) const override
  {
    return m_validator.IsCurrent({authorization.presentation, authorization.frame,
                                  authorization.schedulerExecutionGeneration});
  }

private:
  const IRendererPresentationAuthorizationValidator& m_validator;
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

  // RenderManager PreInit runs before Wayland has created and made current its
  // first OpenGL context.  It publishes this unconfigured shell only so the
  // manager can reserve its exact execution lifetime; no frame can be
  // admitted because IsConfigured remains false.  The later, render-thread
  // Configure transaction constructs a fresh context-bound candidate and
  // validates that candidate before publication.  A graph that already
  // exists, however, must still acknowledge the exact prepared lifetime.
  if (!m_graph && m_lifecycle == StandaloneLibplaceboLifecycle::UNCONFIGURED)
    return RendererExecutionBindStatus::ACCEPTED;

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
  graph->renderSurfaceOwner = std::make_unique<CLibplaceboRenderSurfaceOwner>();
  graph->presentationLayoutOwner = std::make_unique<CLibplaceboPresentationLayoutOwner>();
  // Ownership-only S11.3 dispatch seam. No importer call is made in S11.2.
  graph->softwareImporter = std::make_unique<CSoftwareFrameImporter>();
  graph->vaapiExporter = std::make_unique<CVaapiDmaBufExportAdapter>();
  graph->vaapiImporter = std::make_unique<CVaapiDmaBufFrameImporter>(
      *graph->backend, *graph->backend, *graph->vaapiExporter, COpenGLLibplaceboDmaBufImporter{});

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
  m_graph->admissionClosed = false;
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
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::VideoColorRenderRequest& color)
{
  return SubmitVideoPicture(picture, handle,
                            KODI::VIDEO::QualifiedVideoExecution::Process(color));
}

RendererSubmissionResult CRendererLibplacebo::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::QualifiedVideoExecution& execution)
{
  if (!m_graph)
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->executionQualified || m_graph->admissionClosed || !m_graph->IsLifetimeCurrent() ||
      !handle.HasGeneration() || handle.index < 0 || picture.videoBuffer == nullptr ||
      !execution.IsGenerationQualified() || execution.Identity() == nullptr ||
      execution.Handle() == nullptr || !SamePresentation(picture.identity, *execution.Identity()) ||
      *execution.Handle() != handle ||
      execution.RendererExecutionGeneration() != GetRendererExecutionGeneration())
  {
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (const auto* color = execution.ProcessRequest();
      color && !KODI::VIDEO::ValidateVideoColorRenderRequestTransport(*color, handle, picture.identity))
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};

  const auto snapshot = m_graph->backend->Snapshot();
  const KODI::VIDEO::LIBPLACEBO::PresentationResourceSet resources =
      KODI::VIDEO::LIBPLACEBO::PresentationResourceSet::SinglePrimary(picture.identity, handle);
  const auto reserve = m_graph->slots->ReserveCurrentExecution(resources, snapshot.executionContext);
  if (!reserve.IsAccepted())
  {
    return {reserve.status == KODI::VIDEO::LIBPLACEBO::RendererSlotAcquireStatus::NO_FREE_SLOT
                    ? RendererSubmissionStatus::RETRY_LATER
                    : RendererSubmissionStatus::STALE_HANDLE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  const auto staged = m_graph->slots->StageSubmission(reserve.handle, resources.primary,
                                                        snapshot.executionContext, picture, execution);
  if (staged != KODI::VIDEO::LIBPLACEBO::RendererSlotStageStatus::ACCEPTED)
  {
    static_cast<void>(m_graph->slots->Retire(reserve.handle, snapshot.executionContext));
    static_cast<void>(m_graph->slots->TerminalizeResource(reserve.handle, resources.primary,
                                                           snapshot.executionContext));
    return {RendererSubmissionStatus::BACKEND_ERROR, RendererSubmissionDisposition::CALLER_RETAINED};
  }
  CLog::LogF(LOGDEBUG,
             "STANDALONE-LIBPLACEBO staged frame handle={} identity={}:{}:{} contextGeneration={}",
             handle.ToString(), picture.identity.epoch, picture.identity.sequence,
             picture.identity.timelineGeneration, snapshot.executionContext.contextGeneration);
  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

KODI::VIDEO::RendererQualifiedExecutionCapability CRendererLibplacebo::
    GetQualifiedExecutionCapability() const
{
  return {0, m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED, false};
}

KODI::VIDEO::RendererQualifiedExecutionClass CRendererLibplacebo::GetQualifiedExecutionClass() const
{
  return m_graph ? KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR
                 : KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY;
}

KODI::VIDEO::RendererQualifiedExecutionAdmission CRendererLibplacebo::AdmitQualifiedExecution(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const
{
  return AdmitQualifiedExecution(KODI::VIDEO::QualifiedVideoExecution::Process(colorRequest));
}

KODI::VIDEO::RendererQualifiedExecutionAdmission CRendererLibplacebo::AdmitQualifiedExecution(
    const KODI::VIDEO::QualifiedVideoExecution& execution) const
{
  if (!m_graph)
    return KODI::VIDEO::RejectQualifiedVideoExecution(
        execution, KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  if (m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED || !m_graph ||
      !m_graph->IsLifetimeCurrent() || execution.RendererExecutionGeneration() !=
                                          GetRendererExecutionGeneration())
  {
    return KODI::VIDEO::RejectQualifiedVideoExecution(
        execution, KODI::VIDEO::RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
  }
  // S08 has already selected policy.  This admission validates transport and
  // current execution only; it does not select output behavior.
  const auto* direct = execution.DirectAuthorization();
  const auto* colorRequest = execution.ProcessRequest();
  if (!execution.IsGenerationQualified() || execution.Identity() == nullptr || execution.Handle() == nullptr ||
      (direct && direct->scanMode != KODI::VIDEO::SourceScanMode::PROGRESSIVE) ||
      (colorRequest && colorRequest->scanMode != KODI::VIDEO::SourceScanMode::PROGRESSIVE))
    return KODI::VIDEO::RejectQualifiedVideoExecution(
        execution, KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  return {colorRequest && colorRequest->execution == KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK
              ? KODI::VIDEO::RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK
              : KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          KODI::VIDEO::RendererQualifiedExecutionRejection::NONE, *execution.Identity(),
          *execution.Handle(), direct ? direct->rendererGeneration : colorRequest->rendererGeneration,
          execution.RendererExecutionGeneration()};
}

RendererSubmissionCapacity CRendererLibplacebo::GetSubmissionCapacity() const
{
  return m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED && m_graph &&
                 !m_graph->admissionClosed
             ? RendererSubmissionCapacity::AVAILABLE
             : RendererSubmissionCapacity::BLOCKED;
}

KODI::VIDEO::RendererColorCapabilities CRendererLibplacebo::GetColorCapabilities() const
{
  KODI::VIDEO::RendererColorCapabilities capabilities;
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED)
    return capabilities;
  // These are existing S08 execution capabilities only. Output selection
  // remains in the RenderManager/window-system control plane.
  capabilities.sourceImport = KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  capabilities.dolbyVision =
      KODI::VIDEO::DolbyVisionProcessingCapability::SINGLE_LAYER_NO_RESIDUAL;
  capabilities.dolbyVisionNlqReshape = false;
  capabilities.hlg = KODI::VIDEO::HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
#ifdef PL_HAVE_LAV_HDR
  capabilities.hdr10Plus = KODI::VIDEO::Hdr10PlusCapability::PROCESS;
#endif
  capabilities.pqToneMapping = true;
  return capabilities;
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
    const KODI::VIDEO::VideoOutputColorState& output)
{
  if (!m_graph)
    return KODI::VIDEO::ColorOutputSignalSubmissionStatus::UNSUPPORTED_COMPATIBILITY_PATH;
  if (m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsLifetimeCurrent() || !KODI::VIDEO::IsVideoColorOutputStateValid(output))
  {
    return KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  }
  // The control plane has already selected this state. Keep it only as an
  // exact compatibility acknowledgement; this renderer never activates a
  // Wayland image description, EGL colorspace, or HDR mode.
  m_graph->acknowledgedOutput = output;
  return KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED;
}

bool CRendererLibplacebo::IsPictureIdentityCurrent(int, const VideoPictureIdentity&) const
{
  // The legacy index-only compatibility query lacks a lifetime generation and
  // is deliberately not allowed to authorize a reusable standalone slot.
  return false;
}

bool CRendererLibplacebo::IsPictureIdentityCurrent(
    const RenderFrameHandle& handle, const VideoPictureIdentity& identity) const
{
  if (!m_graph || !m_graph->IsExactCurrent())
    return false;
  const auto backend = m_graph->backend->Snapshot();
  const auto slot = m_graph->slots->FindSlotForPresentation(handle, backend.executionContext);
  if (!slot)
    return false;
  const auto snapshot = m_graph->slots->Snapshot(*slot);
  return snapshot && SamePresentation(snapshot->presentationIdentity, identity) &&
         snapshot->resources.primary.primaryHandle == handle;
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

bool CRendererLibplacebo::HasBufferOwnership(const RenderFrameHandle& handle)
{
  if (!m_graph || !m_graph->IsExactCurrent())
    return false;
  const auto backend = m_graph->backend->Snapshot();
  return m_graph->slots->FindSlotForPresentation(handle, backend.executionContext).has_value();
}

void CRendererLibplacebo::RetireFrame(const RenderFrameHandle& handle, RendererRetirementReason)
{
  if (!m_graph || !m_graph->IsExactCurrent())
    return;
  const auto backend = m_graph->backend->Snapshot();
  if (const auto slot =
          m_graph->slots->FindSlotForPresentation(handle, backend.executionContext))
  {
    static_cast<void>(m_graph->slots->Retire(*slot, backend.executionContext));
  }
}

RendererReleaseStatus CRendererLibplacebo::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!m_graph)
    return RendererReleaseStatus::BACKEND_ERROR;
  if (!m_graph->IsExactCurrent())
    return RendererReleaseStatus::SYNC_ERROR;
  const auto backend = m_graph->backend->Snapshot();
  const auto slot = m_graph->slots->FindSlotForPresentation(handle, backend.executionContext);
  if (!slot)
    return RendererReleaseStatus::STALE_HANDLE;
  const auto snapshot = m_graph->slots->Snapshot(*slot);
  if (!snapshot || snapshot->resourceStates.empty())
    return RendererReleaseStatus::BACKEND_ERROR;
  const auto& resource = snapshot->resourceStates.front();
  if (resource.state == KODI::VIDEO::LIBPLACEBO::RendererResourceLifecycleState::NOT_IMPORTED)
  {
    return m_graph->slots->TerminalizeResource(*slot, resource.lease, backend.executionContext) ==
                   KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ACCEPTED
               ? RendererReleaseStatus::RELEASED
               : RendererReleaseStatus::PENDING;
  }
  if (!resource.importerKind)
    return RendererReleaseStatus::PENDING;
  KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* importer =
      *resource.importerKind == KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE
          ? static_cast<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter*>(m_graph->softwareImporter.get())
          : static_cast<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter*>(m_graph->vaapiImporter.get());
  const auto retired =
      m_graph->slots->RetireImportedResource(*slot, resource.lease, backend, *importer);
  return retired == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ACCEPTED
             ? RendererReleaseStatus::RELEASED
         : retired == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::PENDING_COMPLETION ||
                 retired == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW
             ? RendererReleaseStatus::PENDING
             : RendererReleaseStatus::SYNC_ERROR;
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

void CRendererLibplacebo::RenderUpdate(
    const RenderFrameHandle& handle,
    const RenderFrameHandle& handle2,
    bool clear,
    unsigned int flags,
    unsigned int alpha,
    const RendererPresentationAuthorization& authorization,
    const IRendererPresentationAuthorizationValidator& validator)
{
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsExactCurrent() || !authorization.IsStructurallyValid() ||
      authorization.handle != handle ||
      authorization.rendererExecutionGeneration != GetRendererExecutionGeneration() ||
      !validator.IsCurrent(authorization))
  {
    CLog::LogF(LOGDEBUG,
               "STANDALONE-LIBPLACEBO presentation rejected before draw handle={} executionGeneration={}",
               handle.ToString(), authorization.rendererExecutionGeneration);
    return;
  }

  const auto windowSurface = m_graph->windowSystem->GetOpenGLRenderSurfaceLifetimeSnapshot();
  const auto backend = m_graph->backend->Snapshot();
  if (!windowSurface.IsCurrent() || windowSurface.contextGeneration != m_graph->contextGeneration ||
      backend.executionContext.contextGeneration != windowSurface.contextGeneration ||
      !m_graph->renderSurfaceOwner || !m_graph->presentationLayoutOwner)
  {
    CLog::LogF(LOGDEBUG, "STANDALONE-LIBPLACEBO stale drawable rejected before draw handle={}",
               handle.ToString());
    return;
  }

  if (m_graph->windowSurfaceGeneration != windowSurface.surfaceGeneration)
  {
    m_graph->renderSurface = m_graph->renderSurfaceOwner->Publish(backend.executionContext);
    m_graph->windowSurfaceGeneration = windowSurface.surfaceGeneration;
  }
  if (!m_graph->renderSurface)
    return;

  CRect source, destination, view;
  GetVideoRect(source, destination, view);
  LibplaceboPresentationLayoutSnapshot layout{};
  layout.surface = *m_graph->renderSurface;
  layout.backbufferPixelWidth = windowSurface.pixelWidth;
  layout.backbufferPixelHeight = windowSurface.pixelHeight;
  layout.destination = {{{destination.x1, destination.y1}, {destination.x2, destination.y1},
                         {destination.x2, destination.y2}, {destination.x1, destination.y2}}};
  layout.compositeAlpha = 1.0F;
  layout.authorization = {authorization.identity, authorization.handle,
                          authorization.rendererExecutionGeneration};
  if (!m_graph->presentationLayoutOwner->Publish(layout))
    return;

  // Poll before new issue. This is the only normal GL-context-serialized
  // maintenance location; it never fabricates W/P completion.
  static_cast<void>(m_graph->executor->MaintainCompletions(
      *m_graph->backend, *m_graph->completionProvider, *m_graph->slots, *m_graph->target));

  KODI::VIDEO::LIBPLACEBO::RendererSlotHandle slot;
  if (const auto* staged =
          m_graph->slots->FindStagedSubmission(handle, backend.executionContext, &slot))
  {
    KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest importRequest{
        staged->picture.get(), staged->primary, backend.executionContext, backend};
    KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* importer{};
    const auto softwareAdmission = m_graph->softwareImporter->CanImport(importRequest);
    const auto vaapiAdmission = m_graph->vaapiImporter->CanImport(importRequest);
    if (softwareAdmission ==
        KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::ACCEPTED)
    {
      importer = m_graph->softwareImporter.get();
    }
    else if (vaapiAdmission ==
             KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::ACCEPTED)
    {
      importer = m_graph->vaapiImporter.get();
    }
    if (importer == nullptr)
    {
      CLog::LogF(LOGERROR,
                 "STANDALONE-LIBPLACEBO unsupported source handle={} layout={} planes={} "
                 "softwareAdmission={} vaapiAdmission={}",
                 handle.ToString(), static_cast<int>(staged->picture->sourceColorState.layout.kind),
                 staged->picture->sourceColorState.layout.planeCount,
                 static_cast<int>(softwareAdmission), static_cast<int>(vaapiAdmission));
      static_cast<void>(m_graph->slots->Retire(slot, backend.executionContext));
      static_cast<void>(m_graph->slots->TerminalizeResource(slot, staged->primary,
                                                            backend.executionContext));
      return;
    }

    auto imported = importer->Import(importRequest);
    if (imported.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS ||
        !imported.imported)
    {
      CLog::LogF(LOGERROR, "STANDALONE-LIBPLACEBO import failed handle={} status={}",
                 handle.ToString(), static_cast<int>(imported.status));
      static_cast<void>(m_graph->slots->Retire(slot, backend.executionContext));
      static_cast<void>(m_graph->slots->TerminalizeResource(slot, staged->primary,
                                                            backend.executionContext));
      return;
    }
    auto importedLayout = ToQualifiedImportedLayout(imported.imported->layout);
    if (!importedLayout ||
        m_graph->slots->AttachImportedResource(slot, staged->primary, backend.executionContext,
                                                *imported.imported, *importer, backend) !=
            KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::ACCEPTED)
    {
      CLog::LogF(LOGERROR, "STANDALONE-LIBPLACEBO import publication failed handle={}",
                 handle.ToString());
      return;
    }

    KODI::VIDEO::QualifiedVideoExecution execution = staged->execution;
    if (auto* request = std::get_if<KODI::VIDEO::VideoColorRenderRequest>(&execution.value))
      request->importedLayout = *importedLayout;
    const auto render = m_graph->executor->ExecutePrimary(
        *m_graph->backend, *m_graph->core, *m_graph->completionProvider, *m_graph->slots,
        *m_graph->target, slot, staged->picture->identity, staged->primary, execution);
    // The importer owns the source lifetime after AttachImportedResource; the
    // staged CopyRef is now redundant even if render issued/failed and is
    // never used to retry a possibly-issued operation.
    m_graph->slots->ClearStagedSubmission(slot, backend.executionContext);
    if (render.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
    {
      CLog::LogF(LOGERROR, "STANDALONE-LIBPLACEBO render failed handle={} work={} status={}",
                 handle.ToString(), render.work.workGeneration, static_cast<int>(render.status));
      return;
    }
  }

  const auto& current = m_graph->target->CurrentContent();
  const auto& publishedLayout = m_graph->presentationLayoutOwner->Current();
  if (!current || !current->IsPresentable() || !publishedLayout ||
      !SamePresentation(current->presentation, authorization.identity) ||
      !validator.IsCurrent(authorization))
    return;
  auto targetBorrow = m_graph->target->Borrow();
  const auto executionLease =
      m_graph->backend->AcquireExecutionLease(backend.executionContext, backend.executionDomain);
  if (!targetBorrow || !executionLease.IsAccepted())
    return;
  CRenderManagerPresentationAuthorizationAdapter presentationValidator{validator};
  KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationRequest present{
      current->identity.renderedWork, m_graph->target->Descriptor().identity, backend.executionDomain,
      authorization.identity, current->identity, &*targetBorrow, &executionLease, &*publishedLayout,
      m_graph->presentationLayoutOwner.get(), &presentationValidator};
  const auto presented = m_graph->presenter->Present(present);
  if (presented.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS &&
      presented.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER)
  {
    CLog::LogF(LOGERROR, "STANDALONE-LIBPLACEBO presentation failed handle={} status={}",
               handle.ToString(), static_cast<int>(presented.status));
  }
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
