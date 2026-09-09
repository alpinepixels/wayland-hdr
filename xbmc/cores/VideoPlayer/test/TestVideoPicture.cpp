/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"

#include <gtest/gtest.h>

namespace
{
void PopulateHdrPicture(VideoPicture& picture, uint64_t sequence, int metadataSeed)
{
  picture.ResetFrameMetadata();
  picture.identity = {7, sequence, 11};
  picture.color_primaries = AVCOL_PRI_BT2020;
  picture.color_transfer = AVCOL_TRC_SMPTE2084;
  picture.color_space = AVCOL_SPC_BT2020_NCL;
  picture.color_range = 1;
  picture.chroma_position = AVCHROMA_LOC_TOPLEFT;
  picture.colorBits = 10;
  picture.iFlags = DVP_FLAG_INTERLACED | DVP_FLAG_TOP_FIELD_FIRST;
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, true);
  picture.sourceTemporalState = KODI::VIDEO::MakeVideoSourceTemporalState(24000, 1001, false, false, 1);
  picture.sourceDisplayGeometry = KODI::VIDEO::MakeVideoSourceDisplayGeometryState(4, 3, 1, 1, 16.0 / 9.0, true, 90);
  picture.hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  picture.hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
  picture.strDVELType = "MEL";
  picture.hasDoviMetadata = true;
  picture.doviMaxPqY = 0.5f + static_cast<float>(metadataSeed) / 100.0f;
  picture.doviRpuData = {static_cast<uint8_t>(metadataSeed), 2, 3};
  picture.doviMetadataBlob = {static_cast<uint8_t>(metadataSeed), 5, 6};
  picture.hasDisplayMetadata = true;
  picture.displayMetadata.has_primaries = 1;
  picture.displayMetadata.display_primaries[0][0] = {metadataSeed, 100};
  picture.hasLightMetadata = true;
  picture.lightMetadata.MaxCLL = metadataSeed;
  picture.lightMetadata.MaxFALL = metadataSeed + 1;
}

KODI::VIDEO::VideoSourceLayout MakeSourceLayout(KODI::VIDEO::VideoSourceLayoutKind kind,
                                                uint32_t width,
                                                uint32_t height,
                                                AVPixelFormat pixelFormat,
                                                uint8_t planeCount,
                                                uint8_t sampleDepth,
                                                uint8_t storageDepth)
{
  KODI::VIDEO::VideoSourceLayout layout;
  layout.kind = kind;
  layout.decodedWidth = width;
  layout.decodedHeight = height;
  layout.visibleWidth = width;
  layout.visibleHeight = height;
  layout.codedWidth = width;
  layout.codedHeight = height;
  layout.pixelFormat = pixelFormat;
  layout.planeCount = planeCount;
  layout.sampleDepth = sampleDepth;
  layout.storageDepth = storageDepth;
  return layout;
}
} // namespace

TEST(TestVideoPicture, AssignDecodedPictureIdentity)
{
  VideoPictureIdentity identity;
  identity.timelineGeneration = 9;
  uint64_t sequence = 0;

  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.epoch, 3U);
  EXPECT_EQ(identity.sequence, 1U);
  EXPECT_EQ(identity.timelineGeneration, 9U);

  identity.sequence = 42;
  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.sequence, 2U);

  const VideoPictureIdentity current = identity;
  identity.epoch = 2;
  EXPECT_FALSE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(sequence, 2U);
  EXPECT_EQ(identity.epoch, 2U);

  identity = current;
  sequence = UINT64_MAX;
  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.sequence, 1U);
}

TEST(TestVideoPicture, AssignDecodedPictureIdentityRequiresCurrentTimeline)
{
  VideoPictureIdentity identity;
  uint64_t sequence = 0;
  EXPECT_FALSE(AssignDecodedPictureIdentity(identity, 3, 0, sequence));
  EXPECT_FALSE(identity.IsValid());

  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, 9, sequence));
  EXPECT_EQ(identity.epoch, 3U);
  EXPECT_EQ(identity.sequence, 1U);
  EXPECT_EQ(identity.timelineGeneration, 9U);

  identity = {3, 0, 8};
  EXPECT_FALSE(AssignDecodedPictureIdentity(identity, 3, 9, sequence));
  EXPECT_EQ(sequence, 1U);
}

