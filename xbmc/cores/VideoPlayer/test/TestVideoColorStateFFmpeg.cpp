/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/VideoDecodedImageDescription.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoColorSemanticCandidate.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"

extern "C"
{
#include <libavutil/dovi_meta.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/mem.h>
#include <libavutil/video_enc_params.h>
}

#include <cstring>
#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
class FrameContext
{
public:
  FrameContext()
  {
    frame = av_frame_alloc();
    codec = avcodec_alloc_context3(nullptr);
    frame->width = 1920;
    frame->height = 1080;
    frame->format = AV_PIX_FMT_P010LE;
    codec->coded_width = 1920;
    codec->coded_height = 1088;
    codec->sw_pix_fmt = AV_PIX_FMT_P010LE;
  }

  ~FrameContext()
  {
    av_frame_free(&frame);
    avcodec_free_context(&codec);
  }

  void SetPq()
  {
    frame->color_primaries = AVCOL_PRI_BT2020;
    frame->color_trc = AVCOL_TRC_SMPTE2084;
    frame->colorspace = AVCOL_SPC_BT2020_NCL;
    frame->color_range = AVCOL_RANGE_MPEG;
    frame->chroma_location = AVCHROMA_LOC_LEFT;
  }

  AVFrame* frame{nullptr};
  AVCodecContext* codec{nullptr};
  CDVDStreamInfo stream;
};

AVFrameSideData* AddSideData(AVFrame& frame, AVFrameSideDataType type, size_t size)
{
  return av_frame_new_side_data(&frame, type, size);
}

void SetDoviConfig(CDVDStreamInfo& stream, uint8_t profile, uint8_t compatibilityId)
{
  stream.dovi.dv_profile = profile;
  stream.dovi.dv_level = 6;
  stream.dovi.dv_bl_signal_compatibility_id = compatibilityId;
  stream.dovi.bl_present_flag = 1;
  stream.dovi.rpu_present_flag = 1;
}

void AddRpu(AVFrame& frame, std::initializer_list<uint8_t> bytes)
{
  AVFrameSideData* sideData = AddSideData(frame, AV_FRAME_DATA_DOVI_RPU_BUFFER, bytes.size());
  ASSERT_NE(sideData, nullptr);
  std::copy(bytes.begin(), bytes.end(), sideData->data);
}

void AddValidHdr10Plus(AVFrame& frame, uint8_t countryCode = 0, uint8_t applicationVersion = 0)
{
  AVDynamicHDRPlus* metadata = av_dynamic_hdr_plus_create_side_data(&frame);
  ASSERT_NE(metadata, nullptr);
  metadata->itu_t_t35_country_code = countryCode;
  metadata->application_version = applicationVersion;
  metadata->num_windows = 1;
  metadata->targeted_system_display_maximum_luminance = {1000, 1};
  for (AVRational& maxScl : metadata->params[0].maxscl)
    maxScl = {0, 1};
  metadata->params[0].average_maxrgb = {0, 1};
  metadata->params[0].fraction_bright_pixels = {0, 1};
}

enum class DoviNlqMode
{
  NONE,
  NEUTRAL,
  ACTIVE,
  MALFORMED,
};

void AddParsedDoviMetadata(AVFrame& frame,
                           int64_t linearCoefficient = 2,
                           uint16_t maximumPq = 3079,
                           uint16_t averagePq = 1024,
                           bool residualDisabled = true,
                           DoviNlqMode nlqMode = DoviNlqMode::NONE,
                           uint8_t coefficientLog2Denominator = 1)
{
  size_t size = 0;
  AVDOVIMetadata* metadata = av_dovi_metadata_alloc(&size);
  ASSERT_NE(metadata, nullptr);
  const size_t baseSize = size;
  metadata = static_cast<AVDOVIMetadata*>(av_realloc_f(metadata, 1, size + sizeof(AVDOVIDmData)));
  ASSERT_NE(metadata, nullptr);
  std::memset(reinterpret_cast<uint8_t*>(metadata) + baseSize, 0, sizeof(AVDOVIDmData));
  metadata->ext_block_offset = baseSize;
  metadata->ext_block_size = sizeof(AVDOVIDmData);
  metadata->num_ext_blocks = 1;
  size += sizeof(AVDOVIDmData);
  AVDOVIRpuDataHeader* header = av_dovi_get_header(metadata);
  header->bl_bit_depth = 10;
  header->el_bit_depth = 10;
  header->vdr_bit_depth = 12;
  header->coef_log2_denom = coefficientLog2Denominator;
  header->disable_residual_flag = residualDisabled ? 1 : 0;
  AVDOVIDataMapping* mapping = av_dovi_get_mapping(metadata);
  mapping->nlq_method_idc = nlqMode == DoviNlqMode::NONE ? AV_DOVI_NLQ_NONE
                                                          : AV_DOVI_NLQ_LINEAR_DZ;
  if (nlqMode != DoviNlqMode::NONE)
  {
    mapping->num_x_partitions = 1;
    mapping->num_y_partitions = 1;
    mapping->nlq_pivots[0] = 1;
    mapping->nlq_pivots[1] = nlqMode == DoviNlqMode::MALFORMED ? 1 : 2;
    for (AVDOVINLQParams& component : mapping->nlq)
      component.vdr_in_max = UINT64_C(1) << coefficientLog2Denominator;
    if (nlqMode == DoviNlqMode::ACTIVE)
      mapping->nlq[1].linear_deadzone_slope = 1;
  }
  for (AVDOVIReshapingCurve& curve : mapping->curves)
  {
    curve.num_pivots = 2;
    curve.pivots[0] = 0;
    curve.pivots[1] = 1023;
    curve.mapping_idc[0] = AV_DOVI_MAPPING_POLYNOMIAL;
    curve.poly_order[0] = 1;
    curve.poly_coef[0][1] = linearCoefficient;
  }
  AVDOVIColorMetadata* color = av_dovi_get_color(metadata);
  color->dm_metadata_id = 7;
  color->scene_refresh_flag = 1;
  color->signal_eotf = 2084;
  color->signal_eotf_param0 = 11;
  color->signal_eotf_param1 = 22;
  color->signal_eotf_param2 = 33;
  color->signal_bit_depth = 12;
  color->signal_color_space = 9;
  color->signal_chroma_format = 1;
  color->signal_full_range_flag = 0;
  color->source_diagonal = 42;
  color->source_min_pq = 7;
  color->source_max_pq = 3079;
  AVDOVIDmData* level1 = av_dovi_get_ext(metadata, 0);
  level1->level = 1;
  level1->l1.max_pq = maximumPq;
  level1->l1.avg_pq = averagePq;
  for (AVRational& coefficient : color->ycc_to_rgb_matrix)
    coefficient = {0, 1};
  for (AVRational& coefficient : color->ycc_to_rgb_offset)
    coefficient = {0, 1};
  for (AVRational& coefficient : color->rgb_to_lms_matrix)
    coefficient = {0, 1};
  AVFrameSideData* sideData = AddSideData(frame, AV_FRAME_DATA_DOVI_METADATA, size);
  ASSERT_NE(sideData, nullptr);
  std::memcpy(sideData->data, metadata, size);
  av_free(metadata);
}
} // unnamed namespace


TEST(TestVideoColorStateFFmpeg,
     DecodedImageDescriptionPreserves422TwelveBitThreePlaneSemanticsWithoutBackend)
{
  auto source =
      KODI::VIDEO::BuildUnknownVideoSourceColorState(
          3840,
          2160,
          3840,
          2160,
          AV_PIX_FMT_YUV422P12LE);

  source.encoding.chromaLocation =
      AVCHROMA_LOC_LEFT;

  ASSERT_TRUE(source.IsStructurallyValid());

  const auto description =
      KODI::VIDEO::DescribeDecodedImage(
          source.layout);

  ASSERT_TRUE(description.has_value());
  ASSERT_TRUE(description->IsStructurallyValid());

  EXPECT_EQ(
      description->organization,
      KODI::VIDEO::VideoSourcePixelOrganization::YUV);

  EXPECT_TRUE(
      description->chromaSubsampling.applicable);

  EXPECT_EQ(
      description->chromaSubsampling.widthShift,
      1);

  EXPECT_EQ(
      description->chromaSubsampling.heightShift,
      0);

  EXPECT_EQ(
      description->packing.sampleDepth,
      12);

  EXPECT_EQ(
      description->packing.storageDepth,
      16);

  EXPECT_EQ(
      description->packing.bitShift,
      0);

  EXPECT_EQ(
      description->packing.alignment,
      KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED);

  ASSERT_EQ(
      description->planes.size(),
      3U);

  EXPECT_EQ(
      description->planes[0].width,
      3840U);

  EXPECT_EQ(
      description->planes[0].height,
      2160U);

  EXPECT_EQ(
      description->planes[1].width,
      1920U);

  EXPECT_EQ(
      description->planes[1].height,
      2160U);

  EXPECT_EQ(
      description->planes[2].width,
      1920U);

  EXPECT_EQ(
      description->planes[2].height,
      2160U);

  ASSERT_EQ(
      description->planes[0].componentCount,
      1);

  ASSERT_EQ(
      description->planes[1].componentCount,
      1);

  ASSERT_EQ(
      description->planes[2].componentCount,
      1);

  EXPECT_EQ(
      description->planes[0].components[0].semantic,
      KODI::VIDEO::VideoSourceComponentSemantic::LUMA);

  EXPECT_EQ(
      description->planes[1].components[0].semantic,
      KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_BLUE);

  EXPECT_EQ(
      description->planes[2].components[0].semantic,
      KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_RED);

  EXPECT_EQ(
      source.encoding.chromaLocation,
      AVCHROMA_LOC_LEFT);
}

TEST(TestVideoColorStateFFmpeg,
     DecodedImageDescriptionPreservesP012MemoryPackingWithoutBackend)
{
  const auto source =
      KODI::VIDEO::BuildUnknownVideoSourceColorState(
          1920,
          1080,
          1920,
          1080,
          AV_PIX_FMT_P012LE);

  ASSERT_TRUE(source.IsStructurallyValid());

  const auto description =
      KODI::VIDEO::DescribeDecodedImage(
          source.layout);

  ASSERT_TRUE(description.has_value());
  ASSERT_TRUE(description->IsStructurallyValid());

  EXPECT_EQ(
      description->packing.sampleDepth,
      12);

  EXPECT_EQ(
      description->packing.storageDepth,
      16);

  EXPECT_EQ(
      description->packing.bitShift,
      4);

  EXPECT_EQ(
      description->packing.alignment,
      KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED);

  ASSERT_EQ(
      description->planes.size(),
      2U);

  EXPECT_EQ(
      description->planes[0].width,
      1920U);

  EXPECT_EQ(
      description->planes[0].height,
      1080U);

  EXPECT_EQ(
      description->planes[1].width,
      960U);

  EXPECT_EQ(
      description->planes[1].height,
      540U);

  ASSERT_EQ(
      description->planes[0].componentCount,
      1);

  ASSERT_EQ(
      description->planes[1].componentCount,
      2);

  const auto& y =
      description->planes[0].components[0];

  EXPECT_EQ(
      y.semantic,
      KODI::VIDEO::VideoSourceComponentSemantic::LUMA);

  EXPECT_EQ(y.sampleDepth, 12);
  EXPECT_EQ(y.bitShift, 4);
  EXPECT_EQ(y.byteOffset, 0U);
  EXPECT_EQ(y.byteStep, 2U);

  const auto& cb =
      description->planes[1].components[0];

  const auto& cr =
      description->planes[1].components[1];

  EXPECT_EQ(
      cb.semantic,
      KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_BLUE);

  EXPECT_EQ(
      cr.semantic,
      KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_RED);

  EXPECT_EQ(cb.sampleDepth, 12);
  EXPECT_EQ(cr.sampleDepth, 12);

  EXPECT_EQ(cb.bitShift, 4);
  EXPECT_EQ(cr.bitShift, 4);

  EXPECT_EQ(cb.byteOffset, 0U);
  EXPECT_EQ(cr.byteOffset, 2U);

  EXPECT_EQ(cb.byteStep, 4U);
  EXPECT_EQ(cr.byteStep, 4U);
}

