/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "PresentationTargetIdentity.h"
#include "VideoColorState.h"
#include "VideoScaleRelationship.h"
#include "VideoSourceQualification.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

struct PixelExtent
{
  uint32_t width{};
  uint32_t height{};
  [[nodiscard]] constexpr bool IsValid() const noexcept { return width != 0 && height != 0; }
  bool operator==(const PixelExtent&) const = default;
};

struct VisibleSourceRectF
{
  double x1{}, y1{}, x2{}, y2{};
  bool operator==(const VisibleSourceRectF&) const = default;
};

struct DecodedResourceSampleRectF
{
  double x1{}, y1{}, x2{}, y2{};
  bool operator==(const DecodedResourceSampleRectF&) const = default;
};

struct CompositionResourceSampleRectF
{
  double x1{}, y1{}, x2{}, y2{};
  bool operator==(const CompositionResourceSampleRectF&) const = default;
};

struct ViewRectF
{
  double x1{}, y1{}, x2{}, y2{};
  bool operator==(const ViewRectF&) const = default;
};

struct TargetRectF
{
  double x1{}, y1{}, x2{}, y2{};
  bool operator==(const TargetRectF&) const = default;
};

struct TargetPixelBounds
{
  uint32_t left{}, top{}, right{}, bottom{};
  bool operator==(const TargetPixelBounds&) const = default;
};

struct VideoPresentationGeometryIdentity
{
  uint64_t value{};
  [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0; }
  bool operator==(const VideoPresentationGeometryIdentity&) const = default;
};

enum class VideoQuarterTurn : uint8_t
{
  DEG_0,
  DEG_90,
  DEG_180,
  DEG_270,
};

enum class VideoSpatialWarp : uint8_t
{
  LINEAR,
  KODI_NONLINEAR_HORIZONTAL,
};

struct VideoSourceGeometry
{
  VideoPictureIdentity frame;
  VideoSourceLayout layout;
  VideoSourceAspectRatio sampleAspectRatio;
  VideoSourceFactOrigin orientationOrigin{VideoSourceFactOrigin::UNRESOLVED};
  int orientationDegrees{};


  [[nodiscard]] bool IsStructurallyValid() const noexcept;
};

struct VideoSemanticGeometrySnapshot
{
  VisibleSourceRectF source;
  ViewRectF destination;
  ViewRectF view;
  VideoQuarterTurn rotation{VideoQuarterTurn::DEG_0};
  VideoSpatialWarp warp{VideoSpatialWarp::LINEAR};
  VideoPresentationGeometryIdentity identity;
  bool operator==(const VideoSemanticGeometrySnapshot&) const = default;

  [[nodiscard]] bool IsStructurallyValid() const noexcept;
};

struct VideoSemanticGeometryFacts
{
  VisibleSourceRectF source;
  ViewRectF destination;
  ViewRectF view;
  VideoQuarterTurn rotation{VideoQuarterTurn::DEG_0};
  VideoSpatialWarp warp{VideoSpatialWarp::LINEAR};
  bool operator==(const VideoSemanticGeometryFacts&) const = default;

  [[nodiscard]] bool IsStructurallyValid() const noexcept;
};

// A persistent owner (CRenderManager) uses this authority when semantic facts
// become authoritative. Renderer instances report facts; they never allocate IDs.
class VideoSemanticGeometryAuthority
{
public:
  [[nodiscard]] std::optional<VideoSemanticGeometrySnapshot> Observe(
      const std::optional<VideoSemanticGeometryFacts>& facts) noexcept;
  [[nodiscard]] std::optional<VideoSemanticGeometrySnapshot> Current() const noexcept
  {
    return m_current;
  }

private:
  uint64_t m_nextIdentity{};
  std::optional<VideoSemanticGeometryFacts> m_lastFacts;
  std::optional<VideoSemanticGeometrySnapshot> m_current;
};

struct VideoPresentationGeometryPublication
{
  VideoPictureIdentity frame;
  VideoSourceGeometry source;
  VideoSemanticGeometrySnapshot semantic;


  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return frame.IsPresentationAdmissible() && source.IsStructurallyValid() &&
           semantic.IsStructurallyValid() && source.frame == frame;
  }
};

// Bind canonical semantic geometry to an exact source geometry. This is
// intentionally independent of scheduler CURRENT: callers may derive a
// preparation snapshot from an authentic queued source, while presentation
// authority remains a separate RenderManager contract.
[[nodiscard]] std::optional<VideoPresentationGeometryPublication>
MakeVideoPresentationGeometryPublication(
    const VideoSourceGeometry& source,
    const VideoSemanticGeometrySnapshot& semantic) noexcept;

struct PresentationTargetGeometry
{
  PresentationTargetIdentity identity;
  PresentationTargetGeneration generation;
  PixelExtent physicalExtent;
  std::optional<PixelExtent> logicalExtent;
  std::optional<double> platformScale;

  [[nodiscard]] bool IsStructurallyValid() const noexcept;
};

struct CompositionResourceGeometry
{
  struct Identity
  {
    uint64_t targetGeneration{};
    uint64_t imageGeneration{};
    [[nodiscard]] constexpr bool IsValid() const noexcept
    {
      return targetGeneration != 0 && imageGeneration != 0;
    }
    bool operator==(const Identity&) const = default;
  } identity;
  PixelExtent extent;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return identity.IsValid() && extent.IsValid();
  }
};

struct ResolvedPresentationGeometry
{
  VideoPictureIdentity frameIdentity;
  VideoPresentationGeometryIdentity semanticIdentity;
  PresentationTargetIdentity targetIdentity;
  PresentationTargetGeneration targetGeneration;
  CompositionResourceGeometry::Identity compositionResourceIdentity;
  PixelExtent compositionResourceExtent;
  PixelExtent targetExtent;
  DecodedResourceSampleRectF decodedSampleProvenance;
  CompositionResourceSampleRectF sample;
  TargetRectF destination;
  VideoQuarterTurn rotation{VideoQuarterTurn::DEG_0};
  VideoSpatialWarp warp{VideoSpatialWarp::LINEAR};
  TargetPixelBounds coverage;
  bool visible{};
  bool operator==(const ResolvedPresentationGeometry&) const = default;
};

[[nodiscard]] std::optional<DecodedResourceSampleRectF> ResolveDecodedResourceSampleRect(
    const VideoSourceGeometry& source, const VisibleSourceRectF& visible) noexcept;
[[nodiscard]] std::optional<CompositionResourceSampleRectF>
ResolveCompositionResourceSampleRect(const VisibleSourceRectF& visible,
                                     const CompositionResourceGeometry& resource) noexcept;
[[nodiscard]] PixelExtent ExpectedCompositionResourceExtent(
    const VideoSourceGeometry& source) noexcept;
[[nodiscard]] std::optional<TargetRectF> MapViewRectToTarget(const ViewRectF& rect,
                                                             const ViewRectF& view,
                                                             PixelExtent target) noexcept;
[[nodiscard]] std::optional<ResolvedPresentationGeometry> ResolvePresentationGeometry(
    const VideoSourceGeometry& source,
    const VideoSemanticGeometrySnapshot& semantic,
    const CompositionResourceGeometry& resource,
    const PresentationTargetGeometry& target) noexcept;
[[nodiscard]] bool MatchesPresentationTarget(const ResolvedPresentationGeometry& geometry,
                                             const PresentationTargetIdentity& identity,
                                             PresentationTargetGeneration generation) noexcept;

} // namespace KODI::VIDEO
