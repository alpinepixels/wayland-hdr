/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Sinks/pipewire/AESinkPipewire.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireCore.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireNode.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireStream.h"
#include "threads/Event.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <vector>

#include <gtest/gtest.h>
#include <pipewire/keys.h>

#include <pipewire/core.h>

using namespace AE;
using namespace AE::SINK;

TEST(TestAESinkPipewire, RejectsRawInitializationCapabilityWithoutExactStreamType)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;

  EXPECT_FALSE(CAESinkPipewire::SupportsRawFormat(format, {}));
  EXPECT_FALSE(CAESinkPipewire::SupportsRawFormat(
      format, {CAEStreamInfo::STREAM_TYPE_AC3}));
  EXPECT_TRUE(CAESinkPipewire::SupportsRawFormat(
      format, {CAEStreamInfo::STREAM_TYPE_EAC3}));
}

TEST(TestAESinkPipewire, SixChannelPcmEndpointWithAdvertisedTrueHdRemainsAdmissible)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;

  EXPECT_EQ(CAESinkPipewire::RequiredRawCarrierChannels(format.m_streamInfo.m_type), 8U);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                format, {CAEStreamInfo::STREAM_TYPE_TRUEHD}),
            PipewireRawFormatAdmission::SUPPORTED);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(format, {}),
            PipewireRawFormatAdmission::STREAM_TYPE_UNADVERTISED);

  // PCM speaker topology is intentionally absent from raw admission. The
  // PipeWire encoded EnumFormat is the authority; the 7.1 carrier is created
  // internally after codec selection.
}

TEST(TestAESinkPipewire, TopologyTransitionPcmToTrueHdRequalifiesRawSuccessor)
{
  AEAudioFormat currentContract;
  currentContract.m_dataFormat = AE_FMT_RAW;
  currentContract.m_sampleRate = 192000;
  currentContract.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;

  // Prior PCM qualification grants no authority for the new RAW contract.
  // The successor incarnation must publish the exact current codec before it
  // can be admitted.
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                currentContract, {CAEStreamInfo::STREAM_TYPE_EAC3}),
            PipewireRawFormatAdmission::STREAM_TYPE_UNADVERTISED);
  EXPECT_FALSE(CAESinkPipewire::SupportsRawFormat(
      currentContract, {CAEStreamInfo::STREAM_TYPE_EAC3}));

  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                currentContract, {CAEStreamInfo::STREAM_TYPE_TRUEHD}),
            PipewireRawFormatAdmission::SUPPORTED);
  EXPECT_TRUE(CAESinkPipewire::SupportsRawFormat(
      currentContract, {CAEStreamInfo::STREAM_TYPE_TRUEHD}));
}

TEST(TestAESinkPipewire, SixChannelPcmEndpointWithAdvertisedDtsHdMaRemainsAdmissible)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;

  EXPECT_EQ(CAESinkPipewire::RequiredRawCarrierChannels(format.m_streamInfo.m_type), 8U);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                format, {CAEStreamInfo::STREAM_TYPE_DTSHD_MA}),
            PipewireRawFormatAdmission::SUPPORTED);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(format, {}),
            PipewireRawFormatAdmission::STREAM_TYPE_UNADVERTISED);
}

TEST(TestAESinkPipewire, RawCarrierLanesAreRetainedForPipewireBufferGeometry)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  for (unsigned int lane = 0; lane < 8; ++lane)
    format.m_channelLayout += AE_CH_RAW;

  // CAEBitstreamPacker supplies AE_CH_RAW lanes for IEC61937. They have no
  // speaker-position representation, but their count is the exact PipeWire
  // buffer stride/frame-size geometry.
  EXPECT_EQ(CAESinkPipewire::PassthroughCarrierChannelCount(format), 8U);
  EXPECT_EQ(CAESinkPipewire::PassthroughCarrierChannelCount(format) * 2, 16U);
  EXPECT_TRUE(CAESinkPipewire::HasValidPassthroughCarrierGeometry(format));
}

TEST(TestAESinkPipewire, ZeroLaneRawCarrierGeometryIsRejectedBeforePipewireConnection)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;

  EXPECT_EQ(CAESinkPipewire::PassthroughCarrierChannelCount(format), 0U);
  EXPECT_FALSE(CAESinkPipewire::HasValidPassthroughCarrierGeometry(format));
}

TEST(TestAESinkPipewire, NonHbrDtsHdUsesTwoCarrierChannels)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;

  EXPECT_EQ(CAESinkPipewire::RequiredRawCarrierChannels(format.m_streamInfo.m_type), 2U);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                format, {CAEStreamInfo::STREAM_TYPE_DTSHD}),
            PipewireRawFormatAdmission::SUPPORTED);
}

TEST(TestAESinkPipewire, WritableOnlyAfterActiveNeedsDataPublication)
{
  using KODI::PIPEWIRE::CPipewireStream;

  EXPECT_FALSE(CPipewireStream::IsWritableState(true, PW_STREAM_STATE_PAUSED, true));
  EXPECT_FALSE(CPipewireStream::IsWritableState(true, PW_STREAM_STATE_STREAMING, false));
  EXPECT_TRUE(CPipewireStream::IsWritableState(true, PW_STREAM_STATE_STREAMING, true));
  EXPECT_FALSE(CPipewireStream::IsWritableState(false, PW_STREAM_STATE_STREAMING, true));
}

TEST(TestAESinkPipewire, ProcessCapacityPublicationReturnsWithoutActorAcknowledgement)
{
  CEvent capacity;
  bool processReturned = false;

  // This is the exact notification operation called by Process(). No actor
  // queue/Accept acknowledgement is supplied or permitted at this boundary.
  KODI::PIPEWIRE::PublishTransportCapacity(&capacity);
  processReturned = true;

  EXPECT_TRUE(processReturned);
  EXPECT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
}

