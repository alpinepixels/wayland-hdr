/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorState.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace KODI::VIDEO
{

enum class VideoImportedRepresentationKind
{
  UNKNOWN,
  SOFTWARE,
  VAAPI,
  EXTERNAL_IMAGE,
};

enum class VideoImportedComponentMapping
{
  NONE,
  COMPONENT_0,
  COMPONENT_1,
  COMPONENT_2,
  COMPONENT_3,
};

struct VideoImportedPlane
{
  uint32_t planeIndex{};
  uint32_t width{};
  uint32_t height{};
  uint8_t componentCount{};
  std::array<VideoImportedComponentMapping, 4> componentMapping{};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return width != 0 && height != 0 && componentCount != 0 && componentCount <= 4;
  }
};

struct VideoImportedRepresentation
{
  VideoImportedRepresentationKind kind{VideoImportedRepresentationKind::UNKNOWN};
  VideoSourceLayoutKind sourceLayoutKind{VideoSourceLayoutKind::UNKNOWN};
  uint32_t decodedWidth{};
  uint32_t decodedHeight{};
  uint8_t sampleDepth{};
  uint8_t storageDepth{};
  uint8_t bitShift{};
  std::vector<VideoImportedPlane> planes;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    if (kind == VideoImportedRepresentationKind::UNKNOWN ||
        sourceLayoutKind == VideoSourceLayoutKind::UNKNOWN || decodedWidth == 0 ||
        decodedHeight == 0 || sampleDepth == 0 || storageDepth < sampleDepth || planes.empty())
      return false;

    for (std::size_t index = 0; index < planes.size(); ++index)
    {
      if (!planes[index].IsStructurallyValid() || planes[index].planeIndex != index)
        return false;
    }
    return true;
  }
};

struct VideoImportedRepresentationObservation
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{};
  VideoImportedRepresentation representation;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return identity.IsPresentationAdmissible() && handle.HasGeneration() &&
           rendererExecutionGeneration != 0 && representation.IsStructurallyValid();
  }
};

} // namespace KODI::VIDEO
