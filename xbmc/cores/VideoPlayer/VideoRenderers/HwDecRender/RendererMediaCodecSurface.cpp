/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererMediaCodecSurface.h"

#include "../RenderFactory.h"
#include "../RenderFlags.h"
#include "DVDCodecs/Video/DVDVideoCodecAndroidMediaCodec.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoRenderers/RenderCapture.h"
#include "rendering/RenderSystem.h"
#include "settings/MediaSettings.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include "platform/android/activity/XBMCApp.h"

#include <chrono>
#include <iterator>
#include <thread>

CRendererMediaCodecSurface::CRendererMediaCodecSurface()
{
  CLog::Log(LOGINFO, "Instancing CRendererMediaCodecSurface");
}

CRendererMediaCodecSurface::~CRendererMediaCodecSurface()
{
  Reset();
}

CBaseRenderer* CRendererMediaCodecSurface::Create(CVideoBuffer* buffer)
{
  if (buffer && dynamic_cast<CMediaCodecVideoBuffer*>(buffer) &&
      !dynamic_cast<CMediaCodecVideoBuffer*>(buffer)->HasSurfaceTexture())
    return new CRendererMediaCodecSurface();
  return nullptr;
}

bool CRendererMediaCodecSurface::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("mediacodec_surface",
                                                  CRendererMediaCodecSurface::Create);
  return true;
}

bool CRendererMediaCodecSurface::Configure(const VideoPicture& picture,
                                           float fps,
                                           unsigned int orientation)
{
  CLog::Log(LOGINFO, "CRendererMediaCodecSurface::Configure");

  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;

  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsColorMatrix(picture.color_space, picture.iWidth, picture.iHeight) |
             GetFlagsColorPrimaries(picture.color_primaries) |
             GetFlagsStereoMode(picture.stereoMode);

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);

  // Configure GUI/OSD for HDR PQ when display is in HDR PQ mode
  if (picture.color_transfer == AVCOL_TRC_SMPTE2084)
  {
    if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
      CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(true);
  }
  else if (picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    if (CServiceBroker::GetWinSystem()->QueryDisplayCapabilities().capabilities.SupportsDolbyVision())
      CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(true);
  }

  return true;
}

CRenderInfo CRendererMediaCodecSurface::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = 4;
  return info;
}

bool CRendererMediaCodecSurface::RenderCapture(int index, CRenderCapture* capture)
{
  capture->BeginRender();
  capture->EndRender();
  return true;
}

void CRendererMediaCodecSurface::AddVideoPicture(const VideoPicture& picture, int index)
void CRendererMediaCodecSurface::AddVideoPicture(const VideoPicture &picture, int index)
{
  ReleaseBuffer(index);

  BUFFER& buf = m_buffers[index];
  if (picture.videoBuffer)
  {
    buf.videoBuffer = picture.videoBuffer;
    buf.videoBuffer->Acquire();
  }
}

RendererSubmissionResult CRendererMediaCodecSurface::SubmitVideoPicture(
    const VideoPicture& picture, const RenderFrameHandle& handle)
{
  constexpr int bufferCount = static_cast<int>(std::size(m_buffers));

  if (!handle.QueueIndexValid(bufferCount) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid MediaCodec Surface submission handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::INVALID_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!picture.videoBuffer || !dynamic_cast<CMediaCodecVideoBuffer*>(picture.videoBuffer))
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing unsupported MediaCodec Surface resource handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  BUFFER& buf = m_buffers[handle.index];
  if (buf.generation != 0 || buf.videoBuffer)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing MediaCodec Surface submission into occupied slot "
               "handle={} currentGeneration={} hasVideoBuffer={}",
               handle.ToString(), buf.generation, buf.videoBuffer != nullptr);
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  AddVideoPicture(picture, handle.index);

  if (buf.videoBuffer != picture.videoBuffer)
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER MediaCodec Surface backend rejected submission handle={}",
               handle.ToString());
    ReleaseBuffer(handle.index);
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  buf.identity = picture.identity;
  buf.sourcePacketSequence = picture.sourcePacketSequence;
  buf.generation = handle.generation;

  CLog::LogF(LOGDEBUG,
             "FRAMEOWNER MediaCodec Surface submission accepted handle={} "
             "epoch={} sequence={} packet={} timeline={}",
             handle.ToString(), picture.identity.epoch, picture.identity.sequence,
             picture.sourcePacketSequence, picture.identity.timelineGeneration);

  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

void CRendererMediaCodecSurface::ReleaseVideoBuffer(int idx, bool render)
{
  BUFFER& buf(m_buffers[idx]);
  if (buf.videoBuffer)
  {
    CMediaCodecVideoBuffer* mcvb(dynamic_cast<CMediaCodecVideoBuffer*>(buf.videoBuffer));
    if (mcvb)
    {
      if (render && m_bConfigured)
        mcvb->RenderUpdate(m_surfDestRect, CXBMCApp::Get().GetNextFrameTime());
      else
        mcvb->ReleaseOutputBuffer(render, 0);
    }
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }
}

void CRendererMediaCodecSurface::ReleaseBuffer(int idx)
{
  BUFFER& buf = m_buffers[idx];

  ReleaseVideoBuffer(idx, false);

  buf.identity.Reset();
  buf.sourcePacketSequence = 0;
  buf.generation = 0;

  if (m_lastRenderBuffer.index == idx)
    m_lastRenderBuffer = {};
}