TEST(TestAESinkPipewire, EstablishedPipewireTerminalStatesWakeClassification)
{
  using KODI::PIPEWIRE::IsPipewireStreamTerminal;

  EXPECT_FALSE(IsPipewireStreamTerminal(false, PW_STREAM_STATE_UNCONNECTED));
  EXPECT_TRUE(IsPipewireStreamTerminal(false, PW_STREAM_STATE_ERROR));
  EXPECT_TRUE(IsPipewireStreamTerminal(true, PW_STREAM_STATE_ERROR));
  EXPECT_TRUE(IsPipewireStreamTerminal(true, PW_STREAM_STATE_UNCONNECTED));
}

TEST(TestAESinkPipewire, LostCurrentConnectionRequiresReplacement)
{
  EXPECT_TRUE(CAESinkPipewire::ShouldAcquirePipewireConnection(false, false));
  EXPECT_FALSE(CAESinkPipewire::ShouldAcquirePipewireConnection(true, false));
  EXPECT_TRUE(CAESinkPipewire::ShouldAcquirePipewireConnection(true, true));
}

TEST(TestAESinkPipewire, OnlyCoreErrorInvalidatesConnectionGeneration)
{
  EXPECT_TRUE(KODI::PIPEWIRE::CPipewireCore::IsCoreError(PW_ID_CORE));
  EXPECT_FALSE(KODI::PIPEWIRE::CPipewireCore::IsCoreError(PW_ID_CORE + 1));
}

TEST(TestAESinkPipewire, SameGenerationRecoveryRequiresHealthyConnection)
{
  EXPECT_TRUE(CAESinkPipewire::CanRecoverPipewireSameGeneration(true, false, true, true));
  EXPECT_FALSE(CAESinkPipewire::CanRecoverPipewireSameGeneration(true, true, true, true));
  EXPECT_FALSE(CAESinkPipewire::CanRecoverPipewireSameGeneration(true, false, false, true));
  EXPECT_FALSE(CAESinkPipewire::CanRecoverPipewireSameGeneration(true, false, true, false));
}

TEST(TestAESinkPipewire, PipewireTerminalStateActionWakesOnlyEstablishedStreams)
{
  using KODI::PIPEWIRE::GetPipewireStreamStateAction;

  const auto initialUnconnected =
      GetPipewireStreamStateAction(false, PW_STREAM_STATE_UNCONNECTED);
  EXPECT_FALSE(initialUnconnected.terminal);
  EXPECT_FALSE(initialUnconnected.wakeTransport);

  const auto establishedError =
      GetPipewireStreamStateAction(true, PW_STREAM_STATE_ERROR);
  EXPECT_TRUE(establishedError.terminal);
  EXPECT_TRUE(establishedError.wakeTransport);

  const auto establishedUnconnected =
      GetPipewireStreamStateAction(true, PW_STREAM_STATE_UNCONNECTED);
  EXPECT_TRUE(establishedUnconnected.terminal);
  EXPECT_TRUE(establishedUnconnected.wakeTransport);
}

TEST(TestAESinkPipewire, TopologyRecoveryDoesNotRequirePublishedTerminalFlag)
{
  // The topology probe is the authorization for this entry path. A stream
  // which is still waiting for its ERROR/UNCONNECTED callback remains a valid
  // recovery context when its old registry incarnation is already absent.
  EXPECT_TRUE(CAESinkPipewire::HasRecoveryContext(true, true));
  EXPECT_FALSE(CAESinkPipewire::HasRecoveryContext(false, true));
  EXPECT_FALSE(CAESinkPipewire::HasRecoveryContext(true, false));
}

TEST(TestAESinkPipewire, RealtimeTransportWaitsForCompletePipewireRequest)
{
  using KODI::PIPEWIRE::PipewireSpscTransport;

  PipewireSpscTransport transport;
  transport.Configure(1, 8);

  const std::array<uint8_t, 8> source{
      0, 1, 2, 3, 4, 5, 6, 7};

  std::array<uint8_t, 8> output{};

  EXPECT_EQ(
      transport.Write(
          source.data(),
          6),
      6U);

  EXPECT_EQ(
      transport.QueuedFrames(),
      6U);

  // Never intentionally pace encoded PipeWire with a short callback buffer.
  EXPECT_EQ(
      transport.ReadExact(
          output.data(),
          8),
      0U);

  EXPECT_EQ(
      transport.QueuedFrames(),
      6U);

  EXPECT_EQ(
      transport.Write(
          source.data() + 6,
          2),
      2U);

  EXPECT_EQ(
      transport.ReadExact(
          output.data(),
          8),
      8U);

  EXPECT_EQ(
      output,
      source);

  EXPECT_EQ(
      transport.QueuedFrames(),
      0U);
}

TEST(TestAESinkPipewire, RealtimeTransportBridgesTrueHdCarrierBoundaryIntoPipewireQuantum)
{
  using KODI::PIPEWIRE::PipewireSpscTransport;

  PipewireSpscTransport transport;

  // Mirrors the runtime geometry:
  //   TrueHD MAT carrier = 3840 physical frames
  //   PipeWire request   = 4096 physical frames
  //   prepared capacity  = 9600 frames
  transport.Configure(
      1,
      9600);

  std::vector<uint8_t> carrierA(3840);
  std::vector<uint8_t> carrierB(3840);
  std::vector<uint8_t> output(4096);

  for (size_t i = 0;
       i < carrierA.size();
       ++i)
  {
    carrierA[i] =
        static_cast<uint8_t>(
            i & 0xff);
  }

  for (size_t i = 0;
       i < carrierB.size();
       ++i)
  {
    carrierB[i] =
        static_cast<uint8_t>(
            (i + 17) & 0xff);
  }

  ASSERT_EQ(
      transport.Write(
          carrierA.data(),
          carrierA.size()),
      3840U);

  ASSERT_EQ(
      transport.Write(
          carrierB.data(),
          carrierB.size()),
      3840U);

  ASSERT_EQ(
      transport.ReadExact(
          output.data(),
          output.size()),
      4096U);

  EXPECT_TRUE(
      std::equal(
          carrierA.begin(),
          carrierA.end(),
          output.begin()));

  EXPECT_TRUE(
      std::equal(
          carrierB.begin(),
          carrierB.begin() + 256,
          output.begin() + 3840));

  EXPECT_EQ(
      transport.QueuedFrames(),
      3584U);
}

