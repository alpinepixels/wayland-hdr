/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinRenderer.h"

#include "RenderCapture.h"
#include "RenderCaptureDX.h"
#include "RenderFactory.h"
#include "RenderFlags.h"
#include "guilib/GUITextureD3D.h"
#include "rendering/dx/RenderContext.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#include "windows/RendererDXVA.h"
#include "windows/RendererShaders.h"
#include "windows/RendererSoftware.h"

#include <mutex>
#include <utility>

struct render_details
{
  using map = std::map<RenderMethod, int>;
  using weights_fn = std::function<void(map&, const VideoPicture&)>;
  using create_fn = std::function<CRendererBase*(CVideoSettings&)>;

  RenderMethod method;
  std::string name;
  create_fn create;
  weights_fn weights;

  template<class T>
  constexpr static render_details get(RenderMethod method, const std::string& name)
  {
    return { method, name, T::Create, T::GetWeight };
  }
};

static std::vector<render_details> RenderMethodDetails = {
  render_details::get<CRendererSoftware>(RENDER_SW, "Software"),
  render_details::get<CRendererShaders>(RENDER_PS, "Pixel Shaders"),
  render_details::get<CRendererDXVA>(RENDER_DXVA, "DXVA"),
};

CBaseRenderer* CWinRenderer::Create(CVideoBuffer*)
{
  return new CWinRenderer();
}

bool CWinRenderer::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", Create);
  return true;
}

CWinRenderer::CWinRenderer()
{
  m_format = AV_PIX_FMT_NONE;
  PreInit();
}

CWinRenderer::~CWinRenderer()
{
  CWinRenderer::UnInit();
}

CRendererBase* CWinRenderer::SelectRenderer(const VideoPicture& picture)
{
  int iRequestedMethod = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);
  CLog::LogF(LOGDEBUG, "requested render method: {}", iRequestedMethod);

  std::map<RenderMethod, int> weights;
  for (auto& details : RenderMethodDetails)
    details.weights(weights, picture);

  RenderMethod method;
  switch (iRequestedMethod)
  {
  case RENDER_METHOD_SOFTWARE:
    if (weights[RENDER_SW])
    {
      method = RENDER_SW;
      break;
    }
    // fallback to PS
  case RENDER_METHOD_D3D_PS:
    if (weights[RENDER_PS])
    {
      method = RENDER_PS;
      break;
    }
    //fallback to DXVA
  case RENDER_METHOD_DXVA:
    if (weights[RENDER_DXVA])
    {
      method = RENDER_DXVA;
      break;
    }
    // fallback to AUTO
  case RENDER_METHOD_AUTO:
  default:
  {
    const auto it = std::max_element(weights.begin(), weights.end(),
      [](auto& w1, auto& w2) { return w1.second < w2.second; });

    if (it != weights.end())
    {
      method = it->first;
      break;
    }

    // there is no elements in weights, so no renderer which supports incoming video buffer
    CLog::LogF(LOGERROR, "unable to select render method for video buffer");
    return nullptr;
  }
  }

  const auto it = std::find_if(RenderMethodDetails.begin(), RenderMethodDetails.end(),
    [method](render_details& d) { return d.method == method; });

  if (it != RenderMethodDetails.end())
  {
    CLog::LogF(LOGDEBUG, "selected render method: {}", it->name);
    return it->create(m_videoSettings);
  }

  // something goes really wrong
  return nullptr;
}

CRect CWinRenderer::GetScreenRect() const
{
  CRect screenRect(0.f, 0.f,
    static_cast<float>(CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth()),
    static_cast<float>(CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight()));

  switch (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode())
  {
    case RenderStereoMode::SPLIT_HORIZONTAL:
      screenRect.y2 *= 2;
      break;
    case RenderStereoMode::SPLIT_VERTICAL:
      screenRect.x2 *= 2;
      break;
    default:
      break;
  }

  return screenRect;
}