bool CRendererMediaCodecSurface::ReleaseBuffer(const RenderFrameHandle& handle)
{
  constexpr int bufferCount = static_cast<int>(std::size(m_buffers));

  if (!handle.QueueIndexValid(bufferCount) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid MediaCodec Surface release handle={}",
               handle.ToString());
    return false;
  }

  const BUFFER& buf = m_buffers[handle.index];
  if (buf.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale MediaCodec Surface release handle={} "
               "currentGeneration={}",
               handle.ToString(), buf.generation);
    return false;
  }

  ReleaseBuffer(handle.index);
  return true;
}

RendererReleaseStatus CRendererMediaCodecSurface::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  constexpr int bufferCount = static_cast<int>(std::size(m_buffers));

  if (!handle.QueueIndexValid(bufferCount) || !handle.HasGeneration())
    return RendererReleaseStatus::INVALID_HANDLE;

  const BUFFER& buf = m_buffers[handle.index];
  if (buf.generation != handle.generation)
    return RendererReleaseStatus::STALE_HANDLE;

  // Once presented, ReleaseVideoBuffer() has transferred the decoder buffer
  // to Android's surface. Kodi retains only the slot identity until retirement.
  return ReleaseBuffer(handle) ? RendererReleaseStatus::RELEASED
                               : RendererReleaseStatus::BACKEND_ERROR;
}

bool CRendererMediaCodecSurface::IsPictureIdentityCurrent(
    const RenderFrameHandle& handle, const VideoPictureIdentity& identity) const
{
  constexpr int bufferCount = static_cast<int>(std::size(m_buffers));

  if (!handle.QueueIndexValid(bufferCount) || !handle.HasGeneration())
    return false;

  const BUFFER& buf = m_buffers[handle.index];
  return buf.generation == handle.generation && buf.identity.epoch == identity.epoch &&
         buf.identity.sequence == identity.sequence &&
         buf.identity.timelineGeneration == identity.timelineGeneration;
}

bool CRendererMediaCodecSurface::Supports(ERENDERFEATURE feature) const
{
  if (feature == RENDERFEATURE_ZOOM || feature == RENDERFEATURE_STRETCH ||
      feature == RENDERFEATURE_PIXEL_RATIO || feature == RENDERFEATURE_VERTICAL_SHIFT ||
      feature == RENDERFEATURE_ROTATION)
    return true;

  return false;
}

void CRendererMediaCodecSurface::Reset()
{
  for (int i = 0; i < static_cast<int>(std::size(m_buffers)); ++i)
    ReleaseBuffer(i);

  m_lastRenderBuffer = {};

  CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(false);
}

void CRendererMediaCodecSurface::RenderUpdate(
    int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  constexpr int bufferCount = static_cast<int>(std::size(m_buffers));

  if (index < 0 || index >= bufferCount)
    return;

  RenderUpdate({index, m_buffers[index].generation}, {}, clear, flags, alpha);
}

void CRendererMediaCodecSurface::RenderUpdate(const RenderFrameHandle& handle,
                                              const RenderFrameHandle& handle2,
                                              bool clear,
                                              unsigned int flags,
                                              unsigned int alpha)
{
  constexpr int bufferCount = static_cast<int>(std::size(m_buffers));

  if (!handle.QueueIndexValid(bufferCount) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid MediaCodec Surface render handle={}",
               handle.ToString());
    return;
  }

  const BUFFER& buf = m_buffers[handle.index];
  if (buf.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale MediaCodec Surface render handle={} "
               "currentGeneration={}",
               handle.ToString(), buf.generation);
    return;
  }

  m_bConfigured = true;

  // this hack is needed to get the 2D mode of a 3D movie going
  RenderStereoMode stereoMode = CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode();
  if (stereoMode != RenderStereoMode::OFF)
    CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::LEFT);

  ManageRenderArea();

  if (stereoMode != RenderStereoMode::OFF)
    CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::OFF);

  m_surfDestRect = m_destRect;
  switch (stereoMode)
  {
    case RenderStereoMode::SPLIT_HORIZONTAL:
      m_surfDestRect.y2 *= 2.0;
      break;
    case RenderStereoMode::SPLIT_VERTICAL:
      m_surfDestRect.x2 *= 2.0;
      break;
    case RenderStereoMode::MONO:
      if (CONF_FLAGS_STEREO_MODE_MASK(m_iFlags) == CONF_FLAGS_STEREO_MODE_TAB)
        m_surfDestRect.y2 *= 2.0f;
      else
        m_surfDestRect.x2 *= 2.0f;
      break;
    default:
      break;
  }

  if (handle != m_lastRenderBuffer)
  {
    if (!buf.videoBuffer)
    {
      CLog::LogF(LOGERROR,
                 "FRAMEOWNER refusing MediaCodec Surface render without resource "
                 "handle={}",
                 handle.ToString());
      return;
    }

    ReleaseVideoBuffer(handle.index, true);
    m_lastRenderBuffer = handle;
  }
}

void CRendererMediaCodecSurface::ReorderDrawPoints()
{
  CBaseRenderer::ReorderDrawPoints();

  // Handle orientation
  switch (m_renderOrientation)
  {
    case 90:
    case 270:
    {
      double scale = static_cast<double>(m_surfDestRect.Height() / m_surfDestRect.Width());
      int diff = static_cast<int>(static_cast<double>(m_surfDestRect.Height()) * scale -
                                  static_cast<double>(m_surfDestRect.Width())) /
                 2;
      m_surfDestRect = CRect(m_surfDestRect.x1 - diff, m_surfDestRect.y1, m_surfDestRect.x2 + diff,
                             m_surfDestRect.y2);
    }
    default:
      break;
  }
}
