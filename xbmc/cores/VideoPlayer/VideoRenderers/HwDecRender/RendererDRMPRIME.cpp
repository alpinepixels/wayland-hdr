/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererDRMPRIME.h"

#include "DRMPRIMEFlush.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DRMPRIMECaptureGLES.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/VideoLayerBridgeDRMPRIME.h"
#include "cores/VideoPlayer/VideoRenderers/RenderCapture.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"

using namespace KODI::WINDOWING::GBM;

bool CRendererDRMPRIME::RenderCapture(int index, CRenderCapture* capture)
{
  capture->BeginRender();
  capture->EndRender();
  return true;
}

CRendererDRMPRIME::~CRendererDRMPRIME()
{
  Flush(false);

  auto* winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());

  // Clear the scanout colorspace and HDR metadata set during Configure so
  // the GUI after playback falls back to Default / SDR.
  winSystem->SetGuiCompositing(false);
  winSystem->SetHDR(nullptr);
  winSystem->SetColorimetry(nullptr);
}

CBaseRenderer* CRendererDRMPRIME::Create(CVideoBuffer* buffer)
{
  auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER))
    return nullptr;

  if (buffer && settings->GetInt(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER) == 0)
  {
    auto buf = dynamic_cast<CVideoBufferDRMPRIME*>(buffer);
    if (!buf)
      return nullptr;

    auto winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    if (!winSystem)
      return nullptr;

    auto drm = std::static_pointer_cast<CDRMAtomic>(winSystem->GetDrm());
    if (!drm)
      return nullptr;

    if (!buf->AcquireDescriptor())
      return nullptr;

    AVDRMFrameDescriptor* desc = buf->GetDescriptor();
    if (!desc)
    {
      buf->ReleaseDescriptor();
      return nullptr;
    }

    AVDRMLayerDescriptor* layer = &desc->layers[0];
    uint32_t format = layer->format;
    uint64_t modifier = desc->objects[0].format_modifier;
    uint64_t width = buf->GetWidth();
    uint64_t height = buf->GetHeight();

    buf->ReleaseDescriptor();

    auto gui = drm->GetGuiPlane();
    if (!gui)
      return nullptr;

    if (!drm->FindVideoAndGuiPlane(format, modifier, width, height))
      return nullptr;

    return new CRendererDRMPRIME();
  }

  return nullptr;
}

void CRendererDRMPRIME::Register()
{
  CWinSystemGbm* winSystem = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (winSystem && std::dynamic_pointer_cast<CDRMAtomic>(winSystem->GetDrm()))
  {
    CServiceBroker::GetSettingsComponent()
        ->GetSettings()
        ->GetSetting(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER)
        ->SetVisible(true);
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("drm_prime", CRendererDRMPRIME::Create);
    return;
  }
}

bool CRendererDRMPRIME::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  m_format = picture.videoBuffer->GetFormat();
  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;

  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsColorMatrix(picture.color_space, picture.iWidth, picture.iHeight) |
             GetFlagsColorPrimaries(picture.color_primaries) |
             GetFlagsStereoMode(picture.stereoMode);

  // Signal source colorimetry and HDR metadata on the scanout via the DRM
  // Colorspace and HDR_OUTPUT_METADATA connector properties. The direct-to-
  // plane scanout path bypasses GL video rendering entirely.
  if (auto* winSystem = CServiceBroker::GetWinSystem())
  {
    winSystem->SetColorimetry(&picture);

    const bool passthroughHDR = winSystem->SetHDR(&picture);
    CLog::Log(LOGDEBUG, "CRendererDRMPRIME::Configure: HDR passthrough: {}",
              passthroughHDR ? "on" : "off");

    const bool hdrFboActive =
        passthroughHDR && winSystem->SetGuiCompositing(picture.color_transfer);
    if (passthroughHDR && !hdrFboActive)
      CLog::Log(LOGWARNING, "CRendererDRMPRIME::Configure: HDR passthrough active but "
                            "GUI compositing not supported by windowing system");
  }

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  Flush(false);

  m_bConfigured = true;
  return true;
}