bool CWinRenderer::Configure(const VideoPicture &picture, float fps, unsigned int orientation)
{
  m_pendingColorOutput.reset();
  m_sourceWidth       = picture.iWidth;
  m_sourceHeight      = picture.iHeight;
  m_renderOrientation = orientation;
  m_fps = fps;
  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsColorMatrix(picture.color_space, picture.iWidth, picture.iHeight) |
             GetFlagsColorPrimaries(picture.color_primaries) |
             GetFlagsStereoMode(picture.stereoMode);
  m_format = picture.videoBuffer->GetFormat();

  // calculate the input frame aspect ratio
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  m_renderer.reset(SelectRenderer(picture));
  if (!m_renderer || !m_renderer->Configure(picture, fps, orientation))
  {
    m_renderer.reset();
    return false;
  }

  m_bConfigured = true;
  return true;
}

int CWinRenderer::NextBuffer() const
{
  return m_renderer->NextBuffer();
}

void CWinRenderer::AddVideoPicture(const VideoPicture &picture, int index)
{
  m_renderer->AddVideoPicture(picture, index);
}

KODI::VIDEO::RendererColorCapabilities CWinRenderer::GetColorCapabilities() const
{
  using namespace KODI::VIDEO;

  // The existing Windows DXVA, pixel-shader and software paths already import
  // progressive pictures and perform PQ-to-SDR tone mapping. HLG remains
  // undeclared until derived HDR10 metadata and exact qualified execution are
  // represented by the output contract.
  RendererColorCapabilities capabilities;
  capabilities.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  capabilities.dolbyVision = DolbyVisionProcessingCapability::NONE;
  capabilities.hlg = HlgProcessingCapability::NONE;
  capabilities.hdr10Plus = Hdr10PlusCapability::NONE;
  capabilities.pqToneMapping = true;
  capabilities.nativePlatformPresentation = false;
  return capabilities;
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus CWinRenderer::SubmitColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output)
{
  using namespace KODI::VIDEO;

  if (!IsWindowsColorOutputSignalSupported(output))
  {
    CLog::LogF(
        LOGDEBUG,
        "COLOR-POLICY Windows compatibility renderer rejected output encoding={} mode={}",
        static_cast<int>(output.encoding), static_cast<int>(output.mode));
    return ColorOutputSignalSubmissionStatus::REJECTED;
  }

  // RenderManager holds m_rendererLifecycleMutex across this call and its
  // immediately following SubmitVideoPicture(). Reject a second signal rather
  // than replacing an unconsumed exact submission authority.
  if (m_pendingColorOutput)
  {
    CLog::Log(LOGERROR,
              "COLOR-POLICY Windows renderer refused an output signal while the prior "
              "signal is still pending submission");
    return ColorOutputSignalSubmissionStatus::REJECTED;
  }

  m_pendingColorOutput = output;
  return ColorOutputSignalSubmissionStatus::ACCEPTED;
}

RendererSubmissionResult CWinRenderer::SubmitVideoPicture(const VideoPicture& picture,
                                                          const RenderFrameHandle& handle)
{
  return SubmitVideoPictureWithColorExecution(picture, handle, nullptr);
}

RendererSubmissionResult CWinRenderer::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest)
{
  return SubmitVideoPictureWithColorExecution(picture, handle, &colorRequest);
}

