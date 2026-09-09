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
  }

  ~TestDemux() override = default;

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
    Dispose();
  }

  void StartSession()
  {
    m_pFormatContext = avformat_alloc_context();
  }

  void SetCurrentSpeed(int speed)
  {
    m_speed = speed;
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