TEST(TestAESinkPipewire, RealtimeTransportWrapsWithoutLosingFrameOrder)
{
  using KODI::PIPEWIRE::PipewireSpscTransport;

  PipewireSpscTransport transport;
  transport.Configure(1, 8);

  const std::array<uint8_t, 8> first{
      0, 1, 2, 3, 4, 5, 6, 7};

  const std::array<uint8_t, 4> second{
      12, 13, 14, 15};

  std::array<uint8_t, 4> prefix{};
  std::array<uint8_t, 8> wrapped{};

  EXPECT_EQ(
      transport.Write(
          first.data(),
          first.size()),
      8U);

  EXPECT_EQ(
      transport.ReadExact(
          prefix.data(),
          prefix.size()),
      4U);

  EXPECT_EQ(
      prefix,
      (std::array<uint8_t, 4>{
          0, 1, 2, 3}));

  EXPECT_EQ(
      transport.Write(
          second.data(),
          second.size()),
      4U);

  EXPECT_EQ(
      transport.QueuedFrames(),
      8U);

  EXPECT_EQ(
      transport.ReadExact(
          wrapped.data(),
          wrapped.size()),
      8U);

  EXPECT_EQ(
      wrapped,
      (std::array<uint8_t, 8>{
          4, 5, 6, 7,
          12, 13, 14, 15}));

  EXPECT_EQ(
      transport.QueuedFrames(),
      0U);
}

TEST(TestAESinkPipewire, RealtimeTransportDiscardRevokesQueuedPrefix)
{
  using KODI::PIPEWIRE::PipewireSpscTransport;

  PipewireSpscTransport transport;
  transport.Configure(1, 8);

  const std::array<uint8_t, 8> oldGeneration{
      0, 1, 2, 3, 4, 5, 6, 7};

  const std::array<uint8_t, 8> newGeneration{
      8, 9, 10, 11, 12, 13, 14, 15};

  std::array<uint8_t, 8> output{};

  EXPECT_EQ(
      transport.Write(
          oldGeneration.data(),
          oldGeneration.size()),
      8U);

  transport.Discard();

  // Logical inventory is invalid immediately, but storage is reclaimed only
  // after the consumer sees the discard barrier.
  EXPECT_EQ(
      transport.QueuedFrames(),
      0U);

  EXPECT_EQ(
      transport.Write(
          newGeneration.data(),
          newGeneration.size()),
      0U);

  EXPECT_EQ(
      transport.ReadExact(
          output.data(),
          1),
      0U);

  EXPECT_EQ(
      transport.Write(
          newGeneration.data(),
          newGeneration.size()),
      8U);

  EXPECT_EQ(
      transport.ReadExact(
          output.data(),
          output.size()),
      8U);

  EXPECT_EQ(
      output,
      newGeneration);
}

TEST(TestAESinkPipewire, RealtimeTransportTracksPreparedAbsoluteRanges)
{
  using KODI::PIPEWIRE::PipewireSpscTransport;

  PipewireSpscTransport transport;
  transport.Configure(1, 8);

  const std::array<uint8_t, 8> source{
      0, 1, 2, 3, 4, 5, 6, 7};

  const auto first =
      transport.WriteTracked(
          source.data(),
          6);

  ASSERT_TRUE(first.IsValid());
  EXPECT_EQ(first.frames, 6U);
  EXPECT_EQ(first.epoch, 1U);
  EXPECT_EQ(first.beginFrame, 0U);
  EXPECT_EQ(first.endFrame, 6U);

  const auto second =
      transport.WriteTracked(
          source.data() + 6,
          2);

  ASSERT_TRUE(second.IsValid());
  EXPECT_EQ(second.frames, 2U);
  EXPECT_EQ(second.epoch, first.epoch);
  EXPECT_EQ(second.beginFrame, first.endFrame);
  EXPECT_EQ(second.endFrame, 8U);
}

TEST(TestAESinkPipewire, RealtimePcmPartialRequestPreservesExactMediaReceipt)
{
  KODI::PIPEWIRE::PipewireSpscTransport transport;
  transport.Configure(1, 2048);
  std::array<uint8_t, 736> source{};
  source.fill(42);
  std::array<uint8_t, 1024> output{};
  ASSERT_EQ(transport.Write(source.data(), source.size()), source.size());
  EXPECT_FALSE(transport.ReadExactTracked(output.data(), output.size()).IsValid());
  EXPECT_EQ(transport.QueuedFrames(), 736U);
  const auto range = transport.ReadUpToTracked(output.data(), output.size());
  ASSERT_TRUE(range.IsValid());
  EXPECT_EQ(range.frames, 736U);
  EXPECT_EQ(range.endFrame - range.beginFrame, 736U);
  EXPECT_TRUE(std::equal(source.begin(), source.end(), output.begin()));
  EXPECT_EQ(output[736], 0U);
  EXPECT_EQ(transport.GetPhysicalCursor().submittedThroughFrame, 0U);
  EXPECT_EQ(transport.QueuedFrames(), 0U);
  transport.PublishPhysicalSubmission(range);
  EXPECT_EQ(transport.GetPhysicalCursor().submittedThroughFrame, range.endFrame);
  EXPECT_FALSE(transport.ReadUpToTracked(output.data(), output.size()).IsValid());
}