KODI::VIDEO::RendererQualifiedExecutionAdmission CWinRenderer::AdmitQualifiedExecution(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const
{
  if (!m_pendingColorOutput)
  {
    return KODI::VIDEO::RejectRendererQualifiedExecution(
        colorRequest,
        KODI::VIDEO::RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
  }

  return KODI::VIDEO::AdmitWindowsQualifiedExecution(
      colorRequest, *m_pendingColorOutput, GetRendererExecutionGeneration());
}

RendererSubmissionResult CWinRenderer::SubmitVideoPictureWithColorExecution(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::VideoColorRenderRequest* colorRequest)
{
  using namespace KODI::VIDEO;

  // Consume on every attempt. If this attempt is rejected, its signal must
  // not be paired with a later frame.
  const std::optional<VideoOutputColorState> submittedOutput =
      std::exchange(m_pendingColorOutput, std::nullopt);

  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid Windows submission handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::INVALID_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!m_bConfigured || !m_renderer || !picture.videoBuffer)
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing unsupported Windows submission handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!picture.identity.IsPresentationAdmissible())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing Windows submission with invalid picture identity "
                         "handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::INVALID_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!submittedOutput)
  {
    CLog::LogF(LOGERROR, "COLOR-POLICY Windows submission has no exact output signal handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (colorRequest)
  {
    const auto admission =
        AdmitWindowsQualifiedExecution(*colorRequest, *submittedOutput,
                                       GetRendererExecutionGeneration());
    if (!admission.IsAccepted())
    {
      CLog::LogF(LOGERROR,
                 "COLOR-POLICY Windows submission rejected common qualified admission "
                 "handle={} rejection={}",
                 handle.ToString(), static_cast<int>(admission.rejection));
      return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
              RendererSubmissionDisposition::CALLER_RETAINED};
    }
  }

  BUFFER& slot = m_buffers[handle.index];
  if (slot.generation != 0)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing Windows submission into occupied slot "
               "handle={} currentGeneration={}",
               handle.ToString(), slot.generation);
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  WindowsColorExecutionResult execution =
      colorRequest ? ResolveWindowsQualifiedColorExecution(*colorRequest, *submittedOutput, handle,
                                                            picture.identity)
                   : ResolveWindowsDirectColorExecution(picture.sourceColorState, *submittedOutput);
  if (!execution.IsAccepted())
  {
    CLog::LogF(LOGERROR,
               "COLOR-POLICY Windows submission rejected colour execution handle={} status={} "
               "qualified={}",
               handle.ToString(), static_cast<int>(execution.status), colorRequest != nullptr);
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  const WindowsColorExecutionIntentResult intent =
      ResolveWindowsColorExecutionIntent(*execution.plan);
  if (!intent.IsAccepted())
  {
    CLog::LogF(LOGERROR,
               "COLOR-POLICY Windows submission cannot execute retained plan handle={} status={}",
               handle.ToString(), static_cast<int>(intent.status));
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  const WindowsColorExecutionBinding binding{
      handle, picture.identity, *execution.plan,
      colorRequest ? colorRequest->rendererGeneration : 0,
      colorRequest ? colorRequest->rendererExecutionGeneration : 0};
  const WindowsColorExecutionBindingStatus bindStatus = m_colorExecutionBindings.Bind(binding);
  if (bindStatus != WindowsColorExecutionBindingStatus::BOUND)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing Windows colour execution binding handle={} status={}",
               handle.ToString(), static_cast<int>(bindStatus));
    return {bindStatus == WindowsColorExecutionBindingStatus::OCCUPIED
                ? RendererSubmissionStatus::STALE_HANDLE
                : RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!m_renderer->SubmitVideoPicture(picture, handle.index))
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER Windows backend rejected submission handle={}",
               handle.ToString());
    ClearWindowsColorExecution(handle, picture.identity);
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  slot.identity = picture.identity;
  slot.sourcePacketSequence = picture.sourcePacketSequence;
  slot.generation = handle.generation;

  CLog::LogF(LOGDEBUG,
             "FRAMEOWNER Windows submission accepted handle={} "
             "epoch={} sequence={} packet={} timeline={}",
             handle.ToString(), picture.identity.epoch, picture.identity.sequence,
             picture.sourcePacketSequence, picture.identity.timelineGeneration);

  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

void CWinRenderer::Update()
{
  if (!m_bConfigured)
    return;

  ManageRenderArea();
  m_renderer->ManageTextures();
}

void CWinRenderer::RenderUpdate(
    int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  if (index < 0 || index >= NUM_BUFFERS)
    return;

  RenderUpdate({index, m_buffers[index].generation}, {}, clear, flags, alpha);
}

void CWinRenderer::RenderUpdate(const RenderFrameHandle& handle,
                                const RenderFrameHandle& handle2,
                                bool clear,
                                unsigned int flags,
                                unsigned int alpha)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid Windows render handle={}", handle.ToString());
    return;
  }

  const BUFFER& slot = m_buffers[handle.index];
  if (slot.generation != handle.generation)
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing stale Windows render handle={} currentGeneration={}",
               handle.ToString(), slot.generation);
    return;
  }

  if (!m_bConfigured || !m_renderer)
    return;

  const auto executionPlan =
      m_colorExecutionBindings.Lookup(handle, slot.identity, GetRendererExecutionGeneration());
  if (!executionPlan)
  {
    CLog::LogF(LOGERROR,
               "COLOR-POLICY refusing Windows render without an exact execution binding "
               "handle={} epoch={} sequence={} timeline={}",
               handle.ToString(), slot.identity.epoch, slot.identity.sequence,
               slot.identity.timelineGeneration);
    return;
  }

  if (clear)
    ClearBackBuffer();

  DX::Windowing()->SetAlphaBlendEnable(alpha < 255);

  ManageRenderArea();
  if (!m_renderer->Render(handle.index, handle2.index, DX::Windowing()->GetBackBuffer(), m_sourceRect,
                          m_destRect, GetScreenRect(), flags, *executionPlan))
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER Windows renderer refused retained colour execution plan handle={} epoch={} "
               "sequence={} timeline={}",
               handle.ToString(), slot.identity.epoch, slot.identity.sequence,
               slot.identity.timelineGeneration);
    return;
  }

  BUFFER& renderedSlot = m_buffers[handle.index];
  auto deviceResources = DX::DeviceResources::Get();
  auto* device = deviceResources->GetD3DDevice();
  auto* immediateContext = deviceResources->GetImmediateContext();

  if (!renderedSlot.gpuCompletionQuery)
  {
    CD3D11_QUERY_DESC queryDesc(D3D11_QUERY_EVENT);
    const HRESULT createResult =
        device->CreateQuery(&queryDesc, renderedSlot.gpuCompletionQuery.ReleaseAndGetAddressOf());
    if (FAILED(createResult))
    {
      CLog::LogF(LOGERROR,
                 "FRAMEOWNER Windows completion-query creation failed handle={}",
                 handle.ToString());
    }
  }

  if (renderedSlot.gpuCompletionQuery)
  {
    // The video renderer records through Kodi's deferred D3D context.
    // Submit those commands before inserting the completion marker on the
    // immediate context so the event covers this exact frame's GPU work.
    deviceResources->FinishCommandList();
    immediateContext->End(renderedSlot.gpuCompletionQuery.Get());
    renderedSlot.gpuUseGeneration = handle.generation;
  }
  else
  {
    // Preserve the generation as requiring synchronization. Retirement will
    // report SYNC_ERROR rather than incorrectly treating missing evidence as
    // completion.
    renderedSlot.gpuUseGeneration = handle.generation;
  }

  DX::Windowing()->SetAlphaBlendEnable(true);
}

