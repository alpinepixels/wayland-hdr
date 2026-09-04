/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/HDRCapabilities.h"

#include <cmath>

namespace KODI::WINDOWING::WINDOWS
{
// This is the subset of DXGI_OUTPUT_DESC1 that has a current policy meaning.
// It intentionally represents the current output color space, not monitor HDR
// modes which DXGI does not report while they are inactive.
enum class DxgiCurrentOutputColorSpace
{
  SDR_OR_OTHER,
  PQ_BT2020,
};

struct DxgiCurrentOutputCapabilityFacts
{
  DxgiCurrentOutputColorSpace colorSpace{DxgiCurrentOutputColorSpace::SDR_OR_OTHER};
  float minimumLuminanceNits{0.0F};
  float maximumLuminanceNits{0.0F};
  float maximumFullFrameLuminanceNits{0.0F};
};

[[nodiscard]] inline DisplayCapabilityQuery MakeDxgiDisplayCapabilityQueryFailure()
{
  return {DisplayCapabilityQueryStatus::QUERY_FAILED};
}

[[nodiscard]] inline DisplayCapabilityQuery MakeDxgiDisplayCapabilityQuery(
    const DxgiCurrentOutputCapabilityFacts& facts)
{
  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  if (facts.colorSpace == DxgiCurrentOutputColorSpace::PQ_BT2020)
    query.capabilities.SetHDR10();

  if (std::isfinite(facts.minimumLuminanceNits) && facts.minimumLuminanceNits >= 0.0F)
    query.minimumLuminanceNits = facts.minimumLuminanceNits;
  if (std::isfinite(facts.maximumLuminanceNits) && facts.maximumLuminanceNits > 0.0F)
    query.peakLuminanceNits = facts.maximumLuminanceNits;

  return query;
}
} // namespace KODI::WINDOWING::WINDOWS