TEST(TestVideoColorStateFFmpeg, FrameColorFieldsOverrideCodecAndStreamDefaults)
{
  FrameContext input;
  input.SetPq();
  input.codec->color_primaries = AVCOL_PRI_BT709;
  input.codec->color_trc = AVCOL_TRC_BT709;
  input.codec->colorspace = AVCOL_SPC_BT709;
  input.codec->color_range = AVCOL_RANGE_JPEG;
  input.stream.colorPrimaries = AVCOL_PRI_BT470BG;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT2020);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE2084);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_BT2020_NCL);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.classification, VideoSourceClassification::HDR10);
}

TEST(TestVideoColorStateFFmpeg, CodecThenStreamFillOnlyUnspecifiedFrameFields)
{
  FrameContext input;
  input.codec->color_primaries = AVCOL_PRI_BT2020;
  input.codec->color_trc = AVCOL_TRC_UNSPECIFIED;
  input.codec->colorspace = AVCOL_SPC_BT2020_NCL;
  input.stream.colorTransferCharacteristic = AVCOL_TRC_SMPTE2084;
  input.stream.colorRange = AVCOL_RANGE_MPEG;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT2020);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE2084);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_BT2020_NCL);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::CODEC);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::STREAM);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::CODEC);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::STREAM);
}

TEST(TestVideoColorStateFFmpeg, ClassifiesPqHlgExplicitSdrAndInfersHdSdr)
{
  FrameContext input;
  input.SetPq();
  EXPECT_EQ(BuildVideoSourceColorState(*input.frame, *input.codec, input.stream).classification,
            VideoSourceClassification::HDR10);

  input.frame->color_trc = AVCOL_TRC_ARIB_STD_B67;
  EXPECT_EQ(BuildVideoSourceColorState(*input.frame, *input.codec, input.stream).classification,
            VideoSourceClassification::HLG);

  input.frame->color_trc = AVCOL_TRC_BT709;
  EXPECT_EQ(BuildVideoSourceColorState(*input.frame, *input.codec, input.stream).classification,
            VideoSourceClassification::SDR);

  input.frame->color_primaries = AVCOL_PRI_UNSPECIFIED;
  input.frame->color_trc = AVCOL_TRC_UNSPECIFIED;
  input.frame->colorspace = AVCOL_SPC_UNSPECIFIED;
  input.frame->color_range = AVCOL_RANGE_UNSPECIFIED;
  input.codec->color_primaries = AVCOL_PRI_UNSPECIFIED;
  input.codec->color_trc = AVCOL_TRC_UNSPECIFIED;
  input.codec->colorspace = AVCOL_SPC_UNSPECIFIED;
  input.codec->color_range = AVCOL_RANGE_UNSPECIFIED;
  input.stream.colorPrimaries = AVCOL_PRI_UNSPECIFIED;
  input.stream.colorTransferCharacteristic = AVCOL_TRC_UNSPECIFIED;
  input.stream.colorSpace = AVCOL_SPC_UNSPECIFIED;
  input.stream.colorRange = AVCOL_RANGE_UNSPECIFIED;
  const VideoSourceColorState inferred =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(inferred.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(inferred.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(inferred.encoding.transfer, AVCOL_TRC_BT709);
  EXPECT_EQ(inferred.encoding.matrix, AVCOL_SPC_BT709);
  EXPECT_EQ(inferred.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(inferred.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_HD_SDR);
  EXPECT_EQ(inferred.encodingProvenance.transfer, VideoColorFactOrigin::INFERRED_HD_SDR);
  EXPECT_EQ(inferred.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_HD_SDR);
  EXPECT_EQ(inferred.encodingProvenance.range, VideoColorFactOrigin::DEFAULTED_YUV_RANGE);
}

TEST(TestVideoColorStateFFmpeg, InfersUnspecified525LineSdAsBt601)
{
  FrameContext input;
  input.frame->width = 720;
  input.frame->height = 480;
  input.codec->coded_width = 720;
  input.codec->coded_height = 480;
  input.codec->sw_pix_fmt = AV_PIX_FMT_NV12;
  input.frame->format = AV_PIX_FMT_NV12;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_SMPTE170M);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE170M);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_SMPTE170M);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_SD_525);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::INFERRED_SD_525);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_SD_525);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::DEFAULTED_YUV_RANGE);
}

TEST(TestVideoColorStateFFmpeg, InfersUnspecified625LineSdAsBt601)
{
  FrameContext input;
  input.frame->width = 720;
  input.frame->height = 576;
  input.codec->coded_width = 720;
  input.codec->coded_height = 576;
  input.codec->sw_pix_fmt = AV_PIX_FMT_NV12;
  input.frame->format = AV_PIX_FMT_NV12;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT470BG);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE170M);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_BT470BG);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_SD_625);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::INFERRED_SD_625);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_SD_625);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::DEFAULTED_YUV_RANGE);
}

TEST(TestVideoColorStateFFmpeg, NonStandardUnspecifiedSdUsesGenericYuvFallback)
{
  FrameContext input;
  input.frame->width = 960;
  input.frame->height = 540;
  input.codec->coded_width = 960;
  input.codec->coded_height = 540;
  input.codec->sw_pix_fmt = AV_PIX_FMT_NV12;
  input.frame->format = AV_PIX_FMT_NV12;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_BT709);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_SMPTE170M);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::DEFAULTED_YUV_RANGE);
}

TEST(TestVideoColorStateFFmpeg, InfersNonCanonicalSd23976As525ByCadence)
{
  FrameContext input;
  input.frame->width = 624;
  input.frame->height = 352;
  input.codec->coded_width = 624;
  input.codec->coded_height = 352;
  input.codec->sw_pix_fmt = AV_PIX_FMT_YUV420P;
  input.frame->format = AV_PIX_FMT_YUV420P;
  input.stream.fpsrate = 24000;
  input.stream.fpsscale = 1001;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_SMPTE170M);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE170M);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_SMPTE170M);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries,
            VideoColorFactOrigin::INFERRED_SD_525_CADENCE);
  EXPECT_EQ(state.encodingProvenance.transfer,
            VideoColorFactOrigin::INFERRED_SD_525_CADENCE);
  EXPECT_EQ(state.encodingProvenance.matrix,
            VideoColorFactOrigin::INFERRED_SD_525_CADENCE);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::DEFAULTED_YUV_RANGE);
}

TEST(TestVideoColorStateFFmpeg, InfersNonCanonicalSd25As625ByCadence)
{
  FrameContext input;
  input.frame->width = 624;
  input.frame->height = 352;
  input.codec->coded_width = 624;
  input.codec->coded_height = 352;
  input.codec->sw_pix_fmt = AV_PIX_FMT_YUV420P;
  input.frame->format = AV_PIX_FMT_YUV420P;
  input.stream.fpsrate = 25;
  input.stream.fpsscale = 1;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT470BG);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE170M);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_BT470BG);
  EXPECT_EQ(state.encodingProvenance.primaries,
            VideoColorFactOrigin::INFERRED_SD_625_CADENCE);
  EXPECT_EQ(state.encodingProvenance.transfer,
            VideoColorFactOrigin::INFERRED_SD_625_CADENCE);
  EXPECT_EQ(state.encodingProvenance.matrix,
            VideoColorFactOrigin::INFERRED_SD_625_CADENCE);
}

TEST(TestVideoColorStateFFmpeg, NonCanonicalSdExact24UsesGenericYuvFallback)
{
  FrameContext input;
  input.frame->width = 624;
  input.frame->height = 352;
  input.codec->coded_width = 624;
  input.codec->coded_height = 352;
  input.codec->sw_pix_fmt = AV_PIX_FMT_YUV420P;
  input.frame->format = AV_PIX_FMT_YUV420P;
  input.stream.fpsrate = 24;
  input.stream.fpsscale = 1;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_BT709);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_SMPTE170M);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
}

TEST(TestVideoColorStateFFmpeg, NonCanonicalSdVfrSkipsCadenceAndUsesGenericYuvFallback)
{
  FrameContext input;
  input.frame->width = 624;
  input.frame->height = 352;
  input.codec->coded_width = 624;
  input.codec->coded_height = 352;
  input.codec->sw_pix_fmt = AV_PIX_FMT_YUV420P;
  input.frame->format = AV_PIX_FMT_YUV420P;
  input.stream.fpsrate = 24000;
  input.stream.fpsscale = 1001;
  input.stream.vfr = true;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_SMPTE170M);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
}

TEST(TestVideoColorStateFFmpeg, GenericYuvFallbackPreservesExplicitFacts)
{
  FrameContext input;
  input.frame->width = 960;
  input.frame->height = 540;
  input.codec->coded_width = 960;
  input.codec->coded_height = 540;
  input.codec->sw_pix_fmt = AV_PIX_FMT_YUV420P;
  input.frame->format = AV_PIX_FMT_YUV420P;
  input.frame->color_primaries = AVCOL_PRI_BT470BG;
  input.frame->color_trc = AVCOL_TRC_BT709;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT470BG);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_BT709);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_SMPTE170M);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_GENERIC_YUV);
}

TEST(TestVideoColorStateFFmpeg, CanonicalSdRasterWinsOverContraryCadence)
{
  FrameContext input;
  input.frame->width = 720;
  input.frame->height = 480;
  input.codec->coded_width = 720;
  input.codec->coded_height = 480;
  input.codec->sw_pix_fmt = AV_PIX_FMT_NV12;
  input.frame->format = AV_PIX_FMT_NV12;
  input.stream.fpsrate = 25;
  input.stream.fpsscale = 1;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_SMPTE170M);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_SMPTE170M);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_SD_525);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_SD_525);
}

