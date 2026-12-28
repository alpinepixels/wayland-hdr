/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpeg.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxUtils.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStream.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "test/TestUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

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
      auto*& kodiStream = m_streams[id];
      if (!kodiStream)
        kodiStream = new CDemuxStream();
      kodiStream->uniqueId = id;
      kodiStream->codec = AV_CODEC_ID_H264;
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
  auto* const stream = avformat_new_stream(demux.m_pFormatContext, nullptr);
  ASSERT_NE(stream, nullptr);
  demux.m_pFormatContext->streams[1] = nullptr;

  demux.EnableStream(1, false);

  EXPECT_FALSE(demux.IsRuntimeDisabled(1));

  // Restore the original FFmpeg-owned stream before freeing the context.
  demux.m_pFormatContext->streams[1] = stream;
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

namespace
{
class FixtureInputStream final : public CDVDInputStream, public CDVDInputStream::IPosTime
{
public:
  FixtureInputStream(const CFileItem& item, std::vector<uint8_t> bytes, bool usePosTime = false)
    : CDVDInputStream(DVDSTREAM_TYPE_FILE, item), m_bytes(std::move(bytes)), m_usePosTime(usePosTime)
  {
  }

  int Read(uint8_t* buffer, int size) override
  {
    ++m_readCalls;
    const size_t available = m_bytes.size() - m_position;
    const size_t count = std::min(available, static_cast<size_t>(size));
    if (count == 0)
      return 0;
    std::memcpy(buffer, m_bytes.data() + m_position, count);
    m_position += count;
    m_bytesRead += count;
    return static_cast<int>(count);
  }

  int64_t Seek(int64_t offset, int whence) override
  {
    if (whence == DVDSTREAM_SEEK_POSSIBLE)
      return 1;
    ++m_seekCalls;
    int64_t base = 0;
    if (whence == SEEK_CUR)
      base = static_cast<int64_t>(m_position);
    else if (whence == SEEK_END)
      base = static_cast<int64_t>(m_bytes.size());
    const int64_t target = base + offset;
    if (target < 0 || static_cast<uint64_t>(target) > m_bytes.size())
      return -1;
    m_position = static_cast<size_t>(target);
    return target;
  }

