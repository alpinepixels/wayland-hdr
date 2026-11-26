/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

// Structurally valid source colour states for every classification, shared by the colour-policy
// tests and the policy/executor guard test.

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoColorState.h"

#include <utility>

namespace KODI::VIDEO::TEST
{
inline VideoSourceLayout Layout(VideoSourceLayoutKind kind = VideoSourceLayoutKind::SOFTWARE_PLANES)
{
  VideoSourceLayout layout;
  layout.kind = kind;
  layout.decodedWidth = layout.visibleWidth = layout.codedWidth = 3840;
  layout.decodedHeight = layout.visibleHeight = layout.codedHeight = 2160;
  if (kind != VideoSourceLayoutKind::PLATFORM_OPAQUE && kind != VideoSourceLayoutKind::UNKNOWN)
  {
    layout.pixelFormat = AV_PIX_FMT_P010LE;
    layout.planeCount = 2;
    layout.sampleDepth = 10;
    layout.storageDepth = 16;
    layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  }
  return layout;
}

inline OwnedDynamicMetadata Metadata(DynamicMetadataStatus status)
{
  OwnedDynamicMetadata metadata;
  metadata.status = status;
  metadata.sideDataPresent = status != DynamicMetadataStatus::ABSENT;
  if (status == DynamicMetadataStatus::VALID || status == DynamicMetadataStatus::UNVALIDATED)
    metadata.payload = {1, 2, 3};
  return metadata;
}

inline VideoSourceColorState Source(VideoSourceClassification classification)
{
  VideoSourceColorState source;
  source.classification = classification;
  source.layout = Layout();
  source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709, VideoColorRange::LIMITED,
                     AVCHROMA_LOC_LEFT};

  switch (classification)
  {
    case VideoSourceClassification::HDR10:
      source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                         VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
      break;
    case VideoSourceClassification::HDR10_PLUS:
      source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                         VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
      source.dynamicMetadata.hdr10Plus = Metadata(DynamicMetadataStatus::VALID);
      break;
    case VideoSourceClassification::HLG:
      source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_ARIB_STD_B67, AVCOL_SPC_BT2020_NCL,
                         VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
      break;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
    {
      source.encoding = {
          AVCOL_PRI_BT2020,
          classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4
              ? AVCOL_TRC_ARIB_STD_B67
              : AVCOL_TRC_SMPTE2084,
          AVCOL_SPC_BT2020_NCL,
          VideoColorRange::LIMITED,
          AVCHROMA_LOC_LEFT};
      const uint8_t profile =
          classification == VideoSourceClassification::DOLBY_VISION_PROFILE_5     ? 5
          : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7   ? 7
          : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ? 8
          : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ? 8
          : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 ? 10
                                                                                  : 9;
      const uint8_t compatibilityId =
          classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ? 1
          : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ? 4
          : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 ? 1
                                                                                   : 0;
      source.dolbyVision =
          DolbyVisionSourceDescription{profile,
                                       9,
                                       compatibilityId,
                                       true,
                                       false,
                                       DolbyVisionResidualRequirement::NONE,
                                       DolbyVisionBaseLayerCompatibility::UNPROVEN};
      if (classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
          classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1)
      {
        source.dolbyVision->baseLayerCompatibility =
            DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
      }
      else if (classification ==
               VideoSourceClassification::DOLBY_VISION_PROFILE_8_4)
      {
        source.dolbyVision->baseLayerCompatibility =
            DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE;
      }
      else if (classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10)
      {
        source.dolbyVision->baseLayerCompatibility =
            DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
      }
      source.dynamicMetadata.dolbyVisionRpu =
          Metadata(DynamicMetadataStatus::VALID);
      source.dolbyVisionReshape.status = DolbyVisionReshapeStatus::COMPLETE;
      source.dolbyVisionReshape.baseLayerBitDepth = 10;
      source.dolbyVisionReshape.enhancementLayerBitDepth = 10;
      source.dolbyVisionReshape.outputBitDepth = 12;
      source.dolbyVisionReshape.residualDisabled = true;

      source.dolbyVisionLuminance = {true, 7, 3079, 0.75F, 0.25F};
      for (auto& component : source.dolbyVisionReshape.components)
      {
        component.pivots = {0.0, 1.0};
        DolbyVisionReshapePiece piece;
        piece.polynomial.order = 1;
        piece.polynomial.coefficients = {0.0, 1.0, 0.0};
        component.pieces.emplace_back(piece);
      }
      break;
    }
    case VideoSourceClassification::UNKNOWN:
      source.encoding = {};
      break;
    case VideoSourceClassification::CONTRADICTORY:
    case VideoSourceClassification::SDR:
      break;
  }
  return source;
}

inline VideoSourceColorState WithNlq(VideoSourceColorState source)
{
  source.dolbyVisionReshape.hasNlq = true;
  source.dolbyVisionReshape.horizontalPartitions = 1;
  source.dolbyVisionReshape.verticalPartitions = 1;
  source.dolbyVisionReshape.nlqPivots = {64, 940};
  source.dolbyVisionReshape.nlq[0] = {1, 1023, 2, 3};
  source.dolbyVisionReshape.nlq[1] = {4, 1023, 5, 6};
  source.dolbyVisionReshape.nlq[2] = {7, 1023, 8, 9};
  return source;
}

inline VideoSourceColorState WithRequiredProfile7FelNlq(VideoSourceColorState source)
{
  source = WithNlq(std::move(source));
  source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
  source.dolbyVisionReshape.residualDisabled = false;
  return source;
}

} // namespace KODI::VIDEO::TEST