bool CWinRenderer::RenderCapture(int index, CRenderCapture* capture)
{
  if (!m_bConfigured)
    return false;

  capture->BeginRender();
  if (capture->GetState() != CAPTURESTATE_FAILED)
  {
    const CRect destRect(0, 0, static_cast<float>(capture->GetWidth()),
                         static_cast<float>(capture->GetHeight()));

    auto cap = static_cast<CRenderCaptureDX*>(capture);

    m_renderer->Render(cap->GetTarget(), m_sourceRect, destRect, GetScreenRect());
    capture->EndRender();

    return true;
  }

  return false;
}

void CWinRenderer::SetBufferSize(int numBuffers)
{
  if (!m_bConfigured)
    return;

  m_renderer->SetBufferSize(numBuffers);
}

void CWinRenderer::PreInit()
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  m_bConfigured = false;
  UnInit();
}

void CWinRenderer::UnInit()
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  m_renderer.reset();
  m_pendingColorOutput.reset();
  m_colorExecutionBindings.ClearAll();
  for (BUFFER& slot : m_buffers)
  {
    slot.identity.Reset();
    slot.sourcePacketSequence = 0;
    slot.generation = 0;
    slot.gpuUseGeneration = 0;
    slot.gpuCompletionQuery = nullptr;
  }
  m_bConfigured = false;
}