TEST(TestVideoPicture, ResetFrameMetadata)
{
  VideoPicture picture;
  picture.identity = {3, 7, 9};
  picture.sourcePacketSequence = 11;
  picture.hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  picture.hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
  picture.strDVELType = "FEL";
  picture.hasDoviMetadata = true;
  picture.doviMaxPqY = 0.75f;
  picture.doviRpuData = {1, 2, 3};
  picture.doviMetadataBlob = {4, 5, 6};
  picture.hasDisplayMetadata = true;
  picture.hasLightMetadata = true;
  picture.pixelFormat = AV_PIX_FMT_YUV420P;
  picture.m_originalColorPrimaries = AVCOL_PRI_BT2020;
  picture.sourceColorState.classification =
      KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  picture.sourceCodedFormat.codec = {
      "h264", KODI::VIDEO::VideoSourceFactAvailability::KNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::CODEC};
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, false);
  picture.sourceTemporalState = KODI::VIDEO::MakeVideoSourceTemporalState(30000, 1001, false, false, 2);
  picture.sourceDisplayGeometry = KODI::VIDEO::MakeVideoSourceDisplayGeometryState(16, 15, 1, 1, 4.0 / 3.0, false, 270);

  picture.ResetFrameMetadata();

  EXPECT_FALSE(picture.identity.IsValid());
  EXPECT_EQ(picture.sourcePacketSequence, 0U);
  EXPECT_EQ(picture.hdrType, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_EQ(picture.hdrTypeAlt, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_TRUE(picture.strDVELType.empty());
  EXPECT_FALSE(picture.hasDoviMetadata);
  EXPECT_FLOAT_EQ(picture.doviMaxPqY, 0.0f);
  EXPECT_TRUE(picture.doviRpuData.empty());
  EXPECT_TRUE(picture.doviMetadataBlob.empty());
  EXPECT_FALSE(picture.hasDisplayMetadata);
  EXPECT_FALSE(picture.hasLightMetadata);
  EXPECT_EQ(picture.pixelFormat, AV_PIX_FMT_NONE);
  EXPECT_EQ(picture.m_originalColorPrimaries, AVCOL_PRI_UNSPECIFIED);
  EXPECT_EQ(picture.sourceColorState.classification,
            KODI::VIDEO::VideoSourceClassification::UNKNOWN);
  EXPECT_TRUE(picture.sourceCodedFormat.IsStructurallyValid());
  EXPECT_EQ(picture.sourceCodedFormat.codec.availability,
            KODI::VIDEO::VideoSourceFactAvailability::NOT_OBSERVED);
  EXPECT_EQ(picture.sourceScanState.scan,
            KODI::VIDEO::VideoSourceScanType::UNKNOWN);
  EXPECT_EQ(picture.sourceScanState.fieldOrder,
            KODI::VIDEO::VideoSourceFieldOrder::UNKNOWN);
  EXPECT_EQ(picture.sourceScanState.scanOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED);
  EXPECT_TRUE(picture.sourceScanState.IsStructurallyValid());
  EXPECT_EQ(picture.sourceTemporalState.mode,
            KODI::VIDEO::VideoSourceTemporalMode::UNKNOWN);
  EXPECT_FALSE(picture.sourceTemporalState.nominalRate.IsQualified());
  EXPECT_EQ(picture.sourceTemporalState.frameRepeatPict, 0);
  EXPECT_EQ(picture.sourceTemporalState.frameRepeatPictOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED);
  EXPECT_TRUE(picture.sourceTemporalState.IsStructurallyValid());
  EXPECT_FALSE(picture.sourceDisplayGeometry.HasQualifiedSampleAspectRatio());
  EXPECT_FALSE(picture.sourceDisplayGeometry.HasQualifiedStreamDisplayAspect());
  EXPECT_EQ(picture.sourceDisplayGeometry.orientationDegrees, 0);
  EXPECT_EQ(picture.sourceDisplayGeometry.orientationOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED);
  EXPECT_TRUE(picture.sourceDisplayGeometry.IsStructurallyValid());
}

TEST(TestVideoPicture, CodedSourceFactsCopyAndQualifyExactly)
{
  VideoPicture source;
  source.identity = {1, 2, 3};
  source.sourceCodedFormat.codec = {
      "h265", KODI::VIDEO::VideoSourceFactAvailability::KNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::CODEC};
  source.sourceCodedFormat.container = {
      "matroska", KODI::VIDEO::VideoSourceFactAvailability::KNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::DEMUXER};

  const auto qualified = source.GetQualifiedSource();
  EXPECT_EQ(qualified.coded.codec.value, "h265");
  EXPECT_EQ(qualified.coded.container.value, "matroska");

  VideoPicture copied;
  copied.CopyRef(source);
  EXPECT_EQ(copied.sourceCodedFormat.codec.value, "h265");
  EXPECT_EQ(copied.sourceCodedFormat.container.origin,
            KODI::VIDEO::VideoSourceFactOrigin::DEMUXER);

  VideoPicture params;
  params.SetParams(source);
  EXPECT_EQ(params.sourceCodedFormat.codec.value, "h265");
  EXPECT_EQ(params.sourceCodedFormat.container.value, "matroska");
}

TEST(TestVideoPicture, CodedSourceFactsDoNotCrossPictureBoundaries)
{
  VideoPicture first;
  first.sourceCodedFormat.codec = {
      "h264", KODI::VIDEO::VideoSourceFactAvailability::KNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::CODEC};

  VideoPicture second;
  second.sourceCodedFormat.codec = {
      "av1", KODI::VIDEO::VideoSourceFactAvailability::KNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::CODEC};

  EXPECT_EQ(first.GetQualifiedSource().coded.codec.value, "h264");
  EXPECT_EQ(second.GetQualifiedSource().coded.codec.value, "av1");
}

TEST(TestVideoPicture, ConsecutiveCopyAndReusePreserveExactFrameMetadata)
{
  VideoPicture frameA;
  PopulateHdrPicture(frameA, 1, 1000);
  VideoPicture frameB;
  frameB.identity = {7, 2, 11};
  VideoPicture frameC;
  PopulateHdrPicture(frameC, 3, 4000);

  VideoPicture reused;
  reused.CopyRef(frameA);
  EXPECT_TRUE(reused.hasDoviMetadata);
  EXPECT_EQ(reused.lightMetadata.MaxCLL, 1000U);

  reused.ResetFrameMetadata();
  reused.CopyRef(frameB);
  EXPECT_EQ(reused.identity.sequence, 2U);
  EXPECT_EQ(reused.hdrType, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_FALSE(reused.hasDisplayMetadata);
  EXPECT_FALSE(reused.hasLightMetadata);
  EXPECT_FALSE(reused.hasDoviMetadata);
  EXPECT_TRUE(reused.doviRpuData.empty());
  EXPECT_TRUE(reused.doviMetadataBlob.empty());

  reused.ResetFrameMetadata();
  reused.CopyRef(frameC);
  EXPECT_EQ(reused.identity.sequence, 3U);
  EXPECT_EQ(reused.lightMetadata.MaxCLL, 4000U);
  EXPECT_EQ(reused.doviRpuData.front(), 4000U & 0xffU);
}


TEST(TestVideoPicture, SourceScanStateCopiesExactly)
{
  VideoPicture source;
  source.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, false);

  VideoPicture copied;
  copied.CopyRef(source);

  EXPECT_EQ(copied.sourceScanState.scan,
            KODI::VIDEO::VideoSourceScanType::INTERLACED);
  EXPECT_EQ(copied.sourceScanState.fieldOrder,
            KODI::VIDEO::VideoSourceFieldOrder::BOTTOM_FIRST);
  EXPECT_EQ(copied.sourceScanState.scanOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::FRAME);
  EXPECT_EQ(copied.sourceScanState.fieldOrderOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::FRAME);

  VideoPicture params;
  params.SetParams(source);

  EXPECT_EQ(params.sourceScanState.scan,
            source.sourceScanState.scan);
  EXPECT_EQ(params.sourceScanState.fieldOrder,
            source.sourceScanState.fieldOrder);
  EXPECT_EQ(params.sourceScanState.scanOrigin,
            source.sourceScanState.scanOrigin);
  EXPECT_EQ(params.sourceScanState.fieldOrderOrigin,
            source.sourceScanState.fieldOrderOrigin);
}


TEST(TestVideoPicture, SourceTemporalStateCopiesExactly)
{
  VideoPicture source;
  source.sourceTemporalState =
      KODI::VIDEO::MakeVideoSourceTemporalState(
          60000, 1001, false, false, 2);

  VideoPicture copied;
  copied.CopyRef(source);

  EXPECT_EQ(copied.sourceTemporalState.mode,
            KODI::VIDEO::VideoSourceTemporalMode::FIXED_RATE);
  EXPECT_EQ(copied.sourceTemporalState.nominalRate.rate, 60000);
  EXPECT_EQ(copied.sourceTemporalState.nominalRate.scale, 1001);
  EXPECT_EQ(copied.sourceTemporalState.frameRepeatPict, 2);
  EXPECT_TRUE(copied.sourceTemporalState.HasStableCadence());

  VideoPicture params;
  params.SetParams(source);

  EXPECT_EQ(params.sourceTemporalState.mode,
            source.sourceTemporalState.mode);
  EXPECT_EQ(params.sourceTemporalState.nominalRate.rate,
            source.sourceTemporalState.nominalRate.rate);
  EXPECT_EQ(params.sourceTemporalState.nominalRate.scale,
            source.sourceTemporalState.nominalRate.scale);
  EXPECT_EQ(params.sourceTemporalState.frameRepeatPict,
            source.sourceTemporalState.frameRepeatPict);
}


TEST(TestVideoPicture, SourceDisplayGeometryCopiesExactly)
{
  VideoPicture source;
  source.sourceDisplayGeometry =
      KODI::VIDEO::MakeVideoSourceDisplayGeometryState(
          16, 15,
          1, 1,
          4.0 / 3.0,
          true,
          270);

  VideoPicture copied;
  copied.CopyRef(source);

  EXPECT_EQ(copied.sourceDisplayGeometry.sampleAspectRatio.numerator, 16);
  EXPECT_EQ(copied.sourceDisplayGeometry.sampleAspectRatio.denominator, 15);
  EXPECT_EQ(copied.sourceDisplayGeometry.sampleAspectRatio.origin,
            KODI::VIDEO::VideoSourceFactOrigin::FRAME);
  EXPECT_DOUBLE_EQ(copied.sourceDisplayGeometry.streamDisplayAspect,
                   4.0 / 3.0);
  EXPECT_TRUE(copied.sourceDisplayGeometry.forcedDisplayAspect);
  EXPECT_EQ(copied.sourceDisplayGeometry.orientationDegrees, 270);
  EXPECT_TRUE(copied.sourceDisplayGeometry.IsStructurallyValid());

  VideoPicture params;
  params.SetParams(source);

  EXPECT_EQ(params.sourceDisplayGeometry.sampleAspectRatio.numerator,
            source.sourceDisplayGeometry.sampleAspectRatio.numerator);
  EXPECT_EQ(params.sourceDisplayGeometry.sampleAspectRatio.denominator,
            source.sourceDisplayGeometry.sampleAspectRatio.denominator);
  EXPECT_DOUBLE_EQ(params.sourceDisplayGeometry.streamDisplayAspect,
                   source.sourceDisplayGeometry.streamDisplayAspect);
  EXPECT_EQ(params.sourceDisplayGeometry.orientationDegrees,
            source.sourceDisplayGeometry.orientationDegrees);
}


TEST(TestVideoPicture, QualifiedSourceSnapshotComposesAuthoritativeMembers)
{
  VideoPicture picture;
  PopulateHdrPicture(picture, 42, 1000);

  // PopulateHdrPicture predates the typed source contract and intentionally
  // exercises legacy frame metadata. This test additionally requires a
  // structurally valid authoritative source layout before asking whether the
  // unified source is transport-qualified.
  picture.sourceColorState.layout =
      MakeSourceLayout(KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES,
                       1920, 1080,
                       AV_PIX_FMT_YUV420P10LE,
                       3, 10, 16);

  ASSERT_TRUE(picture.sourceColorState.IsStructurallyValid());

  const auto source = picture.GetQualifiedSource();

  EXPECT_EQ(source.identity.epoch, picture.identity.epoch);
  EXPECT_EQ(source.identity.sequence, picture.identity.sequence);
  EXPECT_EQ(source.identity.timelineGeneration,
            picture.identity.timelineGeneration);

  EXPECT_EQ(source.color.classification,
            picture.sourceColorState.classification);

  EXPECT_EQ(source.scan.scan,
            picture.sourceScanState.scan);
  EXPECT_EQ(source.scan.fieldOrder,
            picture.sourceScanState.fieldOrder);

  EXPECT_EQ(source.temporal.mode,
            picture.sourceTemporalState.mode);
  EXPECT_EQ(source.temporal.nominalRate.rate,
            picture.sourceTemporalState.nominalRate.rate);
  EXPECT_EQ(source.temporal.nominalRate.scale,
            picture.sourceTemporalState.nominalRate.scale);

  EXPECT_EQ(source.displayGeometry.orientationDegrees,
            picture.sourceDisplayGeometry.orientationDegrees);
  EXPECT_DOUBLE_EQ(source.displayGeometry.streamDisplayAspect,
                   picture.sourceDisplayGeometry.streamDisplayAspect);

  EXPECT_EQ(source.Layout().decodedWidth,
            picture.sourceColorState.layout.decodedWidth);
  EXPECT_EQ(source.Layout().decodedHeight,
            picture.sourceColorState.layout.decodedHeight);

  EXPECT_TRUE(source.IsQualifiedForTransport());
}

TEST(TestVideoPicture, QualifiedSourceSnapshotIsIndependentValue)
{
  VideoPicture picture;
  PopulateHdrPicture(picture, 7, 1000);

  auto source = picture.GetQualifiedSource();

  const auto originalPictureWidth =
      picture.sourceColorState.layout.visibleWidth;
  const auto originalPictureScan =
      picture.sourceScanState.scan;

  source.color.layout.visibleWidth = 123;
  source.scan.scan = KODI::VIDEO::VideoSourceScanType::UNKNOWN;

  // The aggregate is transient. Mutating the returned value cannot mutate the
  // authoritative VideoPicture members.
  EXPECT_EQ(picture.sourceColorState.layout.visibleWidth,
            originalPictureWidth);
  EXPECT_EQ(picture.sourceScanState.scan,
            originalPictureScan);
}

TEST(TestVideoPicture, SourceResourceLayoutIgnoresColorAndDisplayMetadata)
{
  VideoPicture current;
  current.iWidth = 1920;
  current.iHeight = 1080;
  current.iDisplayWidth = 1920;
  current.iDisplayHeight = 1080;
  current.sourceColorState.layout =
      MakeSourceLayout(KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES, 1920, 1080,
                       AV_PIX_FMT_YUV420P10LE, 3, 10, 16);
  VideoPicture proposed;
  proposed.SetParams(current);
  proposed.iDisplayWidth = 1280;
  proposed.iDisplayHeight = 720;
  proposed.color_space = AVCOL_SPC_BT2020_NCL;
  proposed.color_range = 1;
  proposed.color_primaries = AVCOL_PRI_BT2020;
  proposed.color_transfer = AVCOL_TRC_SMPTE2084;
  proposed.chroma_position = AVCHROMA_LOC_TOPLEFT;
  proposed.colorBits = 12;
  proposed.hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  proposed.hasDisplayMetadata = true;
  proposed.hasLightMetadata = true;
  proposed.sourceColorState.classification =
      KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  proposed.sourceColorState.layout.cropLeft = 4;
  proposed.sourceColorState.layout.visibleWidth = 1916;

  EXPECT_TRUE(current.HasSameSourceResourceLayout(proposed));
  EXPECT_FALSE(current.IsSameParams(proposed));
}

TEST(TestVideoPicture, SourceResourceLayoutDetectsPhysicalDifferences)
{
  VideoPicture current;
  current.iWidth = 1920;
  current.iHeight = 1080;
  current.sourceColorState.layout =
      MakeSourceLayout(KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES, 1920, 1080,
                       AV_PIX_FMT_YUV420P10LE, 3, 10, 16);

  VideoPicture proposed;
  proposed.SetParams(current);
  ++proposed.sourceColorState.layout.planeCount;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
  proposed.SetParams(current);
  proposed.sourceColorState.layout.pixelFormat = AV_PIX_FMT_NV12;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
  proposed.SetParams(current);
  ++proposed.sourceColorState.layout.storageDepth;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
  proposed.SetParams(current);
  ++proposed.iWidth;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
}


TEST(TestVideoPicture, ExecutionScanCanDivergeFromImmutableSource)
{
  VideoPicture picture;

  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, true);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);

  ASSERT_EQ(picture.sourceScanState.scan,
            KODI::VIDEO::VideoSourceScanType::INTERLACED);
  ASSERT_EQ(picture.executionScanState.scan,
            KODI::VIDEO::VideoSourceScanType::INTERLACED);

  picture.executionScanState =
      KODI::VIDEO::MakeProducerProgressiveVideoExecutionScanState();

  EXPECT_EQ(picture.sourceScanState.scan,
            KODI::VIDEO::VideoSourceScanType::INTERLACED);
  EXPECT_EQ(picture.sourceScanState.fieldOrder,
            KODI::VIDEO::VideoSourceFieldOrder::TOP_FIRST);
  EXPECT_EQ(picture.sourceScanState.scanOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::FRAME);

  EXPECT_EQ(picture.executionScanState.scan,
            KODI::VIDEO::VideoSourceScanType::PROGRESSIVE);
  EXPECT_EQ(picture.executionScanState.fieldOrder,
            KODI::VIDEO::VideoSourceFieldOrder::UNKNOWN);
  EXPECT_EQ(picture.executionScanState.scanOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::PRODUCER);
}

