/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoColorState.h"

extern "C"
{
#include <libavutil/pixdesc.h>
}

#include <limits>

#include <algorithm>
#include <cmath>
#include <tuple>

#include <fmt/format.h>

namespace KODI::VIDEO
{
namespace
{
bool IsDolbyVisionClassification(VideoSourceClassification classification)
{
  switch (classification)
  {
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return true;
    default:
      return false;
  }
}

bool MatchesDolbyVisionDescription(VideoSourceClassification classification,
                                   const DolbyVisionSourceDescription& description)
{
  switch (classification)
  {
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
      return description.profile == 5 && description.baseLayerPresent;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
      return description.profile == 7 && description.baseLayerPresent;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
      return description.profile == 8 && description.compatibilityId == 1 &&
             description.baseLayerPresent;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
      return description.profile == 8 && description.compatibilityId == 4 &&
             description.baseLayerPresent;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
      return description.profile == 10 && description.baseLayerPresent;
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return true;
    default:
      return false;
  }
}

bool IsPqTransfer(AVColorTransferCharacteristic transfer)
{
  return transfer == AVCOL_TRC_SMPTE2084;
}

bool IsHlgTransfer(AVColorTransferCharacteristic transfer)
{
  return transfer == AVCOL_TRC_ARIB_STD_B67;
}

bool HasSameRational(const VideoColorRational& left, const VideoColorRational& right)
{
  return left.numerator == right.numerator && left.denominator == right.denominator;
}

bool IsLessThanOrEqual(const VideoColorRational& left, const VideoColorRational& right)
{
  return static_cast<int64_t>(left.numerator) * right.denominator <=
         static_cast<int64_t>(right.numerator) * left.denominator;
}

bool HasSameChromaticity(const VideoChromaticity& left, const VideoChromaticity& right)
{
  return HasSameRational(left.x, right.x) && HasSameRational(left.y, right.y);
}

bool HasSameMasteringPrimaries(const VideoMasteringDisplayPrimaries& left,
                               const VideoMasteringDisplayPrimaries& right)
{
  return HasSameChromaticity(left.red, right.red) && HasSameChromaticity(left.green, right.green) &&
         HasSameChromaticity(left.blue, right.blue) &&
         HasSameChromaticity(left.whitePoint, right.whitePoint);
}

bool HasSameMasteringLuminance(const VideoMasteringDisplayLuminance& left,
                               const VideoMasteringDisplayLuminance& right)
{
  return HasSameRational(left.minimum, right.minimum) &&
         HasSameRational(left.maximum, right.maximum);
}

bool HasSameMasteringMetadata(const VideoMasteringDisplayMetadata& left,
                              const VideoMasteringDisplayMetadata& right)
{
  if (left.primaries.has_value() != right.primaries.has_value() ||
      left.luminance.has_value() != right.luminance.has_value())
    return false;

  if (left.primaries && !HasSameMasteringPrimaries(*left.primaries, *right.primaries))
    return false;

  return !left.luminance || HasSameMasteringLuminance(*left.luminance, *right.luminance);
}

bool HasSameOwnedDynamicMetadata(const OwnedDynamicMetadata& left,
                                 const OwnedDynamicMetadata& right)
{
  return left.status == right.status && left.sideDataPresent == right.sideDataPresent &&
         left.role == right.role && left.payload == right.payload;
}

bool HasSameDolbyVisionDescription(const std::optional<DolbyVisionSourceDescription>& left,
                                   const std::optional<DolbyVisionSourceDescription>& right)
{
  if (left.has_value() != right.has_value())
    return false;
  if (!left)
    return true;

  return std::tie(left->profile, left->level, left->compatibilityId, left->baseLayerPresent,
                  left->enhancementLayerPresent, left->residualRequirement,
                  left->baseLayerCompatibility, left->versionMajor, left->versionMinor) ==
         std::tie(right->profile, right->level, right->compatibilityId, right->baseLayerPresent,
                  right->enhancementLayerPresent, right->residualRequirement,
                  right->baseLayerCompatibility, right->versionMajor, right->versionMinor);
}
} // unnamed namespace

bool VideoSourceColorEncoding::IsStructurallyValid(VideoSourceClassification classification) const
{
  switch (classification)
  {
    case VideoSourceClassification::UNKNOWN:
    case VideoSourceClassification::CONTRADICTORY:
      return true;
    case VideoSourceClassification::SDR:
      return !IsPqTransfer(transfer) && !IsHlgTransfer(transfer);
    case VideoSourceClassification::HDR10:
    case VideoSourceClassification::HDR10_PLUS:
      return IsPqTransfer(transfer);
    case VideoSourceClassification::HLG:
      return IsHlgTransfer(transfer);
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
      // Known HDR10-compatible Dolby Vision base layers use PQ.
      return transfer == AVCOL_TRC_UNSPECIFIED || IsPqTransfer(transfer);
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
      // Profile 10 may carry either a PQ/HDR10-compatible or HLG-compatible
      // base; the exact compatibility ID remains authoritative for policy.
      return transfer == AVCOL_TRC_UNSPECIFIED || IsPqTransfer(transfer) ||
             IsHlgTransfer(transfer);
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
      // Profile 8.4 carries an HLG-compatible base layer.
      return transfer == AVCOL_TRC_UNSPECIFIED || IsHlgTransfer(transfer);
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      // Preserve contradictory encoding facts for explicit later fallback;
      // unsupported does not authorize a processing interpretation.
      return true;
  }

  return false;
}

bool VideoSourceLayout::IsStructurallyValid() const
{
  if (decodedWidth == 0 || decodedHeight == 0 || codedWidth < decodedWidth ||
      codedHeight < decodedHeight || static_cast<uint64_t>(cropLeft) + cropRight >= decodedWidth ||
      static_cast<uint64_t>(cropTop) + cropBottom >= decodedHeight ||
      visibleWidth != decodedWidth - cropLeft - cropRight ||
      visibleHeight != decodedHeight - cropTop - cropBottom)
    return false;

  switch (kind)
  {
    case VideoSourceLayoutKind::UNKNOWN:
    case VideoSourceLayoutKind::PLATFORM_OPAQUE:
      return pixelFormat == AV_PIX_FMT_NONE && planeCount == 0 && sampleDepth == 0 &&
             storageDepth == 0 && !pixelStructure.IsSpecified();
    case VideoSourceLayoutKind::SOFTWARE_PLANES:
    case VideoSourceLayoutKind::HARDWARE_PLANES:
      return pixelFormat != AV_PIX_FMT_NONE && planeCount > 0 && sampleDepth > 0 &&
             storageDepth >= sampleDepth &&
             (packing.sampleDepth == 0 ||
              (packing.IsStructurallyValid() && packing.sampleDepth == sampleDepth &&
               packing.storageDepth == storageDepth)) &&
             (!pixelStructure.IsSpecified() ||
              (pixelStructure.IsStructurallyValid() &&
               pixelStructure.planeCount == planeCount &&
               pixelStructure.sampleDepth == sampleDepth));
  }
  return false;
}

bool VideoStoragePacking::IsStructurallyValid() const
{
  if (sampleDepth == 0 || storageDepth < sampleDepth || bitShift > storageDepth - sampleDepth)
    return false;
  if (alignment == VideoSamplePacking::UNKNOWN)
    return false;
  return alignment == VideoSamplePacking::MSB_ALIGNED ? bitShift == storageDepth - sampleDepth
                                                      : bitShift == 0;
}


bool VideoSourcePixelStructure::IsStructurallyValid() const
{
  if (!IsSpecified() || planeCount == 0 || planeCount > planes.size() ||
      componentCount == 0 || componentCount > components.size() || sampleDepth == 0)
  {
    return false;
  }

  switch (organization)
  {
    case VideoSourcePixelOrganization::UNKNOWN:
      return false;

    case VideoSourcePixelOrganization::YUV:
      if (!chromaSubsampling.applicable)
        return false;
      break;

    case VideoSourcePixelOrganization::RGB:
    case VideoSourcePixelOrganization::GRAY:
      if (chromaSubsampling.applicable || chromaSubsampling.widthShift != 0 ||
          chromaSubsampling.heightShift != 0)
      {
        return false;
      }
      break;
  }

  std::array<uint8_t, 4> componentsPerPlane{};
  std::array<bool, 4> planeOnlyChroma{};
  planeOnlyChroma.fill(true);

  uint8_t maximumDepth = 0;
  bool hasLuma = false;
  bool hasCb = false;
  bool hasCr = false;
  bool hasRed = false;
  bool hasGreen = false;
  bool hasBlue = false;
  bool hasAlpha = false;

  for (std::size_t index = 0; index < componentCount; ++index)
  {
    const auto& component = components[index];

    if (component.semantic == VideoSourceComponentSemantic::UNKNOWN ||
        component.planeIndex >= planeCount || component.sampleDepth == 0 ||
        component.byteStep == 0 || component.byteOffset >= component.byteStep)
    {
      return false;
    }

    const uint64_t availableBits =
        static_cast<uint64_t>(component.byteStep - component.byteOffset) * 8U;

    if (static_cast<uint64_t>(component.bitShift) + component.sampleDepth > availableBits)
      return false;

    ++componentsPerPlane[component.planeIndex];
    maximumDepth = std::max(maximumDepth, component.sampleDepth);

    switch (component.semantic)
    {
      case VideoSourceComponentSemantic::LUMA:
        hasLuma = true;
        planeOnlyChroma[component.planeIndex] = false;
        break;

      case VideoSourceComponentSemantic::CHROMA_BLUE:
        hasCb = true;
        break;

      case VideoSourceComponentSemantic::CHROMA_RED:
        hasCr = true;
        break;

      case VideoSourceComponentSemantic::RED:
        hasRed = true;
        planeOnlyChroma[component.planeIndex] = false;
        break;

      case VideoSourceComponentSemantic::GREEN:
        hasGreen = true;
        planeOnlyChroma[component.planeIndex] = false;
        break;

      case VideoSourceComponentSemantic::BLUE:
        hasBlue = true;
        planeOnlyChroma[component.planeIndex] = false;
        break;

      case VideoSourceComponentSemantic::ALPHA:
        hasAlpha = true;
        planeOnlyChroma[component.planeIndex] = false;
        break;

      case VideoSourceComponentSemantic::UNKNOWN:
        return false;
    }
  }

  if (maximumDepth != sampleDepth)
    return false;

  switch (alpha.presence)
  {
    case VideoSourceAlphaPresence::ABSENT:
      if (hasAlpha || alpha.association != VideoSourceAlphaAssociation::NOT_APPLICABLE)
        return false;
      break;

    case VideoSourceAlphaPresence::PRESENT:
      if (!hasAlpha || alpha.association == VideoSourceAlphaAssociation::NOT_APPLICABLE)
        return false;
      break;

    case VideoSourceAlphaPresence::UNKNOWN:
      if (alpha.association != VideoSourceAlphaAssociation::UNKNOWN)
        return false;
      break;
  }

  for (std::size_t plane = 0; plane < planeCount; ++plane)
  {
    if (componentsPerPlane[plane] == 0 ||
        planes[plane].componentCount != componentsPerPlane[plane])
    {
      return false;
    }

    if (organization == VideoSourcePixelOrganization::YUV && planeOnlyChroma[plane])
    {
      if (planes[plane].widthShift != chromaSubsampling.widthShift ||
          planes[plane].heightShift != chromaSubsampling.heightShift)
      {
        return false;
      }
    }
    else if (planes[plane].widthShift != 0 || planes[plane].heightShift != 0)
    {
      return false;
    }
  }

  switch (organization)
  {
    case VideoSourcePixelOrganization::YUV:
      return hasLuma && hasCb && hasCr;

    case VideoSourcePixelOrganization::RGB:
      return hasRed && hasGreen && hasBlue;

    case VideoSourcePixelOrganization::GRAY:
      return hasLuma && !hasCb && !hasCr && !hasRed && !hasGreen && !hasBlue;

    case VideoSourcePixelOrganization::UNKNOWN:
      return false;
  }

  return false;
}

std::optional<VideoSourcePixelStructure> DescribeVideoSourcePixelStructure(
    AVPixelFormat format)
{
  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(format);

  if (descriptor == nullptr || descriptor->nb_components <= 0 ||
      descriptor->nb_components > 4 ||
      (descriptor->flags &
       (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BITSTREAM)))
  {
    return std::nullopt;
  }

  const bool rgb = descriptor->flags & AV_PIX_FMT_FLAG_RGB;
  const bool alpha = descriptor->flags & AV_PIX_FMT_FLAG_ALPHA;

  VideoSourcePixelStructure structure;
  structure.alpha = {alpha ? VideoSourceAlphaPresence::PRESENT
                            : VideoSourceAlphaPresence::ABSENT,
                     alpha ? VideoSourceAlphaAssociation::UNKNOWN
                           : VideoSourceAlphaAssociation::NOT_APPLICABLE};

  if (rgb)
  {
    if (descriptor->nb_components < 3)
      return std::nullopt;

    structure.organization = VideoSourcePixelOrganization::RGB;
  }
  else if (descriptor->nb_components == 1 ||
           (descriptor->nb_components == 2 && alpha))
  {
    structure.organization = VideoSourcePixelOrganization::GRAY;
  }
  else if (descriptor->nb_components >= 3)
  {
    structure.organization = VideoSourcePixelOrganization::YUV;
  }
  else
  {
    return std::nullopt;
  }

  if (structure.organization == VideoSourcePixelOrganization::YUV)
  {
    structure.chromaSubsampling.applicable = true;
    structure.chromaSubsampling.widthShift =
        static_cast<uint8_t>(descriptor->log2_chroma_w);
    structure.chromaSubsampling.heightShift =
        static_cast<uint8_t>(descriptor->log2_chroma_h);
  }

  std::array<bool, 4> planeUsed{};
  std::array<bool, 4> planeOnlyChroma{};
  planeOnlyChroma.fill(true);

  int highestPlane = -1;
  int maximumDepth = 0;

  const auto semanticFor =
      [&structure, alpha](int component) -> VideoSourceComponentSemantic
  {
    switch (structure.organization)
    {
      case VideoSourcePixelOrganization::YUV:
        switch (component)
        {
          case 0:
            return VideoSourceComponentSemantic::LUMA;
          case 1:
            return VideoSourceComponentSemantic::CHROMA_BLUE;
          case 2:
            return VideoSourceComponentSemantic::CHROMA_RED;
          case 3:
            return alpha ? VideoSourceComponentSemantic::ALPHA
                         : VideoSourceComponentSemantic::UNKNOWN;
          default:
            return VideoSourceComponentSemantic::UNKNOWN;
        }

      case VideoSourcePixelOrganization::RGB:
        switch (component)
        {
          case 0:
            return VideoSourceComponentSemantic::RED;
          case 1:
            return VideoSourceComponentSemantic::GREEN;
          case 2:
            return VideoSourceComponentSemantic::BLUE;
          case 3:
            return alpha ? VideoSourceComponentSemantic::ALPHA
                         : VideoSourceComponentSemantic::UNKNOWN;
          default:
            return VideoSourceComponentSemantic::UNKNOWN;
        }

      case VideoSourcePixelOrganization::GRAY:
        switch (component)
        {
          case 0:
            return VideoSourceComponentSemantic::LUMA;
          case 1:
            return alpha ? VideoSourceComponentSemantic::ALPHA
                         : VideoSourceComponentSemantic::UNKNOWN;
          default:
            return VideoSourceComponentSemantic::UNKNOWN;
        }

      case VideoSourcePixelOrganization::UNKNOWN:
        return VideoSourceComponentSemantic::UNKNOWN;
    }

    return VideoSourceComponentSemantic::UNKNOWN;
  };

  for (int index = 0; index < descriptor->nb_components; ++index)
  {
    const AVComponentDescriptor& component = descriptor->comp[index];

    if (component.plane < 0 || component.plane >= 4 ||
        component.depth <= 0 ||
        component.depth > std::numeric_limits<uint8_t>::max() ||
        component.shift < 0 ||
        component.shift > std::numeric_limits<uint8_t>::max() ||
        component.offset < 0 ||
        component.step <= 0 ||
        static_cast<uint64_t>(component.offset) >
            std::numeric_limits<uint32_t>::max() ||
        static_cast<uint64_t>(component.step) >
            std::numeric_limits<uint32_t>::max())
    {
      return std::nullopt;
    }

    const VideoSourceComponentSemantic semantic = semanticFor(index);
    if (semantic == VideoSourceComponentSemantic::UNKNOWN)
      return std::nullopt;

    if (component.offset >= component.step)
      return std::nullopt;

    const uint64_t availableBits =
        static_cast<uint64_t>(component.step - component.offset) * 8U;

    if (static_cast<uint64_t>(component.shift) + component.depth > availableBits)
      return std::nullopt;

    auto& target = structure.components[index];

    target.semantic = semantic;
    target.planeIndex = static_cast<uint8_t>(component.plane);
    target.sampleDepth = static_cast<uint8_t>(component.depth);
    target.bitShift = static_cast<uint8_t>(component.shift);
    target.byteOffset = static_cast<uint32_t>(component.offset);
    target.byteStep = static_cast<uint32_t>(component.step);

    auto& plane = structure.planes[component.plane];
    ++plane.componentCount;

    planeUsed[component.plane] = true;
    highestPlane = std::max(highestPlane, component.plane);
    maximumDepth = std::max(maximumDepth, component.depth);

    if (semantic != VideoSourceComponentSemantic::CHROMA_BLUE &&
        semantic != VideoSourceComponentSemantic::CHROMA_RED)
    {
      planeOnlyChroma[component.plane] = false;
    }
  }

  if (highestPlane < 0 || highestPlane >= 4 ||
      maximumDepth <= 0 ||
      maximumDepth > std::numeric_limits<uint8_t>::max())
  {
    return std::nullopt;
  }

  structure.planeCount = static_cast<uint8_t>(highestPlane + 1);
  structure.componentCount = static_cast<uint8_t>(descriptor->nb_components);
  structure.sampleDepth = static_cast<uint8_t>(maximumDepth);

  for (int plane = 0; plane < structure.planeCount; ++plane)
  {
    if (!planeUsed[plane])
      return std::nullopt;

    if (structure.organization == VideoSourcePixelOrganization::YUV &&
        planeOnlyChroma[plane])
    {
      structure.planes[plane].widthShift =
          structure.chromaSubsampling.widthShift;
      structure.planes[plane].heightShift =
          structure.chromaSubsampling.heightShift;
    }
  }

  return structure.IsStructurallyValid()
             ? std::optional<VideoSourcePixelStructure>{structure}
             : std::nullopt;
}


bool VideoMasteringDisplayPrimaries::IsStructurallyValid() const
{
  const auto valid = [](const VideoChromaticity& value)
  { return value.x.IsNonNegative() && value.y.IsNonNegative(); };
  return valid(red) && valid(green) && valid(blue) && valid(whitePoint);
}

bool VideoMasteringDisplayLuminance::IsStructurallyValid() const
{
  return minimum.IsNonNegative() && maximum.IsNonNegative() && IsLessThanOrEqual(minimum, maximum);
}

bool VideoMasteringDisplayMetadata::IsStructurallyValid() const
{
  if (!primaries && !luminance)
    return false;

  return (!primaries || primaries->IsStructurallyValid()) &&
         (!luminance || luminance->IsStructurallyValid());
}

bool VideoContentLightMetadata::IsStructurallyValid() const
{
  return maxCll == 0 || maxFall == 0 || maxFall <= maxCll;
}

bool VideoStaticHdrMetadata::IsStructurallyValid() const
{
  return (!masteringDisplay || masteringDisplay->IsStructurallyValid()) &&
         (!contentLight || contentLight->IsStructurallyValid());
}

bool OwnedDynamicMetadata::IsStructurallyValid() const
{
  switch (status)
  {
    case DynamicMetadataStatus::ABSENT:
      return role == DynamicMetadataRole::PRIMARY && !sideDataPresent && payload.empty();
    case DynamicMetadataStatus::VALID:
      return sideDataPresent && !payload.empty();
    case DynamicMetadataStatus::UNVALIDATED:
      return sideDataPresent && !payload.empty();
    case DynamicMetadataStatus::MALFORMED:
      return sideDataPresent;
    case DynamicMetadataStatus::UNSUPPORTED:
      return sideDataPresent || payload.empty();
  }

  return false;
}

bool OwnedDynamicMetadata::HasUsableDynamicMetadata() const
{
  return IsStructurallyValid() && status == DynamicMetadataStatus::VALID &&
         role == DynamicMetadataRole::PRIMARY;
}

bool VideoDynamicHdrMetadata::IsStructurallyValid() const
{
  return hdr10Plus.IsStructurallyValid() && dolbyVisionRpu.IsStructurallyValid();
}

bool DolbyVisionReshapeState::IsStructurallyValid() const
{
  if (status == DolbyVisionReshapeStatus::ABSENT)
    return baseLayerBitDepth == 0 && enhancementLayerBitDepth == 0 && outputBitDepth == 0 &&
           components[0].pivots.empty() && components[1].pivots.empty() &&
           components[2].pivots.empty();
  if (status == DolbyVisionReshapeStatus::INVALID)
    return true;
  if (baseLayerBitDepth < 8 || baseLayerBitDepth > 16 || enhancementLayerBitDepth < 8 ||
      enhancementLayerBitDepth > 16 || outputBitDepth < 8 || outputBitDepth > 16 ||
      coefficientLog2Denominator > 63)
    return false;
  if (hasNlq &&
      (horizontalPartitions == 0 || verticalPartitions == 0 || nlqPivots[0] >= nlqPivots[1]))
    return false;
  const auto finite = [](double value) { return std::isfinite(value); };
  if (!std::all_of(nonlinearOffsets.begin(), nonlinearOffsets.end(), finite) ||
      !std::all_of(nonlinearMatrix.begin(), nonlinearMatrix.end(), finite) ||
      !std::all_of(linearMatrix.begin(), linearMatrix.end(), finite))
    return false;
  for (const auto& component : components)
  {
    if (component.pivots.size() < 2 || component.pivots.size() > 9 ||
        component.pieces.size() + 1 != component.pivots.size() ||
        !std::is_sorted(component.pivots.begin(), component.pivots.end(), std::less<>()) ||
        component.pivots.front() < 0.0 || component.pivots.back() > 1.0)
      return false;
    for (size_t index = 1; index < component.pivots.size(); ++index)
      if (component.pivots[index - 1] >= component.pivots[index])
        return false;
    for (const auto& piece : component.pieces)
    {
      if (piece.method == DolbyVisionMappingMethod::POLYNOMIAL)
      {
        if (piece.polynomial.order < 1 || piece.polynomial.order > 2 ||
            !std::all_of(piece.polynomial.coefficients.begin(), piece.polynomial.coefficients.end(),
                         finite))
          return false;
      }
      else
      {
        if (piece.mmr.order < 1 || piece.mmr.order > 3 || !finite(piece.mmr.constant))
          return false;
        for (const auto& order : piece.mmr.coefficients)
          if (!std::all_of(order.begin(), order.end(), finite))
            return false;
      }
    }
  }
  return true;
}

bool DolbyVisionReshapeState::IsComplete() const
{
  return status == DolbyVisionReshapeStatus::COMPLETE && IsStructurallyValid();
}

bool RequiresDolbyVisionResidualReconstruction(const DolbyVisionReshapeState& state) noexcept
{
  if (!state.IsComplete() || !state.hasNlq || state.residualDisabled ||
      state.coefficientLog2Denominator > 63)
    return false;

  const uint64_t neutralInputMaximum = UINT64_C(1) << state.coefficientLog2Denominator;
  return std::any_of(state.nlq.begin(), state.nlq.end(), [neutralInputMaximum](const auto& component) {
    return component.offset != 0 || component.inputMaximum != neutralInputMaximum ||
           component.linearDeadzoneSlope != 0 || component.linearDeadzoneThreshold != 0;
  });
}

bool DolbyVisionLuminanceState::IsStructurallyValid() const
{
  if (!present)
    return sourceMinimumPq == 0 && sourceMaximumPq == 0 && !maximumPqY && !averagePqY;

  if (sourceMinimumPq > 4095 || sourceMaximumPq > 4095 || sourceMinimumPq > sourceMaximumPq)
    return false;

  const auto isValidPq = [](const std::optional<float>& value)
  { return !value || (std::isfinite(*value) && *value >= 0.0F && *value <= 1.0F); };
  return isValidPq(maximumPqY) && isValidPq(averagePqY);
}

bool DolbyVisionSignalMetadata::IsStructurallyValid() const
{
  if (status == DolbyVisionSignalStatus::INVALID)
    return true;
  if (status == DolbyVisionSignalStatus::ABSENT)
    return dmMetadataId == 0 && sceneRefreshFlag == 0 && signalEotf == 0 &&
           signalEotfParam0 == 0 && signalEotfParam1 == 0 && signalEotfParam2 == 0 &&
           signalBitDepth == 0 && signalColorSpace == 0 && signalChromaFormat == 0 &&
           signalFullRangeFlag == 0 && sourceDiagonal == 0;
  return signalFullRangeFlag <= 3 && signalBitDepth <= 16 && signalColorSpace <= 31 &&
         signalChromaFormat <= 3;
}

bool DolbyVisionSourceDescription::IsStructurallyValid() const
{
  if (baseLayerCompatibility == DolbyVisionBaseLayerCompatibility::UNPROVEN)
    return true;
  if (!baseLayerPresent)
    return false;

  // Profile 7 may contain an independently valid HDR10 base while its
  // enhancement layer still requires residual processing for complete
  // Dolby Vision reconstruction.
  if (profile == 7 &&
      baseLayerCompatibility == DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE)
    return true;

  return !enhancementLayerPresent &&
         residualRequirement == DolbyVisionResidualRequirement::NONE;
}

void VideoSourceColorState::Reset()
{
  *this = {};
}

bool VideoSourceColorState::IsStructurallyValid() const
{
  if (!layout.IsStructurallyValid() || !encoding.IsStructurallyValid(classification) ||
      !staticMetadata.IsStructurallyValid() || !dynamicMetadata.IsStructurallyValid() ||
      !dolbyVisionLuminance.IsStructurallyValid() ||
      !dolbyVisionSignal.IsStructurallyValid() || !dolbyVisionReshape.IsStructurallyValid())
    return false;

  const bool isDolbyVision = IsDolbyVisionClassification(classification);
  if (isDolbyVision != dolbyVision.has_value())
    return false;

  if (dolbyVision && (!dolbyVision->IsStructurallyValid() ||
                      !MatchesDolbyVisionDescription(classification, *dolbyVision)))
    return false;

  // A complete reshape is an owned, validated representation copied from
  // AV_FRAME_DATA_DOVI_METADATA. Raw RPU bytes are an alternative metadata
  // representation and are not required for transport once the parsed mapping
  // and its luminance contract have been captured.
  if (dolbyVisionReshape.IsComplete() &&
      (!dolbyVisionLuminance.present ||
       RequiresDolbyVisionResidualReconstruction(dolbyVisionReshape) !=
           (dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED)))
    return false;

  if (dolbyVision &&
      dolbyVision->baseLayerCompatibility == DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE &&
      ((dolbyVision->profile != 7 && dolbyVision->enhancementLayerPresent) ||
       encoding.primaries != AVCOL_PRI_BT2020 ||
       encoding.transfer != AVCOL_TRC_SMPTE2084 ||
       encoding.matrix != AVCOL_SPC_BT2020_NCL))
    return false;

  if (dolbyVision &&
      dolbyVision->baseLayerCompatibility == DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE &&
      (dolbyVision->enhancementLayerPresent || encoding.primaries != AVCOL_PRI_BT2020 ||
       encoding.transfer != AVCOL_TRC_ARIB_STD_B67 || encoding.matrix != AVCOL_SPC_BT2020_NCL))
    return false;

  if (!isDolbyVision && dynamicMetadata.dolbyVisionRpu.status != DynamicMetadataStatus::ABSENT)
    return false;
  if (!isDolbyVision && dolbyVisionLuminance.present)
    return false;
  if (!isDolbyVision && dolbyVisionSignal.status != DolbyVisionSignalStatus::ABSENT)
    return false;
  if (!isDolbyVision && dolbyVisionReshape.status != DolbyVisionReshapeStatus::ABSENT)
    return false;

  if (classification == VideoSourceClassification::HDR10_PLUS)
    return dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata();

  // Valid HDR10+ metadata would make this a frame-level HDR10+ source.
  // Malformed/unsupported metadata may remain attached solely for diagnostic
  // transport and explicit fallback in later policy.
  return dynamicMetadata.hdr10Plus.status != DynamicMetadataStatus::VALID ||
         dynamicMetadata.hdr10Plus.role == DynamicMetadataRole::SECONDARY_DIAGNOSTIC;
}

bool VideoSourceColorState::HasUsableDynamicMetadata() const
{
  if (!IsStructurallyValid())
    return false;

  if (classification == VideoSourceClassification::HDR10_PLUS)
    return dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata();

  if (IsDolbyVisionClassification(classification))
    return dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata();

  return false;
}

bool IsLinearSdrRoutePrimaries(AVColorPrimaries primaries)
{
  return primaries == AVCOL_PRI_BT709 || primaries == AVCOL_PRI_SMPTE170M ||
         primaries == AVCOL_PRI_BT470BG;
}

bool IsLinearSdrRouteTransfer(AVColorTransferCharacteristic transfer)
{
  return transfer == AVCOL_TRC_BT709 || transfer == AVCOL_TRC_SMPTE170M;
}

bool IsLinearSdrRouteYuvMatrix(AVColorSpace matrix)
{
  return matrix == AVCOL_SPC_BT709 || matrix == AVCOL_SPC_SMPTE170M ||
         matrix == AVCOL_SPC_BT470BG;
}

bool HasLinearSdrRouteColorimetry(const VideoSourceColorState& source)
{
  if (!IsLinearSdrRoutePrimaries(source.encoding.primaries) ||
      !IsLinearSdrRouteTransfer(source.encoding.transfer))
    return false;
  switch (source.layout.pixelStructure.organization)
  {
    case VideoSourcePixelOrganization::YUV:
      return IsLinearSdrRouteYuvMatrix(source.encoding.matrix);
    case VideoSourcePixelOrganization::RGB:
      return source.encoding.matrix == AVCOL_SPC_RGB;
    default:
      return false;
  }
}

bool QualifiedVideoSourceColorState::IsIdentityQualified() const
{
  return identity.IsValid() && identity.timelineGeneration != 0;
}

bool QualifiedVideoSourceColorState::IsQualifiedForTransport() const
{
  return source.IsStructurallyValid() && IsIdentityQualified();
}


static bool HasSamePixelStructure(const VideoSourcePixelStructure& left,
                                  const VideoSourcePixelStructure& right)
{
  if (std::tie(left.organization,
               left.chromaSubsampling.applicable,
               left.chromaSubsampling.widthShift,
               left.chromaSubsampling.heightShift,
               left.alpha.presence,
               left.alpha.association,
               left.planeCount,
               left.componentCount,
               left.sampleDepth) !=
      std::tie(right.organization,
               right.chromaSubsampling.applicable,
               right.chromaSubsampling.widthShift,
               right.chromaSubsampling.heightShift,
               right.alpha.presence,
               right.alpha.association,
               right.planeCount,
               right.componentCount,
               right.sampleDepth))
  {
    return false;
  }

  for (std::size_t index = 0; index < left.planes.size(); ++index)
  {
    if (std::tie(left.planes[index].componentCount,
                 left.planes[index].widthShift,
                 left.planes[index].heightShift) !=
        std::tie(right.planes[index].componentCount,
                 right.planes[index].widthShift,
                 right.planes[index].heightShift))
    {
      return false;
    }
  }

  for (std::size_t index = 0; index < left.components.size(); ++index)
  {
    if (std::tie(left.components[index].semantic,
                 left.components[index].planeIndex,
                 left.components[index].sampleDepth,
                 left.components[index].bitShift,
                 left.components[index].byteOffset,
                 left.components[index].byteStep) !=
        std::tie(right.components[index].semantic,
                 right.components[index].planeIndex,
                 right.components[index].sampleDepth,
                 right.components[index].bitShift,
                 right.components[index].byteOffset,
                 right.components[index].byteStep))
    {
      return false;
    }
  }

  return true;
}

bool HasSameSourceLayout(const VideoSourceLayout& left, const VideoSourceLayout& right)
{
  if (!HasSamePixelStructure(left.pixelStructure, right.pixelStructure))
    return false;

  return std::tie(left.kind, left.decodedWidth, left.decodedHeight, left.cropLeft, left.cropTop,
                  left.cropRight, left.cropBottom, left.visibleWidth, left.visibleHeight,
                  left.codedWidth, left.codedHeight, left.pixelFormat, left.planeCount,
                  left.sampleDepth, left.storageDepth, left.packing.sampleDepth,
                  left.packing.storageDepth, left.packing.bitShift, left.packing.alignment) ==
         std::tie(right.kind, right.decodedWidth, right.decodedHeight, right.cropLeft,
                  right.cropTop, right.cropRight, right.cropBottom, right.visibleWidth,
                  right.visibleHeight, right.codedWidth, right.codedHeight, right.pixelFormat,
                  right.planeCount, right.sampleDepth, right.storageDepth,
                  right.packing.sampleDepth, right.packing.storageDepth, right.packing.bitShift,
                  right.packing.alignment);
}

bool HasSameSourceColorEncoding(const VideoSourceColorEncoding& left,
                                const VideoSourceColorEncoding& right)
{
  return std::tie(left.primaries, left.transfer, left.matrix, left.range, left.chromaLocation) ==
         std::tie(right.primaries, right.transfer, right.matrix, right.range, right.chromaLocation);
}

bool HasSameStaticHdrMetadata(const VideoStaticHdrMetadata& left,
                              const VideoStaticHdrMetadata& right)
{
  if (left.masteringDisplay.has_value() != right.masteringDisplay.has_value() ||
      left.contentLight.has_value() != right.contentLight.has_value())
    return false;

  if (left.masteringDisplay &&
      !HasSameMasteringMetadata(*left.masteringDisplay, *right.masteringDisplay))
    return false;

  return !left.contentLight ||
         std::tie(left.contentLight->maxCll, left.contentLight->maxFall) ==
             std::tie(right.contentLight->maxCll, right.contentLight->maxFall);
}

bool HasSameDynamicHdrMetadata(const VideoDynamicHdrMetadata& left,
                               const VideoDynamicHdrMetadata& right)
{
  return HasSameOwnedDynamicMetadata(left.hdr10Plus, right.hdr10Plus) &&
         HasSameOwnedDynamicMetadata(left.dolbyVisionRpu, right.dolbyVisionRpu);
}

bool HasSameDolbyVisionReshapeState(const DolbyVisionReshapeState& left,
                                    const DolbyVisionReshapeState& right)
{
  return left.status == right.status && left.baseLayerBitDepth == right.baseLayerBitDepth &&
         left.enhancementLayerBitDepth == right.enhancementLayerBitDepth &&
         left.outputBitDepth == right.outputBitDepth &&
         left.coefficientLog2Denominator == right.coefficientLog2Denominator &&
         left.mappingColorSpace == right.mappingColorSpace &&
         left.mappingChromaFormat == right.mappingChromaFormat &&
         left.horizontalPartitions == right.horizontalPartitions &&
         left.verticalPartitions == right.verticalPartitions &&
         left.residualDisabled == right.residualDisabled &&
         left.nonlinearOffsets == right.nonlinearOffsets &&
         left.nonlinearMatrix == right.nonlinearMatrix && left.linearMatrix == right.linearMatrix &&
         left.components == right.components && left.hasNlq == right.hasNlq &&
         left.nlqPivots == right.nlqPivots && left.nlq == right.nlq;
}

bool HasSameDolbyVisionLuminanceState(const DolbyVisionLuminanceState& left,
                                      const DolbyVisionLuminanceState& right)
{
  return std::tie(left.present, left.sourceMinimumPq, left.sourceMaximumPq, left.maximumPqY,
                  left.averagePqY) == std::tie(right.present, right.sourceMinimumPq,
                                               right.sourceMaximumPq, right.maximumPqY,
                                               right.averagePqY);
}

bool HasSameDolbyVisionSignalMetadata(const DolbyVisionSignalMetadata& left,
                                      const DolbyVisionSignalMetadata& right)
{
  return std::tie(left.status, left.dmMetadataId, left.sceneRefreshFlag, left.signalEotf,
                  left.signalEotfParam0, left.signalEotfParam1, left.signalEotfParam2,
                  left.signalBitDepth, left.signalColorSpace, left.signalChromaFormat,
                  left.signalFullRangeFlag, left.sourceDiagonal) ==
         std::tie(right.status, right.dmMetadataId, right.sceneRefreshFlag, right.signalEotf,
                  right.signalEotfParam0, right.signalEotfParam1, right.signalEotfParam2,
                  right.signalBitDepth, right.signalColorSpace, right.signalChromaFormat,
                  right.signalFullRangeFlag, right.sourceDiagonal);
}

bool HasSameSemanticSourceState(const VideoSourceColorState& left,
                                const VideoSourceColorState& right)
{
  return left.classification == right.classification &&
         HasSameSourceLayout(left.layout, right.layout) &&
         HasSameSourceColorEncoding(left.encoding, right.encoding) &&
         HasSameStaticHdrMetadata(left.staticMetadata, right.staticMetadata) &&
         HasSameDynamicHdrMetadata(left.dynamicMetadata, right.dynamicMetadata) &&
         HasSameDolbyVisionLuminanceState(left.dolbyVisionLuminance, right.dolbyVisionLuminance) &&
         HasSameDolbyVisionSignalMetadata(left.dolbyVisionSignal, right.dolbyVisionSignal) &&
         HasSameDolbyVisionReshapeState(left.dolbyVisionReshape, right.dolbyVisionReshape) &&
         HasSameDolbyVisionDescription(left.dolbyVision, right.dolbyVision);
}

bool HasSamePictureQualification(const QualifiedVideoSourceColorState& left,
                                 const QualifiedVideoSourceColorState& right)
{
  return std::tie(left.identity.epoch, left.identity.sequence, left.identity.timelineGeneration) ==
         std::tie(right.identity.epoch, right.identity.sequence, right.identity.timelineGeneration);
}

bool HasSameQualifiedSourceState(const QualifiedVideoSourceColorState& left,
                                 const QualifiedVideoSourceColorState& right)
{
  return HasSamePictureQualification(left, right) &&
         HasSameSemanticSourceState(left.source, right.source);
}

const char* ToString(VideoSourceClassification classification)
{
  switch (classification)
  {
    case VideoSourceClassification::UNKNOWN:
      return "UNKNOWN";
    case VideoSourceClassification::CONTRADICTORY:
      return "CONTRADICTORY";
    case VideoSourceClassification::SDR:
      return "SDR";
    case VideoSourceClassification::HDR10:
      return "HDR10";
    case VideoSourceClassification::HLG:
      return "HLG";
    case VideoSourceClassification::HDR10_PLUS:
      return "HDR10_PLUS";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
      return "DV_P5";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
      return "DV_P7";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
      return "DV_P8_1";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
      return "DV_P8_4";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
      return "DV_P10";
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return "DV_UNSUPPORTED";
  }

  return "UNKNOWN";
}

const char* ToString(VideoColorRange range)
{
  switch (range)
  {
    case VideoColorRange::UNKNOWN:
      return "UNKNOWN";
    case VideoColorRange::LIMITED:
      return "LIMITED";
    case VideoColorRange::FULL:
      return "FULL";
  }

  return "UNKNOWN";
}

const char* ToString(VideoColorFactOrigin origin)
{
  switch (origin)
  {
    case VideoColorFactOrigin::UNRESOLVED:
      return "UNRESOLVED";
    case VideoColorFactOrigin::FRAME:
      return "FRAME";
    case VideoColorFactOrigin::CODEC:
      return "CODEC";
    case VideoColorFactOrigin::STREAM:
      return "STREAM";
    case VideoColorFactOrigin::PRODUCER:
      return "PRODUCER";
    case VideoColorFactOrigin::INFERRED_HD_SDR:
      return "INFERRED_HD_SDR";
    case VideoColorFactOrigin::INFERRED_SD_525:
      return "INFERRED_SD_525";
    case VideoColorFactOrigin::INFERRED_SD_625:
      return "INFERRED_SD_625";
    case VideoColorFactOrigin::INFERRED_SD_525_CADENCE:
      return "INFERRED_SD_525_CADENCE";
    case VideoColorFactOrigin::INFERRED_SD_625_CADENCE:
      return "INFERRED_SD_625_CADENCE";
    case VideoColorFactOrigin::INFERRED_GENERIC_YUV:
      return "INFERRED_GENERIC_YUV";
    case VideoColorFactOrigin::DEFAULTED_YUV_RANGE:
      return "DEFAULTED_YUV_RANGE";
  }

  return "UNRESOLVED";
}

const char* ToString(DynamicMetadataStatus status)
{
  switch (status)
  {
    case DynamicMetadataStatus::ABSENT:
      return "ABSENT";
    case DynamicMetadataStatus::VALID:
      return "VALID";
    case DynamicMetadataStatus::UNVALIDATED:
      return "UNVALIDATED";
    case DynamicMetadataStatus::MALFORMED:
      return "MALFORMED";
    case DynamicMetadataStatus::UNSUPPORTED:
      return "UNSUPPORTED";
  }

  return "UNSUPPORTED";
}

const char* ToString(DynamicMetadataRole role)
{
  switch (role)
  {
    case DynamicMetadataRole::PRIMARY:
      return "PRIMARY";
    case DynamicMetadataRole::SECONDARY_DIAGNOSTIC:
      return "SECONDARY";
  }
  return "PRIMARY";
}

const char* ToString(VideoSourceLayoutKind kind)
{
  switch (kind)
  {
    case VideoSourceLayoutKind::UNKNOWN:
      return "UNKNOWN";
    case VideoSourceLayoutKind::SOFTWARE_PLANES:
      return "SOFTWARE_PLANES";
    case VideoSourceLayoutKind::HARDWARE_PLANES:
      return "HARDWARE_PLANES";
    case VideoSourceLayoutKind::PLATFORM_OPAQUE:
      return "PLATFORM_OPAQUE";
  }
  return "UNKNOWN";
}

const char* ToString(DolbyVisionResidualRequirement requirement)
{
  switch (requirement)
  {
    case DolbyVisionResidualRequirement::NONE:
      return "NONE";
    case DolbyVisionResidualRequirement::REQUIRED:
      return "REQUIRED";
  }

  return "NONE";
}

const char* ToString(DolbyVisionBaseLayerCompatibility compatibility)
{
  switch (compatibility)
  {
    case DolbyVisionBaseLayerCompatibility::UNPROVEN:
      return "UNPROVEN";
    case DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE:
      return "HDR10_COMPATIBLE";
    case DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE:
      return "HLG_COMPATIBLE";
  }

  return "UNPROVEN";
}

std::string ToString(const VideoSourceColorState& state)
{
  const char* pixelFormat = av_get_pix_fmt_name(state.layout.pixelFormat);
  return fmt::format(
      "source={} layout={} decoded={}x{} crop={}/{}/{}/{} visible={}x{} coded={}x{} "
      "pixfmt={} planes={} depth={}/{} prim={}({}) trc={}({}) "
      "matrix={}({}) range={}({}) chroma={}({}) mastering={} light={} hdr10plus={}:{}:{} "
      "hdr10plusRole={} doviRpu={}:{}:{} doviRpuRole={} dovi={} doviSignal={}:{}:{}:{}:{}:{}:{}:{}:{}:{}:{}:{} "
      "residual={} doviBase={}",
      ToString(state.classification), ToString(state.layout.kind), state.layout.decodedWidth,
      state.layout.decodedHeight, state.layout.cropLeft, state.layout.cropTop,
      state.layout.cropRight, state.layout.cropBottom, state.layout.visibleWidth,
      state.layout.visibleHeight, state.layout.codedWidth, state.layout.codedHeight,
      pixelFormat ? pixelFormat : "none", state.layout.planeCount, state.layout.sampleDepth,
      state.layout.storageDepth, static_cast<int>(state.encoding.primaries),
      ToString(state.encodingProvenance.primaries), static_cast<int>(state.encoding.transfer),
      ToString(state.encodingProvenance.transfer), static_cast<int>(state.encoding.matrix),
      ToString(state.encodingProvenance.matrix), ToString(state.encoding.range),
      ToString(state.encodingProvenance.range), static_cast<int>(state.encoding.chromaLocation),
      ToString(state.encodingProvenance.chromaLocation),
      state.staticMetadata.masteringDisplay.has_value(),
      state.staticMetadata.contentLight.has_value(),
      ToString(state.dynamicMetadata.hdr10Plus.status),
      state.dynamicMetadata.hdr10Plus.sideDataPresent,
      state.dynamicMetadata.hdr10Plus.payload.size(),
      ToString(state.dynamicMetadata.hdr10Plus.role),
      ToString(state.dynamicMetadata.dolbyVisionRpu.status),
      state.dynamicMetadata.dolbyVisionRpu.sideDataPresent,
      state.dynamicMetadata.dolbyVisionRpu.payload.size(),
      ToString(state.dynamicMetadata.dolbyVisionRpu.role), state.dolbyVision.has_value(),
      static_cast<int>(state.dolbyVisionSignal.status), state.dolbyVisionSignal.dmMetadataId,
      state.dolbyVisionSignal.sceneRefreshFlag, state.dolbyVisionSignal.signalEotf,
      state.dolbyVisionSignal.signalEotfParam0, state.dolbyVisionSignal.signalEotfParam1,
      state.dolbyVisionSignal.signalEotfParam2, state.dolbyVisionSignal.signalBitDepth,
      state.dolbyVisionSignal.signalColorSpace, state.dolbyVisionSignal.signalChromaFormat,
      state.dolbyVisionSignal.signalFullRangeFlag, state.dolbyVisionSignal.sourceDiagonal,
      state.dolbyVision ? ToString(state.dolbyVision->residualRequirement) : "N/A",
      state.dolbyVision ? ToString(state.dolbyVision->baseLayerCompatibility) : "N/A");
}

std::string ToString(const QualifiedVideoSourceColorState& state)
{
  return fmt::format("{} identity={}/{}/{} identityQualified={} transportQualified={}",
                     ToString(state.source), state.identity.epoch, state.identity.sequence,
                     state.identity.timelineGeneration, state.IsIdentityQualified(),
                     state.IsQualifiedForTransport());
}

} // namespace KODI::VIDEO