RendererFlushResult CWinRenderer::FlushWithDisposition(bool saveBuffers)
{
  RendererFlushResult result;
  m_pendingColorOutput.reset();
  if (!m_bConfigured || !m_renderer)
    return result;

  /*
   * Do not destructively flush the inner Windows renderer while an exact
   * generation may still be referenced by submitted D3D work.
   *
   * CRendererBase::Flush(false) deletes CRenderBuffer objects and therefore
   * releases their VideoPicture references. That is terminal resource
   * destruction and may only happen after every live outer generation has
   * exact physical-completion evidence.
   *
   * Flush(true) preserves those resources while retirement is reconciled.
   */
  const bool preservationAccepted = m_renderer->Flush(true);
  result.buffersPreserved = preservationAccepted && saveBuffers;

  /*
   * A terminal flush may occur when no later Present() is going to submit
   * additional work. Flush the immediate context so already-inserted event
   * queries can make progress. This is queue submission only: it is not
   * completion evidence and is intentionally non-blocking.
   */
  if (!saveBuffers)
    DX::DeviceResources::Get()->GetImmediateContext()->Flush();

  bool allLiveGenerationsComplete = true;

  for (int index = 0; index < NUM_BUFFERS; ++index)
  {
    BUFFER& slot = m_buffers[index];

    RendererFlushSlotDisposition disposition;
    disposition.index = index;
    disposition.generation = slot.generation;
    disposition.bufferPreserved = result.buffersPreserved;
    disposition.texturePreserved = result.buffersPreserved;
    disposition.mappingPreserved = result.buffersPreserved;

    if (slot.generation != 0)
    {
      if (saveBuffers)
      {
        /*
         * Buffer preservation is not terminal ownership completion.
         * The renderer retains exact responsibility for this generation
         * so completion may be established asynchronously later.
         */
        disposition.releaseStatus = RendererReleaseStatus::PENDING;
        disposition.asynchronousRetirementAccepted = true;
        allLiveGenerationsComplete = false;
      }
      else if (slot.gpuUseGeneration == 0)
      {
        /*
         * The generation was accepted by the renderer but never consumed
         * by D3D. There is no GPU use to wait for.
         */
        disposition.releaseStatus = RendererReleaseStatus::RELEASED;
      }
      else if (slot.gpuUseGeneration == slot.generation &&
               slot.gpuCompletionQuery)
      {
        const HRESULT queryResult =
            DX::DeviceResources::Get()->GetImmediateContext()->GetData(
                slot.gpuCompletionQuery.Get(), nullptr, 0,
                D3D11_ASYNC_GETDATA_DONOTFLUSH);

        if (queryResult == S_OK)
        {
          disposition.releaseStatus = RendererReleaseStatus::RELEASED;
        }
        else if (queryResult == S_FALSE)
        {
          disposition.releaseStatus = RendererReleaseStatus::PENDING;
          disposition.asynchronousRetirementAccepted = true;
          allLiveGenerationsComplete = false;
        }
        else if (FAILED(queryResult))
        {
          CLog::LogF(
              LOGERROR,
              "FRAMEOWNER Windows flush completion query failed handle={}",
              RenderFrameHandle{index, slot.generation}.ToString());
          disposition.releaseStatus = RendererReleaseStatus::SYNC_ERROR;
          allLiveGenerationsComplete = false;
        }
        else
        {
          disposition.releaseStatus = RendererReleaseStatus::PENDING;
          disposition.asynchronousRetirementAccepted = true;
          allLiveGenerationsComplete = false;
        }
      }
      else
      {
        /*
         * Missing or generation-mismatched synchronization state cannot
         * establish physical completion.
         */
        CLog::LogF(
            LOGERROR,
            "FRAMEOWNER Windows flush synchronization mismatch "
            "handle={} gpuGeneration={} query={}",
            RenderFrameHandle{index, slot.generation}.ToString(),
            slot.gpuUseGeneration,
            slot.gpuCompletionQuery ? "present" : "missing");
        disposition.releaseStatus = RendererReleaseStatus::SYNC_ERROR;
        allLiveGenerationsComplete = false;
      }

      if (disposition.releaseStatus == RendererReleaseStatus::RELEASED)
      {
        /*
         * Exact GPU completion has now been established. Release the inner
         * renderer's VideoPicture reference before clearing outer identity.
         * The CRenderBuffer object itself may remain allocated until the
         * final destructive inner flush below.
         */
        m_renderer->ReleaseBuffer(index);

        ClearWindowsColorExecution({index, slot.generation}, slot.identity);

        slot.identity.Reset();
        slot.sourcePacketSequence = 0;
        slot.generation = 0;
        slot.gpuUseGeneration = 0;
        slot.gpuCompletionQuery = nullptr;
      }
    }

    result.slots.emplace_back(disposition);
  }

  /*
   * Only after every live generation has exact completion evidence may
   * CRendererBase::Flush(false) destroy/reset the inner render-buffer pool.
   *
   * gpuIdle is backend-global diagnostic state only. RenderManager does not
   * accept it as generation-qualified retirement evidence.
   */
  if (!saveBuffers && allLiveGenerationsComplete)
    result.gpuIdle = m_renderer->Flush(false);
  else
    result.gpuIdle = false;

  return result;
}

