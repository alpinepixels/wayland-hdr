/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoColorState.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoSourceLayout P010Layout()
{
  VideoSourceLayout layout;
  layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = layout.visibleWidth = layout.codedWidth = 3840;
  layout.decodedHeight = layout.visibleHeight = layout.codedHeight = 2160;
  layout.pixelFormat = AV_PIX_FMT_P010LE;
  layout.planeCount = 2;
  layout.sampleDepth = 10;
  layout.storageDepth = 16;
  return layout;
}

OwnedDynamicMetadata Metadata(DynamicMetadataStatus status,
                              bool present,
                              std::vector<uint8_t> payload,
                              DynamicMetadataRole role = DynamicMetadataRole::PRIMARY)
{
  return {status, role, present, std::move(payload)};
}

VideoSourceColorState ValidHdr10State()
{
  VideoSourceColorState state;
  state.classification = VideoSourceClassification::HDR10;
  state.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                    VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  state.layout = P010Layout();
  state.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  return state;
}

VideoSourceColorState ValidDolbyVisionState(DynamicMetadataStatus status)
{
  VideoSourceColorState state = ValidHdr10State();
  state.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  state.dynamicMetadata.dolbyVisionRpu.status = status;
  state.dynamicMetadata.dolbyVisionRpu.sideDataPresent = true;
  if (status != DynamicMetadataStatus::MALFORMED)
    state.dynamicMetadata.dolbyVisionRpu.payload = {1, 2, 3};
  state.dolbyVision = DolbyVisionSourceDescription{5,
                                                   9,
                                                   0,
                                                   true,
                                                   false,
                                                   DolbyVisionResidualRequirement::NONE,
                                                   DolbyVisionBaseLayerCompatibility::UNPROVEN};
  return state;
}

VideoMasteringDisplayPrimaries ValidPrimaries()
{
  VideoMasteringDisplayPrimaries primaries;
  primaries.red = {{68000, 100000}, {32000, 100000}};
  primaries.green = {{26500, 100000}, {69000, 100000}};
  primaries.blue = {{15000, 100000}, {6000, 100000}};
  primaries.whitePoint = {{31270, 100000}, {32900, 100000}};
  return primaries;
}
} // unnamed namespace

TEST(TestVideoColorState, DefaultAndResetAreStructurallyInvalid)
{
  VideoSourceColorState state;
  EXPECT_EQ(state.classification, VideoSourceClassification::UNKNOWN);
  EXPECT_FALSE(state.IsStructurallyValid());

  state = ValidHdr10State();
  ASSERT_TRUE(state.IsStructurallyValid());
  state.Reset();
  EXPECT_EQ(state.classification, VideoSourceClassification::UNKNOWN);
  EXPECT_FALSE(state.IsStructurallyValid());
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::ABSENT);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::ABSENT);
}

TEST(TestVideoColorState, SameLayoutWithChangedMaxCllOnlyChangesStaticMetadata)
{
  VideoSourceColorState left = ValidHdr10State();
  VideoSourceColorState right = left;
  right.staticMetadata.contentLight->maxCll = 4000;

  EXPECT_TRUE(HasSameSourceLayout(left.layout, right.layout));
  EXPECT_TRUE(HasSameSourceColorEncoding(left.encoding, right.encoding));
  EXPECT_FALSE(HasSameStaticHdrMetadata(left.staticMetadata, right.staticMetadata));
  EXPECT_FALSE(HasSameSemanticSourceState(left, right));
}

TEST(TestVideoColorState, SameEncodingWithChangedRpuOnlyChangesDynamicMetadata)
{
  VideoSourceColorState left = ValidDolbyVisionState(DynamicMetadataStatus::VALID);
  VideoSourceColorState right = left;
  right.dynamicMetadata.dolbyVisionRpu.payload = {4, 5, 6};

  EXPECT_TRUE(HasSameSourceColorEncoding(left.encoding, right.encoding));
  EXPECT_TRUE(HasSameSourceLayout(left.layout, right.layout));
  EXPECT_FALSE(HasSameDynamicHdrMetadata(left.dynamicMetadata, right.dynamicMetadata));
  EXPECT_FALSE(HasSameSemanticSourceState(left, right));
}

