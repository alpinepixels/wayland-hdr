/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetOutputProjection.h"
#include "VideoOutputContractBuilder.h"

namespace KODI::VIDEO
{

bool PresentationTargetOutputProjection::IsValid() const
{
  switch (surfaceEncoding)
  {
    case OutputSurfaceEncoding::SDR:
      return primaries == OutputColorPrimaries::BT709 &&
             transfer == OutputColorTransfer::SDR && targetEncoding == OutputEncoding::SDR_BT709;
    case OutputSurfaceEncoding::PQ:
      return primaries == OutputColorPrimaries::BT2020 &&
             transfer == OutputColorTransfer::PQ && targetEncoding == OutputEncoding::PQ_BT2020;
    case OutputSurfaceEncoding::HLG:
      return primaries == OutputColorPrimaries::BT2020 &&
             transfer == OutputColorTransfer::HLG && targetEncoding == OutputEncoding::HLG_BT2020;
  }
  return false;
}

std::optional<PresentationTargetOutputProjection> BuildPresentationTargetOutputProjection(
    const VideoOutputContractBuildResult& output)
{
  if (!output.IsValid())
    return std::nullopt;

  const auto& contracts = output.contracts;
  PresentationTargetOutputProjection projection{contracts.surface.encoding,
                                                contracts.metadata.primaries,
                                                contracts.metadata.transfer,
                                                contracts.surface.range,
                                                contracts.target.encoding};
  if (!projection.IsValid() || contracts.metadata.encoding != projection.surfaceEncoding ||
      contracts.metadata.range != projection.range || contracts.target.primaries != projection.primaries ||
      contracts.target.transfer != projection.transfer || contracts.target.range != projection.range)
  {
    return std::nullopt;
  }

  return projection;
}

} // namespace KODI::VIDEO