TEST(TestAESinkPipewire, RealtimeTransportPreparedReadIsNotPhysicalReceipt)
{
  using KODI::PIPEWIRE::PipewireSpscTransport;

  PipewireSpscTransport transport;
  transport.Configure(1, 8);

  const std::array<uint8_t, 8> source{
      0, 1, 2, 3, 4, 5, 6, 7};

  std::array<uint8_t, 8> output{};

  ASSERT_EQ(
      transport.Write(
          source.data(),
          source.size()),
      source.size());

  const auto consumed =
      transport.ReadExactTracked(
          output.data(),
          output.size());

  ASSERT_TRUE(consumed.IsValid());

  // Merely removing prepared bytes from the SPSC is not yet a physical
  // receipt. PipeWire must successfully queue the corresponding graph buffer.
  auto cursor =
      transport.GetPhysicalCursor();

  EXPECT_EQ(cursor.epoch, 0U);
  EXPECT_EQ(cursor.submittedThroughFrame, 0U);

  transport.PublishPhysicalSubmission(
      consumed);

  cursor =
      transport.GetPhysicalCursor();

  EXPECT_EQ(cursor.epoch, consumed.epoch);
  EXPECT_EQ(cursor.submittedThroughFrame, consumed.endFrame);
}

TEST(TestAESinkPipewire, RealtimeTransportDiscardStartsNewReceiptEpoch)
{
  using KODI::PIPEWIRE::PipewireSpscTransport;

  PipewireSpscTransport transport;
  transport.Configure(1, 8);

  const std::array<uint8_t, 8> oldGeneration{
      0, 1, 2, 3, 4, 5, 6, 7};

  const std::array<uint8_t, 8> newGeneration{
      8, 9, 10, 11, 12, 13, 14, 15};

  std::array<uint8_t, 8> output{};

  const auto oldPrepared =
      transport.WriteTracked(
          oldGeneration.data(),
          oldGeneration.size());

  ASSERT_TRUE(oldPrepared.IsValid());
  EXPECT_EQ(oldPrepared.epoch, 1U);

  transport.Discard();

  EXPECT_EQ(
      transport.CurrentEpoch(),
      2U);

  // Consumer acknowledges the discard barrier; old bytes never become a
  // physical receipt.
  EXPECT_EQ(
      transport.ReadExact(
          output.data(),
          1),
      0U);

  const auto newPrepared =
      transport.WriteTracked(
          newGeneration.data(),
          newGeneration.size());

  ASSERT_TRUE(newPrepared.IsValid());

  EXPECT_EQ(newPrepared.epoch, 2U);

  // Absolute positions remain monotonic across discard.
  EXPECT_EQ(newPrepared.beginFrame, 8U);
  EXPECT_EQ(newPrepared.endFrame, 16U);

  const auto newConsumed =
      transport.ReadExactTracked(
          output.data(),
          output.size());

  ASSERT_TRUE(newConsumed.IsValid());
  EXPECT_EQ(newConsumed.epoch, 2U);
  EXPECT_EQ(newConsumed.beginFrame, 8U);
  EXPECT_EQ(newConsumed.endFrame, 16U);

  transport.PublishPhysicalSubmission(
      newConsumed);

  const auto cursor =
      transport.GetPhysicalCursor();

  EXPECT_EQ(cursor.epoch, 2U);
  EXPECT_EQ(cursor.submittedThroughFrame, 16U);
  EXPECT_EQ(output, newGeneration);
}

TEST(TestAESinkPipewire, PreparedSinkResultIsNotPhysicalAcceptance)
{
  AESinkTransportResult result;

  result.status =
      AESinkTransportStatus::PREPARED;

  result.acceptedFrames =
      3840;

  result.preparedRange = {
      7,
      4096,
      7936};

  EXPECT_EQ(
      result.status,
      AESinkTransportStatus::PREPARED);

  EXPECT_NE(
      result.status,
      AESinkTransportStatus::ACCEPTED);

  EXPECT_NE(
      result.status,
      AESinkTransportStatus::PARTIAL);

  EXPECT_TRUE(
      result.preparedRange.IsValid(
          result.acceptedFrames));
}

TEST(TestAESinkPipewire, PhysicalCursorIsIndependentOfPreparedRange)
{
  AESinkPreparedRange prepared{
      3,
      100,
      200};

  AESinkPhysicalCursor cursor{
      3,
      150};

  ASSERT_TRUE(
      prepared.IsValid(100));

  ASSERT_TRUE(
      cursor.IsValid());

  // Prepared ownership can lead the actual physical queue boundary.
  EXPECT_LT(
      cursor.submittedThroughFrame,
      prepared.endFrame);
}

TEST(TestAESinkPipewire, ReconfigureTargetUsesStableNodeNameAndAnyConnectTarget)
{
  using namespace KODI::PIPEWIRE;

  // 66 is the registry/global id and 98 is the object serial from Retest 5.
  // They are diagnostic facts, never dual connection targets. A recreated
  // device may receive new values for both while retaining its configured
  // node.name.
  const auto first = MakePipewireTarget(66, "alsa_output.hdmi-surround", "66", "98", "45");
  const auto recreated =
      MakePipewireTarget(109, "alsa_output.hdmi-surround", "109", "141", "45");

  EXPECT_EQ(first.registryNodeId, 66U);
  EXPECT_EQ(first.objectId, "66");
  EXPECT_EQ(first.objectSerial, "98");
  EXPECT_EQ(first.targetObject, "alsa_output.hdmi-surround");
  EXPECT_EQ(first.source, PipewireTargetObjectSource::NODE_NAME);
  EXPECT_EQ(recreated.targetObject, first.targetObject);
  EXPECT_EQ(GetPipewireConnectTargetId(), PW_ID_ANY);
}

TEST(TestAESinkPipewire, TargetSerialIsCompatibilityFallbackNotObjectId)
{
  using namespace KODI::PIPEWIRE;

  const auto serialFallback = MakePipewireTarget(66, "", "66", "98", "45");
  const auto idOnly = MakePipewireTarget(66, "", "66", "", "45");

  EXPECT_EQ(serialFallback.targetObject, "98");
  EXPECT_EQ(serialFallback.source, PipewireTargetObjectSource::OBJECT_SERIAL);
  EXPECT_TRUE(idOnly.targetObject.empty());
  EXPECT_EQ(idOnly.source, PipewireTargetObjectSource::NONE);
}

