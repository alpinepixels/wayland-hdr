/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoColorPolicy.h"
#include "VideoExecutionScanState.h"
#include "ImportedVideoRepresentation.h"
#include "VideoScaleRelationship.h"
#include "VideoSourceQualification.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "cores/VideoSettings.h"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace KODI::VIDEO
{

// ERENDERFEATURE has no sentinel. Keep this count in sync while
// RENDERFEATURE_TONEMAP remains the current final enumerator.
inline constexpr std::size_t RENDER_FEATURE_CAPABILITY_COUNT =
    static_cast<std::size_t>(RENDERFEATURE_TONEMAP) + 1;

struct VideoPresentationGeometry
{
  CRect source;
  CRect destination;
  CRect view;
  unsigned int orientation{0};
};

enum class VideoPresentationFactAvailability
{
  NOT_COLLECTED,
  AVAILABLE,
  NOT_APPLICABLE,
  AUTHORITY_UNAVAILABLE,
};

struct RendererPresentationCapabilities
{
  // This identifies the renderer instance lifetime, not the colour-policy
  // semantic generation held inside colorCapabilities.
  uint64_t rendererExecutionGeneration{0};
  std::optional<int> activeRenderMethod;
  // Colour capability authority is published independently by the colour
  // policy snapshot owner and is joined only when its generation matches the
  // exact current frame.
  std::optional<RendererColorCapabilities> colorCapabilities;
  std::optional<std::bitset<RENDER_FEATURE_CAPABILITY_COUNT>> renderFeatures;
  std::optional<std::bitset<static_cast<std::size_t>(VS_SCALINGMETHOD_MAX)>> scalingMethods;
  // The authoritative renderer-side deinterlace capability list is not yet
  // collected by this contract. The status keeps that fact distinct from a
  // renderer which has no deinterlace capability.
  std::optional<std::bitset<static_cast<std::size_t>(VS_INTERLACEMETHOD_MAX)>> deinterlaceMethods;
  VideoPresentationFactAvailability deinterlaceMethodsAvailability{
      VideoPresentationFactAvailability::NOT_COLLECTED};

  [[nodiscard]] std::optional<bool> Supports(ERENDERFEATURE feature) const noexcept
  {
    if (!renderFeatures)
      return std::nullopt;

    const std::size_t index = static_cast<std::size_t>(feature);
    if (index >= renderFeatures->size())
      return false;

    return renderFeatures->test(index);
  }

  [[nodiscard]] std::optional<bool> Supports(ESCALINGMETHOD method) const noexcept
  {
    if (!scalingMethods)
      return std::nullopt;

    const std::size_t index = static_cast<std::size_t>(method);
    if (index >= scalingMethods->size())
      return false;

    return scalingMethods->test(index);
  }

  [[nodiscard]] std::optional<bool> Supports(EINTERLACEMETHOD method) const noexcept
  {
    if (!deinterlaceMethods)
      return std::nullopt;

    const std::size_t index = static_cast<std::size_t>(method);
    if (index >= deinterlaceMethods->size())
      return false;

    return deinterlaceMethods->test(index);
  }

  [[nodiscard]] std::optional<bool> HasDeinterlaceCapability(EINTERLACEMETHOD method) const noexcept
  {
    return Supports(method);
  }
};

struct VideoPresentationInfo
{
  bool valid{false};
  bool current{false};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t sourcePacketSequence{0};
  // Player-owned exact snapshot of the streams which can be selected.
  std::optional<unsigned int> selectableVideoStreamCount;

  // This is a value snapshot composed from the exact presentation's source
  // members. PresentationFrame persists those members individually.
  QualifiedVideoSource source;
  VideoExecutionScanState executionScanState;
  std::string stereoMode;

  VideoColorPolicyResult colorPolicy;
  QualifiedVideoResourceSet qualifiedResources;
  std::optional<VideoImportedRepresentationObservation> importedRepresentation;

  // Geometry is renderer-owned and may be unavailable when no coherent
  // configured observation exists. It is deliberately not persisted in the
  // PresentationFrame.
  std::optional<VideoPresentationGeometry> geometry;
  VideoScaleState scale;

  RendererPresentationCapabilities rendererCapabilities;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return valid && identity.IsPresentationAdmissible() && handle.HasGeneration();
  }

  [[nodiscard]] bool IsCurrent() const noexcept { return current && IsValid(); }
};

} // namespace KODI::VIDEO
