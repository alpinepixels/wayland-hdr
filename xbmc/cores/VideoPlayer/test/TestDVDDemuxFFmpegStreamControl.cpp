/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpeg.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <gtest/gtest.h>

#include <initializer_list>

extern "C"
{
#include <libavformat/avformat.h>
}

namespace
{
class TestDemux final : public CDVDDemuxFFmpeg
{
public:
  TestDemux()
  {
    m_pFormatContext = avformat_alloc_context();
    m_pFormatContext->iformat = av_find_input_format("mpegts");
  }

  ~TestDemux() override
  {
    DisposeStreams();
    avformat_free_context(m_pFormatContext);
    m_pFormatContext = nullptr;
  }

  AVStream* AddExposedStream(int id)
  {
    while (m_pFormatContext->nb_streams <= static_cast<unsigned int>(id))
      avformat_new_stream(m_pFormatContext, nullptr);

    auto* stream = new CDemuxStream();
    stream->uniqueId = id;
    m_streams[id] = stream;
    return m_pFormatContext->streams[id];
  }

  void AddMissingMapEntry(int id)
  {
    while (m_pFormatContext->nb_streams <= static_cast<unsigned int>(id))
      avformat_new_stream(m_pFormatContext, nullptr);
  }

  bool IsRuntimeDisabled(int id) const
  {
    return m_runtimeDisabledStreams.contains(id);
  }

  CDemuxStream* ExposedStream(int id)
  {
    return m_streams.at(id);
  }

  void DisposeSession()
  {
    DisposeStreams();
    avformat_free_context(m_pFormatContext);
    m_pFormatContext = nullptr;
    CDVDDemuxFFmpeg::Dispose();
  }

  void StartSession()
  {
    m_pFormatContext = avformat_alloc_context();
    m_pFormatContext->iformat = av_find_input_format("mpegts");
  }

  void SetCurrentSpeed(int speed)
  {
    m_speed = speed;
  }

  void RebuildExposed(std::initializer_list<int> ids)
  {
    DisposeStreams();
    for (const int id : ids)
    {
      auto* stream = new CDemuxStream();
      stream->uniqueId = id;
      m_streams[id] = stream;
    }
    ReapplyStreamDiscardPolicy();
  }

  CDemuxStream* CurrentStream(int id)
  {
    return GetStream(id);
  }

  void ConfigureProgram(int id, bool exposed)
  {
    AVStream* stream = m_pFormatContext->streams[id];
    stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    stream->codecpar->codec_id = AV_CODEC_ID_H264;
    av_new_program(m_pFormatContext, 100);
    av_program_add_stream_index(m_pFormatContext, 100, id);
    m_program = 0;
    m_newProgram = 0;
    m_streamsInProgram = 1;
    m_initialProgramNumber = UINT_MAX;

    if (exposed)
    {
      auto* kodiStream = new CDemuxStream();
      kodiStream->uniqueId = id;
      kodiStream->codec = AV_CODEC_ID_H264;
      m_streams[id] = kodiStream;
    }
  }

  bool ObserveProgramChange()
  {
    return IsProgramChange();
  }
};
} // namespace

TEST(TestDVDDemuxFFmpegStreamControl, ValidDisableIsExplicitAndIdempotent)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  stream->discard = AVDISCARD_NONE;

  demux.EnableStream(0, false);
  EXPECT_TRUE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_ALL);

  demux.EnableStream(0, false);
  EXPECT_TRUE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_ALL);
}

TEST(TestDVDDemuxFFmpegStreamControl, EnableRestoresNormalPlaybackPolicy)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  demux.EnableStream(0, false);
  demux.EnableStream(0, true);

  EXPECT_FALSE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegStreamControl, EnableRestoresBidirPolicyAboveTwoTimes)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  demux.SetSpeed(3 * DVD_PLAYSPEED_NORMAL);
  demux.EnableStream(0, false);
  demux.EnableStream(0, true);

  EXPECT_EQ(stream->discard, AVDISCARD_BIDIR);
}