TEST(TestAESinkPipewire, EndpointObjectPathMatchesSuccessorWithNewNodeName)
{
  const PipewireEndpointIdentity identity{"", "hw:HDMI", "/dev/denon"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"", "hw:HDMI", "/dev/denon"}, "Audio/Sink", "alsa_output.hdmi-stereo",
      "101", "202", 77}};

  const auto result = ResolvePipewireEndpoint(identity, candidates);

  EXPECT_EQ(result.result, PipewireEndpointResolution::UNIQUE_MATCH);
  ASSERT_EQ(result.index, 0U);
  EXPECT_EQ(candidates[result.index].nodeName, "alsa_output.hdmi-stereo");
}

TEST(TestAESinkPipewire, EndpointParentRouteMatchesAcrossProfileObjectPaths)
{
  const PipewireEndpointIdentity identity{
      "alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:4:playback"},
      "Audio/Sink", "alsa_output.hdmi-stereo", "new-id", "new-serial", 77}};

  const auto result = ResolvePipewireEndpoint(identity, candidates);

  EXPECT_EQ(result.result, PipewireEndpointResolution::UNIQUE_MATCH);
  ASSERT_EQ(result.index, 0U);
}

TEST(TestAESinkPipewire, EndpointParentGlobalIdChangesPreserveParentRoute)
{
  const std::map<uint32_t, std::string> parentDeviceNames{
      {53, "alsa_card.pci-0000_15_00.1"},
      {87, "alsa_card.pci-0000_15_00.1"}};

  // The child IDs are live graph join keys. Both current IDs resolve to the
  // same parent device.name before the durable endpoint identities are built.
  const PipewireEndpointIdentity original{
      parentDeviceNames.at(53), "hdmi:1", "alsa:acp:Generic:5:playback"};
  const PipewireEndpointIdentity successor{
      parentDeviceNames.at(87), "hdmi:1", "alsa:acp:Generic:4:playback"};

  const std::vector<PipewireEndpointCandidate> candidates{{
      successor, "Audio/Sink", "alsa_output.hdmi-stereo", "new-id", "new-serial", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(original, candidates).result,
            PipewireEndpointResolution::UNIQUE_MATCH);
}

TEST(TestAESinkPipewire, PipewireTopologyProbeTransitionsUntilSuccessorAppears)
{
  EXPECT_EQ(ClassifyPipewireTopology(false, true, PipewireEndpointResolution::NO_MATCH,
                                     false, true, true),
            AESinkTopologyStatus::TRANSITIONING);
}

TEST(TestAESinkPipewire, PipewireTopologyProbeLosesMissingParent)
{
  EXPECT_EQ(ClassifyPipewireTopology(false, false, PipewireEndpointResolution::NO_MATCH,
                                     false, true, true),
            AESinkTopologyStatus::LOST);
}

TEST(TestAESinkPipewire, PipewireTopologyProbeAdmitsCompleteRawSuccessor)
{
  EXPECT_EQ(ClassifyPipewireTopology(false, true, PipewireEndpointResolution::UNIQUE_MATCH,
                                     true, true, true),
            AESinkTopologyStatus::REPLACED);
}

TEST(TestAESinkPipewire, PipewireTopologyProbeRejectsAuthoritativeRawUnsupported)
{
  EXPECT_EQ(ClassifyPipewireTopology(false, true, PipewireEndpointResolution::UNIQUE_MATCH,
                                     true, true, false),
            AESinkTopologyStatus::LOST);
}

TEST(TestAESinkPipewire, PipewireTopologyProbeWaitsForRawCapabilityPublication)
{
  EXPECT_EQ(ClassifyPipewireTopology(false, true, PipewireEndpointResolution::UNIQUE_MATCH,
                                     true, false, false),
            AESinkTopologyStatus::TRANSITIONING);
}

TEST(TestAESinkPipewire, PipewireTopologyProbeRejectsAmbiguousSuccessors)
{
  EXPECT_EQ(ClassifyPipewireTopology(false, true, PipewireEndpointResolution::AMBIGUOUS,
                                     false, true, true),
            AESinkTopologyStatus::LOST);
}

TEST(TestAESinkPipewire, FirstEmptyIec958PublicationCountsAsCapabilityChange)
{
  const std::set<spa_audio_iec958_codec> empty;

  EXPECT_TRUE(KODI::PIPEWIRE::HasIEC958CodecCapabilityChanged(false, empty, empty));
  EXPECT_FALSE(KODI::PIPEWIRE::HasIEC958CodecCapabilityChanged(true, empty, empty));
}

TEST(TestAESinkPipewire, FirstNonEmptyIec958PublicationCountsAsCapabilityChange)
{
  const std::set<spa_audio_iec958_codec> codecs{SPA_AUDIO_IEC958_CODEC_TRUEHD};

  EXPECT_TRUE(KODI::PIPEWIRE::HasIEC958CodecCapabilityChanged(false, {}, codecs));
}

TEST(TestAESinkPipewire, ChangedIec958PublicationCountsAsCapabilityChange)
{
  const std::set<spa_audio_iec958_codec> oldCodecs{SPA_AUDIO_IEC958_CODEC_AC3};
  const std::set<spa_audio_iec958_codec> currentCodecs{SPA_AUDIO_IEC958_CODEC_TRUEHD};

  EXPECT_TRUE(
      KODI::PIPEWIRE::HasIEC958CodecCapabilityChanged(true, oldCodecs, currentCodecs));
}

TEST(TestAESinkPipewire, EndpointParentRouteRejectsDifferentParent)
{
  const PipewireEndpointIdentity identity{
      "alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"alsa_card.pci-0000_03_00.1", "hdmi:1", "alsa:acp:Generic:4:playback"},
      "Audio/Sink", "alsa_output.hdmi-stereo", "101", "202", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::NO_MATCH);
}

TEST(TestAESinkPipewire, EndpointParentRouteRejectsDifferentAlsaRoute)
{
  const PipewireEndpointIdentity identity{
      "alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"alsa_card.pci-0000_15_00.1", "hdmi:2", "alsa:acp:Generic:4:playback"},
      "Audio/Sink", "alsa_output.hdmi-stereo", "101", "202", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::NO_MATCH);
}

TEST(TestAESinkPipewire, EndpointChildObjectPathDoesNotVetoParentRouteMatch)
{
  const PipewireEndpointIdentity identity{
      "alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"alsa_card.pci-0000_15_00.1", "hdmi:1", "child-object-path-changed"},
      "Audio/Sink", "different-node-name", "new-id", "new-serial", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::UNIQUE_MATCH);
}

TEST(TestAESinkPipewire, EndpointParentRouteOutranksLegacyFallback)
{
  const PipewireEndpointIdentity identity{
      "alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"};
  const std::vector<PipewireEndpointCandidate> candidates{
      {{"alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:4:playback"},
       "Audio/Sink", "hdmi-primary", "101", "202", 77},
      {{"", "hdmi:1", ""},
       "Audio/Sink", "hdmi-legacy", "102", "203", 78}};

  const auto result = ResolvePipewireEndpoint(identity, candidates);

  EXPECT_EQ(result.result, PipewireEndpointResolution::UNIQUE_MATCH);
  ASSERT_EQ(result.index, 0U);
  EXPECT_EQ(candidates[result.index].nodeName, "hdmi-primary");
}

TEST(TestAESinkPipewire, EndpointParentRouteContradictionRejectsObjectPath)
{
  const PipewireEndpointIdentity identity{
      "alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"alsa_card.pci-0000_03_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"},
      "Audio/Sink", "alsa_output.hdmi-surround", "101", "202", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::NO_MATCH);
}

TEST(TestAESinkPipewire, EndpointObjectPathFallbackMatchesWhenParentRouteUnavailable)
{
  const PipewireEndpointIdentity identity{"", "", "alsa:acp:Generic:5:playback"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"", "", "alsa:acp:Generic:5:playback"}, "Audio/Sink", "alsa_output.hdmi-stereo",
      "101", "202", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::UNIQUE_MATCH);
}

