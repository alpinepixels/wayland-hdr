/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "RendererLibplacebo.h"

#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"

using KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderCore;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboRendererSlots;
using KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend;
using KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi;
using KODI::VIDEO::LIBPLACEBO::RendererSlotShutdownStatus;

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
  // S11.2A records only manager-owned authority. Actual graph composition and
  // frame admission remain blocked until S11.2/S11.3.
  m_boundRendererExecutionGeneration = generation;
  return RendererExecutionBindStatus::ACCEPTED;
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

bool CRendererLibplacebo::Configure(const VideoPicture&, float, unsigned int)
{
  return false;
}

bool CRendererLibplacebo::IsConfigured()
{
  return false;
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

void CRendererLibplacebo::UnInit()
{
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
  return false;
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