bool CWinRenderer::Supports(ERENDERFEATURE feature) const
{
  if (!m_bConfigured)
    return false;

  return m_renderer->Supports(feature);
}

bool CWinRenderer::Supports(ESCALINGMETHOD method) const
{
  if (!m_bConfigured)
    return false;

  return m_renderer->Supports(method);
}

bool CWinRenderer::WantsDoublePass()
{
  if (!m_bConfigured)
    return false;

  return m_renderer->WantsDoublePass();
}

bool CWinRenderer::ConfigChanged(const VideoPicture& picture)
{
  if (!m_bConfigured)
    return true;

  return picture.videoBuffer->GetFormat() != m_format;
}

CRenderInfo CWinRenderer::GetRenderInfo()
{
  if (!m_bConfigured)
    return {};

  return m_renderer->GetRenderInfo();
}

void CWinRenderer::ReleaseBuffer(int idx)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
    return;

  BUFFER& slot = m_buffers[idx];
  const RenderFrameHandle handle{idx, slot.generation};
  const VideoPictureIdentity identity = slot.identity;

  if (m_renderer)
    m_renderer->ReleaseBuffer(idx);

  if (handle.HasGeneration())
    ClearWindowsColorExecution(handle, identity);

  slot.identity.Reset();
  slot.sourcePacketSequence = 0;
  slot.generation = 0;
  slot.gpuUseGeneration = 0;
  slot.gpuCompletionQuery = nullptr;
}

bool CWinRenderer::ReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid Windows release handle={}",
               handle.ToString());
    return false;
  }

  const BUFFER& slot = m_buffers[handle.index];
  if (slot.generation != handle.generation)
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing stale Windows release handle={} currentGeneration={}",
               handle.ToString(), slot.generation);
    return false;
  }

  ReleaseBuffer(handle.index);
  return true;
}