void CRendererDRMPRIME::ManageRenderArea()
{
  CBaseRenderer::ManageRenderArea();

  RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  if (info.iScreenWidth != info.iWidth)
  {
    CalcDestRect(0, 0, info.iScreenWidth, info.iScreenHeight,
                 GetAspectRatio() * CDisplaySettings::GetInstance().GetPixelRatio(),
                 CDisplaySettings::GetInstance().GetZoomAmount(),
                 CDisplaySettings::GetInstance().GetVerticalShift(), m_planeDestRect);
  }
  else
  {
    m_planeDestRect = m_destRect;
  }
}

void CRendererDRMPRIME::AddVideoPicture(const VideoPicture& picture, int index)
{
  BUFFER& buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    CLog::LogF(LOGERROR, "unreleased video buffer");
    buf.videoBuffer->Release();
  }
  buf.videoBuffer = picture.videoBuffer;
  buf.videoBuffer->Acquire();

  // CDVDVideoCodecDRMPRIME fills its buffers at decode; CVideoBufferDMA arrives unfilled
  auto* drmBuffer = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (drmBuffer && !dynamic_cast<CVideoBufferDRMPRIMEFFmpeg*>(drmBuffer))
    drmBuffer->SetPictureParams(picture);
}

RendererSubmissionResult CRendererDRMPRIME::SubmitVideoPicture(const VideoPicture& picture,
                                                               const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid DRMPRIME submission handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::INVALID_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!picture.videoBuffer)
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing DRMPRIME submission without video buffer handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  BUFFER& buf = m_buffers[handle.index];
  if (buf.generation != 0 || buf.videoBuffer)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing DRMPRIME submission into occupied slot handle={} "
               "currentGeneration={} hasVideoBuffer={}",
               handle.ToString(), buf.generation, buf.videoBuffer != nullptr);
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  AddVideoPicture(picture, handle.index);

  if (buf.videoBuffer != picture.videoBuffer)
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER DRMPRIME backend rejected submission handle={}",
               handle.ToString());
    ReleaseBuffer(handle.index);
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  buf.identity = picture.identity;
  buf.sourcePacketSequence = picture.sourcePacketSequence;
  buf.generation = handle.generation;

  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

RendererFlushResult CRendererDRMPRIME::FlushWithDisposition(bool saveBuffers)
{
  return FlushWithDisposition(
      {saveBuffers ? RenderFlushReason::TIMELINE_INVALIDATION
                   : RenderFlushReason::RECONFIGURE});
}

RendererFlushResult CRendererDRMPRIME::FlushWithDisposition(
    const RenderFlushRequest& request)
{
  RendererFlushResult result;
  result.buffersPreserved = DRMPRIME::AllowsFlushReuse(request);
  bool allComplete = true;

  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    RendererFlushSlotDisposition disposition;
    disposition.index = i;
    disposition.generation = m_buffers[i].generation;

    const RenderFrameHandle handle{i, disposition.generation};
    const bool retainedByScanout =
        m_videoLayerBridge && m_videoLayerBridge->HasBufferOwnership(handle);
    if (DRMPRIME::DirectReleaseComplete(handle, retainedByScanout))
    {
      ReleaseBuffer(i);
      disposition.releaseStatus = RendererReleaseStatus::RELEASED;
    }
    else
    {
      // The video-layer bridge owns the framebuffer, GEM handles, descriptor,
      // and buffer reference until KMS scanout completion is established.
      // Retain exact asynchronous retirement responsibility rather than
      // guessing that physical completion has occurred.
      disposition.releaseStatus = RendererReleaseStatus::PENDING;
      disposition.asynchronousRetirementAccepted = true;
      allComplete = false;
    }

    result.slots.emplace_back(disposition);
  }

  result.gpuIdle = allComplete;
  return result;
}

void CRendererDRMPRIME::ReleaseBuffer(int index)
{
  BUFFER& buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }

  buf.identity.Reset();
  buf.sourcePacketSequence = 0;
  buf.generation = 0;
}

bool CRendererDRMPRIME::ReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid DRMPRIME release handle={}",
               handle.ToString());
    return false;
  }

  const BUFFER& buf = m_buffers[handle.index];
  if (buf.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale DRMPRIME release handle={} currentGeneration={}",
               handle.ToString(), buf.generation);
    return false;
  }

  ReleaseBuffer(handle.index);
  return true;
}

bool CRendererDRMPRIME::NeedBuffer(int index)
{
  return m_lastRenderBuffer.index == index;
}

