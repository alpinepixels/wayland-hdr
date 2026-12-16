/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoColorPolicy.h"
#include "VideoFieldProcessingRequirement.h"
#include "VideoRenderers/RenderFrameHandle.h"

#include <array>
#include <cstdint>

namespace KODI::VIDEO
{

struct VideoVisibleCrop
{
  unsigned int left{0};
  unsigned int top{0};
  unsigned int right{0};
  unsigned int bottom{0};
};

struct VideoColorImportedPlane
{
  uint8_t componentCount{0};
  uint8_t widthShift{0};
  uint8_t heightShift{0};
};

struct VideoColorImportedLayout
{
  uint8_t importedTextureCount{0};
  uint8_t libplaceboPlaneCount{0};
  std::array<VideoColorImportedPlane, 3> planes{};
  VideoStoragePacking packing;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (importedTextureCount == 0 || importedTextureCount > planes.size() ||
        libplaceboPlaneCount != importedTextureCount || !packing.IsStructurallyValid())
      return false;
    for (size_t index = 0; index < importedTextureCount; ++index)
    {
      if (planes[index].componentCount == 0 || planes[index].componentCount > 4 ||
          planes[index].widthShift > 2 || planes[index].heightShift > 2)
        return false;
    }
    return true;
  }
};

// The importer and libplacebo frame description must use the exact same
// packing facts as source qualification. bitShift locates meaningful bits in
// storage; it does not change the logical sample code range.
[[nodiscard]] inline bool HasExactImportedPacking(const VideoSourceColorState& source,
                                                  const VideoColorImportedLayout& imported) noexcept
{
  const auto& packing = source.layout.packing;
  return source.IsStructurallyValid() && imported.IsStructurallyValid() &&
         packing.IsStructurallyValid() && imported.packing.IsStructurallyValid() &&
         imported.packing.sampleDepth == packing.sampleDepth &&
         imported.packing.storageDepth == packing.storageDepth &&
         imported.packing.bitShift == packing.bitShift &&
         imported.packing.alignment == packing.alignment;
}

// This is execution-realization evidence for the canonical hardware NV12
// representation. Keep it separate from generic 8-bit hardware YUV: the
// source descriptor must describe Y in plane 0 and interleaved Cb/Cr in plane
// 1, and the imported resource must retain that exact two-plane topology.
// Actual libplacebo channel mapping and plane extents are checked later by
// LibplaceboSourceFrameDescription/SourceFrameBuilder.
[[nodiscard]] inline bool IsExactHardwareEightInEightNV12Representation(
    const VideoSourceColorState& source, const VideoColorImportedLayout& imported) noexcept
{
  const auto& layout = source.layout;
  const auto& structure = layout.pixelStructure;
  if (!source.IsStructurallyValid() || layout.kind != VideoSourceLayoutKind::HARDWARE_PLANES ||
      layout.pixelFormat != AV_PIX_FMT_NV12 ||
      structure.organization != VideoSourcePixelOrganization::YUV ||
      !structure.chromaSubsampling.applicable || structure.chromaSubsampling.widthShift != 1 ||
      structure.chromaSubsampling.heightShift != 1 ||
      structure.alpha.presence != VideoSourceAlphaPresence::ABSENT || layout.sampleDepth != 8 ||
      layout.storageDepth != 8 || layout.packing.sampleDepth != 8 ||
      layout.packing.storageDepth != 8 || layout.packing.bitShift != 0 ||
      layout.packing.alignment != VideoSamplePacking::LSB_ALIGNED ||
      !structure.IsStructurallyValid() || structure.planeCount != 2 ||
      structure.componentCount != 3 || structure.planes[0].componentCount != 1 ||
      structure.planes[0].widthShift != 0 || structure.planes[0].heightShift != 0 ||
      structure.planes[1].componentCount != 2 || structure.planes[1].widthShift != 1 ||
      structure.planes[1].heightShift != 1 || !HasExactImportedPacking(source, imported) ||
      imported.importedTextureCount != 2 || imported.libplaceboPlaneCount != 2 ||
      imported.planes[0].componentCount != 1 || imported.planes[0].widthShift != 0 ||
      imported.planes[0].heightShift != 0 || imported.planes[1].componentCount != 2 ||
      imported.planes[1].widthShift != 1 || imported.planes[1].heightShift != 1)
    return false;

  bool luma{};
  bool chromaBlue{};
  bool chromaRed{};
  for (uint8_t index = 0; index < structure.componentCount; ++index)
  {
    const auto& component = structure.components[index];
    if (component.sampleDepth != 8 || component.bitShift != 0)
      return false;
    switch (component.semantic)
    {
      case VideoSourceComponentSemantic::LUMA:
        if (component.planeIndex != 0 || component.byteOffset != 0 || component.byteStep != 1)
          return false;
        luma = true;
        break;
      case VideoSourceComponentSemantic::CHROMA_BLUE:
        if (component.planeIndex != 1 || component.byteOffset != 0 || component.byteStep != 2)
          return false;
        chromaBlue = true;
        break;
      case VideoSourceComponentSemantic::CHROMA_RED:
        if (component.planeIndex != 1 || component.byteOffset != 1 || component.byteStep != 2)
          return false;
        chromaRed = true;
        break;
      default:
        return false;
    }
  }
  return luma && chromaBlue && chromaRed;
}