TEST(TestAESinkPipewire, EndpointAmbiguousIdentityFailsClosed)
{
  const PipewireEndpointIdentity identity{"", "", "/dev/denon"};
  const std::vector<PipewireEndpointCandidate> candidates{
      {{"", "", "/dev/denon"}, "Audio/Sink", "hdmi-a", "101", "201", 77},
      {{"", "", "/dev/denon"}, "Audio/Sink", "hdmi-b", "102", "202", 78}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::AMBIGUOUS);
}

TEST(TestAESinkPipewire, EndpointRegistryAndObjectIdentityChangesDoNotPreventResolution)
{
  const PipewireEndpointIdentity identity{"", "", "/dev/denon"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"", "", "/dev/denon"}, "Audio/Sink", "hdmi-stereo", "new-id",
      "new-serial", 999}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::UNIQUE_MATCH);
}

TEST(TestAESinkPipewire, EndpointResolverRequiresAudioSink)
{
  const PipewireEndpointIdentity identity{"", "", "/dev/denon"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"", "", "/dev/denon"}, "Audio/Source", "source", "101", "202", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::NO_MATCH);
}

TEST(TestAESinkPipewire, EndpointRuntimeCandidatePreservesNonSinkMediaClass)
{
  const PipewireEndpointIdentity identity{"", "", "/dev/denon"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"", "", "/dev/denon"}, "Audio/Source", "source", "101", "202", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::NO_MATCH);
}

TEST(TestAESinkPipewire, EndpointConflictingObjectPathDoesNotFallback)
{
  const PipewireEndpointIdentity identity{"", "", "/dev/denon"};
  const std::vector<PipewireEndpointCandidate> candidates{{
      {"", "", "/dev/other"}, "Audio/Sink", "hdmi-other", "101", "202", 77}};

  EXPECT_EQ(ResolvePipewireEndpoint(identity, candidates).result,
            PipewireEndpointResolution::NO_MATCH);
}

TEST(TestAESinkPipewire, EndpointPrimaryObjectPathOutranksFallbackCandidate)
{
  const PipewireEndpointIdentity identity{"", "", "/dev/denon"};
  const std::vector<PipewireEndpointCandidate> candidates{
      {{"", "", "/dev/denon"}, "Audio/Sink", "hdmi-primary", "101", "202", 77},
      {{"", "", ""}, "Audio/Sink", "hdmi-fallback", "102", "203", 78}};

  const auto result = ResolvePipewireEndpoint(identity, candidates);

  EXPECT_EQ(result.result, PipewireEndpointResolution::UNIQUE_MATCH);
  ASSERT_EQ(result.index, 0U);
  EXPECT_EQ(candidates[result.index].nodeName, "hdmi-primary");
}

TEST(TestAESinkPipewire, RawSuccessorWithExactCodecIsAdmissible)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;

  EXPECT_TRUE(CAESinkPipewire::SupportsRawFormat(
      format, {CAEStreamInfo::STREAM_TYPE_TRUEHD}));
}

TEST(TestAESinkPipewire, RawSuccessorWithoutExactCodecFailsClosed)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;

  EXPECT_FALSE(CAESinkPipewire::SupportsRawFormat(
      format, {CAEStreamInfo::STREAM_TYPE_AC3}));
}

TEST(TestAESinkPipewire, RebindRequiresTerminalErrorAndUniqueReplacement)
{
  EXPECT_TRUE(ShouldRebindPipewireEndpoint(
      true, false, false, PipewireEndpointResolution::UNIQUE_MATCH));
  EXPECT_FALSE(ShouldRebindPipewireEndpoint(
      true, false, true, PipewireEndpointResolution::UNIQUE_MATCH));
}

TEST(TestAESinkPipewire, RebindDoesNotRetryUnrelatedTerminalError)
{
  EXPECT_FALSE(ShouldRebindPipewireEndpoint(
      true, true, false, PipewireEndpointResolution::UNIQUE_MATCH));
  EXPECT_FALSE(ShouldRebindPipewireEndpoint(
      false, false, false, PipewireEndpointResolution::UNIQUE_MATCH));
  EXPECT_FALSE(ShouldRebindPipewireEndpoint(
      true, false, false, PipewireEndpointResolution::NO_MATCH));
}

