/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerSubtitle.h"

#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDCodecs/Overlay/DVDOverlayCodec.h"
#include "DVDCodecs/Overlay/DVDOverlaySpu.h"
#include "DVDSubtitles/DVDSubtitleParser.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <atomic>
#include <mutex>

CVideoPlayerSubtitle::CVideoPlayerSubtitle(CDVDOverlayContainer* pOverlayContainer, CProcessInfo &processInfo)
: IDVDStreamPlayer(processInfo)
{
  m_pOverlayContainer = pOverlayContainer;
  m_lastPts = DVD_NOPTS_VALUE;
}

CVideoPlayerSubtitle::~CVideoPlayerSubtitle()
{
  CloseStream(true);
}


void CVideoPlayerSubtitle::Flush()
{
  SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_FLUSH), 0);
}

namespace
{
std::shared_ptr<CDVDOverlayGroup> InitialiseNewOverlayGroup(std::shared_ptr<CDVDOverlay>& overlay)
{
  auto group{std::make_shared<CDVDOverlayGroup>()};
  group->iPTSStartTime = overlay->iPTSStartTime;
  group->iPTSStopTime = overlay->iPTSStopTime;
  group->bForced = overlay->bForced;
  group->replace = overlay->replace;
  group->SetOverlayContainerFlushable(overlay->IsOverlayContainerFlushable());
  group->m_overlays.emplace_back(overlay);
  return group;
}
} // namespace

namespace
{
std::atomic<uint64_t> g_subtitleDiagPackets{0}; // subtitle diagnostic category
bool SubtitleDiagSample(uint64_t n)
{
  return n <= 40 || n % 50 == 0;
}
} // namespace

void CVideoPlayerSubtitle::SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority)
{
  std::unique_lock lock(m_section);

  if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET))
  {
    auto pMsgDemuxerPacket = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg);
    const uint64_t diagPacket = ++g_subtitleDiagPackets;
    if (pMsgDemuxerPacket->GetPacketDrop())
    {
      if (SubtitleDiagSample(diagPacket))
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(::KODI::UTILS::VideoDiagnosticCategory::SUBTITLE,
                                           LOGDEBUG, "SUBTITLE-DIAG packet n={} dropped=true",
                                           diagPacket);
      return;
    }

    DemuxPacket* pPacket = pMsgDemuxerPacket->GetPacket();

    if (m_pOverlayCodec)
    {
      OverlayMessage result = m_pOverlayCodec->Decode(pPacket);
      if (SubtitleDiagSample(diagPacket))
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            ::KODI::UTILS::VideoDiagnosticCategory::SUBTITLE, LOGDEBUG,
            "SUBTITLE-DIAG packet n={} pts={:.3f} dts={:.3f} duration={:.3f} size={} "
            "result={} containerSize={}",
            diagPacket, pPacket ? pPacket->pts / DVD_TIME_BASE : -1.0,
            pPacket ? pPacket->dts / DVD_TIME_BASE : -1.0,
            pPacket ? pPacket->duration / DVD_TIME_BASE : -1.0, pPacket ? pPacket->iSize : -1,
            static_cast<int>(result), m_pOverlayContainer->GetSize());

      if (result == OverlayMessage::OC_OVERLAY)
      {
        if (std::shared_ptr<CDVDOverlay> overlay{m_pOverlayCodec->GetOverlay()}; overlay != nullptr)
        {
          auto group{InitialiseNewOverlayGroup(overlay)};
          while ((overlay = m_pOverlayCodec->GetOverlay()) != nullptr)
          {
            if (*group->m_overlays.back() == *overlay)
              group->m_overlays.emplace_back(overlay);
            else
            {
              m_pOverlayContainer->ProcessAndAddOverlayIfValid(group);
              group = InitialiseNewOverlayGroup(overlay);
            }
          }
          m_pOverlayContainer->ProcessAndAddOverlayIfValid(group);
        }
      }
    }
    else if (m_streaminfo.codec == AV_CODEC_ID_DVD_SUBTITLE)
    {
      std::shared_ptr<CDVDOverlaySpu> pSPUInfo =
          m_dvdspus.AddData(pPacket->pData, pPacket->iSize, pPacket->pts);
      if (pSPUInfo)
      {
        CLog::Log(LOGDEBUG, "CVideoPlayer::ProcessSubData: Got complete SPU packet");
        m_pOverlayContainer->ProcessAndAddOverlayIfValid(pSPUInfo);
      }
    }

  }
  else if( pMsg->IsType(CDVDMsg::SUBTITLE_CLUTCHANGE) )
  {
    auto pData = std::static_pointer_cast<CDVDMsgSubtitleClutChange>(pMsg);
    for (int i = 0; i < 16; i++)
    {
      uint8_t* color = m_dvdspus.m_clut[i];
      uint8_t* t = (uint8_t*)pData->m_data[i];

// pData->m_data[i] points to an uint32_t
// Byte swapping is needed between big and little endian systems
#ifdef WORDS_BIGENDIAN
      color[0] = t[1]; // Y
      color[1] = t[2]; // Cr
      color[2] = t[3]; // Cb
#else
      color[0] = t[2]; // Y
      color[1] = t[0]; // Cr
      color[2] = t[1]; // Cb
#endif
    }
    m_dvdspus.m_bHasClut = true;
  }
  else if( pMsg->IsType(CDVDMsg::GENERAL_FLUSH)
        || pMsg->IsType(CDVDMsg::GENERAL_RESET) )
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(::KODI::UTILS::VideoDiagnosticCategory::SUBTITLE, LOGDEBUG,
                                       "SUBTITLE-DIAG {} containerSizeBefore={} fileParser={}",
                                       pMsg->IsType(CDVDMsg::GENERAL_FLUSH) ? "FLUSH" : "RESET",
                                       m_pOverlayContainer->GetSize(),
                                       m_pSubtitleFileParser != nullptr);
    m_dvdspus.Reset();
    if (m_pSubtitleFileParser)
      m_pSubtitleFileParser->Reset();

    if (m_pOverlayCodec)
      m_pOverlayCodec->Flush();

    /* We must flush active overlays on flush or if we have a file
     * parser since it will re-populate active items.  */
    if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH) || m_pSubtitleFileParser)
      m_pOverlayContainer->Flush();

    m_lastPts = DVD_NOPTS_VALUE;
  }
}

