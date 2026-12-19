/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodec.h"

#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"

#include <string>
#include <vector>

//******************************************************************************
// VideoPicture
//******************************************************************************
VideoPicture::~VideoPicture()
{
  if (videoBuffer)
  {
    videoBuffer->Release();
  }
}

void VideoPicture::Reset()
{
  if (videoBuffer)
    videoBuffer->Release();
  videoBuffer = nullptr;

  ResetFrameMetadata();
}

void VideoPicture::ResetFrameMetadata()
{
  decoderRoute = KODI::VIDEO::VideoDecoderRoute::UNKNOWN;
  identity.Reset();
  sourceContributorIdentity.Reset();
  sourcePacketSequence = 0;
  layeredContribution.reset();
  enhancementContributor.reset();
  enhancementDecodeUnavailable = false;
  vulkanDecodedPicture.reset();
  sourceColorState.Reset();
  sourceCodedFormat = {};
  sourceScanState = {};
  executionScanState = {};
  sourceTemporalState = {};
  sourceDisplayGeometry = {};
  pts = DVD_NOPTS_VALUE;
  dts = DVD_NOPTS_VALUE;
  iFlags = 0;
  iRepeatPicture = 0;
  iDuration = 0;
  iFrameType = 0;
  color_space = AVCOL_SPC_UNSPECIFIED;
  color_range = 0;
  chroma_position = AVCHROMA_LOC_UNSPECIFIED;
  color_primaries = AVColorPrimaries::AVCOL_PRI_UNSPECIFIED;
  m_originalColorPrimaries = AVColorPrimaries::AVCOL_PRI_UNSPECIFIED;
  color_transfer = AVCOL_TRC_UNSPECIFIED;
  colorBits = 8;
  stereoMode.clear();

  qp_table = nullptr;
  qstride = 0;
  qscale_type = 0;
  pict_type = 0;

  hdrType = StreamHdrType::HDR_TYPE_NONE;
  hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  strDVELType.clear();
  hasDoviMetadata = false;
  doviMaxPqY = 0.0f;
  doviRpuData.clear();
  doviMetadataBlob.clear();

  hasDisplayMetadata = false;
  displayMetadata = {};
  hasLightMetadata = false;
  lightMetadata = {};

  pixelFormat = AV_PIX_FMT_NONE;

  iWidth = 0;
  iHeight = 0;
  iDisplayWidth = 0;
  iDisplayHeight = 0;
}

VideoPicture& VideoPicture::CopyRef(const VideoPicture& pic)
{
  if (videoBuffer)
    videoBuffer->Release();
  *this = pic;
  if (videoBuffer)
    videoBuffer->Acquire();
  return *this;
}

VideoPicture& VideoPicture::SetParams(const VideoPicture& pic)
{
  if (videoBuffer)
    videoBuffer->Release();
  *this = pic;
  videoBuffer = nullptr;
  return *this;
}

bool VideoPicture::CompareDisplayMetadata(const VideoPicture& pic) const
{
  if (hasDisplayMetadata != pic.hasDisplayMetadata)
    return false;

  if (!hasDisplayMetadata)
    return true;

  if (displayMetadata.has_primaries != pic.displayMetadata.has_primaries ||
      displayMetadata.has_luminance != pic.displayMetadata.has_luminance)
  {
    return false;
  }

  if (displayMetadata.has_primaries)
  {
    for (int primary = 0; primary < 3; ++primary)
    {
      for (int coordinate = 0; coordinate < 2; ++coordinate)
      {
        const AVRational& lhs = displayMetadata.display_primaries[primary][coordinate];
        const AVRational& rhs = pic.displayMetadata.display_primaries[primary][coordinate];
        if (lhs.num != rhs.num || lhs.den != rhs.den)
          return false;
      }
    }

    for (int coordinate = 0; coordinate < 2; ++coordinate)
    {
      const AVRational& lhs = displayMetadata.white_point[coordinate];
      const AVRational& rhs = pic.displayMetadata.white_point[coordinate];
      if (lhs.num != rhs.num || lhs.den != rhs.den)
        return false;
    }
  }

  if (displayMetadata.has_luminance)
  {
    if (displayMetadata.max_luminance.num != pic.displayMetadata.max_luminance.num ||
        displayMetadata.max_luminance.den != pic.displayMetadata.max_luminance.den ||
        displayMetadata.min_luminance.num != pic.displayMetadata.min_luminance.num ||
        displayMetadata.min_luminance.den != pic.displayMetadata.min_luminance.den)
    {
      return false;
    }
  }

  return true;
}

bool VideoPicture::CompareLightMetadata(const VideoPicture& pic) const
{
  if (hasLightMetadata != pic.hasLightMetadata)
    return false;

  if (!hasLightMetadata)
    return true;

  return lightMetadata.MaxCLL == pic.lightMetadata.MaxCLL &&
         lightMetadata.MaxFALL == pic.lightMetadata.MaxFALL;
}


KODI::VIDEO::QualifiedVideoSource VideoPicture::GetQualifiedSource() const
{
  return KODI::VIDEO::MakeQualifiedVideoSource(
      identity,
      sourceColorState,
      sourceCodedFormat,
      sourceScanState,
      sourceTemporalState,
      sourceDisplayGeometry);
}

bool VideoPicture::IsSameParams(const VideoPicture& pic) const
{
  return iWidth == pic.iWidth && iHeight == pic.iHeight && iDisplayWidth == pic.iDisplayWidth &&
         iDisplayHeight == pic.iDisplayHeight && stereoMode == pic.stereoMode &&
         color_space == pic.color_space && color_range == pic.color_range &&
         chroma_position == pic.chroma_position && color_primaries == pic.color_primaries &&
         color_transfer == pic.color_transfer && colorBits == pic.colorBits &&
         hdrType == pic.hdrType && CompareDisplayMetadata(pic) && CompareLightMetadata(pic);
}

bool VideoPicture::HasSameSourceResourceLayout(const VideoPicture& pic) const
{
  const auto& layout = sourceColorState.layout;
  const auto& otherLayout = pic.sourceColorState.layout;

  return iWidth == pic.iWidth && iHeight == pic.iHeight &&
         std::tie(layout.kind, layout.codedWidth, layout.codedHeight, layout.pixelFormat,
                  layout.planeCount, layout.storageDepth) ==
             std::tie(otherLayout.kind, otherLayout.codedWidth, otherLayout.codedHeight,
                      otherLayout.pixelFormat, otherLayout.planeCount, otherLayout.storageDepth);
}