TEST(TestDVDDemuxFFmpegStreamControl, EnableRestoresNonKeyPolicyBeyondSmoothLimit)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  demux.SetSpeed(5 * DVD_PLAYSPEED_NORMAL);
  demux.EnableStream(0, false);
  demux.EnableStream(0, true);

  EXPECT_EQ(stream->discard, AVDISCARD_NONKEY);
}

TEST(TestDVDDemuxFFmpegStreamControl, OpenStreamUsesEnableSemantics)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  demux.EnableStream(0, false);
  demux.OpenStream(0);

  EXPECT_FALSE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegStreamControl, InvalidIdsDoNotMutateState)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  stream->discard = AVDISCARD_NONE;

  demux.EnableStream(-1, false);
  demux.EnableStream(1, false);
  demux.OpenStream(-1);
  demux.OpenStream(1);

  EXPECT_FALSE(demux.IsRuntimeDisabled(-1));
  EXPECT_FALSE(demux.IsRuntimeDisabled(1));
  EXPECT_EQ(stream->discard, AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegStreamControl, MissingStreamSlotIsRejected)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  avformat_new_stream(demux.m_pFormatContext, nullptr);
  demux.m_pFormatContext->streams[1] = nullptr;

  demux.EnableStream(1, false);

  EXPECT_FALSE(demux.IsRuntimeDisabled(1));
}

TEST(TestDVDDemuxFFmpegStreamControl, StreamAbsentFromMapIsRejected)
{
  TestDemux demux;
  demux.AddMissingMapEntry(0);
  demux.m_pFormatContext->streams[0]->discard = AVDISCARD_NONE;

  demux.EnableStream(0, false);

  EXPECT_FALSE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegStreamControl, SpeedChangeKeepsRuntimeDisabledStreamDiscarded)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  demux.EnableStream(0, false);
  demux.SetSpeed(3 * DVD_PLAYSPEED_NORMAL);

  EXPECT_TRUE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_ALL);
}

TEST(TestDVDDemuxFFmpegStreamControl, ReenabledStreamFollowsLaterSpeedChanges)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  demux.EnableStream(0, false);
  demux.EnableStream(0, true);
  demux.SetSpeed(3 * DVD_PLAYSPEED_NORMAL);

  EXPECT_EQ(stream->discard, AVDISCARD_BIDIR);
}

TEST(TestDVDDemuxFFmpegStreamControl, StructuralDiscardIsNotRuntimeOwned)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  stream->discard = AVDISCARD_ALL;
  demux.SetSpeed(3 * DVD_PLAYSPEED_NORMAL);

  EXPECT_FALSE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_ALL);
}

TEST(TestDVDDemuxFFmpegStreamControl, UnsupportedStreamIsNotRevivedByOpen)
{
  TestDemux demux;
  AVStream* stream = demux.AddExposedStream(0);
  demux.ExposedStream(0)->disabled = true;
  stream->discard = AVDISCARD_ALL;

  demux.OpenStream(0);

  EXPECT_FALSE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_ALL);
}

TEST(TestDVDDemuxFFmpegStreamControl, DisposedSessionClearsRuntimeDisabledState)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.EnableStream(0, false);
  demux.DisposeSession();
  demux.StartSession();

  AVStream* stream = demux.AddExposedStream(0);
  demux.SetCurrentSpeed(DVD_PLAYSPEED_NORMAL);
  demux.OpenStream(0);

  EXPECT_FALSE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(stream->discard, AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegStreamControl, SameContextRebuildPreservesRuntimeDisable)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.EnableStream(0, false);

  demux.RebuildExposed({0});

  ASSERT_NE(demux.CurrentStream(0), nullptr);
  EXPECT_TRUE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_ALL);
}