TEST(TestAESinkPipewire, RebindAllowsSameNodeNameWithNewIncarnation)
{
  const auto original =
      KODI::PIPEWIRE::MakePipewireTarget(66, "alsa_output.hdmi", "66", "98", "45");
  const PipewireEndpointCandidate successor{
      {"", "hw:HDMI", "/dev/denon"}, "Audio/Sink", "alsa_output.hdmi",
      "109", "141", 109};

  EXPECT_FALSE(IsSamePipewireIncarnation(original, successor));
  EXPECT_TRUE(ShouldRebindPipewireEndpoint(
      true, false, false, PipewireEndpointResolution::UNIQUE_MATCH));
}

TEST(TestAESinkPipewire, RebindSameParentRouteNewChildIncarnation)
{
  const auto original =
      KODI::PIPEWIRE::MakePipewireTarget(
          66, "alsa_output.hdmi-surround", "66", "98", "53");
  const PipewireEndpointIdentity identity{
      "alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:5:playback"};
  const PipewireEndpointCandidate successor{
      {"alsa_card.pci-0000_15_00.1", "hdmi:1", "alsa:acp:Generic:4:playback"},
      "Audio/Sink", "alsa_output.hdmi-stereo", "109", "141", 109};

  const auto resolution = ResolvePipewireEndpoint(identity, {successor});

  EXPECT_EQ(resolution.result, PipewireEndpointResolution::UNIQUE_MATCH);
  EXPECT_FALSE(IsSamePipewireIncarnation(original, successor));
  EXPECT_TRUE(ShouldRebindPipewireEndpoint(
      true, false, false, resolution.result));
}

TEST(TestAESinkPipewire, RebindRejectsWhenOriginalIncarnationStillExists)
{
  const auto original =
      KODI::PIPEWIRE::MakePipewireTarget(66, "alsa_output.hdmi", "66", "98", "45");
  const PipewireEndpointCandidate current{
      {"", "hw:HDMI", "/dev/denon"}, "Audio/Sink", "alsa_output.hdmi",
      "66", "98", 66};

  EXPECT_TRUE(IsSamePipewireIncarnation(original, current));
  EXPECT_FALSE(ShouldRebindPipewireEndpoint(
      true, true, false, PipewireEndpointResolution::UNIQUE_MATCH));
}

// A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
TEST(TestAESinkPipewire, TerminalCurrentRawEndpointIsTransientInitialActivationFailure)
{
  EXPECT_TRUE(
      CAESinkPipewire::IsTransientInitialActivationFailure(
          true,
          true,
          true));

  EXPECT_FALSE(
      CAESinkPipewire::IsTransientInitialActivationFailure(
          false,
          true,
          true));

  EXPECT_FALSE(
      CAESinkPipewire::IsTransientInitialActivationFailure(
          true,
          false,
          true));

  EXPECT_FALSE(
      CAESinkPipewire::IsTransientInitialActivationFailure(
          true,
          true,
          false));
}

TEST(TestAESinkPipewire, RawStreamRequestsExclusiveUnremixedTarget)
{
  using namespace KODI::PIPEWIRE;
  const PipewireStreamPolicy policy{true, "1234"};
  pw_properties* properties = CreatePipewireStreamProperties(policy);

  ASSERT_NE(properties, nullptr);
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_NODE_EXCLUSIVE), "true");
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_STREAM_DONT_REMIX), "true");
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_TARGET_OBJECT), "1234");
  EXPECT_NE(static_cast<int>(GetPipewireStreamFlags(true)) & PW_STREAM_FLAG_EXCLUSIVE, 0);
  EXPECT_EQ(static_cast<int>(GetPipewireStreamFlags(true)) & PW_STREAM_FLAG_ASYNC, 0);
  EXPECT_NE(static_cast<int>(GetPipewireStreamFlags(true)) & PW_STREAM_FLAG_RT_PROCESS, 0);
  EXPECT_EQ(static_cast<int>(GetPipewireStreamFlags(true)) & PW_STREAM_FLAG_EARLY_PROCESS, 0);
  pw_properties_free(properties);
}

TEST(TestAESinkPipewire, PcmStreamDoesNotReceivePassthroughPolicy)
{
  using namespace KODI::PIPEWIRE;
  const PipewireStreamPolicy policy{false, "alsa_output.test"};
  pw_properties* properties = CreatePipewireStreamProperties(policy);

  ASSERT_NE(properties, nullptr);

  // PCM endpoint/remixing policy remains ordinary PCM.
  EXPECT_EQ(pw_properties_get(properties, PW_KEY_NODE_EXCLUSIVE), nullptr);
  EXPECT_EQ(pw_properties_get(properties, PW_KEY_STREAM_DONT_REMIX), nullptr);
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_TARGET_OBJECT), "alsa_output.test");

  // A6.6_02_PCM_RT_TRANSPORT
  //
  // Delivery policy is now shared with passthrough without inheriting any
  // passthrough endpoint policy.
  EXPECT_EQ(static_cast<int>(GetPipewireStreamFlags(false)) & PW_STREAM_FLAG_EXCLUSIVE, 0);
  EXPECT_EQ(static_cast<int>(GetPipewireStreamFlags(false)) & PW_STREAM_FLAG_ASYNC, 0);
  EXPECT_NE(static_cast<int>(GetPipewireStreamFlags(false)) & PW_STREAM_FLAG_RT_PROCESS, 0);
  EXPECT_EQ(static_cast<int>(GetPipewireStreamFlags(false)) & PW_STREAM_FLAG_EARLY_PROCESS, 0);

  pw_properties_free(properties);
}


// A6.6_02_PCM_RT_TRANSPORT