TEST(TestVideoColorStateFFmpeg, Explicit625LineSdrFillsOnlyCompatibleMissingFacts)
{
  FrameContext input;
  input.frame->width = 720;
  input.frame->height = 576;
  input.codec->coded_width = 720;
  input.codec->coded_height = 576;
  input.codec->sw_pix_fmt = AV_PIX_FMT_NV12;
  input.frame->format = AV_PIX_FMT_NV12;
  input.frame->color_trc = AVCOL_TRC_SMPTE170M;
  input.frame->color_range = AVCOL_RANGE_MPEG;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT470BG);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE170M);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_BT470BG);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_SD_625);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_SD_625);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::FRAME);
}

TEST(TestVideoColorStateFFmpeg, IncompatibleExplicitSdPrimariesPreventFamilyInference)
{
  FrameContext input;
  input.frame->width = 720;
  input.frame->height = 576;
  input.codec->coded_width = 720;
  input.codec->coded_height = 576;
  input.codec->sw_pix_fmt = AV_PIX_FMT_NV12;
  input.frame->format = AV_PIX_FMT_NV12;
  input.frame->color_primaries = AVCOL_PRI_BT709;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::UNKNOWN);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_UNSPECIFIED);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_UNSPECIFIED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::UNRESOLVED);
}

TEST(TestVideoColorStateFFmpeg, StaticHdrEvidencePreventsHdSdrInference)
{
  FrameContext input;
  input.stream.contentLightMetadata =
      std::make_shared<AVContentLightMetadata>(AVContentLightMetadata{1000, 400});

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::UNKNOWN);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_UNSPECIFIED);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::UNRESOLVED);
}

TEST(TestVideoColorStateFFmpeg, ExplicitHdSdrFillsOnlyMissingBt709CompatibleFacts)
{
  FrameContext input;
  input.frame->color_trc = AVCOL_TRC_BT709;
  input.frame->color_range = AVCOL_RANGE_UNSPECIFIED;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_BT709);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_BT709);
  EXPECT_EQ(state.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::INFERRED_HD_SDR);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::FRAME);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::INFERRED_HD_SDR);
  EXPECT_EQ(state.encodingProvenance.range, VideoColorFactOrigin::DEFAULTED_YUV_RANGE);
}

TEST(TestVideoColorStateFFmpeg, InferredHdSdrFormattingExposesProvenance)
{
  FrameContext input;
  const std::string formatted =
      ToString(BuildVideoSourceColorState(*input.frame, *input.codec, input.stream));
  EXPECT_NE(formatted.find("source=SDR"), std::string::npos);
  EXPECT_NE(formatted.find("prim=1(INFERRED_HD_SDR)"), std::string::npos);
  EXPECT_NE(formatted.find("trc=1(INFERRED_HD_SDR)"), std::string::npos);
  EXPECT_NE(formatted.find("matrix=1(INFERRED_HD_SDR)"), std::string::npos);
  EXPECT_NE(formatted.find("range=LIMITED(DEFAULTED_YUV_RANGE)"), std::string::npos);
}

TEST(TestVideoColorStateFFmpeg, ClassifiesDolbyVisionProfilesAndMissingRpu)
{
  FrameContext input;
  input.SetPq();

  SetDoviConfig(input.stream, 5, 0);
  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility, DolbyVisionBaseLayerCompatibility::UNPROVEN);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::ABSENT);
  EXPECT_FALSE(state.HasUsableDynamicMetadata());

  SetDoviConfig(input.stream, 8, 1);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility,
            DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE);

  SetDoviConfig(input.stream, 7, 0);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_7);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility,
            DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE);

  SetDoviConfig(input.stream, 8, 4);
  input.frame->color_trc = AVCOL_TRC_ARIB_STD_B67;
  input.codec->color_trc = AVCOL_TRC_ARIB_STD_B67;
  input.stream.colorTransferCharacteristic = AVCOL_TRC_ARIB_STD_B67;
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_8_4);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility,
            DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE);
  EXPECT_TRUE(state.IsStructurallyValid());

  input.frame->color_trc = AVCOL_TRC_SMPTE2084;
  input.codec->color_trc = AVCOL_TRC_SMPTE2084;
  input.stream.colorTransferCharacteristic = AVCOL_TRC_SMPTE2084;
  SetDoviConfig(input.stream, 8, 2);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_UNSUPPORTED);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility,
            DolbyVisionBaseLayerCompatibility::UNPROVEN);

  SetDoviConfig(input.stream, 9, 0);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_UNSUPPORTED);
}

TEST(TestVideoColorStateFFmpeg, ParsedProfile10MappingIsTransportableWithoutRawRpu)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 10, 1);
  input.stream.dovi.dv_version_major = 1;
  input.stream.dovi.dv_version_minor = 1;
  AddParsedDoviMetadata(*input.frame);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);

  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_10);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->profile, 10);
  EXPECT_EQ(state.dolbyVision->compatibilityId, 1);
  EXPECT_EQ(state.dolbyVision->versionMajor, 1);
  EXPECT_EQ(state.dolbyVision->versionMinor, 1);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility,
            DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE);

  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::ABSENT);
  EXPECT_FALSE(state.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata());

  EXPECT_TRUE(state.dolbyVisionReshape.IsComplete());
  EXPECT_TRUE(state.dolbyVisionLuminance.present);
  EXPECT_TRUE(state.IsStructurallyValid());

  // Parsed mapping transport does not fabricate ownership of raw RPU bytes.
  EXPECT_FALSE(state.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, PreservesDolbyVisionSignalMetadataAsOwnedSourceFacts)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddParsedDoviMetadata(*input.frame);

  const auto state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_EQ(state.dolbyVisionSignal.status, DolbyVisionSignalStatus::COMPLETE);
  EXPECT_EQ(state.dolbyVisionSignal.dmMetadataId, 7);
  EXPECT_EQ(state.dolbyVisionSignal.sceneRefreshFlag, 1);
  EXPECT_EQ(state.dolbyVisionSignal.signalEotf, 2084);
  EXPECT_EQ(state.dolbyVisionSignal.signalEotfParam0, 11);
  EXPECT_EQ(state.dolbyVisionSignal.signalEotfParam1, 22);
  EXPECT_EQ(state.dolbyVisionSignal.signalEotfParam2, 33U);
  EXPECT_EQ(state.dolbyVisionSignal.signalBitDepth, 12);
  EXPECT_EQ(state.dolbyVisionSignal.signalColorSpace, 9);
  EXPECT_EQ(state.dolbyVisionSignal.signalChromaFormat, 1);
  EXPECT_EQ(state.dolbyVisionSignal.sourceDiagonal, 42);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_SMPTE2084);

  auto copy = state;
  copy.dolbyVisionSignal.signalEotf = 2085;
  EXPECT_EQ(state.dolbyVisionSignal.signalEotf, 2084);

  av_frame_remove_side_data(input.frame, AV_FRAME_DATA_DOVI_METADATA);
  av_frame_remove_side_data(input.frame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
  const auto absent = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(absent.dolbyVisionSignal.status, DolbyVisionSignalStatus::ABSENT);
}

TEST(TestVideoColorStateFFmpeg, Profile5KeepsUnspecifiedConventionalEncodingWithDolbyFacts)
{
  FrameContext input;
  SetDoviConfig(input.stream, 5, 0);
  input.frame->color_primaries = AVCOL_PRI_UNSPECIFIED;
  input.frame->color_trc = AVCOL_TRC_UNSPECIFIED;
  input.frame->colorspace = AVCOL_SPC_UNSPECIFIED;
  input.codec->color_primaries = AVCOL_PRI_UNSPECIFIED;
  input.codec->color_trc = AVCOL_TRC_UNSPECIFIED;
  input.codec->colorspace = AVCOL_SPC_UNSPECIFIED;
  input.stream.colorPrimaries = AVCOL_PRI_UNSPECIFIED;
  input.stream.colorTransferCharacteristic = AVCOL_TRC_UNSPECIFIED;
  input.stream.colorSpace = AVCOL_SPC_UNSPECIFIED;
  AddRpu(*input.frame, {1, 2, 3});
  AddParsedDoviMetadata(*input.frame);

  const auto state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVisionSignal.status, DolbyVisionSignalStatus::COMPLETE);
  EXPECT_EQ(state.encoding.primaries, AVCOL_PRI_UNSPECIFIED);
  EXPECT_EQ(state.encoding.transfer, AVCOL_TRC_UNSPECIFIED);
  EXPECT_EQ(state.encoding.matrix, AVCOL_SPC_UNSPECIFIED);
  EXPECT_EQ(state.encodingProvenance.primaries, VideoColorFactOrigin::UNRESOLVED);
  EXPECT_EQ(state.encodingProvenance.transfer, VideoColorFactOrigin::UNRESOLVED);
  EXPECT_EQ(state.encodingProvenance.matrix, VideoColorFactOrigin::UNRESOLVED);
  EXPECT_TRUE(state.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, BaseLayerCompatibilityRequiresCompleteNormalizedContract)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 8, 1);

  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility,
            DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE);

  input.frame->color_primaries = AVCOL_PRI_BT709;
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility, DolbyVisionBaseLayerCompatibility::UNPROVEN);

  input.frame->color_primaries = AVCOL_PRI_BT2020;
  input.stream.dovi.el_present_flag = 1;
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility, DolbyVisionBaseLayerCompatibility::UNPROVEN);
}

TEST(TestVideoColorStateFFmpeg, Profile7ActiveNlqRetainsProvenHdr10BaseWithRequiredResidual)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 7, 0);
  input.stream.dovi.el_present_flag = 1;
  AddParsedDoviMetadata(*input.frame, 2, 3079, 1024, false, DoviNlqMode::ACTIVE);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);

  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_7);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_TRUE(state.dolbyVision->baseLayerPresent);
  EXPECT_TRUE(state.dolbyVision->enhancementLayerPresent);
  EXPECT_EQ(state.dolbyVision->residualRequirement,
            DolbyVisionResidualRequirement::REQUIRED);
  EXPECT_EQ(state.dolbyVision->baseLayerCompatibility,
            DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE);
  EXPECT_TRUE(state.dolbyVisionReshape.IsComplete());
  EXPECT_FALSE(state.dolbyVisionReshape.residualDisabled);
  EXPECT_TRUE(state.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, Profile7NeutralNlqIsMelNotResidualFEL)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 7, 0);
  input.stream.dovi.el_present_flag = 1;
  AddParsedDoviMetadata(*input.frame, 2, 3079, 1024, false, DoviNlqMode::NEUTRAL, 23);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);

  ASSERT_TRUE(state.dolbyVision);
  EXPECT_EQ(state.dolbyVision->residualRequirement, DolbyVisionResidualRequirement::NONE);
  EXPECT_TRUE(state.dolbyVisionReshape.hasNlq);
  EXPECT_FALSE(state.dolbyVisionReshape.residualDisabled);
  EXPECT_FALSE(RequiresDolbyVisionResidualReconstruction(state.dolbyVisionReshape));
  EXPECT_TRUE(state.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, Profile7ResidualRequirementSurvivesPicturePublication)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 7, 0);
  input.stream.dovi.el_present_flag = 1;
  AddParsedDoviMetadata(*input.frame, 2, 3079, 1024, false, DoviNlqMode::ACTIVE);

  const auto source = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(source.dolbyVision);
  ASSERT_EQ(source.dolbyVision->residualRequirement,
            DolbyVisionResidualRequirement::REQUIRED);

  VideoPicture picture;
  picture.sourceColorState = source;
  ASSERT_TRUE(picture.sourceColorState.dolbyVision);
  EXPECT_EQ(picture.sourceColorState.dolbyVision->residualRequirement,
            DolbyVisionResidualRequirement::REQUIRED);
  EXPECT_TRUE(RequiresDolbyVisionResidualReconstruction(
      picture.sourceColorState.dolbyVisionReshape));
}

