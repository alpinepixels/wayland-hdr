/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorState.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace KODI::VIDEO
{

/*!
 * \brief Resolved backend-neutral description of one decoded image plane.
 *
 * VideoSourcePixelStructure remains the source semantic authority. This type
 * resolves its plane-relative geometry to concrete decoded dimensions while
 * retaining the exact neutral component structures supplied by that source
 * description.
 *
 * It deliberately contains no graphics API, platform transport, renderer
 * resource or backend capability state.
 */
struct VideoDecodedImagePlaneDescription
{
  uint32_t planeIndex{};
  uint32_t width{};
  uint32_t height{};
  uint8_t componentCount{};
  std::array<VideoSourceComponentStructure, 4> components{};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    if (width == 0 || height == 0 || componentCount == 0 ||
        componentCount > components.size())
    {
      return false;
    }

    for (uint8_t index = 0; index < componentCount; ++index)
    {
      const auto& component = components[index];

      if (component.semantic == VideoSourceComponentSemantic::UNKNOWN ||
          component.planeIndex != planeIndex ||
          component.sampleDepth == 0 ||
          component.byteStep == 0)
      {
        return false;
      }
    }

    return true;
  }
};

/*!
 * \brief Concrete backend-neutral decoded-image memory/layout description.
 *
 * VideoSourceLayout describes authoritative source-format structure.
 * VideoDecodedImageDescription resolves that structure into concrete image
 * planes suitable for transport/admission contracts.
 *
 * Backend capability is intentionally absent. A graphics backend separately
 * answers whether it can realize/import this description.
 */
struct VideoDecodedImageDescription
{
  VideoSourceLayoutKind sourceLayoutKind{VideoSourceLayoutKind::UNKNOWN};
  VideoSourcePixelOrganization organization{VideoSourcePixelOrganization::UNKNOWN};
  VideoSourceChromaSubsampling chromaSubsampling;
  uint32_t decodedWidth{};
  uint32_t decodedHeight{};
  VideoStoragePacking packing;
  std::vector<VideoDecodedImagePlaneDescription> planes;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    if ((sourceLayoutKind != VideoSourceLayoutKind::SOFTWARE_PLANES &&
         sourceLayoutKind != VideoSourceLayoutKind::HARDWARE_PLANES) ||
        organization == VideoSourcePixelOrganization::UNKNOWN ||
        decodedWidth == 0 || decodedHeight == 0 ||
        !packing.IsStructurallyValid() ||
        planes.empty() || planes.size() > 4)
    {
      return false;
    }

    for (std::size_t index = 0; index < planes.size(); ++index)
    {
      if (!planes[index].IsStructurallyValid() ||
          planes[index].planeIndex != index)
      {
        return false;
      }
    }

    return true;
  }
};

inline bool ResolveDecodedImagePlaneExtent(uint32_t fullExtent,
                                           uint8_t shift,
                                           uint32_t& planeExtent) noexcept
{
  if (fullExtent == 0 || shift >= 32)
    return false;

  const uint64_t divisor = uint64_t{1} << shift;
  const uint64_t resolved =
      (static_cast<uint64_t>(fullExtent) + divisor - 1) / divisor;

  if (resolved == 0 ||
      resolved > std::numeric_limits<uint32_t>::max())
  {
    return false;
  }

  planeExtent = static_cast<uint32_t>(resolved);
  return true;
}

/*!
 * \brief Resolve a qualified source layout into concrete decoded-image facts.
 *
 * This operation is pure description/validation. It performs no mapper query,
 * GPU capability query, texture creation or backend initialization.
 */
inline std::optional<VideoDecodedImageDescription>
DescribeDecodedImage(const VideoSourceLayout& layout)
{
  if (!layout.IsStructurallyValid() ||
      (layout.kind != VideoSourceLayoutKind::SOFTWARE_PLANES &&
       layout.kind != VideoSourceLayoutKind::HARDWARE_PLANES) ||
      !layout.packing.IsStructurallyValid() ||
      !layout.pixelStructure.IsSpecified() ||
      !layout.pixelStructure.IsStructurallyValid() ||
      layout.pixelStructure.planeCount != layout.planeCount ||
      layout.pixelStructure.sampleDepth != layout.sampleDepth ||
      layout.packing.sampleDepth != layout.sampleDepth ||
      layout.packing.storageDepth != layout.storageDepth)
  {
    return std::nullopt;
  }

  const auto& structure = layout.pixelStructure;

  VideoDecodedImageDescription description;
  description.sourceLayoutKind = layout.kind;
  description.organization = structure.organization;
  description.chromaSubsampling = structure.chromaSubsampling;
  description.decodedWidth = layout.decodedWidth;
  description.decodedHeight = layout.decodedHeight;
  description.packing = layout.packing;
  description.planes.reserve(structure.planeCount);

  for (uint8_t planeIndex = 0;
       planeIndex < structure.planeCount;
       ++planeIndex)
  {
    const auto& sourcePlane = structure.planes[planeIndex];

    VideoDecodedImagePlaneDescription plane;
    plane.planeIndex = planeIndex;
    plane.componentCount = sourcePlane.componentCount;

    if (!ResolveDecodedImagePlaneExtent(layout.decodedWidth,
                                        sourcePlane.widthShift,
                                        plane.width) ||
        !ResolveDecodedImagePlaneExtent(layout.decodedHeight,
                                        sourcePlane.heightShift,
                                        plane.height))
    {
      return std::nullopt;
    }

    uint8_t resolvedComponents = 0;

    for (uint8_t componentIndex = 0;
         componentIndex < structure.componentCount;
         ++componentIndex)
    {
      const auto& component =
          structure.components[componentIndex];

      if (component.planeIndex != planeIndex)
        continue;

      if (resolvedComponents >= plane.components.size())
        return std::nullopt;

      plane.components[resolvedComponents++] = component;
    }

    if (resolvedComponents != plane.componentCount ||
        !plane.IsStructurallyValid())
    {
      return std::nullopt;
    }

    description.planes.push_back(plane);
  }

  if (!description.IsStructurallyValid())
    return std::nullopt;

  return description;
}

} // namespace KODI::VIDEO