TEST(TestDVDDemuxFFmpegStreamControl, RebuiltRuntimeDisabledStreamRemainsExposed)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.EnableStream(0, false);

  demux.RebuildExposed({0});

  EXPECT_NE(demux.CurrentStream(0), nullptr);
}

TEST(TestDVDDemuxFFmpegStreamControl, RebuildRestoresNormalPlaybackDiscard)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.m_pFormatContext->streams[0]->discard = AVDISCARD_ALL;

  demux.RebuildExposed({0});

  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegStreamControl, RebuildRestoresBidirWithoutSpeedTransition)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.SetCurrentSpeed(3 * DVD_PLAYSPEED_NORMAL);
  demux.m_pFormatContext->streams[0]->discard = AVDISCARD_NONE;

  demux.RebuildExposed({0});

  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_BIDIR);
}

TEST(TestDVDDemuxFFmpegStreamControl, RebuildRestoresNonKeyBeyondSmoothLimit)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.SetCurrentSpeed(5 * DVD_PLAYSPEED_NORMAL);
  demux.m_pFormatContext->streams[0]->discard = AVDISCARD_NONE;

  demux.RebuildExposed({0});

  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_NONKEY);
}

TEST(TestDVDDemuxFFmpegStreamControl, StructuralAbsenceRemainsDiscarded)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.AddExposedStream(1);

  demux.RebuildExposed({0});

  EXPECT_EQ(demux.m_pFormatContext->streams[1]->discard, AVDISCARD_ALL);
  EXPECT_EQ(demux.CurrentStream(1), nullptr);
}

TEST(TestDVDDemuxFFmpegStreamControl, RuntimeIntentWaitsWhileProgramDoesNotExposeStream)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.AddExposedStream(1);
  demux.RebuildExposed({0});
  demux.EnableStream(0, false);

  demux.RebuildExposed({1});

  EXPECT_TRUE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(demux.CurrentStream(0), nullptr);
  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_ALL);
}

TEST(TestDVDDemuxFFmpegStreamControl, RuntimeIntentReturnsWhenSameStreamIsExposedAgain)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.AddExposedStream(1);
  demux.RebuildExposed({0});
  demux.EnableStream(0, false);
  demux.RebuildExposed({1});

  demux.RebuildExposed({0});

  EXPECT_TRUE(demux.IsRuntimeDisabled(0));
  EXPECT_NE(demux.CurrentStream(0), nullptr);
  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_ALL);
}

TEST(TestDVDDemuxFFmpegStreamControl, RuntimeDisabledExposedStreamRemainsObservable)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.ConfigureProgram(0, true);
  demux.EnableStream(0, false);
  demux.m_pFormatContext->streams[0]->codecpar->codec_id = AV_CODEC_ID_HEVC;

  EXPECT_TRUE(demux.ObserveProgramChange());
}

TEST(TestDVDDemuxFFmpegStreamControl, RetainedRuntimeIntentAbsentStreamIsNotProgramChange)
{
  TestDemux demux;
  demux.AddExposedStream(0);
  demux.ConfigureProgram(0, true);
  demux.EnableStream(0, false);
  demux.RebuildExposed({});

  EXPECT_TRUE(demux.IsRuntimeDisabled(0));
  EXPECT_EQ(demux.CurrentStream(0), nullptr);
  EXPECT_EQ(demux.m_pFormatContext->streams[0]->discard, AVDISCARD_ALL);
  EXPECT_FALSE(demux.ObserveProgramChange());
}

TEST(TestDVDDemuxFFmpegStreamControl, StructuralDiscardRemainsSkippedByObservation)
{
  TestDemux demux;
  avformat_new_stream(demux.m_pFormatContext, nullptr);
  demux.ConfigureProgram(0, false);
  demux.m_pFormatContext->streams[0]->discard = AVDISCARD_ALL;

  EXPECT_FALSE(demux.ObserveProgramChange());
}