TEST(TestVideoColorStateFFmpeg, Profile7MissingOrMalformedNlqCannotInventResidualFEL)
{
  FrameContext missing;
  missing.SetPq();
  SetDoviConfig(missing.stream, 7, 0);
  missing.stream.dovi.el_present_flag = 1;
  AddParsedDoviMetadata(*missing.frame, 2, 3079, 1024, false, DoviNlqMode::NONE);
  const auto missingState =
      BuildVideoSourceColorState(*missing.frame, *missing.codec, missing.stream);
  ASSERT_TRUE(missingState.dolbyVision);
  EXPECT_EQ(missingState.dolbyVision->residualRequirement, DolbyVisionResidualRequirement::NONE);
  EXPECT_FALSE(RequiresDolbyVisionResidualReconstruction(missingState.dolbyVisionReshape));

  FrameContext malformed;
  malformed.SetPq();
  SetDoviConfig(malformed.stream, 7, 0);
  malformed.stream.dovi.el_present_flag = 1;
  AddParsedDoviMetadata(*malformed.frame, 2, 3079, 1024, false, DoviNlqMode::MALFORMED);
  const auto malformedState =
      BuildVideoSourceColorState(*malformed.frame, *malformed.codec, malformed.stream);
  ASSERT_TRUE(malformedState.dolbyVision);
  EXPECT_EQ(malformedState.dolbyVision->residualRequirement,
            DolbyVisionResidualRequirement::NONE);
  EXPECT_EQ(malformedState.dolbyVisionReshape.status, DolbyVisionReshapeStatus::INVALID);
  EXPECT_FALSE(RequiresDolbyVisionResidualReconstruction(malformedState.dolbyVisionReshape));
}

TEST(TestVideoColorStateFFmpeg, ReusedPictureTransitionsFromDoviToHdr10ThenSdr)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddRpu(*input.frame, {1, 2, 3});

  VideoPicture picture;
  picture.sourceColorState = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_EQ(picture.sourceColorState.classification,
            VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  ASSERT_TRUE(picture.sourceColorState.dynamicMetadata.dolbyVisionRpu.sideDataPresent);

  picture.ResetFrameMetadata();
  input.stream.dovi = {};
  av_frame_remove_side_data(input.frame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
  picture.sourceColorState = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(picture.sourceColorState.classification, VideoSourceClassification::HDR10);
  EXPECT_EQ(picture.sourceColorState.dynamicMetadata.dolbyVisionRpu.status,
            DynamicMetadataStatus::ABSENT);

  picture.ResetFrameMetadata();
  input.frame->color_primaries = AVCOL_PRI_BT709;
  input.frame->color_trc = AVCOL_TRC_BT709;
  input.frame->colorspace = AVCOL_SPC_BT709;
  input.frame->format = AV_PIX_FMT_NV12;
  picture.sourceColorState = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(picture.sourceColorState.classification, VideoSourceClassification::SDR);
  EXPECT_FALSE(picture.sourceColorState.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, OwnsRpuAndRejectsTruncatedParsedDoviMetadata)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddRpu(*input.frame, {1, 2, 3});
  AVFrameSideData* malformed = AddSideData(*input.frame, AV_FRAME_DATA_DOVI_METADATA, 1);
  ASSERT_NE(malformed, nullptr);
  malformed->data[0] = 0xaa;

  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::MALFORMED);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.payload, (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_FALSE(state.HasUsableDynamicMetadata());

  input.frame->side_data[0]->data[0] = 9;
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.payload.front(), 1);
}

TEST(TestVideoColorStateFFmpeg, TruncatedDoviMetadataWithoutRpuRemainsMalformed)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AVFrameSideData* malformed = AddSideData(*input.frame, AV_FRAME_DATA_DOVI_METADATA, 1);
  ASSERT_NE(malformed, nullptr);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::MALFORMED);
  EXPECT_TRUE(state.dynamicMetadata.dolbyVisionRpu.sideDataPresent);
  EXPECT_FALSE(state.HasUsableDynamicMetadata());
  EXPECT_TRUE(state.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, FfmpegParsedHdr10PlusIsOwnedAndAbsentOnFollowingFrame)
{
  FrameContext input;
  input.SetPq();
  AddValidHdr10Plus(*input.frame);

  VideoSourceColorState withMetadata =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_EQ(withMetadata.classification, VideoSourceClassification::HDR10_PLUS);
  ASSERT_TRUE(withMetadata.dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata());
  ASSERT_FALSE(withMetadata.dynamicMetadata.hdr10Plus.payload.empty());
  const uint8_t ownedFirstByte = withMetadata.dynamicMetadata.hdr10Plus.payload.front();

  av_frame_remove_side_data(input.frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
  VideoSourceColorState withoutMetadata =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(withoutMetadata.classification, VideoSourceClassification::HDR10);
  EXPECT_EQ(withoutMetadata.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::ABSENT);
  EXPECT_EQ(withMetadata.dynamicMetadata.hdr10Plus.payload.front(), ownedFirstByte);
}

TEST(TestVideoColorStateFFmpeg, CurrentFfmpegHdr10PlusApplicationVersionOneIsValid)
{
  FrameContext input;
  input.SetPq();
  AddValidHdr10Plus(*input.frame, 0, 1);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);

  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::VALID);
  EXPECT_EQ(state.classification, VideoSourceClassification::HDR10_PLUS);
  EXPECT_TRUE(state.dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, FfmpegParsedHdr10PlusReachesPolicyAndCandidate)
{
  FrameContext input;
  input.SetPq();
  AddValidHdr10Plus(*input.frame);

  const VideoSourceColorState source =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);

  VideoColorPolicySnapshots snapshots;
  snapshots.renderer.generation = 11;
  snapshots.renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  snapshots.renderer.hdr10Plus = Hdr10PlusCapability::PROCESS;
  snapshots.renderer.pqToneMapping = true;
  snapshots.display.generation = 12;
  snapshots.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.display.hdrOutputRouteEnabled = true;
  snapshots.display.pqBt2020 = true;
  snapshots.display.peakLuminanceNits = 1000.0F;
  snapshots.display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  snapshots.settings.generation = 13;
  snapshots.settings.toneMapMethod = VideoToneMapMethod::REINHARD;

  const VideoColorPolicyResult policy = ResolveVideoColorPolicy(
      {source, SourceScanMode::PROGRESSIVE}, snapshots.renderer, snapshots.display,
      snapshots.settings);
  ASSERT_EQ(policy.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(policy.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(policy.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);

  const VideoColorSemanticCandidate candidate = BuildVideoColorSemanticCandidate(
      {1, 2, 3}, {1, 4}, source, snapshots, policy, 3);
  EXPECT_EQ(candidate.status, VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE);
  EXPECT_EQ(candidate.source.classification, VideoSourceClassification::HDR10_PLUS);
  EXPECT_EQ(candidate.source.hdr10Plus, DynamicMetadataStatus::VALID);
  EXPECT_EQ(candidate.policy.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(candidate.policy.desiredOutput.outputSignal.decision,
            OutputStaticMetadataDecision::OMIT);
}

TEST(TestVideoColorStateFFmpeg, ExplicitHdr10PlusCountryCodeRemainsAccepted)
{
  FrameContext input;
  input.SetPq();
  AddValidHdr10Plus(*input.frame, 0xb5);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::HDR10_PLUS);
  EXPECT_TRUE(state.dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, UnsupportedHdr10PlusCountryCodeIsRetainedAsUnsupported)
{
  FrameContext input;
  input.SetPq();
  AddValidHdr10Plus(*input.frame, 0x44);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::HDR10);
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::UNSUPPORTED);
  EXPECT_FALSE(state.dynamicMetadata.hdr10Plus.payload.empty());
  EXPECT_FALSE(state.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, TruncatedHdr10PlusIsMalformedAndNotUsable)
{
  FrameContext input;
  input.SetPq();
  AVFrameSideData* malformed = AddSideData(*input.frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS, 2);
  ASSERT_NE(malformed, nullptr);
  malformed->data[0] = 0xde;
  malformed->data[1] = 0xad;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::HDR10);
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::MALFORMED);
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.payload, (std::vector<uint8_t>{0xde, 0xad}));
  EXPECT_FALSE(state.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, UnknownHdr10PlusApplicationIsRetainedAsUnsupported)
{
  FrameContext input;
  input.SetPq();
  AddValidHdr10Plus(*input.frame);
  auto* metadata = reinterpret_cast<AVDynamicHDRPlus*>(
      av_frame_get_side_data(input.frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS)->data);
  metadata->application_version = 2;

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::HDR10);
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::UNSUPPORTED);
  EXPECT_FALSE(state.dynamicMetadata.hdr10Plus.payload.empty());
  EXPECT_FALSE(state.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, StaticMetadataUsesFrameThenStreamAndPreservesAbsence)
{
  FrameContext input;
  input.SetPq();
  input.stream.contentLightMetadata =
      std::make_shared<AVContentLightMetadata>(AVContentLightMetadata{1000, 400});

  AVFrameSideData* light =
      AddSideData(*input.frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL, sizeof(AVContentLightMetadata));
  ASSERT_NE(light, nullptr);
  auto* frameLight = reinterpret_cast<AVContentLightMetadata*>(light->data);
  *frameLight = {4000, 1000};

  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(state.staticMetadata.contentLight);
  EXPECT_EQ(state.staticMetadata.contentLight->maxCll, 4000U);

  av_frame_remove_side_data(input.frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(state.staticMetadata.contentLight);
  EXPECT_EQ(state.staticMetadata.contentLight->maxCll, 1000U);

  input.stream.contentLightMetadata.reset();
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_FALSE(state.staticMetadata.contentLight);
}

TEST(TestVideoColorStateFFmpeg, PartialMasteringMetadataIsCopiedExactly)
{
  FrameContext input;
  input.SetPq();
  AVFrameSideData* sideData = AddSideData(*input.frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA,
                                          sizeof(AVMasteringDisplayMetadata));
  ASSERT_NE(sideData, nullptr);
  auto* mastering = reinterpret_cast<AVMasteringDisplayMetadata*>(sideData->data);
  *mastering = {};
  mastering->has_luminance = 1;
  mastering->min_luminance = {1, 10000};
  mastering->max_luminance = {1000, 1};

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(state.staticMetadata.masteringDisplay);
  EXPECT_FALSE(state.staticMetadata.masteringDisplay->primaries);
  ASSERT_TRUE(state.staticMetadata.masteringDisplay->luminance);
  EXPECT_EQ(state.staticMetadata.masteringDisplay->luminance->minimum.numerator, 1);
  EXPECT_EQ(state.staticMetadata.masteringDisplay->luminance->minimum.denominator, 10000);
}

TEST(TestVideoColorStateFFmpeg, LayoutUsesVisibleCodedAndNormalizedSoftwareFormats)
{
  FrameContext input;
  input.frame->width = 1918;
  input.frame->height = 1080;
  input.codec->coded_width = 1920;
  input.codec->coded_height = 1088;
  input.frame->format = AV_PIX_FMT_NV12;

  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.layout.visibleWidth, 1918U);
  EXPECT_EQ(state.layout.codedWidth, 1920U);
  EXPECT_EQ(state.layout.codedHeight, 1088U);
  EXPECT_EQ(state.layout.pixelFormat, AV_PIX_FMT_NV12);
  EXPECT_EQ(state.layout.planeCount, 2);
  EXPECT_EQ(state.layout.sampleDepth, 8);
  EXPECT_EQ(state.layout.storageDepth, 8);

  input.frame->format = AV_PIX_FMT_P010LE;
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.layout.pixelFormat, AV_PIX_FMT_P010LE);
  EXPECT_EQ(state.layout.sampleDepth, 10);
  EXPECT_EQ(state.layout.storageDepth, 16);
}