// Source-only evidence for the canonical hardware P010 representation. Transport
// admission can precede import; execution still requires the exact imported layout.
[[nodiscard]] inline bool IsExactHardwareTenInSixteenP010Source(
    const VideoSourceColorState& source) noexcept
{
  const auto& layout = source.layout;
  const auto& structure = layout.pixelStructure;
  if (!source.IsStructurallyValid() || layout.kind != VideoSourceLayoutKind::HARDWARE_PLANES ||
      structure.organization != VideoSourcePixelOrganization::YUV ||
      structure.alpha.presence != VideoSourceAlphaPresence::ABSENT || layout.sampleDepth != 10 ||
      layout.storageDepth != 16 || layout.packing.sampleDepth != 10 ||
      layout.packing.storageDepth != 16 || layout.packing.bitShift != 6 ||
      layout.packing.alignment != VideoSamplePacking::MSB_ALIGNED ||
      !structure.IsStructurallyValid() || structure.planeCount != 2 ||
      structure.componentCount != 3 || structure.planes[0].componentCount != 1 ||
      structure.planes[0].widthShift != 0 || structure.planes[0].heightShift != 0 ||
      structure.planes[1].componentCount != 2 || structure.planes[1].widthShift != 1 ||
      structure.planes[1].heightShift != 1)
    return false;

  bool luma{};
  bool chromaBlue{};
  bool chromaRed{};
  for (uint8_t index = 0; index < structure.componentCount; ++index)
  {
    const auto& component = structure.components[index];
    if (component.sampleDepth != 10 || component.bitShift != 6)
      return false;
    luma |= component.semantic == VideoSourceComponentSemantic::LUMA && component.planeIndex == 0;
    chromaBlue |= component.semantic == VideoSourceComponentSemantic::CHROMA_BLUE &&
                  component.planeIndex == 1;
    chromaRed |=
        component.semantic == VideoSourceComponentSemantic::CHROMA_RED && component.planeIndex == 1;
  }
  return luma && chromaBlue && chromaRed;
}

// Require the original import evidence in addition to the canonical source facts.
[[nodiscard]] inline bool IsExactHardwareTenInSixteenP010Representation(
    const VideoSourceColorState& source, const VideoColorImportedLayout& imported) noexcept
{
  return IsExactHardwareTenInSixteenP010Source(source) &&
         HasExactImportedPacking(source, imported) && imported.importedTextureCount == 2 &&
         imported.libplaceboPlaneCount == 2 && imported.planes[0].componentCount == 1 &&
         imported.planes[0].widthShift == 0 && imported.planes[0].heightShift == 0 &&
         imported.planes[1].componentCount == 2 && imported.planes[1].widthShift == 1 &&
         imported.planes[1].heightShift == 1;
}

[[nodiscard]] inline bool IsExactHardwareTenInSixteenP010Import(
    const VideoSourceColorState& source, const VideoColorImportedLayout& imported) noexcept
{
  return source.classification == VideoSourceClassification::HDR10 &&
         IsExactHardwareTenInSixteenP010Representation(source, imported);
}

struct VideoColorRenderRequest
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  VideoSourceColorState source;
  VideoProcessingColorState processing;
  VideoOutputColorState desiredOutput;
  PolicyDisposition disposition{PolicyDisposition::INVALID_INPUT};
  ColorExecutionDisposition execution{ColorExecutionDisposition::REJECT};
  SafeFallbackExecution safeFallbackExecution{SafeFallbackExecution::NONE};
  PolicyReason reason{PolicyReason::INVALID_SOURCE};
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  SourceScanMode scanMode{SourceScanMode::PROGRESSIVE};
  VideoVisibleCrop visibleCrop;
  VideoColorImportedLayout importedLayout;
  std::optional<float> displayPeakLuminanceNits;
  std::optional<OutputEnvironmentSnapshot> outputEnvironment;
  std::optional<VideoOutputProcessingIntent> outputProcessingIntent;
  VideoFieldProcessingRequirement fieldRequirement;

  [[nodiscard]] bool IsGenerationQualified() const
  {
    return identity.IsValid() && handle.index >= 0 && handle.HasGeneration() &&
           rendererGeneration != 0 && rendererExecutionGeneration != 0 &&
           displayGeneration != 0 && settingsGeneration != 0 &&
           fieldRequirement.IsStructurallyValidFor(identity, scanMode);
  }
};

enum class VideoColorRenderStatus
{
  SUCCESS,
  SAFE_FALLBACK_USED,
  UNSUPPORTED_MANDATORY_PROCESSING,
  STALE_PRESENTATION,
  SOURCE_IMPORT_FAILURE,
  METADATA_MAPPING_FAILURE,
  RENDER_FAILURE,
  TARGET_RESOURCE_FAILURE,
  INVALID_REQUEST,
};

struct VideoColorRenderResult
{
  // HDRDV-06A defines transport vocabulary only. Live rendering must not
  // fabricate SUCCESS before HDRDV-06B executes the request.
  VideoColorRenderStatus status{VideoColorRenderStatus::STALE_PRESENTATION};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
};

} // namespace KODI::VIDEO
