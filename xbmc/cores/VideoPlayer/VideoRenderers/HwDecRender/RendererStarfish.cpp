/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererStarfish.h"

#include "../RenderFactory.h"
#include "ServiceBroker.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "settings/MediaSettings.h"
#include "utils/log.h"
#include "windowing/wayland/WinSystemWaylandWebOS.h"

#include <iterator>

#include <appswitching-control-block/AcbAPI.h>

CRendererStarfish::CRendererStarfish()
{
  CLog::LogF(LOGINFO, "Instanced");
}

CRendererStarfish::~CRendererStarfish()
{
  CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(false);
}

CBaseRenderer* CRendererStarfish::Create(CVideoBuffer* buffer)
{
  if (buffer && dynamic_cast<CStarfishVideoBuffer*>(buffer))
    return new CRendererStarfish();
  return nullptr;
}

bool CRendererStarfish::Configure(const VideoPicture& picture,
                                  float fps,
                                  const unsigned int orientation)
{
  m_videoBuffer = static_cast<CStarfishVideoBuffer*>(picture.videoBuffer);
  if (m_videoBuffer->GetAcbHandle())
  {
    EnableAlwaysClip();
  }
  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsColorMatrix(picture.color_space, picture.iWidth, picture.iHeight) |
             GetFlagsColorPrimaries(picture.color_primaries) |
             GetFlagsStereoMode(picture.stereoMode);

  m_format = picture.videoBuffer->GetFormat();
  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  const bool transferPQ = CServiceBroker::GetWinSystem()->IsHDRDisplay() &&
                          (picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
                           picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION);
  CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(transferPQ);

  m_configured = true;

  return true;
}

bool CRendererStarfish::IsConfigured()
{
  return m_configured;
}

bool CRendererStarfish::ConfigChanged(const VideoPicture& picture)
{
  if (picture.videoBuffer->GetFormat() != m_format)
  {
    return true;
  }

  return false;
}

bool CRendererStarfish::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("starfish", CRendererStarfish::Create);
  return true;
}

void CRendererStarfish::ManageRenderArea()
{
  // this hack is needed to get the 2D mode of a 3D movie going
  const RenderStereoMode stereoMode =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode();
  if (stereoMode == RenderStereoMode::MONO)
    CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::LEFT);

  CBaseRenderer::ManageRenderArea();

  if (stereoMode == RenderStereoMode::MONO)
    CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::OFF);

  switch (stereoMode)
  {
    case RenderStereoMode::SPLIT_HORIZONTAL:
      m_destRect.y2 *= 2.0f;
      break;
    case RenderStereoMode::SPLIT_VERTICAL:
      m_destRect.x2 *= 2.0f;
      break;
    default:
      break;
  }

  if ((m_exportedDestRect != m_destRect || m_exportedSourceRect != m_sourceRect) &&
      !m_sourceRect.IsEmpty() && !m_destRect.IsEmpty())
  {
    const auto origRect =
        CRect{0, 0, static_cast<float>(m_sourceWidth), static_cast<float>(m_sourceHeight)};
    using namespace KODI::WINDOWING::WAYLAND;
    auto winSystem = static_cast<CWinSystemWaylandWebOS*>(CServiceBroker::GetWinSystem());
    if (winSystem->SupportsExportedWindow())
    {
      winSystem->SetExportedWindow(origRect, m_sourceRect, m_destRect);
    }
    else if (m_videoBuffer->GetAcbHandle())
    {
      AcbAPI_setCustomDisplayWindow(
          m_videoBuffer->GetAcbHandle()->Id(), static_cast<long>(m_sourceRect.x1),
          static_cast<long>(m_sourceRect.y1), static_cast<long>(m_sourceRect.Width()),
          static_cast<long>(m_sourceRect.Height()), static_cast<long>(m_destRect.x1),
          static_cast<long>(m_destRect.y1), static_cast<long>(m_destRect.Width()),
          static_cast<long>(m_destRect.Height()), false, &m_videoBuffer->GetAcbHandle()->TaskId());
    }
    m_exportedSourceRect = m_sourceRect;
    m_exportedDestRect = m_destRect;
  }
}

bool CRendererStarfish::Supports(const ERENDERFEATURE feature) const
{
  return (feature == RENDERFEATURE_ZOOM || feature == RENDERFEATURE_STRETCH ||
          feature == RENDERFEATURE_PIXEL_RATIO || feature == RENDERFEATURE_VERTICAL_SHIFT ||
          feature == RENDERFEATURE_ROTATION);
}

bool CRendererStarfish::Supports(ESCALINGMETHOD method) const
{
  return false;
}

bool CRendererStarfish::SupportsMultiPassRendering()
{
  return false;
}

void CRendererStarfish::AddVideoPicture(const VideoPicture& picture, int index)
{
}

