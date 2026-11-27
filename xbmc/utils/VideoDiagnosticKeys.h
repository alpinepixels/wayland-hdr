/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoPresentationGeometry.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace KODI::UTILS
{
template<typename Key>
[[nodiscard]] inline bool ShouldEmitImageQualityDiagnostic(std::optional<Key>& previous,
                                                            const Key& current)
{
  if (previous && *previous == current)
    return false;
  previous = current;
  return true;
}

struct VideoGeometryDiagnosticKey
{
  uint64_t runtimeOwner{};
  uint64_t runtimeGeneration{};
  uint64_t semanticIdentity{};
  uint64_t surfaceGeneration{};
  uint64_t drawableGeneration{};
  uint64_t targetGeneration{};
  uint32_t targetWidth{};
  uint32_t targetHeight{};
  uint32_t coverageLeft{};
  uint32_t coverageTop{};
  uint32_t coverageRight{};
  uint32_t coverageBottom{};
  bool visible{};
  uint8_t rotation{};
  uint8_t warp{};
  uint8_t layoutKind{};
  uint8_t orientationOrigin{};
  uint8_t sampleAspectOrigin{};
  uint32_t decodedWidth{};
  uint32_t decodedHeight{};
  uint32_t codedWidth{};
  uint32_t codedHeight{};
  uint32_t visibleWidth{};
  uint32_t visibleHeight{};
  uint32_t cropLeft{};
  uint32_t cropTop{};
  uint32_t cropRight{};
  uint32_t cropBottom{};
  int32_t sampleAspectNumerator{};
  int32_t sampleAspectDenominator{};
  int orientationDegrees{};
  std::array<uint64_t, 24> exactGeometryValues{};

  bool operator==(const VideoGeometryDiagnosticKey&) const = default;
};

[[nodiscard]] inline VideoGeometryDiagnosticKey MakeVideoGeometryDiagnosticKey(
    uint64_t runtimeOwner,
    uint64_t runtimeGeneration,
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    const KODI::VIDEO::ResolvedPresentationGeometry& resolved) noexcept
{
  const auto& source = publication.source;
  const auto& layout = source.layout;
  const auto& semantic = publication.semantic;

  const std::array<double, 24> values{semantic.source.x1,
                                      semantic.source.y1,
                                      semantic.source.x2,
                                      semantic.source.y2,
                                      semantic.destination.x1,
                                      semantic.destination.y1,
                                      semantic.destination.x2,
                                      semantic.destination.y2,
                                      semantic.view.x1,
                                      semantic.view.y1,
                                      semantic.view.x2,
                                      semantic.view.y2,
                                      resolved.decodedSampleProvenance.x1,
                                      resolved.decodedSampleProvenance.y1,
                                      resolved.decodedSampleProvenance.x2,
                                      resolved.decodedSampleProvenance.y2,
                                      resolved.sample.x1,
                                      resolved.sample.y1,
                                      resolved.sample.x2,
                                      resolved.sample.y2,
                                      resolved.destination.x1,
                                      resolved.destination.y1,
                                      resolved.destination.x2,
                                      resolved.destination.y2};

  VideoGeometryDiagnosticKey key;
  key.runtimeOwner = runtimeOwner;
  key.runtimeGeneration = runtimeGeneration;
  key.semanticIdentity = semantic.identity.value;
  key.surfaceGeneration = resolved.targetIdentity.surface.generation;
  key.drawableGeneration = resolved.targetIdentity.drawable.value;
  key.targetGeneration = resolved.targetGeneration.value;
  key.targetWidth = resolved.targetExtent.width;
  key.targetHeight = resolved.targetExtent.height;
  key.coverageLeft = resolved.coverage.left;
  key.coverageTop = resolved.coverage.top;
  key.coverageRight = resolved.coverage.right;
  key.coverageBottom = resolved.coverage.bottom;
  key.visible = resolved.visible;
  key.rotation = static_cast<uint8_t>(semantic.rotation);
  key.warp = static_cast<uint8_t>(semantic.warp);
  key.layoutKind = static_cast<uint8_t>(layout.kind);
  key.orientationOrigin = static_cast<uint8_t>(source.orientationOrigin);
  key.sampleAspectOrigin = static_cast<uint8_t>(source.sampleAspectRatio.origin);
  key.decodedWidth = layout.decodedWidth;
  key.decodedHeight = layout.decodedHeight;
  key.codedWidth = layout.codedWidth;
  key.codedHeight = layout.codedHeight;
  key.visibleWidth = layout.visibleWidth;
  key.visibleHeight = layout.visibleHeight;
  key.cropLeft = layout.cropLeft;
  key.cropTop = layout.cropTop;
  key.cropRight = layout.cropRight;
  key.cropBottom = layout.cropBottom;
  key.sampleAspectNumerator = source.sampleAspectRatio.numerator;
  key.sampleAspectDenominator = source.sampleAspectRatio.denominator;
  key.orientationDegrees = source.orientationDegrees;
  for (size_t i = 0; i < values.size(); ++i)
    key.exactGeometryValues[i] = std::bit_cast<uint64_t>(values[i]);
  return key;
}

struct Hdr10ContainmentConfigurationValues
{
  uint64_t rendererGeneration{};
  uint64_t executionGeneration{};
  uint64_t displayGeneration{};
  uint64_t settingsGeneration{};
  uint64_t targetGeneration{}; // Receiver identity is deliberately excluded from the key.
  int32_t libplaceboApiVersion{};
  bool oneToOneFullFrame{};
  bool containmentCandidate{};
  bool containmentConfigured{};
  uint32_t hookCount{};
  uint32_t hookStages{};
  uint64_t hookSignature{};
  int32_t execution{};
  int32_t disposition{};
  int32_t safeFallbackExecution{};
  int32_t processingPath{};
  int32_t reshape{};
  int32_t toneMap{};
  int32_t dynamicMetadata{};
  int32_t colorMapMode{};
  int32_t outputEncoding{};
  int32_t outputMode{};
};

struct Hdr10ContainmentConfigurationKey
{
  uint64_t rendererGeneration{};
  uint64_t executionGeneration{};
  uint64_t displayGeneration{};
  uint64_t settingsGeneration{};
  int32_t libplaceboApiVersion{};
  bool oneToOneFullFrame{};
  bool containmentCandidate{};
  bool containmentConfigured{};
  uint32_t hookCount{};
  uint32_t hookStages{};
  uint64_t hookSignature{};
  int32_t execution{};
  int32_t disposition{};
  int32_t safeFallbackExecution{};
  int32_t processingPath{};
  int32_t reshape{};
  int32_t toneMap{};
  int32_t dynamicMetadata{};
  int32_t colorMapMode{};
  int32_t outputEncoding{};
  int32_t outputMode{};

  bool operator==(const Hdr10ContainmentConfigurationKey&) const = default;
};

[[nodiscard]] inline Hdr10ContainmentConfigurationKey MakeHdr10ContainmentConfigurationKey(
    const Hdr10ContainmentConfigurationValues& values) noexcept
{
  return {values.rendererGeneration,
          values.executionGeneration,
          values.displayGeneration,
          values.settingsGeneration,
          values.libplaceboApiVersion,
          values.oneToOneFullFrame,
          values.containmentCandidate,
          values.containmentConfigured,
          values.hookCount,
          values.hookStages,
          values.hookSignature,
          values.execution,
          values.disposition,
          values.safeFallbackExecution,
          values.processingPath,
          values.reshape,
          values.toneMap,
          values.dynamicMetadata,
          values.colorMapMode,
          values.outputEncoding,
          values.outputMode};
}
} // namespace KODI::UTILS