TEST(TestAESinkPipewire,
     RealtimeTransportSupportsSixChannelPcmFrameGeometry)
{
  using namespace KODI::PIPEWIRE;

  constexpr unsigned int channels = 6;
  constexpr unsigned int bytesPerSample = 4;
  constexpr unsigned int frameSize =
      channels * bytesPerSample;

  constexpr unsigned int carrierFrames = 4;

  PipewireSpscTransport transport;

  transport.Configure(
      frameSize,
      16);

  ASSERT_TRUE(
      transport.IsConfigured());

  EXPECT_EQ(
      transport.FrameSize(),
      24U);

  std::vector<uint8_t> source(
      static_cast<size_t>(frameSize) *
          carrierFrames,
      0x5a);

  std::vector<uint8_t> destination(
      source.size(),
      0);

  const auto prepared =
      transport.WriteTracked(
          source.data(),
          carrierFrames);

  ASSERT_TRUE(
      prepared.IsValid());

  EXPECT_EQ(
      prepared.frames,
      carrierFrames);

  EXPECT_EQ(
      prepared.beginFrame,
      0U);

  EXPECT_EQ(
      prepared.endFrame,
      carrierFrames);

  // PREPARED is still not physical receipt.
  {
    const auto cursor =
        transport.GetPhysicalCursor();

    EXPECT_EQ(
        cursor.epoch,
        0U);

    EXPECT_EQ(
        cursor.submittedThroughFrame,
        0U);
  }

  const auto consumed =
      transport.ReadExactTracked(
          destination.data(),
          carrierFrames);

  ASSERT_TRUE(
      consumed.IsValid());

  EXPECT_EQ(
      destination,
      source);

  // Even RT consumption is not physical receipt until the PipeWire buffer
  // queue operation succeeds and PublishPhysicalSubmission() is called.
  {
    const auto cursor =
        transport.GetPhysicalCursor();

    EXPECT_EQ(
        cursor.epoch,
        0U);

    EXPECT_EQ(
        cursor.submittedThroughFrame,
        0U);
  }

  transport.PublishPhysicalSubmission(
      consumed);

  {
    const auto cursor =
        transport.GetPhysicalCursor();

    EXPECT_EQ(
        cursor.epoch,
        consumed.epoch);

    EXPECT_EQ(
        cursor.submittedThroughFrame,
        consumed.endFrame);
  }
}

TEST(TestAESinkPipewire, RecycledOutputBufferClearsPreviousSubmission)
{
  using KODI::PIPEWIRE::PreparePipewireOutputBuffer;
  std::array<uint8_t, 4096> storage{};
  spa_chunk chunk{};
  spa_data data{};
  data.data = storage.data();
  data.maxsize = storage.size();
  data.chunk = &chunk;
  spa_buffer spa{};
  spa.n_datas = 1;
  spa.datas = &data;
  pw_buffer buffer{};
  buffer.buffer = &spa;
  buffer.requested = 1024;

  for (const unsigned int previous : {1024U, 736U, 0U})
  {
    buffer.size = previous;
    chunk.offset = 16;
    chunk.stride = 4;
    chunk.size = previous * 4;
    EXPECT_EQ(PreparePipewireOutputBuffer(buffer), &data);
    EXPECT_EQ(buffer.size, 0U);
    EXPECT_EQ(chunk.offset, 0U);
    EXPECT_EQ(chunk.stride, 0);
    EXPECT_EQ(chunk.size, 0U);
    EXPECT_EQ(buffer.requested, 1024U);
  }
}

TEST(TestAESinkPipewire, UnusableOutputBufferClearsStaleFrameAccounting)
{
  using KODI::PIPEWIRE::PreparePipewireOutputBuffer;
  spa_chunk chunk{};
  spa_data data{};
  spa_buffer spa{};
  pw_buffer buffer{};
  buffer.size = 1024;
  EXPECT_EQ(PreparePipewireOutputBuffer(buffer), nullptr);
  EXPECT_EQ(buffer.size, 0U);

  buffer.buffer = &spa;
  buffer.size = 736;
  EXPECT_EQ(PreparePipewireOutputBuffer(buffer), nullptr);
  EXPECT_EQ(buffer.size, 0U);

  spa.n_datas = 1;
  spa.datas = &data;
  data.chunk = &chunk;
  chunk.size = 4096;
  buffer.size = 1024;
  EXPECT_EQ(PreparePipewireOutputBuffer(buffer), nullptr);
  EXPECT_EQ(buffer.size, 0U);
  EXPECT_EQ(chunk.size, 0U);

  data.chunk = nullptr;
  buffer.size = 736;
  EXPECT_EQ(PreparePipewireOutputBuffer(buffer), nullptr);
  EXPECT_EQ(buffer.size, 0U);
}

TEST(TestAESinkPipewire, TimingSnapshotRejectsPreFlushGraphPosition)
{
  using KODI::PIPEWIRE::IsPipewireTimingSnapshotCurrent;
  EXPECT_FALSE(IsPipewireTimingSnapshotCurrent(2, 2, 999, 1000));
  EXPECT_FALSE(IsPipewireTimingSnapshotCurrent(2, 2, 1000, 1000));
  EXPECT_FALSE(IsPipewireTimingSnapshotCurrent(2, 2, -1, 0));
  EXPECT_FALSE(IsPipewireTimingSnapshotCurrent(2, 2, 0, 0));
  EXPECT_TRUE(IsPipewireTimingSnapshotCurrent(2, 2, 1001, 1000));
}

TEST(TestAESinkPipewire, TimingSnapshotRejectsOverlappingPhysicalSubmission)
{
  using KODI::PIPEWIRE::IsPipewireTimingSnapshotCurrent;
  EXPECT_FALSE(IsPipewireTimingSnapshotCurrent(3, 3, 1001, 1000));
  EXPECT_FALSE(IsPipewireTimingSnapshotCurrent(2, 3, 1001, 1000));
  EXPECT_FALSE(IsPipewireTimingSnapshotCurrent(2, 4, 1001, 1000));
  EXPECT_TRUE(IsPipewireTimingSnapshotCurrent(4, 4, 1001, 1000));
}