RendererSubmissionResult CRendererStarfish::SubmitVideoPicture(const VideoPicture& picture,
                                                               const RenderFrameHandle& handle)
{
  constexpr int slotCount = static_cast<int>(std::size(m_slots));

  if (!handle.QueueIndexValid(slotCount) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid Starfish submission handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::INVALID_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!picture.videoBuffer || !dynamic_cast<CStarfishVideoBuffer*>(picture.videoBuffer))
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing unsupported Starfish resource handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  PresentationSlot& slot = m_slots[handle.index];
  if (slot.generation != 0)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing Starfish submission into occupied slot "
               "handle={} currentGeneration={}",
               handle.ToString(), slot.generation);
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  slot.identity = picture.identity;
  slot.sourcePacketSequence = picture.sourcePacketSequence;
  slot.generation = handle.generation;

  CLog::LogF(LOGDEBUG,
             "FRAMEOWNER Starfish submission accepted handle={} "
             "epoch={} sequence={} packet={} timeline={}",
             handle.ToString(), picture.identity.epoch, picture.identity.sequence,
             picture.sourcePacketSequence, picture.identity.timelineGeneration);

  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

void CRendererStarfish::ReleaseBuffer(int idx)
{
  PresentationSlot& slot = m_slots[idx];
  slot.identity.Reset();
  slot.sourcePacketSequence = 0;
  slot.generation = 0;
}

bool CRendererStarfish::ReleaseBuffer(const RenderFrameHandle& handle)
{
  constexpr int slotCount = static_cast<int>(std::size(m_slots));

  if (!handle.QueueIndexValid(slotCount) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid Starfish release handle={}",
               handle.ToString());
    return false;
  }

  const PresentationSlot& slot = m_slots[handle.index];
  if (slot.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale Starfish release handle={} "
               "currentGeneration={}",
               handle.ToString(), slot.generation);
    return false;
  }

  ReleaseBuffer(handle.index);
  return true;
}

RendererReleaseStatus CRendererStarfish::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  constexpr int slotCount = static_cast<int>(std::size(m_slots));

  if (!handle.QueueIndexValid(slotCount) || !handle.HasGeneration())
    return RendererReleaseStatus::INVALID_HANDLE;

  const PresentationSlot& slot = m_slots[handle.index];
  if (slot.generation != handle.generation)
    return RendererReleaseStatus::STALE_HANDLE;

  // Starfish presentation is owned by the external webOS media pipeline.
  // Kodi's renderer slot retains only presentation identity.
  return ReleaseBuffer(handle) ? RendererReleaseStatus::RELEASED
                               : RendererReleaseStatus::BACKEND_ERROR;
}

bool CRendererStarfish::IsPictureIdentityCurrent(const RenderFrameHandle& handle,
                                                 const VideoPictureIdentity& identity) const
{
  constexpr int slotCount = static_cast<int>(std::size(m_slots));

  if (!handle.QueueIndexValid(slotCount) || !handle.HasGeneration())
    return false;

  const PresentationSlot& slot = m_slots[handle.index];
  return slot.generation == handle.generation && slot.identity.epoch == identity.epoch &&
         slot.identity.sequence == identity.sequence &&
         slot.identity.timelineGeneration == identity.timelineGeneration;
}

CRenderInfo CRendererStarfish::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = 4;
  return info;
}

bool CRendererStarfish::IsGuiLayer()
{
  return false;
}

void CRendererStarfish::UnInit()
{
  for (int i = 0; i < static_cast<int>(std::size(m_slots)); ++i)
    ReleaseBuffer(i);

  m_configured = false;
}

void CRendererStarfish::Update()
{
}

void CRendererStarfish::RenderUpdate(
    int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  constexpr int slotCount = static_cast<int>(std::size(m_slots));

  if (index < 0 || index >= slotCount)
    return;

  RenderUpdate({index, m_slots[index].generation}, {}, clear, flags, alpha);
}

void CRendererStarfish::RenderUpdate(const RenderFrameHandle& handle,
                                     const RenderFrameHandle& handle2,
                                     bool clear,
                                     unsigned int flags,
                                     unsigned int alpha)
{
  constexpr int slotCount = static_cast<int>(std::size(m_slots));

  if (!handle.QueueIndexValid(slotCount) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER refusing invalid Starfish render handle={}",
               handle.ToString());
    return;
  }

  const PresentationSlot& slot = m_slots[handle.index];
  if (slot.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale Starfish render handle={} "
               "currentGeneration={}",
               handle.ToString(), slot.generation);
    return;
  }

  if (!m_configured)
    return;

  ManageRenderArea();
}

bool CRendererStarfish::RenderCapture(int index, CRenderCapture* capture)
{
  return false;
}