TEST(TestVideoColorStateFFmpeg, ActualFrameFormatOverridesEarlierDecoderResourceFormat)
{
  FrameContext input;

  // Model a decoder that originally exposed P012 but whose actual frame
  // reaching the renderer has been converted to P010.
  input.frame->format = AV_PIX_FMT_P010LE;
  input.codec->sw_pix_fmt = AV_PIX_FMT_P012LE;

  EXPECT_EQ(ResolveNormalizedResourceFormat(
                *input.frame, *input.codec, AV_PIX_FMT_P012LE),
            AV_PIX_FMT_P010LE);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(
          *input.frame, *input.codec, input.stream, AV_PIX_FMT_P012LE);

  EXPECT_EQ(state.layout.pixelFormat, AV_PIX_FMT_P010LE);
  EXPECT_EQ(state.layout.sampleDepth, 10);
  EXPECT_EQ(state.layout.storageDepth, 16);
  EXPECT_EQ(state.layout.packing.sampleDepth, 10);
  EXPECT_EQ(state.layout.packing.storageDepth, 16);
  EXPECT_EQ(state.layout.packing.bitShift, 6);
}

TEST(TestVideoColorStateFFmpeg, OpaqueHardwareWrapperUsesExplicitProducerFormatBeforeCodecFallback)
{
  FrameContext input;

  input.frame->format = AV_PIX_FMT_VAAPI;
  input.codec->sw_pix_fmt = AV_PIX_FMT_P010LE;

  EXPECT_EQ(ResolveNormalizedResourceFormat(
                *input.frame, *input.codec, AV_PIX_FMT_P012LE),
            AV_PIX_FMT_P012LE);
}

TEST(TestVideoColorStateFFmpeg, HardwareWrapperUsesUnderlyingFormatAndNeverGuesses)
{
  FrameContext input;
  input.frame->format = AV_PIX_FMT_VAAPI;
  input.codec->sw_pix_fmt = AV_PIX_FMT_P010LE;
  EXPECT_EQ(ResolveNormalizedResourceFormat(*input.frame, *input.codec), AV_PIX_FMT_P010LE);

  input.codec->sw_pix_fmt = AV_PIX_FMT_NONE;
  EXPECT_EQ(ResolveNormalizedResourceFormat(*input.frame, *input.codec), AV_PIX_FMT_NONE);
  const VideoSourceColorState unknown =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(unknown.layout.kind, VideoSourceLayoutKind::UNKNOWN);
  EXPECT_TRUE(unknown.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, VaapiP010Hdr10FrameProducesExactHardwareImportQualification)
{
  FrameContext input;
  input.SetPq();
  input.frame->format = AV_PIX_FMT_VAAPI;
  input.codec->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;

  AVBufferRef* framesRef = av_buffer_allocz(sizeof(AVHWFramesContext));
  ASSERT_NE(framesRef, nullptr);
  auto* framesContext = reinterpret_cast<AVHWFramesContext*>(framesRef->data);
  framesContext->format = AV_PIX_FMT_VAAPI;
  framesContext->sw_format = AV_PIX_FMT_P010;
  input.frame->hw_frames_ctx = framesRef;

  const VideoSourceColorState source =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(source.IsStructurallyValid());
  EXPECT_EQ(source.classification, VideoSourceClassification::HDR10);
  EXPECT_EQ(source.encoding.primaries, AVCOL_PRI_BT2020);
  EXPECT_EQ(source.encoding.transfer, AVCOL_TRC_SMPTE2084);
  EXPECT_EQ(source.encoding.matrix, AVCOL_SPC_BT2020_NCL);
  EXPECT_EQ(source.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(source.layout.kind, VideoSourceLayoutKind::HARDWARE_PLANES);
  EXPECT_EQ(source.layout.pixelFormat, AV_PIX_FMT_P010);
  EXPECT_EQ(source.layout.sampleDepth, 10);
  EXPECT_EQ(source.layout.storageDepth, 16);
  EXPECT_EQ(source.layout.packing.bitShift, 6);
  EXPECT_EQ(source.layout.packing.alignment, VideoSamplePacking::MSB_ALIGNED);
  ASSERT_EQ(source.layout.pixelStructure.planeCount, 2);
  ASSERT_EQ(source.layout.pixelStructure.componentCount, 3);
  EXPECT_EQ(source.layout.pixelStructure.planes[0].componentCount, 1);
  EXPECT_EQ(source.layout.pixelStructure.planes[1].componentCount, 2);

  const auto decoded = DescribeDecodedImage(source.layout);
  ASSERT_TRUE(decoded);
  const auto imported =
      KODI::VIDEO::LIBPLACEBO::DescribeLibplaceboImportedResourceLayout(*decoded);
  ASSERT_TRUE(imported);
  const auto qualified = KODI::VIDEO::LIBPLACEBO::ToQualifiedImportedLayout(*imported);
  ASSERT_TRUE(qualified);
  EXPECT_TRUE(IsExactHardwareTenInSixteenP010Import(source, *qualified));
}

TEST(TestVideoColorStateFFmpeg,
     VulkanVideoNv12FrameNormalizesToExactHardwareImportQualification)
{
  FrameContext input;
  input.frame->width = 7680;
  input.frame->height = 4320;
  input.frame->format = AV_PIX_FMT_VULKAN;
  input.frame->color_primaries = AVCOL_PRI_BT709;
  input.frame->color_trc = AVCOL_TRC_BT709;
  input.frame->colorspace = AVCOL_SPC_BT709;
  input.frame->color_range = AVCOL_RANGE_UNSPECIFIED;
  input.codec->coded_width = 7680;
  input.codec->coded_height = 4320;
  input.codec->sw_pix_fmt = AV_PIX_FMT_NV12;

  AVBufferRef* framesRef = av_buffer_allocz(sizeof(AVHWFramesContext));
  ASSERT_NE(framesRef, nullptr);
  auto* framesContext = reinterpret_cast<AVHWFramesContext*>(framesRef->data);
  framesContext->format = AV_PIX_FMT_VULKAN;
  framesContext->sw_format = AV_PIX_FMT_NV12;
  input.frame->hw_frames_ctx = framesRef;

  const VideoSourceColorState source =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(source.IsStructurallyValid());
  EXPECT_EQ(source.classification, VideoSourceClassification::SDR);
  EXPECT_EQ(source.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(source.encoding.transfer, AVCOL_TRC_BT709);
  EXPECT_EQ(source.encoding.matrix, AVCOL_SPC_BT709);
  EXPECT_EQ(source.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(source.encodingProvenance.range, VideoColorFactOrigin::DEFAULTED_YUV_RANGE);
  EXPECT_EQ(source.layout.kind, VideoSourceLayoutKind::HARDWARE_PLANES);
  EXPECT_EQ(source.layout.pixelFormat, AV_PIX_FMT_NV12);
  EXPECT_EQ(source.layout.sampleDepth, 8);
  EXPECT_EQ(source.layout.storageDepth, 8);
  EXPECT_EQ(source.layout.packing.bitShift, 0);
  EXPECT_EQ(source.layout.packing.alignment, VideoSamplePacking::LSB_ALIGNED);
  ASSERT_EQ(source.layout.pixelStructure.planeCount, 2);
  ASSERT_EQ(source.layout.pixelStructure.componentCount, 3);
  EXPECT_EQ(source.layout.pixelStructure.planes[0].componentCount, 1);
  EXPECT_EQ(source.layout.pixelStructure.planes[1].componentCount, 2);

  const auto decoded = DescribeDecodedImage(source.layout);
  ASSERT_TRUE(decoded.has_value());
  const auto imported =
      KODI::VIDEO::LIBPLACEBO::DescribeLibplaceboImportedResourceLayout(*decoded);
  ASSERT_TRUE(imported.has_value());
  const auto qualified = KODI::VIDEO::LIBPLACEBO::ToQualifiedImportedLayout(*imported);
  ASSERT_TRUE(qualified.has_value());
  EXPECT_TRUE(IsExactHardwareEightInEightNV12Representation(source, *qualified));
}

TEST(TestVideoColorStateFFmpeg, NonFfmpegProducerGetsDeterministicUnknownState)
{
  const VideoSourceColorState state =
      BuildUnknownVideoSourceColorState(1280, 720, 1280, 720, AV_PIX_FMT_NV12,
                                        {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                         VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT});
  EXPECT_EQ(state.classification, VideoSourceClassification::UNKNOWN);
  EXPECT_TRUE(state.IsStructurallyValid());
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::ABSENT);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::ABSENT);
}

TEST(TestVideoColorStateFFmpeg, ReusedPictureResetPreservesBufferAndClearsSourceState)
{
  VideoPicture picture;
  picture.sourceColorState =
      BuildUnknownVideoSourceColorState(1280, 720, 1280, 720, AV_PIX_FMT_NV12);
  auto* sentinel = reinterpret_cast<CVideoBuffer*>(static_cast<uintptr_t>(0x1000));
  picture.videoBuffer = sentinel;

  picture.ResetFrameMetadata();
  EXPECT_EQ(picture.videoBuffer, sentinel);
  EXPECT_FALSE(picture.sourceColorState.IsStructurallyValid());

  picture.videoBuffer = nullptr;
}

TEST(TestVideoColorStateFFmpeg, ReorderedPicturesKeepIdentityAndExactMetadataTogether)
{
  VideoPicture frameA;
  frameA.identity = {1, 1, 7};
  frameA.sourceColorState = BuildUnknownVideoSourceColorState(720, 480, 720, 480, AV_PIX_FMT_NV12);
  VideoPicture frameB;
  frameB.identity = {1, 2, 7};
  frameB.sourceColorState =
      BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1088, AV_PIX_FMT_P010LE);

  VideoPicture output;
  output.CopyRef(frameB);
  EXPECT_EQ(output.identity.sequence, 2U);
  EXPECT_EQ(output.sourceColorState.layout.pixelFormat, AV_PIX_FMT_P010LE);
  output.CopyRef(frameA);
  EXPECT_EQ(output.identity.sequence, 1U);
  EXPECT_EQ(output.sourceColorState.layout.pixelFormat, AV_PIX_FMT_NV12);
}

TEST(TestVideoColorStateFFmpeg, InferredHdSdrStateSurvivesPictureHandoff)
{
  FrameContext input;
  input.frame->color_primaries = AVCOL_PRI_UNSPECIFIED;
  input.frame->color_trc = AVCOL_TRC_UNSPECIFIED;
  input.frame->colorspace = AVCOL_SPC_UNSPECIFIED;
  input.codec->color_primaries = AVCOL_PRI_UNSPECIFIED;
  input.codec->color_trc = AVCOL_TRC_UNSPECIFIED;
  input.codec->colorspace = AVCOL_SPC_UNSPECIFIED;
  input.stream.colorPrimaries = AVCOL_PRI_UNSPECIFIED;
  input.stream.colorTransferCharacteristic = AVCOL_TRC_UNSPECIFIED;
  input.stream.colorSpace = AVCOL_SPC_UNSPECIFIED;

  VideoPicture decoderPicture;
  decoderPicture.sourceColorState =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_EQ(decoderPicture.sourceColorState.classification,
            VideoSourceClassification::SDR);
  ASSERT_EQ(decoderPicture.sourceColorState.encodingProvenance.transfer,
            VideoColorFactOrigin::INFERRED_HD_SDR);
  ASSERT_TRUE(decoderPicture.sourceColorState.IsStructurallyValid());

  VideoPicture playerPicture;
  playerPicture.CopyRef(decoderPicture);
  decoderPicture.ResetFrameMetadata();
  EXPECT_EQ(playerPicture.sourceColorState.classification,
            VideoSourceClassification::SDR);
  EXPECT_EQ(playerPicture.sourceColorState.encodingProvenance.transfer,
            VideoColorFactOrigin::INFERRED_HD_SDR);
  EXPECT_TRUE(playerPicture.sourceColorState.IsStructurallyValid());

  VideoPicture hardwarePicture;
  hardwarePicture.SetParams(playerPicture);
  playerPicture.ResetFrameMetadata();
  EXPECT_EQ(hardwarePicture.sourceColorState.classification,
            VideoSourceClassification::SDR);
  EXPECT_EQ(hardwarePicture.sourceColorState.encodingProvenance.transfer,
            VideoColorFactOrigin::INFERRED_HD_SDR);
  EXPECT_TRUE(hardwarePicture.sourceColorState.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, IngestedFormattingRemainsConcise)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddRpu(*input.frame, {0xde, 0xad, 0xbe, 0xef});
  const std::string formatted =
      ToString(BuildVideoSourceColorState(*input.frame, *input.codec, input.stream));
  EXPECT_NE(formatted.find("source=DV_P5"), std::string::npos);
  EXPECT_NE(formatted.find("doviRpu=UNVALIDATED:true:4"), std::string::npos);
  EXPECT_EQ(formatted.find("deadbeef"), std::string::npos);
}

TEST(TestVideoColorStateFFmpeg, TypedSideDataGuardsRejectNullAndTruncation)
{
  AVFrameSideData sideData{};
  sideData.size = sizeof(AVMasteringDisplayMetadata);
  EXPECT_FALSE(IsMasteringDisplaySideDataStructurallyValid(sideData));
  sideData.size = sizeof(AVContentLightMetadata);
  EXPECT_FALSE(IsContentLightSideDataStructurallyValid(sideData));
  sideData.size = sizeof(AVVideoEncParams);
  EXPECT_FALSE(IsVideoEncParamsSideDataStructurallyValid(sideData));

  std::vector<uint8_t> bytes(sizeof(AVMasteringDisplayMetadata));
  sideData.data = bytes.data();
  sideData.size = sizeof(AVMasteringDisplayMetadata) - 1;
  EXPECT_FALSE(IsMasteringDisplaySideDataStructurallyValid(sideData));
  sideData.size = sizeof(AVContentLightMetadata) - 1;
  EXPECT_FALSE(IsContentLightSideDataStructurallyValid(sideData));
  sideData.size = sizeof(AVVideoEncParams) - 1;
  EXPECT_FALSE(IsVideoEncParamsSideDataStructurallyValid(sideData));
}

TEST(TestVideoColorStateFFmpeg, EncoderParameterGuardValidatesCompleteBlockTable)
{
  size_t size = 0;
  AVVideoEncParams* params = av_video_enc_params_alloc(AV_VIDEO_ENC_PARAMS_MPEG2, 2, &size);
  ASSERT_NE(params, nullptr);
  AVFrameSideData sideData{};
  sideData.data = reinterpret_cast<uint8_t*>(params);
  sideData.size = size;
  EXPECT_TRUE(IsVideoEncParamsSideDataStructurallyValid(sideData));

  sideData.size = size - 1;
  EXPECT_FALSE(IsVideoEncParamsSideDataStructurallyValid(sideData));
  sideData.size = size;
  params->blocks_offset = 1;
  EXPECT_FALSE(IsVideoEncParamsSideDataStructurallyValid(sideData));
  params->blocks_offset = sizeof(AVVideoEncParams);
  params->nb_blocks = std::numeric_limits<unsigned int>::max();
  params->block_size = std::numeric_limits<size_t>::max();
  EXPECT_FALSE(IsVideoEncParamsSideDataStructurallyValid(sideData));
  av_free(params);
}

TEST(TestVideoColorStateFFmpeg, InvalidPresentStaticMetadataDoesNotUseStreamFallback)
{
  FrameContext input;
  input.SetPq();
  input.stream.masteringMetadata =
      std::make_shared<AVMasteringDisplayMetadata>(AVMasteringDisplayMetadata{});
  input.stream.masteringMetadata->has_luminance = 1;
  input.stream.masteringMetadata->min_luminance = {1, 10000};
  input.stream.masteringMetadata->max_luminance = {1000, 1};
  input.stream.contentLightMetadata =
      std::make_shared<AVContentLightMetadata>(AVContentLightMetadata{1000, 400});

  ASSERT_NE(AddSideData(*input.frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA,
                        sizeof(AVMasteringDisplayMetadata) - 1),
            nullptr);
  ASSERT_NE(AddSideData(*input.frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL,
                        sizeof(AVContentLightMetadata) - 1),
            nullptr);
  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_FALSE(state.staticMetadata.masteringDisplay);
  EXPECT_FALSE(state.staticMetadata.contentLight);
}

TEST(TestVideoColorStateFFmpeg, DoviAndHdr10PlusRemainTransportable)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddRpu(*input.frame, {1, 2, 3});
  AddParsedDoviMetadata(*input.frame);
  AddValidHdr10Plus(*input.frame);

  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::VALID);
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.status, DynamicMetadataStatus::VALID);
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.role, DynamicMetadataRole::SECONDARY_DIAGNOSTIC);
  EXPECT_TRUE(state.IsStructurallyValid());
  EXPECT_TRUE(state.HasUsableDynamicMetadata());
}