bool CWinRenderer::NeedBuffer(int idx)
{
  if (!m_bConfigured || !m_renderer || idx < 0 || idx >= NUM_BUFFERS)
    return false;

  return m_renderer->NeedBuffer(idx);
}

RendererReleaseStatus CWinRenderer::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
    return RendererReleaseStatus::INVALID_HANDLE;

  BUFFER& slot = m_buffers[handle.index];
  if (slot.generation != handle.generation)
    return RendererReleaseStatus::STALE_HANDLE;

  if (NeedBuffer(handle.index))
    return RendererReleaseStatus::PENDING;

  // A submitted frame that was never consumed by D3D has no outstanding GPU
  // use. The renderer-owned VideoPicture reference may be released directly.
  if (slot.gpuUseGeneration == 0)
  {
    return ReleaseBuffer(handle) ? RendererReleaseStatus::RELEASED
                                 : RendererReleaseStatus::BACKEND_ERROR;
  }

  if (slot.gpuUseGeneration != handle.generation || !slot.gpuCompletionQuery)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER Windows terminal-release synchronization mismatch "
               "handle={} gpuGeneration={} query={}",
               handle.ToString(), slot.gpuUseGeneration,
               slot.gpuCompletionQuery ? "present" : "missing");
    return RendererReleaseStatus::SYNC_ERROR;
  }

  const HRESULT queryResult =
      DX::DeviceResources::Get()->GetImmediateContext()->GetData(
          slot.gpuCompletionQuery.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);

  if (queryResult == S_FALSE)
    return RendererReleaseStatus::PENDING;

  if (FAILED(queryResult))
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER Windows terminal-release completion query failed handle={}",
               handle.ToString());
    return RendererReleaseStatus::SYNC_ERROR;
  }

  if (queryResult != S_OK)
    return RendererReleaseStatus::PENDING;

  return ReleaseBuffer(handle) ? RendererReleaseStatus::RELEASED
                               : RendererReleaseStatus::BACKEND_ERROR;
}

bool CWinRenderer::IsPictureIdentityCurrent(const RenderFrameHandle& handle,
                                            const VideoPictureIdentity& identity) const
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
    return false;

  const BUFFER& slot = m_buffers[handle.index];
  return slot.generation == handle.generation && slot.identity.epoch == identity.epoch &&
         slot.identity.sequence == identity.sequence &&
         slot.identity.timelineGeneration == identity.timelineGeneration;
}

void CWinRenderer::ClearWindowsColorExecution(const RenderFrameHandle& handle,
                                              const VideoPictureIdentity& identity)
{
  const auto clearStatus = m_colorExecutionBindings.Clear(handle, identity);
  if (clearStatus != KODI::VIDEO::WindowsColorExecutionBindingStatus::CLEARED)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER Windows colour execution clear refused handle={} status={}",
               handle.ToString(), static_cast<int>(clearStatus));
  }
}

DEBUG_INFO_VIDEO CWinRenderer::GetDebugInfo(int idx)
{
  if (!m_bConfigured)
    return {};

  return m_renderer->GetDebugInfo(idx);
}

CRenderCapture* CWinRenderer::GetRenderCapture()
{
  return new CRenderCaptureDX;
}

void CWinRenderer::ClearBackBuffer() const
{
  // Set the entire backbuffer to black
  // If we do a two pass render, we have to draw a quad. else we might occlude OSD elements.
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
      RENDER_ORDER_ALL_BACK_TO_FRONT)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().Clear(0xff000000);
  }
  else
  {
    ClearBackBufferQuad();
  }
}

void CWinRenderer::ClearBackBufferQuad() const
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());

  DX::Windowing()->SetAlphaBlendEnable(false);
  CGUITextureD3D::DrawQuad(windowRect, DX::Windowing()->UseLimitedColor() ? 0x101010 : 0, nullptr,
                           nullptr, -1.f);
}
