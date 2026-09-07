/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorPolicy.h"
#include "VideoOutputSemanticTypes.h"

#include <optional>

namespace KODI::VIDEO
{

struct VideoOutputContractBuildResult;

//! Immutable output facts that a future presentation target must correlate with.
struct PresentationTargetOutputProjection
{
  OutputSurfaceEncoding surfaceEncoding{OutputSurfaceEncoding::SDR};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  OutputColorRange range{OutputColorRange::FULL};
  OutputEncoding targetEncoding{OutputEncoding::INVALID};

  [[nodiscard]] bool IsValid() const;
  bool operator==(const PresentationTargetOutputProjection&) const = default;
};

[[nodiscard]] std::optional<PresentationTargetOutputProjection>
BuildPresentationTargetOutputProjection(const VideoOutputContractBuildResult& output);

} // namespace KODI::VIDEO