TEST(TestVideoColorStateFFmpeg, RawRpuRequiresAuthoritativeParsedAssociation)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddRpu(*input.frame, {0xff});
  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::UNVALIDATED);
  EXPECT_FALSE(state.HasUsableDynamicMetadata());

  AddParsedDoviMetadata(*input.frame);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::VALID);
}

TEST(TestVideoColorStateFFmpeg, OwnedRpuSurvivesFrameDestruction)
{
  VideoSourceColorState state;
  {
    FrameContext input;
    input.SetPq();
    SetDoviConfig(input.stream, 5, 0);
    AddRpu(*input.frame, {4, 5, 6});
    state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  }
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.payload, (std::vector<uint8_t>{4, 5, 6}));
}

TEST(TestVideoColorStateFFmpeg, NormalizesOwnedDolbyVisionReshapeAndStoragePacking)
{
  VideoSourceColorState state;
  {
    FrameContext input;
    input.SetPq();
    input.frame->format = AV_PIX_FMT_P010LE;
    input.codec->sw_pix_fmt = AV_PIX_FMT_P010LE;
    SetDoviConfig(input.stream, 5, 0);
    AddRpu(*input.frame, {1, 2, 3, 4});
    AddParsedDoviMetadata(*input.frame);
    state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  }

  EXPECT_EQ(state.layout.packing.sampleDepth, 10);
  EXPECT_EQ(state.layout.packing.storageDepth, 16);
  EXPECT_EQ(state.layout.packing.bitShift, 6);
  EXPECT_EQ(state.layout.packing.alignment, VideoSamplePacking::MSB_ALIGNED);
  ASSERT_TRUE(state.dolbyVisionReshape.IsComplete());
  ASSERT_TRUE(state.dolbyVisionLuminance.present);
  EXPECT_EQ(state.dolbyVisionLuminance.sourceMinimumPq, 7);
  EXPECT_EQ(state.dolbyVisionLuminance.sourceMaximumPq, 3079);
  ASSERT_TRUE(state.dolbyVisionLuminance.maximumPqY);
  EXPECT_FLOAT_EQ(*state.dolbyVisionLuminance.maximumPqY, 3079.0F / 4095.0F);
  ASSERT_TRUE(state.dolbyVisionLuminance.averagePqY);
  EXPECT_FLOAT_EQ(*state.dolbyVisionLuminance.averagePqY, 1024.0F / 4095.0F);
  EXPECT_EQ(state.dolbyVisionReshape.baseLayerBitDepth, 10);
  EXPECT_EQ(state.dolbyVisionReshape.outputBitDepth, 12);
  ASSERT_EQ(state.dolbyVisionReshape.components[0].pivots.size(), 2U);
  EXPECT_DOUBLE_EQ(state.dolbyVisionReshape.components[0].pivots.back(), 1.0);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.payload, (std::vector<uint8_t>{1, 2, 3, 4}));

  auto copy = state;
  copy.dolbyVisionLuminance.sourceMaximumPq = 2048;
  copy.dolbyVisionLuminance.averagePqY = 0.5F;
  copy.dolbyVisionReshape.components[0].pivots[0] = 0.25;
  EXPECT_EQ(state.dolbyVisionLuminance.sourceMaximumPq, 3079);
  ASSERT_TRUE(state.dolbyVisionLuminance.averagePqY);
  EXPECT_FLOAT_EQ(*state.dolbyVisionLuminance.averagePqY, 1024.0F / 4095.0F);
  EXPECT_DOUBLE_EQ(state.dolbyVisionReshape.components[0].pivots[0], 0.0);
  state.Reset();
  EXPECT_FALSE(state.dolbyVisionLuminance.present);
  EXPECT_FALSE(state.dolbyVisionLuminance.averagePqY);
  EXPECT_EQ(state.dolbyVisionReshape.status, DolbyVisionReshapeStatus::ABSENT);
}