  int64_t GetLength() override { return static_cast<int64_t>(m_bytes.size()); }
  bool IsEOF() override { return m_position >= m_bytes.size(); }
  CDVDInputStream::IPosTime* GetIPosTime() override
  {
    return m_usePosTime ? static_cast<CDVDInputStream::IPosTime*>(this) : nullptr;
  }
  bool PosTime(int ms) override
  {
    m_posTimeCalls++;
    m_posTime = ms;
    return true;
  }
  size_t ReadCalls() const { return m_readCalls; }
  size_t SeekCalls() const { return m_seekCalls; }
  size_t BytesRead() const { return m_bytesRead; }
  size_t PosTimeCalls() const { return m_posTimeCalls; }
  int PosTimeValue() const { return m_posTime; }

private:
  std::vector<uint8_t> m_bytes;
  size_t m_position{0};
  size_t m_readCalls{0};
  size_t m_seekCalls{0};
  size_t m_bytesRead{0};
  bool m_usePosTime{false};
  size_t m_posTimeCalls{0};
  int m_posTime{0};
};

class PlaybackDemux final : public CDVDDemuxFFmpeg
{
public:
  int RetainedAvPacketResult() const { return m_pkt.result; }
  double CurrentPts() const { return m_currentPts; }
  bool HasSeekRecoveryPacket() const { return m_seekRecoveryPacket != nullptr; }
  const DemuxPacket* PendingSeekPacket() const { return m_seekRecoveryPacket; }
  bool CanTransfer(const DemuxPacket* packet) const
  {
    return CanTransferSeekRecoveryPacket(packet);
  }
  void SetCurrentPts(double pts) { m_currentPts = pts; }
};

std::vector<uint8_t> LoadFixture(const std::string& path)
{
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
} // namespace

TEST(TestDVDDemuxFFmpegStreamControl, SeekRecoveryTransfersItsPacketWithoutReprocessing)
{
  size_t fixtureIndex = 0;
  for (const std::string relativeFixture :
      {"xbmc/cores/VideoPlayer/test/testdata/seek_h264_160x90_10fps.mkv",
       "xbmc/cores/VideoPlayer/test/testdata/seek_hevc_64x64_5fps.mkv"})
  {
    SCOPED_TRACE(relativeFixture);
    const std::string fixture = XBMC_REF_FILE_PATH(relativeFixture);
    const std::vector<uint8_t> bytes = LoadFixture(fixture);
    ASSERT_FALSE(bytes.empty());

    CFileItem item(fixture, false);
    auto input = std::make_shared<FixtureInputStream>(item, bytes);
    PlaybackDemux demux;
    ASSERT_TRUE(demux.Open(input, false));
    ASSERT_GT(demux.GetNrOfStreams(), 0);
    const size_t sourceSeeksBefore = input->SeekCalls();
    const size_t sourceReadsBefore = input->ReadCalls();
    const size_t sourceBytesBefore = input->BytesRead();

    double requestedStart = DVD_NOPTS_VALUE;
    ASSERT_TRUE(demux.SeekTime(5000, true, &requestedStart));
    EXPECT_GT(input->SeekCalls(), sourceSeeksBefore)
        << "the production FFmpeg seek must cross the input source boundary";
    EXPECT_DOUBLE_EQ(requestedStart, DVD_MSEC_TO_TIME(5000));
    ASSERT_NE(demux.CurrentPts(), DVD_NOPTS_VALUE);
    ASSERT_TRUE(demux.HasSeekRecoveryPacket());
    EXPECT_EQ(demux.RetainedAvPacketResult(), -1)
        << "the packet observed during timestamp recovery must be transferred, not retained for a "
           "second materialization";
    const std::string prefix = "fixture" + std::to_string(fixtureIndex++);
    RecordProperty(prefix + "_seek_recovery_packet_pending",
                   std::to_string(demux.HasSeekRecoveryPacket()));
    RecordProperty(prefix + "_raw_avpacket_retained_after_recovery",
                   std::to_string(demux.RetainedAvPacketResult() >= 0));

    const size_t readsAtSeekCompletion = input->ReadCalls();
    const size_t bytesAtSeekCompletion = input->BytesRead();
    const size_t seeksAtSeekCompletion = input->SeekCalls();
    DemuxPacket* first = demux.Read();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(input->ReadCalls(), readsAtSeekCompletion);
    EXPECT_EQ(input->BytesRead(), bytesAtSeekCompletion);
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());
    EXPECT_NE(first->iStreamId, DMX_SPECIALID_STREAMCHANGE);
    EXPECT_NE(first->pts, DVD_NOPTS_VALUE);
    EXPECT_TRUE(first->recoveryPoint);
    const double firstTimestamp = first->dts != DVD_NOPTS_VALUE ? first->dts : first->pts;
    EXPECT_DOUBLE_EQ(demux.CurrentPts(), firstTimestamp);
    RecordProperty(prefix + "_recovery_packet_consumed_by_first_read",
                   std::to_string(!demux.HasSeekRecoveryPacket()));
    RecordProperty(prefix + "_source_reads_through_seek",
                   std::to_string(readsAtSeekCompletion - sourceReadsBefore));
    RecordProperty(prefix + "_source_bytes_through_seek",
                   std::to_string(bytesAtSeekCompletion - sourceBytesBefore));
    RecordProperty(prefix + "_source_seek_callbacks_through_seek",
                   std::to_string(seeksAtSeekCompletion - sourceSeeksBefore));
    RecordProperty(prefix + "_source_reads_for_recovered_packet",
                   std::to_string(input->ReadCalls() - readsAtSeekCompletion));
    RecordProperty(prefix + "_source_bytes_for_recovered_packet",
                   std::to_string(input->BytesRead() - bytesAtSeekCompletion));
    CDVDDemuxUtils::FreeDemuxPacket(first);

    DemuxPacket* following = demux.Read();
    ASSERT_NE(following, nullptr);
    const double followingTimestamp =
        following->dts != DVD_NOPTS_VALUE ? following->dts : following->pts;
    EXPECT_GT(followingTimestamp, firstTimestamp)
        << "the recovered packet must be delivered once, followed by the next packet in order";
    CDVDDemuxUtils::FreeDemuxPacket(following);

    double secondStart = DVD_NOPTS_VALUE;
    ASSERT_TRUE(demux.SeekTime(6000, true, &secondStart));
    ASSERT_TRUE(demux.HasSeekRecoveryPacket());
    DemuxPacket* second = demux.Read();
    ASSERT_NE(second, nullptr);
    const double secondTimestamp = second->dts != DVD_NOPTS_VALUE ? second->dts : second->pts;
    EXPECT_DOUBLE_EQ(demux.CurrentPts(), secondTimestamp)
        << "a later seek must publish its packet rather than the prior seek's packet";
    CDVDDemuxUtils::FreeDemuxPacket(second);

    double beyondEnd = DVD_NOPTS_VALUE;
    EXPECT_FALSE(demux.SeekTime(10000, true, &beyondEnd));
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());

