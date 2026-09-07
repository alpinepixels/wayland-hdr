/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "cores/VideoPlayer/PresentationTargetCoordinator.h"

#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"

#include <array>
#include <cstdint>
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