TEST(TestVideoColorStateFFmpeg, MissingAndMalformedDoviMetadataHaveNoOwnedLuminance)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddRpu(*input.frame, {1, 2, 3});

  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_FALSE(state.dolbyVisionLuminance.present);

  ASSERT_NE(AddSideData(*input.frame, AV_FRAME_DATA_DOVI_METADATA, 1), nullptr);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_FALSE(state.dolbyVisionLuminance.present);
  EXPECT_EQ(state.dolbyVisionSignal.status, DolbyVisionSignalStatus::INVALID);
}

TEST(TestVideoColorStateFFmpeg, TruncatedDoviLevel1DoesNotProduceOwnedLuminance)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  AddRpu(*input.frame, {1, 2, 3});
  AddParsedDoviMetadata(*input.frame);

  AVFrameSideData* sideData = av_frame_get_side_data(input.frame, AV_FRAME_DATA_DOVI_METADATA);
  ASSERT_NE(sideData, nullptr);
  auto* metadata = reinterpret_cast<AVDOVIMetadata*>(sideData->data);
  metadata->ext_block_size = 1;

  const auto state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_FALSE(state.dolbyVisionLuminance.present);
  EXPECT_EQ(state.dolbyVisionReshape.status, DolbyVisionReshapeStatus::INVALID);
  EXPECT_EQ(state.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::MALFORMED);
}

TEST(TestVideoColorStateFFmpeg, ConsecutiveDolbyVisionFramesOwnIndependentReshapeMappings)
{
  FrameContext firstInput;
  firstInput.SetPq();
  SetDoviConfig(firstInput.stream, 8, 1);
  AddRpu(*firstInput.frame, {1, 2, 3});
  AddParsedDoviMetadata(*firstInput.frame, 2);
  const auto first =
      BuildVideoSourceColorState(*firstInput.frame, *firstInput.codec, firstInput.stream);

  FrameContext secondInput;
  secondInput.SetPq();
  SetDoviConfig(secondInput.stream, 8, 1);
  AddRpu(*secondInput.frame, {4, 5, 6});
  AddParsedDoviMetadata(*secondInput.frame, 4);
  const auto second =
      BuildVideoSourceColorState(*secondInput.frame, *secondInput.codec, secondInput.stream);

  ASSERT_TRUE(first.dolbyVisionReshape.IsComplete());
  ASSERT_TRUE(second.dolbyVisionReshape.IsComplete());
  EXPECT_NE(first.dynamicMetadata.dolbyVisionRpu.payload,
            second.dynamicMetadata.dolbyVisionRpu.payload);
  EXPECT_NE(first.dolbyVisionReshape.components[0].pieces[0].polynomial.coefficients[1],
            second.dolbyVisionReshape.components[0].pieces[0].polynomial.coefficients[1]);
}

TEST(TestVideoColorStateFFmpeg, CropAndOpaqueLayoutsAreExplicit)
{
  FrameContext input;
  input.frame->crop_left = 2;
  input.frame->crop_right = 4;
  input.frame->crop_top = 6;
  input.frame->crop_bottom = 8;
  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.layout.decodedWidth, 1920U);
  EXPECT_EQ(state.layout.visibleWidth, 1914U);
  EXPECT_EQ(state.layout.visibleHeight, 1066U);
  EXPECT_TRUE(state.IsStructurallyValid());

  input.frame->crop_left = 1920;
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_FALSE(state.IsStructurallyValid());

  const VideoSourceColorState opaque = BuildOpaqueVideoSourceColorState(3840, 2160, input.stream);
  EXPECT_EQ(opaque.layout.kind, VideoSourceLayoutKind::PLATFORM_OPAQUE);
  EXPECT_EQ(opaque.layout.pixelFormat, AV_PIX_FMT_NONE);
  EXPECT_TRUE(opaque.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, DolbyVisionBaseLayerFactsComeOnlyFromConfiguration)
{
  FrameContext input;
  input.SetPq();
  SetDoviConfig(input.stream, 5, 0);
  input.stream.dovi.bl_present_flag = 0;
  const VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  ASSERT_TRUE(state.dolbyVision);
  EXPECT_FALSE(state.dolbyVision->baseLayerPresent);
  EXPECT_EQ(state.classification, VideoSourceClassification::DOLBY_VISION_UNSUPPORTED);
  EXPECT_TRUE(state.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, ContradictoryEncodingFactsRemainTransportable)
{
  FrameContext input;
  input.frame->color_trc = AVCOL_TRC_BT709;
  input.stream.contentLightMetadata =
      std::make_shared<AVContentLightMetadata>(AVContentLightMetadata{1000, 400});
  VideoSourceColorState state =
      BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::CONTRADICTORY);
  EXPECT_TRUE(state.IsStructurallyValid());

  input.frame->color_trc = AVCOL_TRC_ARIB_STD_B67;
  AddValidHdr10Plus(*input.frame);
  state = BuildVideoSourceColorState(*input.frame, *input.codec, input.stream);
  EXPECT_EQ(state.classification, VideoSourceClassification::CONTRADICTORY);
  EXPECT_EQ(state.dynamicMetadata.hdr10Plus.role, DynamicMetadataRole::SECONDARY_DIAGNOSTIC);
  EXPECT_FALSE(state.HasUsableDynamicMetadata());
  EXPECT_TRUE(state.IsStructurallyValid());
}


// FS1-B generic decoded pixel-structure tests

TEST(TestVideoColorStateFFmpeg, PixelStructureDistinguishes420422And444)
{
  struct Case
  {
    AVPixelFormat format;
    uint8_t widthShift;
    uint8_t heightShift;
  };

  for (const auto& test :
       {Case{AV_PIX_FMT_YUV420P10, 1, 1},
        Case{AV_PIX_FMT_YUV422P10, 1, 0},
        Case{AV_PIX_FMT_YUV444P10, 0, 0}})
  {
    const auto structure =
        KODI::VIDEO::DescribeVideoSourcePixelStructure(test.format);

    ASSERT_TRUE(structure.has_value());

    EXPECT_EQ(structure->organization,
              KODI::VIDEO::VideoSourcePixelOrganization::YUV);

    EXPECT_TRUE(structure->chromaSubsampling.applicable);
    EXPECT_EQ(structure->chromaSubsampling.widthShift, test.widthShift);
    EXPECT_EQ(structure->chromaSubsampling.heightShift, test.heightShift);

    EXPECT_EQ(structure->planeCount, 3);
    EXPECT_EQ(structure->componentCount, 3);
    EXPECT_EQ(structure->sampleDepth, 10);

    EXPECT_EQ(structure->planes[0].componentCount, 1);
    EXPECT_EQ(structure->planes[0].widthShift, 0);
    EXPECT_EQ(structure->planes[0].heightShift, 0);

    EXPECT_EQ(structure->planes[1].componentCount, 1);
    EXPECT_EQ(structure->planes[1].widthShift, test.widthShift);
    EXPECT_EQ(structure->planes[1].heightShift, test.heightShift);

    EXPECT_EQ(structure->planes[2].componentCount, 1);
    EXPECT_EQ(structure->planes[2].widthShift, test.widthShift);
    EXPECT_EQ(structure->planes[2].heightShift, test.heightShift);

    EXPECT_EQ(structure->components[0].semantic,
              KODI::VIDEO::VideoSourceComponentSemantic::LUMA);
    EXPECT_EQ(structure->components[1].semantic,
              KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_BLUE);
    EXPECT_EQ(structure->components[2].semantic,
              KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_RED);

    EXPECT_TRUE(structure->IsStructurallyValid());
  }
}

TEST(TestVideoColorStateFFmpeg, PixelStructureDescribesSemiPlanarNv12)
{
  const auto structure =
      KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_NV12);

  ASSERT_TRUE(structure.has_value());

  EXPECT_EQ(structure->organization,
            KODI::VIDEO::VideoSourcePixelOrganization::YUV);

  EXPECT_TRUE(structure->chromaSubsampling.applicable);
  EXPECT_EQ(structure->chromaSubsampling.widthShift, 1);
  EXPECT_EQ(structure->chromaSubsampling.heightShift, 1);

  EXPECT_EQ(structure->planeCount, 2);
  EXPECT_EQ(structure->componentCount, 3);

  EXPECT_EQ(structure->planes[0].componentCount, 1);
  EXPECT_EQ(structure->planes[0].widthShift, 0);
  EXPECT_EQ(structure->planes[0].heightShift, 0);

  EXPECT_EQ(structure->planes[1].componentCount, 2);
  EXPECT_EQ(structure->planes[1].widthShift, 1);
  EXPECT_EQ(structure->planes[1].heightShift, 1);

  EXPECT_EQ(structure->components[0].planeIndex, 0);
  EXPECT_EQ(structure->components[1].planeIndex, 1);
  EXPECT_EQ(structure->components[2].planeIndex, 1);

  EXPECT_EQ(structure->components[1].byteStep,
            structure->components[2].byteStep);
  EXPECT_NE(structure->components[1].byteOffset,
            structure->components[2].byteOffset);

  EXPECT_TRUE(structure->IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, PixelStructureDerivesAlphaPresenceFromDescriptor)
{
  const auto rgba = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_RGBA);
  const auto bgra = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_BGRA);
  const auto bgr0 = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_BGR0);
  const auto yuva = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_YUVA420P);
  const auto yuv = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_YUV420P);

  ASSERT_TRUE(rgba.has_value());
  ASSERT_TRUE(bgra.has_value());
  ASSERT_TRUE(bgr0.has_value());
  ASSERT_TRUE(yuva.has_value());
  ASSERT_TRUE(yuv.has_value());

  EXPECT_EQ(rgba->alpha.presence, VideoSourceAlphaPresence::PRESENT);
  EXPECT_EQ(rgba->alpha.association, VideoSourceAlphaAssociation::UNKNOWN);
  EXPECT_EQ(rgba->components[3].semantic, VideoSourceComponentSemantic::ALPHA);

  EXPECT_EQ(bgra->alpha.presence, VideoSourceAlphaPresence::PRESENT);
  EXPECT_EQ(bgra->components[3].semantic, VideoSourceComponentSemantic::ALPHA);

  EXPECT_EQ(bgr0->alpha.presence, VideoSourceAlphaPresence::ABSENT);
  EXPECT_EQ(bgr0->alpha.association, VideoSourceAlphaAssociation::NOT_APPLICABLE);
  EXPECT_EQ(bgr0->componentCount, 3);
  EXPECT_EQ(bgr0->components[0].semantic, VideoSourceComponentSemantic::RED);
  EXPECT_EQ(bgr0->components[1].semantic, VideoSourceComponentSemantic::GREEN);
  EXPECT_EQ(bgr0->components[2].semantic, VideoSourceComponentSemantic::BLUE);
  EXPECT_EQ(bgr0->components[0].byteStep, 4);

  EXPECT_EQ(yuva->alpha.presence, VideoSourceAlphaPresence::PRESENT);
  EXPECT_EQ(yuva->components[3].semantic, VideoSourceComponentSemantic::ALPHA);
  EXPECT_EQ(yuva->components[3].planeIndex, 3);

  EXPECT_EQ(yuv->alpha.presence, VideoSourceAlphaPresence::ABSENT);
  EXPECT_EQ(yuv->alpha.association, VideoSourceAlphaAssociation::NOT_APPLICABLE);
}