    demux.Dispose();
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());
  }
}

TEST(TestDVDDemuxFFmpegStreamControl, PositionTimeSeekDoesNotEnterFfmpegRecovery)
{
  const std::string fixture =
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/h264_8bit_320x240.mkv");
  auto input = std::make_shared<FixtureInputStream>(CFileItem(fixture, false),
                                                    LoadFixture(fixture), true);
  PlaybackDemux demux;
  ASSERT_TRUE(demux.Open(input, false));

  double start = DVD_NOPTS_VALUE;
  ASSERT_TRUE(demux.SeekTime(750, true, &start));
  EXPECT_EQ(input->PosTimeCalls(), 1);
  EXPECT_EQ(input->PosTimeValue(), 750);
  EXPECT_EQ(start, DVD_NOPTS_VALUE);
  EXPECT_FALSE(demux.HasSeekRecoveryPacket());
}

TEST(TestDVDDemuxFFmpegStreamControl, UntimedMatroskaPacketDoesNotEndTimestampRecovery)
{
  const std::string fixture =
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/seek_h264_160x90_10fps.mkv");
  auto input = std::make_shared<FixtureInputStream>(CFileItem(fixture, false),
                                                    LoadFixture(fixture));
  PlaybackDemux demux;
  ASSERT_TRUE(demux.Open(input, false));

  DemuxPacket packet{};
  packet.iStreamId = 0;
  demux.SetCurrentPts(DVD_NOPTS_VALUE);
  EXPECT_FALSE(demux.CanTransfer(&packet));

  demux.SetCurrentPts(DVD_MSEC_TO_TIME(1000));
  EXPECT_TRUE(demux.CanTransfer(&packet));

  packet.iStreamId = DMX_SPECIALID_STREAMCHANGE;
  EXPECT_FALSE(demux.CanTransfer(&packet));
}

TEST(TestDVDDemuxFFmpegStreamControl, RawH264WithoutTimestampsUsesUnchangedFallback)
{
  const std::string fixture =
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/seek_h264_raw_no_timestamps.h264");
  auto input = std::make_shared<FixtureInputStream>(CFileItem(fixture, false),
                                                    LoadFixture(fixture));
  PlaybackDemux demux;
  ASSERT_TRUE(demux.Open(input, false));

  double requestedStart = DVD_NOPTS_VALUE;
  if (!demux.SeekTime(5000, true, &requestedStart))
  {
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());
    GTEST_SKIP() << "the raw H.264 demuxer did not admit a time seek on this FFmpeg build";
  }

  EXPECT_FALSE(demux.HasSeekRecoveryPacket())
      << "raw H.264 is outside the Matroska packet-transfer path";
  EXPECT_EQ(demux.CurrentPts(), DVD_NOPTS_VALUE)
      << "the elementary stream has no container timestamps";
  EXPECT_LT(demux.RetainedAvPacketResult(), 0)
      << "the raw elementary-stream seek reaches EOF without a timed recovery packet";
  EXPECT_EQ(demux.Read(), nullptr);
}

