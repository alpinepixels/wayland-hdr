#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/VideoSourceCodedFormat.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

TEST(TestVideoSourceCodedFormat, CodecNormalizationIsIndependentOfProfile)
{
  const auto result = NormalizeVideoSourceCodedFormat(
      AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, AV_LEVEL_UNKNOWN);

  EXPECT_EQ(result.codec.value, "h264");
  EXPECT_EQ(result.codec.availability, VideoSourceFactAvailability::KNOWN);
  EXPECT_EQ(result.codec.origin, VideoSourceFactOrigin::STREAM);
}

TEST(TestVideoSourceCodedFormat, ProfileNormalizationUsesCanonicalNames)
{
  const auto result = NormalizeVideoSourceCodedFormat(
      AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, AV_LEVEL_UNKNOWN);

  EXPECT_EQ(result.codec.value, "hevc");
  EXPECT_EQ(result.profile.value, "main-10");
  EXPECT_EQ(result.profile.availability, VideoSourceFactAvailability::KNOWN);
  EXPECT_EQ(result.profile.origin, VideoSourceFactOrigin::STREAM);
}

TEST(TestVideoSourceCodedFormat, UnknownAndUnmappableProfilesRemainNonNumeric)
{
  const auto unknown = NormalizeVideoSourceCodedFormat(
      AV_CODEC_ID_H264, AV_PROFILE_UNKNOWN, AV_LEVEL_UNKNOWN);
  EXPECT_EQ(unknown.profile.availability, VideoSourceFactAvailability::NOT_OBSERVED);

  const auto unresolved = NormalizeVideoSourceCodedFormat(AV_CODEC_ID_H264, 9999,
                                                          AV_LEVEL_UNKNOWN);
  EXPECT_EQ(unresolved.profile.value, "");
  EXPECT_EQ(unresolved.profile.availability, VideoSourceFactAvailability::UNRESOLVED);
  EXPECT_NE(unresolved.profile.value, "9999");
}

TEST(TestVideoSourceCodedFormat, H264LevelNormalizationIsExact)
{
  const auto result = NormalizeVideoSourceCodedFormat(AV_CODEC_ID_H264, AV_PROFILE_UNKNOWN, 41);
  EXPECT_EQ(result.level.value, "4.1");
  EXPECT_EQ(result.level.availability, VideoSourceFactAvailability::KNOWN);
}

TEST(TestVideoSourceCodedFormat, H264LevelOnePointOneRemainsConservative)
{
  const auto result = NormalizeVideoSourceCodedFormat(AV_CODEC_ID_H264, AV_PROFILE_UNKNOWN, 11);
  EXPECT_EQ(result.level.value, "");
  EXPECT_EQ(result.level.availability, VideoSourceFactAvailability::UNRESOLVED);
  EXPECT_EQ(result.level.origin, VideoSourceFactOrigin::STREAM);
}

TEST(TestVideoSourceCodedFormat, HevcLevelNormalizationIsExact)
{
  const auto result = NormalizeVideoSourceCodedFormat(AV_CODEC_ID_HEVC, AV_PROFILE_UNKNOWN, 153);
  EXPECT_EQ(result.level.value, "5.1");
  EXPECT_EQ(result.level.availability, VideoSourceFactAvailability::KNOWN);
}

TEST(TestVideoSourceCodedFormat, HevcLevelSixPointTwoIsExact)
{
  const auto result = NormalizeVideoSourceCodedFormat(AV_CODEC_ID_HEVC, AV_PROFILE_UNKNOWN, 186);
  EXPECT_EQ(result.level.value, "6.2");
  EXPECT_EQ(result.level.availability, VideoSourceFactAvailability::KNOWN);
}

TEST(TestVideoSourceCodedFormat, UnknownCodecLevelIsUnresolved)
{
  const auto result = NormalizeVideoSourceCodedFormat(AV_CODEC_ID_AV1, AV_PROFILE_AV1_MAIN, 41);
  EXPECT_EQ(result.level.value, "");
  EXPECT_EQ(result.level.availability, VideoSourceFactAvailability::UNRESOLVED);
}