TEST(TestVideoColorStateFFmpeg, AlphaSemanticValidationPreservesUnknownAssociation)
{
  const auto rgba = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_RGBA);
  const auto bgr0 = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_BGR0);
  ASSERT_TRUE(rgba.has_value());
  ASSERT_TRUE(bgr0.has_value());

  EXPECT_TRUE(rgba->IsStructurallyValid());
  EXPECT_TRUE(bgr0->IsStructurallyValid());

  auto unknown = *bgr0;
  unknown.alpha = {VideoSourceAlphaPresence::UNKNOWN,
                   VideoSourceAlphaAssociation::UNKNOWN};
  EXPECT_TRUE(unknown.IsStructurallyValid());
  EXPECT_NE(unknown.alpha.presence, bgr0->alpha.presence);

  auto missingAlpha = *rgba;
  missingAlpha.alpha.presence = VideoSourceAlphaPresence::ABSENT;
  missingAlpha.alpha.association = VideoSourceAlphaAssociation::NOT_APPLICABLE;
  EXPECT_FALSE(missingAlpha.IsStructurallyValid());

  auto invalidAssociation = *bgr0;
  invalidAssociation.alpha.association = VideoSourceAlphaAssociation::STRAIGHT;
  EXPECT_FALSE(invalidAssociation.IsStructurallyValid());

  auto presentUnknownAssociation = *rgba;
  presentUnknownAssociation.alpha.association = VideoSourceAlphaAssociation::UNKNOWN;
  EXPECT_TRUE(presentUnknownAssociation.IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, PixelStructurePreservesPacked422SourceTruth)
{
  const auto structure =
      KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_YUYV422);

  ASSERT_TRUE(structure.has_value());

  EXPECT_EQ(structure->organization,
            KODI::VIDEO::VideoSourcePixelOrganization::YUV);

  EXPECT_TRUE(structure->chromaSubsampling.applicable);
  EXPECT_EQ(structure->chromaSubsampling.widthShift, 1);
  EXPECT_EQ(structure->chromaSubsampling.heightShift, 0);

  // Packed YUYV is one full-resolution physical plane even though its chroma
  // samples have 4:2:2 semantics.
  EXPECT_EQ(structure->planeCount, 1);
  EXPECT_EQ(structure->componentCount, 3);
  EXPECT_EQ(structure->planes[0].componentCount, 3);
  EXPECT_EQ(structure->planes[0].widthShift, 0);
  EXPECT_EQ(structure->planes[0].heightShift, 0);

  EXPECT_EQ(structure->components[0].planeIndex, 0);
  EXPECT_EQ(structure->components[1].planeIndex, 0);
  EXPECT_EQ(structure->components[2].planeIndex, 0);

  // This is precisely the topology that current libplacebo's FFmpeg mapper
  // cannot collapse into one uniform pl_plane_data pixel stride.
  EXPECT_TRUE(structure->components[0].byteStep !=
                  structure->components[1].byteStep ||
              structure->components[0].byteStep !=
                  structure->components[2].byteStep);

  EXPECT_TRUE(structure->IsStructurallyValid());
}

TEST(TestVideoColorStateFFmpeg, PixelStructureDistinguishesRgbFromYuv444)
{
  const auto yuv =
      KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_YUV444P10);
  const auto rgb =
      KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_GBRP10);
  const auto gray =
      KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_GRAY8);

  ASSERT_TRUE(yuv.has_value());
  ASSERT_TRUE(rgb.has_value());
  ASSERT_TRUE(gray.has_value());

  EXPECT_EQ(yuv->organization,
            KODI::VIDEO::VideoSourcePixelOrganization::YUV);
  EXPECT_TRUE(yuv->chromaSubsampling.applicable);
  EXPECT_EQ(yuv->chromaSubsampling.widthShift, 0);
  EXPECT_EQ(yuv->chromaSubsampling.heightShift, 0);

  EXPECT_EQ(rgb->organization,
            KODI::VIDEO::VideoSourcePixelOrganization::RGB);
  EXPECT_FALSE(rgb->chromaSubsampling.applicable);

  EXPECT_EQ(rgb->components[0].semantic,
            KODI::VIDEO::VideoSourceComponentSemantic::RED);
  EXPECT_EQ(rgb->components[1].semantic,
            KODI::VIDEO::VideoSourceComponentSemantic::GREEN);
  EXPECT_EQ(rgb->components[2].semantic,
            KODI::VIDEO::VideoSourceComponentSemantic::BLUE);

  for (std::size_t plane = 0; plane < rgb->planeCount; ++plane)
  {
    EXPECT_EQ(rgb->planes[plane].widthShift, 0);
    EXPECT_EQ(rgb->planes[plane].heightShift, 0);
  }

  EXPECT_EQ(gray->organization,
            KODI::VIDEO::VideoSourcePixelOrganization::GRAY);
  EXPECT_FALSE(gray->chromaSubsampling.applicable);
  EXPECT_EQ(gray->componentCount, 1);
  EXPECT_EQ(gray->components[0].semantic,
            KODI::VIDEO::VideoSourceComponentSemantic::LUMA);
}

TEST(TestVideoColorStateFFmpeg, PixelStructureIsAttachedToQualifiedSourceLayout)
{
  const auto state =
      KODI::VIDEO::BuildUnknownVideoSourceColorState(
          1920, 1080, 1920, 1080, AV_PIX_FMT_YUV444P10);

  ASSERT_TRUE(state.IsStructurallyValid());
  ASSERT_TRUE(state.layout.pixelStructure.IsSpecified());
  ASSERT_TRUE(state.layout.pixelStructure.IsStructurallyValid());

  EXPECT_EQ(state.layout.pixelStructure.planeCount,
            state.layout.planeCount);
  EXPECT_EQ(state.layout.pixelStructure.sampleDepth,
            state.layout.sampleDepth);

  KODI::VIDEO::VideoSourceLayout same = state.layout;
  EXPECT_TRUE(KODI::VIDEO::HasSameSourceLayout(state.layout, same));

  ++same.pixelStructure.components[0].byteStep;
  EXPECT_FALSE(KODI::VIDEO::HasSameSourceLayout(state.layout, same));

  // FS1 deliberately permits an unqualified topology for legacy producers and
  // old fixture construction. Qualification can be made mandatory at a later
  // admission boundary without turning this structural patch into a migration.
  same = state.layout;
  same.pixelStructure = {};
  EXPECT_TRUE(same.IsStructurallyValid());
  EXPECT_FALSE(KODI::VIDEO::HasSameSourceLayout(state.layout, same));
}


// FS2-B descriptor-derived P0xx packing

TEST(TestVideoColorStateFFmpeg, DescriptorDerivedStoragePackingCoversP0xxFamily)
{
  struct Case
  {
    AVPixelFormat format;
    uint8_t sampleDepth;
    uint8_t storageDepth;
    uint8_t bitShift;
    KODI::VIDEO::VideoSamplePacking alignment;
  };

  const std::array cases{
      Case{AV_PIX_FMT_P010LE, 10, 16, 6,
           KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED},
      Case{AV_PIX_FMT_P012LE, 12, 16, 4,
           KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED},
      Case{AV_PIX_FMT_P016LE, 16, 16, 0,
           KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED},

      // Ordinary high-depth planar samples remain unshifted in their
      // 16-bit containers.
      Case{AV_PIX_FMT_YUV420P10LE, 10, 16, 0,
           KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED},
      Case{AV_PIX_FMT_YUV420P12LE, 12, 16, 0,
           KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED},
  };

  for (const auto& test : cases)
  {
    const auto state =
        KODI::VIDEO::BuildUnknownVideoSourceColorState(
            1920, 1080, 1920, 1080, test.format);

    ASSERT_TRUE(state.IsStructurallyValid())
        << "format=" << static_cast<int>(test.format);

    EXPECT_EQ(state.layout.sampleDepth, test.sampleDepth);
    EXPECT_EQ(state.layout.storageDepth, test.storageDepth);

    EXPECT_EQ(state.layout.packing.sampleDepth, test.sampleDepth);
    EXPECT_EQ(state.layout.packing.storageDepth, test.storageDepth);
    EXPECT_EQ(state.layout.packing.bitShift, test.bitShift);
    EXPECT_EQ(state.layout.packing.alignment, test.alignment);

    EXPECT_TRUE(state.layout.packing.IsStructurallyValid());
  }
}

TEST(TestVideoColorStateFFmpeg, P012PackingAgreesWithDescriptorComponentShift)
{
  const AVPixFmtDescriptor* descriptor =
      av_pix_fmt_desc_get(AV_PIX_FMT_P012LE);

  ASSERT_NE(descriptor, nullptr);
  ASSERT_EQ(descriptor->nb_components, 3);

  for (int component = 0; component < descriptor->nb_components; ++component)
  {
    EXPECT_EQ(descriptor->comp[component].depth, 12);
    EXPECT_EQ(descriptor->comp[component].shift, 4);
  }

  const auto state =
      KODI::VIDEO::BuildUnknownVideoSourceColorState(
          1920, 1080, 1920, 1080, AV_PIX_FMT_P012LE);

  ASSERT_TRUE(state.IsStructurallyValid());

  EXPECT_EQ(state.layout.packing.sampleDepth, 12);
  EXPECT_EQ(state.layout.packing.storageDepth, 16);
  EXPECT_EQ(state.layout.packing.bitShift, 4);
  EXPECT_EQ(state.layout.packing.alignment,
            KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED);
}


TEST(TestVideoColorStateFFmpeg, OpaqueHardwareFrameUsesProducerHwFramesResourceFormat)
{
  AVFrame frame{};
  frame.format = AV_PIX_FMT_VAAPI;

  AVCodecContext codecContext{};
  codecContext.sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;

  AVBufferRef* framesRef = av_buffer_allocz(sizeof(AVHWFramesContext));
  ASSERT_NE(framesRef, nullptr);

  auto* framesContext = reinterpret_cast<AVHWFramesContext*>(framesRef->data);
  framesContext->format = AV_PIX_FMT_VAAPI;
  framesContext->sw_format = AV_PIX_FMT_P010;
  frame.hw_frames_ctx = framesRef;

  // The concrete producer resource beats the codec's software fallback.
  EXPECT_EQ(KODI::VIDEO::ResolveNormalizedResourceFormat(frame, codecContext),
            AV_PIX_FMT_P010);

  // Preserve the existing explicit-producer override contract.
  EXPECT_EQ(KODI::VIDEO::ResolveNormalizedResourceFormat(
                frame, codecContext, AV_PIX_FMT_NV12),
            AV_PIX_FMT_NV12);

  av_buffer_unref(&frame.hw_frames_ctx);
}