TEST(TestDVDDemuxFFmpegStreamControl, MovSeekRecoveryTransfersPreparedPacket)
{
  for (const std::string relativeFixture :
       {"xbmc/cores/VideoPlayer/test/testdata/seek_h264_reordered.mp4",
        "xbmc/cores/VideoPlayer/test/testdata/seek_hevc10_audio.mp4"})
  {
    SCOPED_TRACE(relativeFixture);
    const std::string fixture = XBMC_REF_FILE_PATH(relativeFixture);
    const auto bytes = LoadFixture(fixture);
    ASSERT_FALSE(bytes.empty());
    auto input = std::make_shared<FixtureInputStream>(CFileItem(fixture, false), bytes);
    PlaybackDemux demux;
    ASSERT_TRUE(demux.Open(input, false));
    ASSERT_GT(demux.GetStreamLength(), 6000);
    using Packet = std::unique_ptr<DemuxPacket, decltype(&CDVDDemuxUtils::FreeDemuxPacket)>;
    for (const int target : {2000, 5000})
    {
      double start = DVD_NOPTS_VALUE;
      ASSERT_TRUE(demux.SeekTime(target, true, &start));
      EXPECT_DOUBLE_EQ(start, DVD_MSEC_TO_TIME(target));
      ASSERT_NE(demux.CurrentPts(), DVD_NOPTS_VALUE);
      ASSERT_TRUE(demux.HasSeekRecoveryPacket()) << "MOV must transfer its prepared recovery packet";
      const auto* pending = demux.PendingSeekPacket();
      ASSERT_GT(pending->iSize, 0);
      const auto pts = pending->pts;
      const auto dts = pending->dts;
      const auto duration = pending->duration;
      const auto id = pending->iStreamId;
      const auto recovery = pending->recoveryPoint;
      const auto boundary = pending->m_recoveryBoundary;
      const auto classified = pending->m_recoveryBoundaryClassified;
      const auto sideData = pending->iSideDataElems;
      const std::vector<uint8_t> payload(pending->pData, pending->pData + pending->iSize);
      const auto reads = input->ReadCalls();
      const auto seeks = input->SeekCalls();
      const auto acquired = input->BytesRead();
      EXPECT_EQ(demux.RetainedAvPacketResult(), -1);
      Packet first(demux.Read(), &CDVDDemuxUtils::FreeDemuxPacket);
      ASSERT_NE(first, nullptr);
      EXPECT_EQ(first.get(), pending);
      EXPECT_EQ(first->iStreamId, id);
      EXPECT_DOUBLE_EQ(first->pts, pts);
      EXPECT_DOUBLE_EQ(first->dts, dts);
      EXPECT_DOUBLE_EQ(first->duration, duration);
      EXPECT_EQ(first->recoveryPoint, recovery);
      EXPECT_EQ(first->m_recoveryBoundary, boundary);
      EXPECT_EQ(first->m_recoveryBoundaryClassified, classified);
      EXPECT_EQ(first->iSideDataElems, sideData);
      ASSERT_EQ(first->iSize, static_cast<int>(payload.size()));
      EXPECT_TRUE(std::equal(payload.begin(), payload.end(), first->pData));
      EXPECT_EQ(input->ReadCalls(), reads);
      EXPECT_EQ(input->SeekCalls(), seeks);
      EXPECT_EQ(input->BytesRead(), acquired);
      EXPECT_FALSE(demux.HasSeekRecoveryPacket());
      Packet next(demux.Read(), &CDVDDemuxUtils::FreeDemuxPacket);
      ASSERT_NE(next, nullptr);
      EXPECT_NE(next.get(), first.get());
      EXPECT_TRUE(next->iStreamId != id || next->pts != pts || next->dts != dts);
    }

    ASSERT_TRUE(demux.SeekTime(2000, true));
    ASSERT_TRUE(demux.HasSeekRecoveryPacket());
    demux.Flush();
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());
    ASSERT_TRUE(demux.SeekTime(5000, true));
    ASSERT_TRUE(demux.HasSeekRecoveryPacket());
    ASSERT_TRUE(demux.SeekTime(2000, true));
    ASSERT_TRUE(demux.HasSeekRecoveryPacket());
    const auto* replacement = demux.PendingSeekPacket();
    Packet first(demux.Read(), &CDVDDemuxUtils::FreeDemuxPacket);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first.get(), replacement);
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());
    ASSERT_TRUE(demux.SeekTime(5000, true));
    EXPECT_FALSE(demux.SeekTime(20000, true));
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());
    demux.Dispose();
    EXPECT_FALSE(demux.HasSeekRecoveryPacket());
  }
}