TEST(TestVideoColorState, P010AndNv12LayoutsAreDifferent)
{
  VideoSourceLayout p010 = P010Layout();
  p010.decodedWidth = p010.visibleWidth = 1920;
  p010.decodedHeight = p010.visibleHeight = 1080;
  p010.codedWidth = 1920;
  p010.codedHeight = 1088;
  VideoSourceLayout nv12 = p010;
  nv12.pixelFormat = AV_PIX_FMT_NV12;
  nv12.sampleDepth = nv12.storageDepth = 8;
  EXPECT_TRUE(p010.IsStructurallyValid());
  EXPECT_TRUE(nv12.IsStructurallyValid());
  EXPECT_FALSE(HasSameSourceLayout(p010, nv12));
}

TEST(TestVideoColorState, StoragePackingValidationIsExplicit)
{
  EXPECT_TRUE(
      (VideoStoragePacking{8, 8, 0, VideoSamplePacking::LSB_ALIGNED}).IsStructurallyValid());
  EXPECT_TRUE(
      (VideoStoragePacking{10, 16, 6, VideoSamplePacking::MSB_ALIGNED}).IsStructurallyValid());
  EXPECT_FALSE(
      (VideoStoragePacking{10, 8, 0, VideoSamplePacking::LSB_ALIGNED}).IsStructurallyValid());
  EXPECT_FALSE(
      (VideoStoragePacking{10, 16, 5, VideoSamplePacking::MSB_ALIGNED}).IsStructurallyValid());
  EXPECT_FALSE(
      (VideoStoragePacking{10, 16, 1, VideoSamplePacking::LSB_ALIGNED}).IsStructurallyValid());
}

TEST(TestVideoColorState, DolbyVisionReshapeRejectsMalformedOwnedMappings)
{
  DolbyVisionReshapeState reshape;
  reshape.status = DolbyVisionReshapeStatus::COMPLETE;
  reshape.baseLayerBitDepth = 10;
  reshape.enhancementLayerBitDepth = 10;
  reshape.outputBitDepth = 12;
  for (auto& component : reshape.components)
  {
    component.pivots = {0.0, 1.0};
    DolbyVisionReshapePiece piece;
    piece.polynomial.order = 1;
    component.pieces.emplace_back(piece);
  }
  EXPECT_TRUE(reshape.IsComplete());

  reshape.components[0].pivots = {0.5, 0.5};
  EXPECT_FALSE(reshape.IsComplete());
  reshape.components[0].pivots = {0.0, 1.0};
  reshape.components[1].pieces[0].method = DolbyVisionMappingMethod::MMR;
  reshape.components[1].pieces[0].mmr.order = 4;
  EXPECT_FALSE(reshape.IsComplete());
}

TEST(TestVideoColorState, DolbyVisionLuminanceValidationAndEqualityAreFrameLocal)
{
  DolbyVisionLuminanceState luminance{true, 7, 3079, 0.75F, 0.25F};
  EXPECT_TRUE(luminance.IsStructurallyValid());

  luminance.sourceMinimumPq = 3080;
  EXPECT_FALSE(luminance.IsStructurallyValid());
  luminance = {true, 0, 4096, std::nullopt, std::nullopt};
  EXPECT_FALSE(luminance.IsStructurallyValid());
  luminance = {true, 0, 4095, std::numeric_limits<float>::infinity(), std::nullopt};
  EXPECT_FALSE(luminance.IsStructurallyValid());
  luminance.maximumPqY = -0.01F;
  EXPECT_FALSE(luminance.IsStructurallyValid());
  luminance.maximumPqY = 1.01F;
  EXPECT_FALSE(luminance.IsStructurallyValid());
  luminance = {true, 0, 4095, 0.75F, std::numeric_limits<float>::infinity()};
  EXPECT_FALSE(luminance.IsStructurallyValid());
  luminance.averagePqY = -0.01F;
  EXPECT_FALSE(luminance.IsStructurallyValid());
  luminance.averagePqY = 1.01F;
  EXPECT_FALSE(luminance.IsStructurallyValid());

  const DolbyVisionLuminanceState original{true, 7, 3079, 0.75F, 0.25F};
  auto changed = original;
  changed.sourceMaximumPq = 3080;
  EXPECT_FALSE(HasSameDolbyVisionLuminanceState(original, changed));
  changed = original;
  changed.maximumPqY = 0.5F;
  EXPECT_FALSE(HasSameDolbyVisionLuminanceState(original, changed));
  changed = original;
  changed.averagePqY = 0.125F;
  EXPECT_FALSE(HasSameDolbyVisionLuminanceState(original, changed));
}