bool CVideoPlayerSubtitle::OpenStream(CDVDStreamInfo &hints, std::string &filename)
{
  std::unique_lock lock(m_section);

  m_processInfo.ResetSubtitleCodecInfo();
  CloseStream(false);
  m_streaminfo = hints;
  g_subtitleDiagPackets = 0;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(::KODI::UTILS::VideoDiagnosticCategory::SUBTITLE, LOGDEBUG,
                                     "SUBTITLE-DIAG open codec={} file={}",
                                     static_cast<int>(hints.codec), !filename.empty());

  // okey check if this is a filesubtitle
  if (!filename.empty() && filename != "dvd")
  {
    m_pSubtitleFileParser.reset(CDVDFactorySubtitle::CreateParser(filename));
    if (!m_pSubtitleFileParser)
    {
      CLog::Log(LOGERROR, "{} - Unable to create subtitle parser", __FUNCTION__);
      CloseStream(true);
      return false;
    }

    CLog::Log(LOGDEBUG, "Created subtitles parser: {}", m_pSubtitleFileParser->GetName());

    if (!m_pSubtitleFileParser->Open(hints))
    {
      CLog::Log(LOGERROR, "{} - Unable to init subtitle parser", __FUNCTION__);
      CloseStream(true);
      return false;
    }
    m_pSubtitleFileParser->Reset();
    return true;
  }

  // dvd's use special subtitle decoder
  if(hints.codec == AV_CODEC_ID_DVD_SUBTITLE && filename == "dvd")
    return true;

  m_pOverlayCodec = CDVDFactoryCodec::CreateOverlayCodec(hints);
  if (m_pOverlayCodec)
  {
    const std::string& name = m_pOverlayCodec->GetName();
    CLog::Log(LOGDEBUG, "Created subtitles overlay codec: {}", name);
    m_processInfo.SetSubtitleDecoderName(name);
    return true;
  }

  CLog::Log(LOGERROR, "{} - Unable to init overlay codec", __FUNCTION__);
  return false;
}

void CVideoPlayerSubtitle::CloseStream(bool bWaitForBuffers)
{
  std::unique_lock lock(m_section);

  m_pSubtitleFileParser.reset();
  m_pOverlayCodec.reset();

  m_dvdspus.FlushCurrentPacket();

  if (!bWaitForBuffers)
    m_pOverlayContainer->Clear();
}

void CVideoPlayerSubtitle::Process(double pts, double offset)
{
  std::unique_lock lock(m_section);

  if (m_pSubtitleFileParser)
  {
    if(pts == DVD_NOPTS_VALUE)
      return;

    if (pts + DVD_SEC_TO_TIME(1) < m_lastPts)
    {
      m_pOverlayContainer->Clear();
      m_pSubtitleFileParser->Reset();
    }

    if(m_pOverlayContainer->GetSize() >= 5)
      return;

    std::shared_ptr<CDVDOverlay> pOverlay = m_pSubtitleFileParser->Parse(pts);
    // add all overlays which fit the pts
    while(pOverlay)
    {
      pOverlay->iPTSStartTime -= offset;
      if(pOverlay->iPTSStopTime != 0.0)
        pOverlay->iPTSStopTime -= offset;

      m_pOverlayContainer->ProcessAndAddOverlayIfValid(pOverlay);
      pOverlay = m_pSubtitleFileParser->Parse(pts);
    }

    m_lastPts = pts;
  }
}

bool CVideoPlayerSubtitle::AcceptsData() const
{
  // FIXME : This may still be causing problems + magic number :(
  return m_pOverlayContainer->GetSize() < 5;
}

