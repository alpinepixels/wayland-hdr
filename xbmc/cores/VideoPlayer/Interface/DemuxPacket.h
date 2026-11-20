/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "TimingConstants.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/inputstream/demux_packet.h"

#define DMX_SPECIALID_STREAMINFO DEMUX_SPECIALID_STREAMINFO
#define DMX_SPECIALID_STREAMCHANGE DEMUX_SPECIALID_STREAMCHANGE

#ifdef __cplusplus
extern "C"
{
#endif /* __cplusplus */

  struct DemuxPacket : DEMUX_PACKET
  {
    DemuxPacket()
    {
      pData = nullptr;
      iSize = 0;
      iStreamId = -1;
      demuxerId = -1;
      iGroupId = -1;

      pSideData = nullptr;
      iSideDataElems = 0;

      pts = DVD_NOPTS_VALUE;
      dts = DVD_NOPTS_VALUE;
      duration = 0;
      dispTime = 0;
      recoveryPoint = false;

      cryptoInfo = nullptr;
    }

    //! @brief Original PTS supplied by the demuxer before VideoPlayer timeline correction.
    double m_sourcePts{DVD_NOPTS_VALUE};

    //! @brief Original DTS supplied by the demuxer before VideoPlayer timeline correction.
    double m_sourceDts{DVD_NOPTS_VALUE};

    //! @brief Monotonic identity assigned when this packet enters VideoPlayer.
    uint64_t m_packetSequence{0};

    //! @brief Identity of the timeline normalization context that produced PTS and DTS.
    uint64_t m_timelineGeneration{0};

    //! @brief True when a decoder recreated before this packet may begin convergence here.
    bool m_recoveryBoundary{false};

    //! @brief True when the demuxer that produced this packet classified m_recoveryBoundary.
    //! Sources that cannot (inputstream add-ons deliver packets without keyframe information)
    //! leave it false, so a wait for a boundary knows none will be marked.
    bool m_recoveryBoundaryClassified{false};

    //! @brief True when this packet is being replayed into a recreated decoder.
    bool m_recoveryReplay{false};

    //! @brief Original ordering of this packet within the recovery replay segment.
    uint64_t m_recoveryReplaySequence{0};

    //! @brief Total PTS offset correction applied to the PTS and DTS.
    double m_ptsOffsetCorrection{0};
  };

#ifdef __cplusplus
} /* extern "C" */
#endif /* __cplusplus */
