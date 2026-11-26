/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboQualifiedColorOperation.h"

#include "LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"

namespace KODI::VIDEO::LIBPLACEBO
{

std::optional<KODI::VIDEO::QualifiedColorOperation> ClassifyQualifiedColorOperation(
    const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  using Kind = QualifiedColorOperationKind;
  const bool peakDetection =
      request.processing.colorMap.peakDetection == VideoPeakDetectionMode::ENABLED;
  const bool sdrOutput = request.desiredOutput.encoding == OutputEncoding::SDR_BT709;
  const auto operation = [&](Kind sdr, Kind pq) {
    return std::optional{QualifiedColorOperation{sdrOutput ? sdr : pq, peakDetection}};
  };

  // The contracts' own nesting (S083 includes S082 includes S081) is resolved from the inside
  // out, so each request lands on the narrowest contract that admits it.
  if (IsS06SdrProcessingAdmitted(request))
    return QualifiedColorOperation{Kind::SDR_PROCESSED, false};
  if (IsS081StaticProcessingAdmitted(request))
  {
    if (IsSdrToPqReferenceWhiteProcessingQualified(request))
      return QualifiedColorOperation{Kind::SDR_TO_PQ_REFERENCE_WHITE, false};
    if (request.source.classification == VideoSourceClassification::HDR10)
      return operation(Kind::HDR10_TO_SDR, Kind::HDR10_TO_PQ);
    // S081's remaining arm: a Dolby Vision HDR10-compatible base, tone mapped to SDR only.
    return QualifiedColorOperation{Kind::HDR10_COMPATIBLE_BASE_TO_SDR, peakDetection};
  }
  if (IsS082Hdr10PlusOrHlgProcessingAdmitted(request))
  {
    if (request.source.classification == VideoSourceClassification::HDR10_PLUS)
      return operation(Kind::HDR10_PLUS_TO_SDR, Kind::HDR10_PLUS_TO_PQ);
    return operation(Kind::HLG_TO_SDR, Kind::HLG_TO_PQ);
  }
  if (IsS083DolbyVisionProcessingAdmitted(request))
    return operation(Kind::DOLBY_VISION_RESHAPE_TO_SDR, Kind::DOLBY_VISION_RESHAPE_TO_PQ);
  if (IsS084DolbyVisionFelProcessingAdmitted(request))
    return operation(Kind::DOLBY_VISION_FEL_TO_SDR, Kind::DOLBY_VISION_FEL_TO_PQ);
  return std::nullopt;
}

KODI::VIDEO::QualifiedColorOperationSet LibplaceboCatalogueOperations(bool peakDetection)
{
  using namespace KODI::VIDEO;
  QualifiedColorOperationSet operations;
  for (std::size_t kind = 0; kind < QUALIFIED_COLOR_OPERATION_KIND_COUNT; ++kind)
    operations.Add(static_cast<QualifiedColorOperationKind>(kind));
  if (peakDetection)
  {
    operations.Add(QualifiedColorOperationKind::HDR10_TO_SDR, true);
    operations.Add(QualifiedColorOperationKind::HDR10_TO_PQ, true);
  }
  return operations;
}

} // namespace KODI::VIDEO::LIBPLACEBO
