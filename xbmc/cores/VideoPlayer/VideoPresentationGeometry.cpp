/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoPresentationGeometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace KODI::VIDEO
{
namespace
{
bool FiniteRect(double x1, double y1, double x2, double y2) noexcept
{
  return std::isfinite(x1) && std::isfinite(y1) && std::isfinite(x2) && std::isfinite(y2);
}

bool PositiveRect(double x1, double y1, double x2, double y2) noexcept
{
  return FiniteRect(x1, y1, x2, y2) && x2 > x1 && y2 > y1;
}

bool ValidRotation(VideoQuarterTurn rotation) noexcept
{
  return rotation == VideoQuarterTurn::DEG_0 || rotation == VideoQuarterTurn::DEG_90 ||
         rotation == VideoQuarterTurn::DEG_180 || rotation == VideoQuarterTurn::DEG_270;
}

bool ValidWarp(VideoSpatialWarp warp) noexcept
{
  return warp == VideoSpatialWarp::LINEAR || warp == VideoSpatialWarp::KODI_NONLINEAR_HORIZONTAL;
}

std::optional<VideoQuarterTurn> QuarterTurn(int degrees) noexcept
{
  switch (degrees)
  {
    case 0:
      return VideoQuarterTurn::DEG_0;
    case 90:
      return VideoQuarterTurn::DEG_90;
    case 180:
      return VideoQuarterTurn::DEG_180;
    case 270:
      return VideoQuarterTurn::DEG_270;
    default:
      return std::nullopt;
  }
}
} // namespace

bool VideoSourceGeometry::IsStructurallyValid() const noexcept
{
  return frame.IsPresentationAdmissible() && layout.IsStructurallyValid() &&
         sampleAspectRatio.IsStructurallyValid() &&
         orientationOrigin != VideoSourceFactOrigin::UNRESOLVED &&
         QuarterTurn(orientationDegrees).has_value();
}

bool VideoSemanticGeometrySnapshot::IsStructurallyValid() const noexcept
{
  return identity.IsValid() && PositiveRect(source.x1, source.y1, source.x2, source.y2) &&
         PositiveRect(destination.x1, destination.y1, destination.x2, destination.y2) &&
         PositiveRect(view.x1, view.y1, view.x2, view.y2) && ValidRotation(rotation) &&
         ValidWarp(warp);
}

bool VideoSemanticGeometryFacts::IsStructurallyValid() const noexcept
{
  return PositiveRect(source.x1, source.y1, source.x2, source.y2) &&
         PositiveRect(destination.x1, destination.y1, destination.x2, destination.y2) &&
         PositiveRect(view.x1, view.y1, view.x2, view.y2) && ValidRotation(rotation) &&
         ValidWarp(warp);
}

std::optional<VideoPresentationGeometryPublication>
MakeVideoPresentationGeometryPublication(
    const VideoSourceGeometry& source,
    const VideoSemanticGeometrySnapshot& semantic) noexcept
{
  if (!source.IsStructurallyValid() || !semantic.IsStructurallyValid())
    return std::nullopt;

  VideoPresentationGeometryPublication publication{source.frame, source, semantic};
  return publication.IsStructurallyValid()
             ? std::optional<VideoPresentationGeometryPublication>{std::move(publication)}
             : std::nullopt;
}

std::optional<VideoSemanticGeometrySnapshot> VideoSemanticGeometryAuthority::Observe(
    const std::optional<VideoSemanticGeometryFacts>& facts) noexcept
{
  if (!facts || !facts->IsStructurallyValid())
  {
    m_lastFacts.reset();
    m_current.reset();
    return std::nullopt;
  }

  if (m_lastFacts && *m_lastFacts == *facts)
    return m_current;

  if (m_nextIdentity == std::numeric_limits<uint64_t>::max())
  {
    m_lastFacts.reset();
    m_current.reset();
    return std::nullopt;
  }
  ++m_nextIdentity;
  m_lastFacts = *facts;
  m_current = VideoSemanticGeometrySnapshot{facts->source,   facts->destination, facts->view,
                                            facts->rotation, facts->warp,        {m_nextIdentity}};
  return m_current;
}

bool PresentationTargetGeometry::IsStructurallyValid() const noexcept
{
  return identity.IsValid() && generation.IsValid() && physicalExtent.IsValid() &&
         (!logicalExtent || logicalExtent->IsValid()) &&
         (!platformScale || (std::isfinite(*platformScale) && *platformScale > 0.0));
}

std::optional<DecodedResourceSampleRectF> ResolveDecodedResourceSampleRect(
    const VideoSourceGeometry& source, const VisibleSourceRectF& visible) noexcept
{
  if (!source.IsStructurallyValid() ||
      !PositiveRect(visible.x1, visible.y1, visible.x2, visible.y2))
    return std::nullopt;

  const auto& layout = source.layout;
  const double visibleRight = static_cast<double>(layout.cropLeft) + layout.visibleWidth;
  const double visibleBottom = static_cast<double>(layout.cropTop) + layout.visibleHeight;
  if (visible.x1 < 0.0 || visible.y1 < 0.0 || visible.x2 > layout.visibleWidth ||
      visible.y2 > layout.visibleHeight)
    return std::nullopt;

  DecodedResourceSampleRectF sample{layout.cropLeft + visible.x1, layout.cropTop + visible.y1,
                                    layout.cropLeft + visible.x2, layout.cropTop + visible.y2};
  if (sample.x1 < layout.cropLeft || sample.y1 < layout.cropTop || sample.x2 > visibleRight ||
      sample.y2 > visibleBottom || sample.x2 > layout.decodedWidth ||
      sample.y2 > layout.decodedHeight)
    return std::nullopt;
  return sample;
}

std::optional<CompositionResourceSampleRectF> ResolveCompositionResourceSampleRect(
    const VisibleSourceRectF& visible, const CompositionResourceGeometry& resource) noexcept
{
  if (!resource.IsStructurallyValid() ||
      !PositiveRect(visible.x1, visible.y1, visible.x2, visible.y2) || visible.x1 < 0.0 ||
      visible.y1 < 0.0 || visible.x2 > resource.extent.width ||
      visible.y2 > resource.extent.height)
    return std::nullopt;

  // The source processor has already consumed decoded crop. The visible picture
  // starts at the composition resource origin; never add decoded crop a second time.
  return CompositionResourceSampleRectF{visible.x1, visible.y1, visible.x2, visible.y2};
}

PixelExtent ExpectedCompositionResourceExtent(const VideoSourceGeometry& source) noexcept
{
  if (!source.IsStructurallyValid())
    return {};
  const auto& layout = source.layout;
  return {layout.visibleWidth != 0 ? layout.visibleWidth : layout.decodedWidth,
          layout.visibleHeight != 0 ? layout.visibleHeight : layout.decodedHeight};
}

std::optional<TargetRectF> MapViewRectToTarget(const ViewRectF& rect,
                                               const ViewRectF& view,
                                               PixelExtent target) noexcept
{
  if (!PositiveRect(rect.x1, rect.y1, rect.x2, rect.y2) ||
      !PositiveRect(view.x1, view.y1, view.x2, view.y2) || !target.IsValid())
    return std::nullopt;
  const double sx = static_cast<double>(target.width) / (view.x2 - view.x1);
  const double sy = static_cast<double>(target.height) / (view.y2 - view.y1);
  TargetRectF mapped{(rect.x1 - view.x1) * sx, (rect.y1 - view.y1) * sy, (rect.x2 - view.x1) * sx,
                     (rect.y2 - view.y1) * sy};
  if (!FiniteRect(mapped.x1, mapped.y1, mapped.x2, mapped.y2))
    return std::nullopt;
  return mapped;
}

std::optional<ResolvedPresentationGeometry> ResolvePresentationGeometry(
    const VideoSourceGeometry& source,
    const VideoSemanticGeometrySnapshot& semantic,
    const CompositionResourceGeometry& resource,
    const PresentationTargetGeometry& target) noexcept
{
  if (!source.IsStructurallyValid() || !semantic.IsStructurallyValid() ||
      !resource.IsStructurallyValid() || !target.IsStructurallyValid())
    return std::nullopt;
  auto decodedSample = ResolveDecodedResourceSampleRect(source, semantic.source);
  auto sample = ResolveCompositionResourceSampleRect(semantic.source, resource);
  auto destination =
      MapViewRectToTarget(semantic.destination, semantic.view, target.physicalExtent);
  if (!decodedSample || !sample || !destination)
    return std::nullopt;

  const auto original = *destination;
  const double left =
      std::clamp(original.x1, 0.0, static_cast<double>(target.physicalExtent.width));
  const double top =
      std::clamp(original.y1, 0.0, static_cast<double>(target.physicalExtent.height));
  const double right =
      std::clamp(original.x2, 0.0, static_cast<double>(target.physicalExtent.width));
  const double bottom =
      std::clamp(original.y2, 0.0, static_cast<double>(target.physicalExtent.height));
  if (!(right > left && bottom > top))
  {
    return ResolvedPresentationGeometry{source.frame,
                                        semantic.identity,
                                        target.identity,
                                        target.generation,
                                        resource.identity,
                                        resource.extent,
                                        target.physicalExtent,
                                        *decodedSample,
                                        *sample,
                                        {left, top, right, bottom},
                                        semantic.rotation,
                                        semantic.warp,
                                        {},
                                        false};
  }

  const double sourceWidth = sample->x2 - sample->x1;
  const double sourceHeight = sample->y2 - sample->y1;
  const double destinationWidth = original.x2 - original.x1;
  const double destinationHeight = original.y2 - original.y1;
  if (!(destinationWidth > 0.0 && destinationHeight > 0.0))
    return std::nullopt;
  const double u0 = std::clamp((left - original.x1) / destinationWidth, 0.0, 1.0);
  const double u1 = std::clamp((right - original.x1) / destinationWidth, 0.0, 1.0);
  const double v0 = std::clamp((top - original.y1) / destinationHeight, 0.0, 1.0);
  const double v1 = std::clamp((bottom - original.y1) / destinationHeight, 0.0, 1.0);

  double sampleU0{}, sampleU1{}, sampleV0{}, sampleV1{};
  switch (semantic.rotation)
  {
    case VideoQuarterTurn::DEG_0:
      sampleU0 = u0;
      sampleU1 = u1;
      sampleV0 = v0;
      sampleV1 = v1;
      break;
    case VideoQuarterTurn::DEG_90:
      sampleU0 = v0;
      sampleU1 = v1;
      sampleV0 = 1.0 - u1;
      sampleV1 = 1.0 - u0;
      break;
    case VideoQuarterTurn::DEG_180:
      sampleU0 = 1.0 - u1;
      sampleU1 = 1.0 - u0;
      sampleV0 = 1.0 - v1;
      sampleV1 = 1.0 - v0;
      break;
    case VideoQuarterTurn::DEG_270:
      sampleU0 = 1.0 - v1;
      sampleU1 = 1.0 - v0;
      sampleV0 = u0;
      sampleV1 = u1;
      break;
  }
  CompositionResourceSampleRectF clippedSample{
      sample->x1 + sampleU0 * sourceWidth, sample->y1 + sampleV0 * sourceHeight,
      sample->x1 + sampleU1 * sourceWidth, sample->y1 + sampleV1 * sourceHeight};
  TargetRectF clippedDestination{left, top, right, bottom};

  const auto safeFloor = [](double value) -> uint32_t
  {
    return static_cast<uint32_t>(std::clamp(
        std::floor(value), 0.0, static_cast<double>(std::numeric_limits<uint32_t>::max())));
  };
  const auto safeCeil = [](double value) -> uint32_t
  {
    return static_cast<uint32_t>(std::clamp(
        std::ceil(value), 0.0, static_cast<double>(std::numeric_limits<uint32_t>::max())));
  };
  TargetPixelBounds coverage{std::min(target.physicalExtent.width, safeFloor(left)),
                             std::min(target.physicalExtent.height, safeFloor(top)),
                             std::min(target.physicalExtent.width, safeCeil(right)),
                             std::min(target.physicalExtent.height, safeCeil(bottom))};
  return ResolvedPresentationGeometry{source.frame,
                                      semantic.identity,
                                      target.identity,
                                      target.generation,
                                      resource.identity,
                                      resource.extent,
                                      target.physicalExtent,
                                      *decodedSample,
                                      clippedSample,
                                      clippedDestination,
                                      semantic.rotation,
                                      semantic.warp,
                                      coverage,
                                      true};
}

bool MatchesPresentationTarget(const ResolvedPresentationGeometry& geometry,
                               const PresentationTargetIdentity& identity,
                               PresentationTargetGeneration generation) noexcept
{
  return identity.IsValid() && generation.IsValid() && geometry.targetIdentity == identity &&
         geometry.targetGeneration == generation;
}

} // namespace KODI::VIDEO
