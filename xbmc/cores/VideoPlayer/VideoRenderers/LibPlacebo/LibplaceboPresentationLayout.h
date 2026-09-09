/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "cores/VideoPlayer/PresentationTargetCoordinator.h"
#include "StandaloneVideoRenderExtent.h"

#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * Neutral identity of Kodi's normal render surface.  It intentionally does
 * not reuse Wayland physical-output generations and contains no native handle.
 */
struct LibplaceboRenderSurfaceIdentity
{
  GraphicsExecutionContextIdentity executionContext;
  uint64_t surfaceGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return executionContext.IsValid() && surfaceGeneration != 0;
  }
  [[nodiscard]] bool operator==(const LibplaceboRenderSurfaceIdentity& other) const
  {
    return executionContext == other.executionContext && surfaceGeneration == other.surfaceGeneration;
  }
  [[nodiscard]] bool operator!=(const LibplaceboRenderSurfaceIdentity& other) const
  {
    return !(*this == other);
  }
};

struct LibplaceboPresentationPoint
{
  float x{};
  float y{};
};

using LibplaceboPresentationQuad = std::array<LibplaceboPresentationPoint, 4>;

struct LibplaceboPresentationDamageRegion
{
  uint64_t drawableGeneration{};
  int x{};
  int y{};
  int width{};
  int height{};

  [[nodiscard]] bool IsValid() const
  {
    return drawableGeneration != 0 && x >= 0 && y >= 0 && width > 0 && height > 0;
  }
};

enum class LibplaceboPresentationSampling
{
  NEAREST,
  LINEAR,
};

/*!
 * Existing RenderManager scheduling facts, copied as an immutable draw
 * admission proof. They are deliberately not physical output authority.
 */
struct LibplaceboPresentationAuthorization
{
  VideoPictureIdentity presentation;
  RenderFrameHandle frame;
  uint64_t schedulerExecutionGeneration{};
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> targetUse;

  [[nodiscard]] bool IsValid() const
  {
    return presentation.IsPresentationAdmissible() && frame.HasGeneration() && frame.index >= 0 &&
           schedulerExecutionGeneration != 0;
  }
  [[nodiscard]] bool operator==(const LibplaceboPresentationAuthorization& other) const
  {
    return presentation.epoch == other.presentation.epoch &&
           presentation.sequence == other.presentation.sequence &&
           presentation.timelineGeneration == other.presentation.timelineGeneration && frame == other.frame &&
           schedulerExecutionGeneration == other.schedulerExecutionGeneration &&
           targetUse == other.targetUse;
  }
};

struct LibplaceboPresentationLayoutSnapshot
{
  LibplaceboRenderSurfaceIdentity surface;
  uint64_t layoutGeneration{};
  uint32_t backbufferPixelWidth{};
  uint32_t backbufferPixelHeight{};
  LibplaceboPresentationQuad destination{};
  LibplaceboPresentationSampling sampling{LibplaceboPresentationSampling::LINEAR};
  float compositeAlpha{};
  LibplaceboPresentationAuthorization authorization;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return surface.IsValid() && layoutGeneration != 0 && backbufferPixelWidth != 0 &&
           backbufferPixelHeight != 0 && compositeAlpha == 1.0F && authorization.IsValid();
  }
};

[[nodiscard]] inline std::optional<LibplaceboPresentationDamageRegion>
ResolveLibplaceboPresentationDamageRegion(const LibplaceboPresentationLayoutSnapshot& layout)
{
  if (!layout.IsStructurallyValid())
    return std::nullopt;

  const CRect destination{layout.destination[0].x, layout.destination[0].y,
                          layout.destination[2].x, layout.destination[2].y};
  const auto extent = ResolveStandaloneVideoRenderExtent(destination);
  if (!extent || extent->width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
      extent->height > static_cast<uint32_t>(std::numeric_limits<int>::max()))
    return std::nullopt;

  const auto roundedCoordinate = [](float coordinate) -> std::optional<int>
  {
    const double rounded = std::round(static_cast<double>(coordinate));
    if (!std::isfinite(rounded) || rounded < 0.0 ||
        rounded > static_cast<double>(std::numeric_limits<int>::max()))
      return std::nullopt;
    return static_cast<int>(rounded);
  };
  const auto x = roundedCoordinate(destination.x1);
  const auto y = roundedCoordinate(destination.y1);
  if (!x || !y)
    return std::nullopt;

  // The render-surface generation identifies the libplacebo/Kodi render
  // surface, not the drawable receiving DrawTexturedQuad(). The exact
  // drawable lifetime is already carried by the qualified PresentationTarget
  // use correlation that admitted this layout.
  if (!layout.authorization.targetUse || !layout.authorization.targetUse->IsValid() ||
      !layout.authorization.targetUse->targetIdentity.drawable.IsValid())
    return std::nullopt;

  return LibplaceboPresentationDamageRegion{
                                            layout.authorization.targetUse->targetIdentity.drawable.value,
                                            *x, *y,
                                            static_cast<int>(extent->width),
                                            static_cast<int>(extent->height)};
}

/*!
 * The normal render-surface owner publishes a new lifetime only after a
 * committed drawable realization/replacement. Same dimensions never alias it.
 */
class CLibplaceboRenderSurfaceOwner
{
public:
  [[nodiscard]] std::optional<LibplaceboRenderSurfaceIdentity> Publish(
      const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] const std::optional<LibplaceboRenderSurfaceIdentity>& Current() const
  {
    return m_current;
  }

private:
  uint64_t m_lastGeneration{};
  std::optional<LibplaceboRenderSurfaceIdentity> m_current;
};

/*!
 * Standalone composition bridge owner. It allocates a new immutable layout
 * lifetime for each authoritative placement tuple, never from a value hash.
 */
class CLibplaceboPresentationLayoutOwner
{
public:
  [[nodiscard]] std::optional<LibplaceboPresentationLayoutSnapshot> Publish(
      const LibplaceboPresentationLayoutSnapshot& candidate);
  [[nodiscard]] bool IsCurrent(const LibplaceboPresentationLayoutSnapshot& snapshot) const;
  [[nodiscard]] const std::optional<LibplaceboPresentationLayoutSnapshot>& Current() const
  {
    return m_current;
  }

private:
  uint64_t m_lastGeneration{};
  std::optional<LibplaceboPresentationLayoutSnapshot> m_current;
};

} // namespace KODI::VIDEO::LIBPLACEBO