TEST(TestVideoPicture, ExecutionScanCopiesAndResetsExactly)
{
  VideoPicture source;
  source.executionScanState =
      KODI::VIDEO::MakeProducerProgressiveVideoExecutionScanState();

  VideoPicture copied;
  copied.CopyRef(source);

  EXPECT_EQ(copied.executionScanState.scan,
            source.executionScanState.scan);
  EXPECT_EQ(copied.executionScanState.fieldOrder,
            source.executionScanState.fieldOrder);
  EXPECT_EQ(copied.executionScanState.scanOrigin,
            source.executionScanState.scanOrigin);

  VideoPicture params;
  params.SetParams(source);

  EXPECT_EQ(params.executionScanState.scan,
            source.executionScanState.scan);
  EXPECT_EQ(params.executionScanState.fieldOrder,
            source.executionScanState.fieldOrder);
  EXPECT_EQ(params.executionScanState.scanOrigin,
            source.executionScanState.scanOrigin);

  params.ResetFrameMetadata();

  EXPECT_EQ(params.executionScanState.scan,
            KODI::VIDEO::VideoSourceScanType::UNKNOWN);
  EXPECT_EQ(params.executionScanState.fieldOrder,
            KODI::VIDEO::VideoSourceFieldOrder::UNKNOWN);
  EXPECT_EQ(params.executionScanState.scanOrigin,
            KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED);
}
