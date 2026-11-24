/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/PresentationTargetRealization.h"
#include "utils/Geometry.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
/*!
 * Integer raster occupied by the video destination before presentation.
 *
 * This is deliberately separate from the window-system backing allocation:
 * fractional-scale quantization belongs to the presentation domain and must
 * not change the private video-processing raster.
 */
struct StandaloneVideoRenderExtent
{
  uint32_t width{};
  uint32_t height{};

  [[nodiscard]] bool IsValid() const { return width != 0 && height != 0; }
  [[nodiscard]] bool operator==(const StandaloneVideoRenderExtent& other) const
  {
    return width == other.width && height == other.height;
  }
  [[nodiscard]] bool operator!=(const StandaloneVideoRenderExtent& other) const
  {
    return !(*this == other);
  }
};

[[nodiscard]] inline std::optional<StandaloneVideoRenderExtent> ResolveStandaloneVideoRenderExtent(
    const CRect& destination)
{
  const auto finite = [](float value) { return std::isfinite(value); };
  if (!finite(destination.x1) || !finite(destination.y1) || !finite(destination.x2) ||
      !finite(destination.y2))
  {
    return std::nullopt;
  }

  const double width = static_cast<double>(destination.x2) - static_cast<double>(destination.x1);
  const double height = static_cast<double>(destination.y2) - static_cast<double>(destination.y1);
  constexpr double maxExtent = static_cast<double>(std::numeric_limits<uint32_t>::max());
  if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0 ||
      width > maxExtent || height > maxExtent)
  {
    return std::nullopt;
  }

  const double rasterWidth = std::round(width);
  const double rasterHeight = std::round(height);
  if (!std::isfinite(rasterWidth) || !std::isfinite(rasterHeight) || rasterWidth <= 0.0 ||
      rasterHeight <= 0.0 || rasterWidth > maxExtent || rasterHeight > maxExtent)
  {
    return std::nullopt;
  }

  const StandaloneVideoRenderExtent result{static_cast<uint32_t>(rasterWidth),
                                           static_cast<uint32_t>(rasterHeight)};
  return result.IsValid() ? std::optional{result} : std::nullopt;
}

struct StandaloneTargetSynchronizationRequest
{
  StandaloneVideoRenderExtent videoRenderExtent;
  uint32_t backbufferPixelWidth{};
  uint32_t backbufferPixelHeight{};
  GraphicsExecutionContextIdentity executionContext;
  bool presentationTargetRetirementRequested{};
};

enum class StandaloneTargetSynchronizationRequirement
{
  NONE,
  VIDEO_EXTENT_REPLACEMENT,
  PRESENTATION_TARGET_REPLACEMENT,
  EXECUTION_CONTEXT_REPLACEMENT,
  INVALID,
};

[[nodiscard]] inline StandaloneTargetSynchronizationRequirement
ResolveStandaloneTargetSynchronization(const LibplaceboRenderTargetDescriptor& current,
                                       const StandaloneTargetSynchronizationRequest& request)
{
  if (!current.IsStructurallyValid() || !request.videoRenderExtent.IsValid() ||
      request.backbufferPixelWidth == 0 || request.backbufferPixelHeight == 0 ||
      !request.executionContext.IsValid())
  {
    return StandaloneTargetSynchronizationRequirement::INVALID;
  }

  // The backing dimensions are intentionally validated above but do not
  // participate in private target identity. They belong to presentation.
  if (current.identity.executionContext != request.executionContext)
    return StandaloneTargetSynchronizationRequirement::EXECUTION_CONTEXT_REPLACEMENT;

  // A retiring render target cannot be reused for the successor presentation
  // target, even when its raster dimensions remain unchanged. Its replacement
  // is admitted through the same exact completion and retirement path as an
  // extent change.
  if (request.presentationTargetRetirementRequested)
    return StandaloneTargetSynchronizationRequirement::PRESENTATION_TARGET_REPLACEMENT;

  if (current.width != request.videoRenderExtent.width ||
      current.height != request.videoRenderExtent.height)
  {
    return StandaloneTargetSynchronizationRequirement::VIDEO_EXTENT_REPLACEMENT;
  }

  return StandaloneTargetSynchronizationRequirement::NONE;
}

[[nodiscard]] inline PresentationTargetRealizationRetirementObservation
BuildTerminalStandaloneTargetRetirementObservation(
    const PresentationTargetRealizationBinding& binding,
    const std::vector<KODI::RENDERING::GraphicsRenderTargetIdentity>& retiredResources)
{
  PresentationTargetRealizationRetirementObservation observation{
      binding.targetGeneration, binding.targetIdentity, {}};
  if (!binding.IsStructurallyValid())
    return observation;

  for (const auto& identity : retiredResources)
  {
    if (!identity.IsValid())
      return {binding.targetGeneration, binding.targetIdentity, {}};

    auto retiredBinding = binding;
    retiredBinding.realizationIdentity = identity;
    observation.realizations.push_back(
        {retiredBinding, PresentationTargetRealizationLifecycle::TERMINAL, false});
  }
  return observation;
}

[[nodiscard]] inline bool CanResumeStandaloneTargetAdmission(
    const PresentationTargetRealizationBinding& retiredBinding,
    const PresentationTargetRealizationRetirementObservation& retirement,
    const PresentationTargetRealizationBinding& successorBinding,
    const KODI::RENDERING::GraphicsRenderTargetIdentity& currentTargetIdentity,
    bool targetActive)
{
  return retiredBinding.IsStructurallyValid() && successorBinding.IsStructurallyValid() &&
         (retiredBinding.targetGeneration != successorBinding.targetGeneration ||
          retiredBinding.targetIdentity != successorBinding.targetIdentity) &&
         retirement.targetGeneration == retiredBinding.targetGeneration &&
         retirement.targetIdentity == retiredBinding.targetIdentity &&
         QualifyPresentationTargetRealizationRetirement(retirement) && targetActive &&
         currentTargetIdentity.IsValid() &&
         successorBinding.realizationIdentity == currentTargetIdentity;
}
} // namespace KODI::VIDEO::LIBPLACEBO