TEST(TestVideoColorState, NonDolbyVisionCannotRetainDolbyVisionLuminance)
{
  VideoSourceColorState state = ValidHdr10State();
  state.dolbyVisionLuminance = {true, 7, 3079, 0.75F, 0.25F};
  EXPECT_FALSE(state.IsStructurallyValid());
  state.Reset();
  EXPECT_FALSE(state.dolbyVisionLuminance.present);
  EXPECT_FALSE(state.dolbyVisionLuminance.maximumPqY);
  EXPECT_FALSE(state.dolbyVisionLuminance.averagePqY);
}

TEST(TestVideoColorState, PqAndHlgEncodingsAreDifferent)
{
  VideoSourceColorEncoding pq{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                              VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  VideoSourceColorEncoding hlg = pq;
  hlg.transfer = AVCOL_TRC_ARIB_STD_B67;
  EXPECT_FALSE(HasSameSourceColorEncoding(pq, hlg));
}

TEST(TestVideoColorState, DynamicMetadataPresenceAndStatusAreExplicit)
{
  OwnedDynamicMetadata absent;
  EXPECT_TRUE(absent.IsStructurallyValid());
  EXPECT_FALSE(absent.HasUsableDynamicMetadata());

  OwnedDynamicMetadata presentEmpty = Metadata(DynamicMetadataStatus::VALID, true, {});
  EXPECT_FALSE(presentEmpty.IsStructurallyValid());

  OwnedDynamicMetadata malformedEmpty = Metadata(DynamicMetadataStatus::MALFORMED, true, {});
  EXPECT_TRUE(malformedEmpty.IsStructurallyValid());
  EXPECT_FALSE(malformedEmpty.HasUsableDynamicMetadata());

  OwnedDynamicMetadata unsupportedWithoutBytes =
      Metadata(DynamicMetadataStatus::UNSUPPORTED, true, {});
  EXPECT_TRUE(unsupportedWithoutBytes.IsStructurallyValid());
  EXPECT_FALSE(unsupportedWithoutBytes.HasUsableDynamicMetadata());

  OwnedDynamicMetadata retainedWithoutSideData =
      Metadata(DynamicMetadataStatus::UNSUPPORTED, false, {1});
  EXPECT_FALSE(retainedWithoutSideData.IsStructurallyValid());
}

TEST(TestVideoColorState, MalformedAndUnsupportedMetadataCanTravelButAreNotUsable)
{
  for (const DynamicMetadataStatus status :
       {DynamicMetadataStatus::MALFORMED, DynamicMetadataStatus::UNSUPPORTED})
  {
    VideoSourceColorState source = ValidDolbyVisionState(status);
    QualifiedVideoSourceColorState qualified{source, {1, 2, 3}};
    EXPECT_TRUE(source.IsStructurallyValid());
    EXPECT_FALSE(source.HasUsableDynamicMetadata());
    EXPECT_TRUE(qualified.IsQualifiedForTransport());
  }
}

TEST(TestVideoColorState, DolbyVisionProfile81RequiresCompatibilityIdOne)
{
  VideoSourceColorState state = ValidDolbyVisionState(DynamicMetadataStatus::VALID);
  state.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  state.dolbyVision->profile = 7;
  state.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  state.dolbyVision->profile = 8;
  state.dolbyVision->compatibilityId = 1;
  EXPECT_TRUE(state.IsStructurallyValid());

  state.dolbyVision->compatibilityId = 0;
  EXPECT_FALSE(state.IsStructurallyValid());
  state.dolbyVision->compatibilityId = 2;
  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoColorState, DolbyVisionProfile84RequiresHlgCompatibleEncoding)
{
  VideoSourceColorState state =
      ValidDolbyVisionState(DynamicMetadataStatus::VALID);
  state.classification =
      VideoSourceClassification::DOLBY_VISION_PROFILE_8_4;
  state.encoding.transfer = AVCOL_TRC_ARIB_STD_B67;
  state.dolbyVision->profile = 8;
  state.dolbyVision->compatibilityId = 4;
  state.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE;

  EXPECT_TRUE(state.IsStructurallyValid());

  state.encoding.transfer = AVCOL_TRC_SMPTE2084;
  EXPECT_FALSE(state.IsStructurallyValid());

  state.encoding.transfer = AVCOL_TRC_ARIB_STD_B67;
  state.dolbyVision->enhancementLayerPresent = true;
  EXPECT_FALSE(state.IsStructurallyValid());

  state.dolbyVision->enhancementLayerPresent = false;
  state.encoding.primaries = AVCOL_PRI_BT709;
  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoColorState, Hdr10CompatibleBaseRequiresCompleteEncodingContract)
{
  VideoSourceColorState state = ValidDolbyVisionState(DynamicMetadataStatus::VALID);
  state.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
  EXPECT_TRUE(state.IsStructurallyValid());

  state.encoding.primaries = AVCOL_PRI_BT709;
  EXPECT_FALSE(state.IsStructurallyValid());

  state = ValidDolbyVisionState(DynamicMetadataStatus::VALID);
  state.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
  state.dolbyVision->enhancementLayerPresent = true;
  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoColorState, NonDolbyVisionCannotCarryRpuMetadata)
{
  VideoSourceColorState state = ValidHdr10State();
  state.dynamicMetadata.dolbyVisionRpu = Metadata(DynamicMetadataStatus::MALFORMED, true, {1});
  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoColorState, Hdr10PlusClassificationRequiresUsablePayload)
{
  VideoSourceColorState state = ValidHdr10State();
  state.classification = VideoSourceClassification::HDR10_PLUS;
  EXPECT_FALSE(state.IsStructurallyValid());

  state.dynamicMetadata.hdr10Plus = Metadata(DynamicMetadataStatus::VALID, true, {1, 2, 3});
  EXPECT_TRUE(state.IsStructurallyValid());
  EXPECT_TRUE(state.HasUsableDynamicMetadata());

  VideoSourceColorState same = state;
  EXPECT_TRUE(HasSameDynamicHdrMetadata(state.dynamicMetadata, same.dynamicMetadata));
  same.dynamicMetadata.hdr10Plus.payload[2] = 4;
  EXPECT_FALSE(HasSameDynamicHdrMetadata(state.dynamicMetadata, same.dynamicMetadata));
}

TEST(TestVideoColorState, NonHdr10PlusMayRetainOnlyUnusableHdr10PlusMetadata)
{
  VideoSourceColorState state = ValidHdr10State();
  state.dynamicMetadata.hdr10Plus = Metadata(DynamicMetadataStatus::MALFORMED, true, {});
  EXPECT_TRUE(state.IsStructurallyValid());
  EXPECT_FALSE(state.HasUsableDynamicMetadata());

  state.dynamicMetadata.hdr10Plus = Metadata(DynamicMetadataStatus::VALID, true, {1});
  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoColorState, MasteringMetadataRequiresMeaningfulValidComponents)
{
  VideoMasteringDisplayMetadata empty;
  EXPECT_FALSE(empty.IsStructurallyValid());

  VideoMasteringDisplayMetadata primariesOnly;
  primariesOnly.primaries = ValidPrimaries();
  EXPECT_TRUE(primariesOnly.IsStructurallyValid());

  VideoMasteringDisplayMetadata luminanceOnly;
  luminanceOnly.luminance = VideoMasteringDisplayLuminance{{1, 10000}, {1000, 1}};
  EXPECT_TRUE(luminanceOnly.IsStructurallyValid());

  luminanceOnly.luminance = VideoMasteringDisplayLuminance{{1001, 1}, {1000, 1}};
  EXPECT_FALSE(luminanceOnly.IsStructurallyValid());
}

TEST(TestVideoColorState, NegativeMasteringValuesAreRejected)
{
  VideoMasteringDisplayMetadata metadata;
  metadata.luminance = VideoMasteringDisplayLuminance{{-1, 10000}, {1000, 1}};
  EXPECT_FALSE(metadata.IsStructurallyValid());

  metadata.luminance.reset();
  metadata.primaries = ValidPrimaries();
  metadata.primaries->red.x.numerator = -1;
  EXPECT_FALSE(metadata.IsStructurallyValid());
}

TEST(TestVideoColorState, ClassifiedTransferFunctionsMustBeCoherent)
{
  VideoSourceColorState state = ValidHdr10State();
  state.encoding.transfer = AVCOL_TRC_BT709;
  EXPECT_FALSE(state.IsStructurallyValid());

  state.classification = VideoSourceClassification::HLG;
  EXPECT_FALSE(state.IsStructurallyValid());
  state.encoding.transfer = AVCOL_TRC_ARIB_STD_B67;
  EXPECT_TRUE(state.IsStructurallyValid());

  state.classification = VideoSourceClassification::SDR;
  EXPECT_FALSE(state.IsStructurallyValid());
  state.encoding.transfer = AVCOL_TRC_BT709;
  EXPECT_TRUE(state.IsStructurallyValid());
}

TEST(TestVideoColorState, UnknownClassificationPermitsUnspecifiedEncoding)
{
  VideoSourceColorState state;
  state.classification = VideoSourceClassification::UNKNOWN;
  state.layout = P010Layout();
  EXPECT_TRUE(state.IsStructurallyValid());
}

TEST(TestVideoColorState, IdentityAndSemanticComparisonsAreIndependent)
{
  QualifiedVideoSourceColorState left{ValidHdr10State(), {3, 7, 11}};
  QualifiedVideoSourceColorState differentIdentity{left.source, {3, 8, 11}};
  QualifiedVideoSourceColorState differentSource = left;
  differentSource.source.staticMetadata.contentLight->maxCll = 4000;

  EXPECT_TRUE(HasSameSemanticSourceState(left.source, differentIdentity.source));
  EXPECT_FALSE(HasSamePictureQualification(left, differentIdentity));
  EXPECT_TRUE(HasSamePictureQualification(left, differentSource));
  EXPECT_FALSE(HasSameQualifiedSourceState(left, differentSource));
}

TEST(TestVideoColorState, StructurallyInvalidStateCannotQualifyForTransport)
{
  QualifiedVideoSourceColorState qualified{ValidHdr10State(), {1, 2, 3}};
  EXPECT_TRUE(qualified.IsIdentityQualified());
  EXPECT_TRUE(qualified.IsQualifiedForTransport());

  qualified.source.encoding.transfer = AVCOL_TRC_BT709;
  EXPECT_TRUE(qualified.IsIdentityQualified());
  EXPECT_FALSE(qualified.IsQualifiedForTransport());
}

TEST(TestVideoColorState, ZeroIdentityComponentsAreNotQualified)
{
  const VideoSourceColorState source = ValidHdr10State();
  EXPECT_FALSE((QualifiedVideoSourceColorState{source, {0, 1, 1}}).IsIdentityQualified());
  EXPECT_FALSE((QualifiedVideoSourceColorState{source, {1, 0, 1}}).IsIdentityQualified());
  EXPECT_FALSE((QualifiedVideoSourceColorState{source, {1, 1, 0}}).IsIdentityQualified());
  EXPECT_TRUE((QualifiedVideoSourceColorState{source, {1, 1, 1}}).IsIdentityQualified());
}

TEST(TestVideoColorState, FormattingIsExactAndDoesNotDumpMalformedPayload)
{
  VideoSourceColorState state = ValidDolbyVisionState(DynamicMetadataStatus::MALFORMED);
  state.dynamicMetadata.dolbyVisionRpu.payload = {0xde, 0xad, 0xbe, 0xef};

  EXPECT_EQ(ToString(state),
            "source=DV_P5 layout=SOFTWARE_PLANES decoded=3840x2160 crop=0/0/0/0 "
            "visible=3840x2160 coded=3840x2160 pixfmt=p010le planes=2 "
            "depth=10/16 prim=9(UNRESOLVED) trc=16(UNRESOLVED) "
            "matrix=9(UNRESOLVED) range=LIMITED(UNRESOLVED) "
            "chroma=1(UNRESOLVED) mastering=false "
            "light=true hdr10plus=ABSENT:false:0 hdr10plusRole=PRIMARY "
            "doviRpu=MALFORMED:true:4 doviRpuRole=PRIMARY "
            "dovi=true doviSignal=0:0:0:0:0:0:0:0:0:0:0:0 residual=NONE "
            "doviBase=UNPROVEN");
  EXPECT_EQ(ToString(state).find("deadbeef"), std::string::npos);
}
