/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace KODI::VIDEO
{

enum class VideoSourceClassification
{
  UNKNOWN,
  CONTRADICTORY,
  SDR,
  HDR10,
  HLG,
  HDR10_PLUS,
  DOLBY_VISION_PROFILE_5,
  DOLBY_VISION_PROFILE_7,
  DOLBY_VISION_PROFILE_8_1,
  DOLBY_VISION_PROFILE_8_4,
  DOLBY_VISION_PROFILE_10,
  DOLBY_VISION_UNSUPPORTED,
};

enum class VideoColorRange
{
  UNKNOWN,
  LIMITED,
  FULL,
};

enum class VideoColorFactOrigin
{
  UNRESOLVED,
  FRAME,
  CODEC,
  STREAM,
  PRODUCER,
  INFERRED_HD_SDR,
  INFERRED_SD_525,
  INFERRED_SD_625,
  INFERRED_SD_525_CADENCE,
  INFERRED_SD_625_CADENCE,
  INFERRED_GENERIC_YUV,
  DEFAULTED_YUV_RANGE,
};

enum class DynamicMetadataStatus
{
  ABSENT,
  VALID,
  UNVALIDATED,
  MALFORMED,
  UNSUPPORTED,
};

enum class DynamicMetadataRole
{
  PRIMARY,
  SECONDARY_DIAGNOSTIC,
};

enum class VideoSourceLayoutKind
{
  UNKNOWN,
  SOFTWARE_PLANES,
  HARDWARE_PLANES,
  PLATFORM_OPAQUE,
};

enum class VideoSamplePacking
{
  UNKNOWN,
  LSB_ALIGNED,
  MSB_ALIGNED,
};

struct VideoStoragePacking
{
  uint8_t sampleDepth{0};
  uint8_t storageDepth{0};
  uint8_t bitShift{0};
  VideoSamplePacking alignment{VideoSamplePacking::UNKNOWN};


  [[nodiscard]] bool IsStructurallyValid() const;
};


/*!
 * \brief Logical family of decoded pixel components.
 *
 * This describes source sample semantics only. It is independent of renderer
 * texture formats and libplacebo/GPU component mappings.
 */
enum class VideoSourcePixelOrganization
{
  UNKNOWN,
  YUV,
  RGB,
  GRAY,
};

/*!
 * \brief Canonical semantic identity of one decoded source component.
 */
enum class VideoSourceComponentSemantic
{
  UNKNOWN,
  LUMA,
  CHROMA_BLUE,
  CHROMA_RED,
  RED,
  GREEN,
  BLUE,
  ALPHA,
};

enum class VideoSourceAlphaPresence
{
  ABSENT,
  PRESENT,
  UNKNOWN,
};

enum class VideoSourceAlphaAssociation
{
  NOT_APPLICABLE,
  STRAIGHT,
  PREMULTIPLIED,
  UNKNOWN,
};

struct VideoSourceAlphaSemantics
{
  VideoSourceAlphaPresence presence{VideoSourceAlphaPresence::UNKNOWN};
  VideoSourceAlphaAssociation association{VideoSourceAlphaAssociation::UNKNOWN};
};

/*!
 * \brief Chroma sampling relationship to the decoded reference dimensions.
 *
 * applicable distinguishes full-resolution YUV 4:4:4 (true, 0/0) from
 * RGB/gray, for which chroma subsampling has no meaning (false, 0/0).
 */
struct VideoSourceChromaSubsampling
{
  bool applicable{false};
  uint8_t widthShift{0};
  uint8_t heightShift{0};
};

/*!
 * \brief Physical geometry of one decoded source plane.
 */
struct VideoSourcePlaneStructure
{
  uint8_t componentCount{0};
  uint8_t widthShift{0};
  uint8_t heightShift{0};
};

/*!
 * \brief Exact FFmpeg component placement within its decoded source plane.
 *
 * byteStep is the byte distance between consecutive samples of this logical
 * component. byteOffset and bitShift locate the component within that step.
 */
struct VideoSourceComponentStructure
{
  VideoSourceComponentSemantic semantic{VideoSourceComponentSemantic::UNKNOWN};
  uint8_t planeIndex{0};
  uint8_t sampleDepth{0};
  uint8_t bitShift{0};
  uint32_t byteOffset{0};
  uint32_t byteStep{0};
};

/*!
 * \brief Renderer-independent decoded pixel topology.
 *
 * FFmpeg AVPixFmtDescriptor is authoritative for this structure. Renderer and
 * libplacebo import topology remain independent evidence and are qualified at
 * later boundaries.
 */
struct VideoSourcePixelStructure
{
  VideoSourcePixelOrganization organization{VideoSourcePixelOrganization::UNKNOWN};
  VideoSourceChromaSubsampling chromaSubsampling;
  VideoSourceAlphaSemantics alpha;

  uint8_t planeCount{0};
  uint8_t componentCount{0};
  uint8_t sampleDepth{0};

  std::array<VideoSourcePlaneStructure, 4> planes{};
  std::array<VideoSourceComponentStructure, 4> components{};

  [[nodiscard]] bool IsSpecified() const noexcept
  {
    return organization != VideoSourcePixelOrganization::UNKNOWN;
  }

  [[nodiscard]] bool IsStructurallyValid() const;
};

enum class DolbyVisionResidualRequirement
{
  NONE,
  REQUIRED,
};

enum class DolbyVisionBaseLayerCompatibility
{
  UNPROVEN,
  HDR10_COMPATIBLE,
  HLG_COMPATIBLE,
};

struct VideoSourceColorEncoding
{
  AVColorPrimaries primaries{AVCOL_PRI_UNSPECIFIED};
  AVColorTransferCharacteristic transfer{AVCOL_TRC_UNSPECIFIED};
  AVColorSpace matrix{AVCOL_SPC_UNSPECIFIED};
  VideoColorRange range{VideoColorRange::UNKNOWN};
  AVChromaLocation chromaLocation{AVCHROMA_LOC_UNSPECIFIED};

  // UNKNOWN sources may preserve unspecified fields. Classified HDR sources
  // require a coherent transfer function, without imposing output policy.
  [[nodiscard]] bool IsStructurallyValid(VideoSourceClassification classification) const;
};

struct VideoSourceColorEncodingProvenance
{
  VideoColorFactOrigin primaries{VideoColorFactOrigin::UNRESOLVED};
  VideoColorFactOrigin transfer{VideoColorFactOrigin::UNRESOLVED};
  VideoColorFactOrigin matrix{VideoColorFactOrigin::UNRESOLVED};
  VideoColorFactOrigin range{VideoColorFactOrigin::UNRESOLVED};
  VideoColorFactOrigin chromaLocation{VideoColorFactOrigin::UNRESOLVED};
};

struct VideoSourceLayout
{
  // Decoded dimensions describe the AVFrame/native decoded image before crop.
  // Coded dimensions describe the coded/allocation extent when known. Crop is
  // expressed as edge counts within the decoded image; visible dimensions are
  // derived from it and do not include sample aspect, rotation, or GUI scaling.
  VideoSourceLayoutKind kind{VideoSourceLayoutKind::UNKNOWN};
  uint32_t decodedWidth{0};
  uint32_t decodedHeight{0};
  uint32_t cropLeft{0};
  uint32_t cropTop{0};
  uint32_t cropRight{0};
  uint32_t cropBottom{0};
  uint32_t visibleWidth{0};
  uint32_t visibleHeight{0};
  uint32_t codedWidth{0};
  uint32_t codedHeight{0};

  // This is the normalized decoded plane format before optional post-process.
  // It is not a renderer-input/resource-lifetime contract. Opaque platform
  // sources intentionally expose no AVPixelFormat or plane description.
  AVPixelFormat pixelFormat{AV_PIX_FMT_NONE};
  uint8_t planeCount{0};
  uint8_t sampleDepth{0};
  uint8_t storageDepth{0};
  VideoStoragePacking packing;


  // Descriptor-derived decoded sample topology. Empty is retained as a
  // compatibility state for producers/tests not yet migrated to qualification.
  VideoSourcePixelStructure pixelStructure;

  [[nodiscard]] bool IsStructurallyValid() const;
};


/*!
 * \brief Describe the exact decoded topology represented by an AVPixelFormat.
 *
 * This is source truth derived only from FFmpeg's AVPixFmtDescriptor. Failure
 * means the structure remains unqualified; it does not authorize conversion or
 * reject an otherwise supported legacy path.
 */
[[nodiscard]] std::optional<VideoSourcePixelStructure>
DescribeVideoSourcePixelStructure(AVPixelFormat format);

struct VideoColorRational
{
  // Matches AVRational's signed 32-bit component range without conversion to
  // floating point or loss of the encoded rational representation.
  int32_t numerator{0};
  int32_t denominator{1};

  [[nodiscard]] bool IsStructurallyValid() const { return denominator > 0; }
  [[nodiscard]] bool IsNonNegative() const { return IsStructurallyValid() && numerator >= 0; }
};

struct VideoChromaticity
{
  VideoColorRational x;
  VideoColorRational y;
};

struct VideoMasteringDisplayPrimaries
{
  VideoChromaticity red;
  VideoChromaticity green;
  VideoChromaticity blue;
  VideoChromaticity whitePoint;

  [[nodiscard]] bool IsStructurallyValid() const;
};

struct VideoMasteringDisplayLuminance
{
  VideoColorRational minimum;
  VideoColorRational maximum;

  [[nodiscard]] bool IsStructurallyValid() const;
};

struct VideoMasteringDisplayMetadata
{
  // Partial mastering metadata is legal, but an engaged value must contain at
  // least one of these meaningful components.
  std::optional<VideoMasteringDisplayPrimaries> primaries;
  std::optional<VideoMasteringDisplayLuminance> luminance;

  [[nodiscard]] bool IsStructurallyValid() const;
};

struct VideoContentLightMetadata
{
  // Owned integer representation. Zero is retained when explicitly supplied
  // as unknown; when both values are known MaxFALL cannot exceed MaxCLL.
  uint32_t maxCll{0};
  uint32_t maxFall{0};

  [[nodiscard]] bool IsStructurallyValid() const;
};

struct VideoStaticHdrMetadata
{
  // A disengaged optional means that metadata block was absent.
  std::optional<VideoMasteringDisplayMetadata> masteringDisplay;
  std::optional<VideoContentLightMetadata> contentLight;

  [[nodiscard]] bool IsStructurallyValid() const;
};

struct OwnedDynamicMetadata
{
  DynamicMetadataStatus status{DynamicMetadataStatus::ABSENT};
  DynamicMetadataRole role{DynamicMetadataRole::PRIMARY};
  bool sideDataPresent{false};
  std::vector<uint8_t> payload;

  [[nodiscard]] bool IsStructurallyValid() const;
  [[nodiscard]] bool HasUsableDynamicMetadata() const;
};

struct VideoDynamicHdrMetadata
{
  OwnedDynamicMetadata hdr10Plus;
  OwnedDynamicMetadata dolbyVisionRpu;

  [[nodiscard]] bool IsStructurallyValid() const;
};

enum class DolbyVisionReshapeStatus
{
  ABSENT,
  COMPLETE,
  INVALID,
};

enum class DolbyVisionMappingMethod
{
  POLYNOMIAL,
  MMR,
};

struct DolbyVisionPolynomial
{
  uint8_t order{0};
  std::array<double, 3> coefficients{};
  bool operator==(const DolbyVisionPolynomial& other) const
  {
    return order == other.order && coefficients == other.coefficients;
  }
};

struct DolbyVisionMmr
{
  uint8_t order{0};
  double constant{0.0};
  std::array<std::array<double, 7>, 3> coefficients{};
  bool operator==(const DolbyVisionMmr& other) const
  {
    return order == other.order && constant == other.constant && coefficients == other.coefficients;
  }
};

struct DolbyVisionReshapePiece
{
  DolbyVisionMappingMethod method{DolbyVisionMappingMethod::POLYNOMIAL};
  DolbyVisionPolynomial polynomial;
  DolbyVisionMmr mmr;
  bool operator==(const DolbyVisionReshapePiece& other) const
  {
    return method == other.method && polynomial == other.polynomial && mmr == other.mmr;
  }
};

struct DolbyVisionReshapeComponent
{
  std::vector<double> pivots;
  std::vector<DolbyVisionReshapePiece> pieces;
  bool operator==(const DolbyVisionReshapeComponent& other) const
  {
    return pivots == other.pivots && pieces == other.pieces;
  }
};

struct DolbyVisionNlqComponent
{
  uint16_t offset{0};
  uint64_t inputMaximum{0};
  uint64_t linearDeadzoneSlope{0};
  uint64_t linearDeadzoneThreshold{0};
  bool operator==(const DolbyVisionNlqComponent& other) const
  {
    return offset == other.offset && inputMaximum == other.inputMaximum &&
           linearDeadzoneSlope == other.linearDeadzoneSlope &&
           linearDeadzoneThreshold == other.linearDeadzoneThreshold;
  }
};

struct DolbyVisionReshapeState
{
  DolbyVisionReshapeStatus status{DolbyVisionReshapeStatus::ABSENT};
  uint8_t baseLayerBitDepth{0};
  uint8_t enhancementLayerBitDepth{0};
  uint8_t outputBitDepth{0};
  uint8_t coefficientLog2Denominator{0};
  uint8_t mappingColorSpace{0};
  uint8_t mappingChromaFormat{0};
  uint32_t horizontalPartitions{0};
  uint32_t verticalPartitions{0};
  bool residualDisabled{false};
  std::array<double, 3> nonlinearOffsets{};
  std::array<double, 9> nonlinearMatrix{};
  std::array<double, 9> linearMatrix{};
  std::array<DolbyVisionReshapeComponent, 3> components;
  bool hasNlq{false};
  std::array<uint16_t, 2> nlqPivots{};
  std::array<DolbyVisionNlqComponent, 3> nlq;

  [[nodiscard]] bool IsStructurallyValid() const;
  [[nodiscard]] bool IsComplete() const;
};

/*! True only when parsed LINEAR_DZ data requires EL residual composition.
 *
 * `disable_residual_flag == 0` and the presence of LINEAR_DZ syntax are not
 * sufficient: Profile 7 MEL commonly carries the neutral three-component
 * LINEAR_DZ form. This is a source fact derived from the immutable RPU
 * mapping, never from timestamps or decoder order.
 */
[[nodiscard]] bool RequiresDolbyVisionResidualReconstruction(
    const DolbyVisionReshapeState& state) noexcept;

struct DolbyVisionLuminanceState
{
  bool present{false};
  uint16_t sourceMinimumPq{0};
  uint16_t sourceMaximumPq{0};
  std::optional<float> maximumPqY;
  std::optional<float> averagePqY;

  [[nodiscard]] bool IsStructurallyValid() const;
};

enum class DolbyVisionSignalStatus
{
  ABSENT,
  COMPLETE,
  INVALID,
};

// Raw signal metadata carried by AVDOVIColorMetadata. These values are source
// facts and are intentionally not translated into conventional VUI fields.
struct DolbyVisionSignalMetadata
{
  DolbyVisionSignalStatus status{DolbyVisionSignalStatus::ABSENT};
  uint8_t dmMetadataId{0};
  uint8_t sceneRefreshFlag{0};
  uint16_t signalEotf{0};
  uint16_t signalEotfParam0{0};
  uint16_t signalEotfParam1{0};
  uint32_t signalEotfParam2{0};
  uint8_t signalBitDepth{0};
  uint8_t signalColorSpace{0};
  uint8_t signalChromaFormat{0};
  uint8_t signalFullRangeFlag{0};
  uint16_t sourceDiagonal{0};

  [[nodiscard]] bool IsStructurallyValid() const;
};

struct DolbyVisionSourceDescription
{
  uint8_t profile{0};
  uint8_t level{0};
  uint8_t compatibilityId{0};
  bool baseLayerPresent{false};
  bool enhancementLayerPresent{false};

  // This is an immutable source/decode fact, not a metadata validity or
  // processing-policy decision.
  DolbyVisionResidualRequirement residualRequirement{DolbyVisionResidualRequirement::NONE};
  DolbyVisionBaseLayerCompatibility baseLayerCompatibility{
      DolbyVisionBaseLayerCompatibility::UNPROVEN};
  uint8_t versionMajor{0};
  uint8_t versionMinor{0};

  [[nodiscard]] bool IsStructurallyValid() const;
};

struct VideoSourceColorState
{
  VideoSourceClassification classification{VideoSourceClassification::UNKNOWN};
  VideoSourceColorEncoding encoding;
  VideoSourceColorEncodingProvenance encodingProvenance;
  VideoSourceLayout layout;
  VideoStaticHdrMetadata staticMetadata;
  VideoDynamicHdrMetadata dynamicMetadata;
  DolbyVisionLuminanceState dolbyVisionLuminance;
  DolbyVisionSignalMetadata dolbyVisionSignal;
  DolbyVisionReshapeState dolbyVisionReshape;
  std::optional<DolbyVisionSourceDescription> dolbyVision;

  void Reset();
  [[nodiscard]] bool IsStructurallyValid() const;

  // Reports only metadata appropriate to this source classification. It does
  // not express processing, reshape, tone-map, or output eligibility.
  [[nodiscard]] bool HasUsableDynamicMetadata() const;
};

// Source colorimetry the linear SDR routes reproduce. The libplacebo producer is given
// VideoSourceColorEncoding verbatim (pl_color_space / pl_color_repr), and its color map
// converts any admitted gamut into the route's linear target, so every SDR route gate asks
// these rather than naming BT.709 itself.
// - Primaries: BT.709 and both BT.601 sets (SMPTE 170M 525-line, BT.470BG 625-line), all D65.
// - Transfer: BT.709 and SMPTE 170M define the same camera curve; the producer linearises
//   both as BT.1886.
// - YUV matrix: BT.709, and the BT.601 matrix (SMPTE 170M and BT.470BG share coefficients).
[[nodiscard]] bool IsLinearSdrRoutePrimaries(AVColorPrimaries primaries);
[[nodiscard]] bool IsLinearSdrRouteTransfer(AVColorTransferCharacteristic transfer);
[[nodiscard]] bool IsLinearSdrRouteYuvMatrix(AVColorSpace matrix);

// Admitted primaries and transfer, and a matrix that fits the pixel organization: an admitted
// YUV matrix for YUV, AVCOL_SPC_RGB for RGB. Range, packing and metadata stay with the caller.
[[nodiscard]] bool HasLinearSdrRouteColorimetry(const VideoSourceColorState& source);

struct QualifiedVideoSourceColorState
{
  VideoSourceColorState source;
  VideoPictureIdentity identity;

  [[nodiscard]] bool IsIdentityQualified() const;
  [[nodiscard]] bool IsQualifiedForTransport() const;
};

[[nodiscard]] bool HasSameSourceLayout(const VideoSourceLayout& left,
                                       const VideoSourceLayout& right);
[[nodiscard]] bool HasSameSourceColorEncoding(const VideoSourceColorEncoding& left,
                                              const VideoSourceColorEncoding& right);
[[nodiscard]] bool HasSameStaticHdrMetadata(const VideoStaticHdrMetadata& left,
                                            const VideoStaticHdrMetadata& right);
[[nodiscard]] bool HasSameDynamicHdrMetadata(const VideoDynamicHdrMetadata& left,
                                             const VideoDynamicHdrMetadata& right);
[[nodiscard]] bool HasSameDolbyVisionLuminanceState(const DolbyVisionLuminanceState& left,
                                                    const DolbyVisionLuminanceState& right);
[[nodiscard]] bool HasSameDolbyVisionSignalMetadata(const DolbyVisionSignalMetadata& left,
                                                     const DolbyVisionSignalMetadata& right);
[[nodiscard]] bool HasSameDolbyVisionReshapeState(const DolbyVisionReshapeState& left,
                                                  const DolbyVisionReshapeState& right);
[[nodiscard]] bool HasSameSemanticSourceState(const VideoSourceColorState& left,
                                              const VideoSourceColorState& right);
[[nodiscard]] bool HasSamePictureQualification(const QualifiedVideoSourceColorState& left,
                                               const QualifiedVideoSourceColorState& right);
[[nodiscard]] bool HasSameQualifiedSourceState(const QualifiedVideoSourceColorState& left,
                                               const QualifiedVideoSourceColorState& right);

[[nodiscard]] const char* ToString(VideoSourceClassification classification);
[[nodiscard]] const char* ToString(VideoColorRange range);
[[nodiscard]] const char* ToString(VideoColorFactOrigin origin);
[[nodiscard]] const char* ToString(DynamicMetadataStatus status);
[[nodiscard]] const char* ToString(DynamicMetadataRole role);
[[nodiscard]] const char* ToString(VideoSourceLayoutKind kind);
[[nodiscard]] const char* ToString(DolbyVisionResidualRequirement requirement);
[[nodiscard]] const char* ToString(DolbyVisionBaseLayerCompatibility compatibility);
[[nodiscard]] std::string ToString(const VideoSourceColorState& state);
[[nodiscard]] std::string ToString(const QualifiedVideoSourceColorState& state);

} // namespace KODI::VIDEO