RendererReleaseStatus CRendererDRMPRIME::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER invalid DRMPRIME terminal-release handle={}",
               handle.ToString());
    return RendererReleaseStatus::INVALID_HANDLE;
  }

  const BUFFER& buf = m_buffers[handle.index];
  if (buf.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER stale DRMPRIME terminal-release handle={} currentGeneration={}",
               handle.ToString(), buf.generation);
    return RendererReleaseStatus::STALE_HANDLE;
  }

  if ((m_videoLayerBridge && m_videoLayerBridge->HasBufferOwnership(handle)) ||
      m_lastRenderBuffer == handle)
    return RendererReleaseStatus::PENDING;

  return ReleaseBuffer(handle) ? RendererReleaseStatus::RELEASED
                               : RendererReleaseStatus::BACKEND_ERROR;
}

bool CRendererDRMPRIME::IsPictureIdentityCurrent(const RenderFrameHandle& handle,
                                                 const VideoPictureIdentity& identity) const
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
    return false;

  const BUFFER& buf = m_buffers[handle.index];
  return buf.generation == handle.generation && buf.identity.epoch == identity.epoch &&
         buf.identity.sequence == identity.sequence &&
         buf.identity.timelineGeneration == identity.timelineGeneration;
}

bool CRendererDRMPRIME::CaptureVideoFrame(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                                          KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  if (m_iLastRenderBuffer < 0)
    return false;

  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(m_buffers[m_iLastRenderBuffer].videoBuffer);
  if (!buffer || !buffer->IsValid())
    return false;

  return CaptureDRMPRIMEVideo(buffer, spec, result);
}

CRenderInfo CRendererDRMPRIME::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = NUM_BUFFERS;
  return info;
}

void CRendererDRMPRIME::Update()
{
  if (!m_bConfigured)
    return;

  ManageRenderArea();
}

void CRendererDRMPRIME::RenderUpdate(
    int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  if (index < 0 || index >= NUM_BUFFERS)
    return;

  RenderUpdate({index, m_buffers[index].generation}, {}, clear, flags, alpha);
}

void CRendererDRMPRIME::RenderUpdate(const RenderFrameHandle& handle,
                                     const RenderFrameHandle& handle2,
                                     bool clear,
                                     unsigned int flags,
                                     unsigned int alpha)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid DRMPRIME render handle={}",
               handle.ToString());
    return;
  }

  const BUFFER& slot = m_buffers[handle.index];
  if (slot.generation != handle.generation)
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing stale DRMPRIME render handle={} currentGeneration={}",
               handle.ToString(), slot.generation);
    return;
  }

  if (m_lastRenderBuffer == handle && m_videoLayerBridge)
  {
    m_videoLayerBridge->UpdateVideoPlane();
    return;
  }

  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(slot.videoBuffer);
  if (!buffer || !buffer->IsValid())
    return;

  if (!m_videoLayerBridge)
  {
    CWinSystemGbm* winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    m_videoLayerBridge =
        std::dynamic_pointer_cast<CVideoLayerBridgeDRMPRIME>(winSystem->GetVideoLayerBridge());
    if (!m_videoLayerBridge)
      m_videoLayerBridge = std::make_shared<CVideoLayerBridgeDRMPRIME>(
          std::dynamic_pointer_cast<CDRMAtomic>(winSystem->GetDrm()));
    winSystem->RegisterVideoLayerBridge(m_videoLayerBridge);
  }

  if (!m_lastRenderBuffer.QueueIndexValid(NUM_BUFFERS))
    m_videoLayerBridge->Configure(buffer);

  m_videoLayerBridge->SetVideoPlane(buffer, handle, m_planeDestRect);
  m_lastRenderBuffer = handle;
}

bool CRendererDRMPRIME::ConfigChanged(const VideoPicture& picture)
{
  if (picture.videoBuffer->GetFormat() != m_format)
    return true;

  return false;
}

bool CRendererDRMPRIME::Supports(ERENDERFEATURE feature) const
{
  switch (feature)
  {
    case RENDERFEATURE_STRETCH:
    case RENDERFEATURE_ZOOM:
    case RENDERFEATURE_VERTICAL_SHIFT:
    case RENDERFEATURE_PIXEL_RATIO:
      return true;
    default:
      return false;
  }
}

bool CRendererDRMPRIME::Supports(ESCALINGMETHOD method) const
{
  return false;
}