TEST(TestVideoSourceCodedFormat, ContainerFamiliesAreCanonicalized)
{
  const auto matroska = NormalizeVideoSourceContainerFormat("matroska,webm");
  EXPECT_EQ(matroska.value, "matroska-webm");
  EXPECT_EQ(matroska.origin, VideoSourceFactOrigin::DEMUXER);

  const auto mov = NormalizeVideoSourceContainerFormat("mov,mp4,m4a,3gp,3g2,mj2");
  EXPECT_EQ(mov.value, "iso-base-media");
  EXPECT_EQ(mov.origin, VideoSourceFactOrigin::DEMUXER);
  EXPECT_EQ(NormalizeVideoSourceContainerFormat("mov").value, "iso-base-media");
  EXPECT_EQ(NormalizeVideoSourceContainerFormat("mpegts").value, "mpeg-ts");
  EXPECT_EQ(NormalizeVideoSourceContainerFormat("avi").value, "avi");
  EXPECT_EQ(NormalizeVideoSourceContainerFormat("flv").value, "flv");
}

TEST(TestVideoSourceCodedFormat, UnknownAndManifestContainersDoNotClaimPhysicalFormat)
{
  const auto unknown = NormalizeVideoSourceContainerFormat("custom-format");
  EXPECT_EQ(unknown.value, "");
  EXPECT_EQ(unknown.availability, VideoSourceFactAvailability::UNRESOLVED);
  EXPECT_EQ(unknown.origin, VideoSourceFactOrigin::DEMUXER);

  const auto manifest = NormalizeVideoSourceContainerFormat("hls");
  EXPECT_EQ(manifest.value, "");
  EXPECT_EQ(manifest.availability, VideoSourceFactAvailability::UNRESOLVED);
  EXPECT_EQ(NormalizeVideoSourceContainerFormat("dash").availability,
            VideoSourceFactAvailability::UNRESOLVED);

  const auto notMatroska = NormalizeVideoSourceContainerFormat("not-matroska");
  EXPECT_EQ(notMatroska.value, "");
  EXPECT_EQ(notMatroska.availability, VideoSourceFactAvailability::UNRESOLVED);
}

TEST(TestVideoSourceCodedFormat, StreamInfoClearsAndCopiesCodedSnapshot)
{
  CDVDStreamInfo original;
  EXPECT_EQ(original.sourceCodedFormat.codec.availability,
            VideoSourceFactAvailability::NOT_OBSERVED);

  original.sourceCodedFormat = NormalizeVideoSourceCodedFormat(
      AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 153);
  CDVDStreamInfo copied{original};
  EXPECT_EQ(copied.sourceCodedFormat.codec.value, "hevc");
  EXPECT_EQ(copied.sourceCodedFormat.profile.value, "main-10");
  EXPECT_EQ(copied.sourceCodedFormat.level.value, "5.1");

  CDVDStreamInfo assigned;
  assigned = original;
  EXPECT_EQ(assigned.sourceCodedFormat.codec.value, original.sourceCodedFormat.codec.value);
  EXPECT_EQ(assigned.sourceCodedFormat.profile.value, original.sourceCodedFormat.profile.value);
  EXPECT_EQ(assigned.sourceCodedFormat.level.value, original.sourceCodedFormat.level.value);
}

TEST(TestVideoSourceCodedFormat, CodedSnapshotDoesNotChangeDecoderConfigurationEquality)
{
  CDVDStreamInfo left;
  CDVDStreamInfo right;
  left.codec = right.codec = AV_CODEC_ID_H264;
  left.type = right.type = StreamType::VIDEO;
  left.sourceCodedFormat = NormalizeVideoSourceCodedFormat(
      AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 41);
  right.sourceCodedFormat = {};

  EXPECT_TRUE(left.Equal(right, CDVDStreamInfo::COMPARE_ALL));
}
