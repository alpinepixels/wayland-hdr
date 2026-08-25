/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Interfaces/AEStreamLifecycle.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAESink.h"

#include <gtest/gtest.h>

#include <array>
#include <future>
#include <thread>

using namespace AE;
using namespace ActiveAE;

namespace
{
class CTestActiveAESink : public CActiveAESink
{
public:
  explicit CTestActiveAESink(CEvent* event) : CActiveAESink(event)
  {
    static const bool registered = []
    {
      AESinkRegEntry entry;
      entry.sinkName = "TEST";
      CAESinkFactory::RegisterSink(entry);
      return true;
    }();
    static_cast<void>(registered);
  }

  void SetDevices(std::vector<AESinkInfo> devices)
  {
    std::unique_lock lock(m_sinkInfoLock);
    m_sinkInfoList = std::move(devices);
  }
};

CAEDeviceInfo Device(std::string name, std::initializer_list<CAEStreamInfo::DataType> types)
{
  CAEDeviceInfo device;
  device.m_deviceName = std::move(name);
  device.m_displayName = device.m_deviceName;
  device.m_deviceType = types.size() == 0 ? AE_DEVTYPE_PCM : AE_DEVTYPE_HDMI;
  device.m_wantsIECPassthrough = true;
  device.m_dataFormats = {AE_FMT_FLOAT, AE_FMT_RAW};
  device.m_sampleRates = {48000, 192000};
  device.m_streamTypes.assign(types.begin(), types.end());
  return device;
}

AESinkInfo Sink(std::initializer_list<CAEDeviceInfo> devices)
{
  AESinkInfo sink;
  sink.m_sinkName = "TEST";
  sink.m_deviceInfoList.assign(devices.begin(), devices.end());
  return sink;
}

AEAudioFormat RawFormat(CAEStreamInfo::DataType streamType)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_sampleRate = 48000;
  format.m_streamInfo.m_type = streamType;
  format.m_streamInfo.m_sampleRate = 48000;
  return format;
}

AEAudioFormat Eac3Format()
{
  return RawFormat(CAEStreamInfo::STREAM_TYPE_EAC3);
}
} // unnamed namespace

TEST(TestActiveAESinkPassthrough, SelectedRawDeviceWithoutStreamTypesIsUnsupported)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.SetDevices({Sink({Device("selected", {})})});
  auto format = Eac3Format();
  EXPECT_FALSE(sink.SupportsFormat("TEST:selected", format));
}

TEST(TestActiveAESinkPassthrough, SelectedRawDeviceWithoutEac3IsUnsupported)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.SetDevices({Sink({Device("selected", {CAEStreamInfo::STREAM_TYPE_AC3})})});
  auto format = Eac3Format();
  EXPECT_FALSE(sink.SupportsFormat("TEST:selected", format));
}

TEST(TestActiveAESinkPassthrough, SelectedRawDeviceWithEac3IsSupported)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.SetDevices({Sink({Device("selected", {CAEStreamInfo::STREAM_TYPE_EAC3})})});
  auto format = Eac3Format();
  EXPECT_TRUE(sink.SupportsFormat("TEST:selected", format));
}

TEST(TestActiveAESinkPassthrough, DifferentCapableDeviceCannotAuthorizeSelectedRawDevice)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.SetDevices({Sink({Device("selected", {}),
                         Device("other", {CAEStreamInfo::STREAM_TYPE_EAC3})})});
  auto format = Eac3Format();
  EXPECT_FALSE(sink.SupportsFormat("TEST:selected", format));
  EXPECT_TRUE(sink.SupportsFormat("TEST:other", format));
  EXPECT_TRUE(sink.ValidateOuputDevice("TEST:selected", true).find("selected") !=
              std::string::npos);
}

TEST(TestActiveAESinkPassthrough, SeparatePcmAndCapableRawDevicesRemainSupported)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.SetDevices({Sink({Device("pcm", {}),
                         Device("raw", {CAEStreamInfo::STREAM_TYPE_EAC3})})});
  auto format = Eac3Format();
  EXPECT_FALSE(sink.SupportsFormat("TEST:pcm", format));
  EXPECT_TRUE(sink.SupportsFormat("TEST:raw", format));
}

TEST(TestActiveAESinkPassthrough, CapabilityRefreshCannotRetainOldEac3Authority)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto format = Eac3Format();
  sink.SetDevices({Sink({Device("raw", {CAEStreamInfo::STREAM_TYPE_EAC3})})});
  ASSERT_TRUE(sink.SupportsFormat("TEST:raw", format));
  sink.SetDevices({Sink({Device("raw", {})})});
  EXPECT_FALSE(sink.SupportsFormat("TEST:raw", format));
}

TEST(TestActiveAESinkPassthrough, DefaultDoesNotResolveToDifferentCapableEndpoint)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.SetDevices({Sink({Device("Default", {}),
                         Device("other", {CAEStreamInfo::STREAM_TYPE_EAC3})})});
  auto format = Eac3Format();
  EXPECT_EQ(sink.ValidateOuputDevice("Default", true), "TEST:Default");
  EXPECT_FALSE(sink.SupportsFormat("TEST:Default", format));
}

TEST(TestActiveAESinkPassthrough, CodecEnablementIsPartOfCapabilitySnapshot)
{
  AudioSettings settings{};
  settings.eac3passthrough = false;
  EXPECT_FALSE(IsPassthroughStreamEnabled(settings, CAEStreamInfo::STREAM_TYPE_EAC3));
  settings.eac3passthrough = true;
  EXPECT_TRUE(IsPassthroughStreamEnabled(settings, CAEStreamInfo::STREAM_TYPE_EAC3));
}

TEST(TestActiveAESinkPassthrough, OutputContractRecreationClassification)
{
  AEAudioFormat pcm;
  pcm.m_dataFormat = AE_FMT_FLOAT;
  AEAudioFormat eac3 = Eac3Format();
  AEAudioFormat ac3 = eac3;
  ac3.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;

  const auto pcmContract = MakeSinkOutputContract(pcm, "TEST:pcm");
  EXPECT_EQ(pcmContract, MakeSinkOutputContract(pcm, "TEST:pcm"));
  EXPECT_NE(pcmContract, MakeSinkOutputContract(eac3, "TEST:raw"));
  EXPECT_NE(MakeSinkOutputContract(eac3, "TEST:raw"),
            MakeSinkOutputContract(pcm, "TEST:pcm"));
  EXPECT_NE(MakeSinkOutputContract(eac3, "TEST:raw"),
            MakeSinkOutputContract(ac3, "TEST:raw"));
  EXPECT_NE(MakeSinkOutputContract(eac3, "TEST:raw"),
            MakeSinkOutputContract(eac3, "TEST:other"));
}

TEST(TestActiveAESinkPassthrough, RejectedContractsRemainExact)
{
  const auto dtsHdMa =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_MA), "TEST:raw");
  const auto dtsCore =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_CORE), "TEST:raw");

  std::vector<SinkOutputContract> rejectedContracts;
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, dtsHdMa));

  EXPECT_TRUE(IsRejectedPassthroughContract(rejectedContracts, dtsHdMa));
  EXPECT_FALSE(IsRejectedPassthroughContract(rejectedContracts, dtsCore));
}

TEST(TestActiveAESinkPassthrough, ParsedDtsCoreRejectionBlocksGenericCoreQuery)
{
  const auto parsedDts =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTS_512), "TEST:raw");
  const auto genericDtsCore =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_CORE), "TEST:raw");

  EXPECT_EQ(parsedDts, genericDtsCore);

  std::vector<SinkOutputContract> rejectedContracts;
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, parsedDts));
  EXPECT_TRUE(IsRejectedPassthroughContract(rejectedContracts, genericDtsCore));
}

TEST(TestActiveAESinkPassthrough, GenericDtsCoreRejectionBlocksAllParsedCoreTypes)
{
  const auto genericDtsCore =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_CORE), "TEST:raw");

  std::vector<SinkOutputContract> rejectedContracts;
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, genericDtsCore));

  EXPECT_TRUE(IsRejectedPassthroughContract(
      rejectedContracts,
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTS_512), "TEST:raw")));
  EXPECT_TRUE(IsRejectedPassthroughContract(
      rejectedContracts,
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTS_1024), "TEST:raw")));
  EXPECT_TRUE(IsRejectedPassthroughContract(
      rejectedContracts,
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTS_2048), "TEST:raw")));
}

TEST(TestActiveAESinkPassthrough, MultipleRejectedContractsRemainUnauthorized)
{
  const auto dtsHdMa =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_MA), "TEST:raw");
  const auto dtsCore =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_CORE), "TEST:raw");

  std::vector<SinkOutputContract> rejectedContracts;
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, dtsHdMa));
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, dtsCore));

  EXPECT_EQ(rejectedContracts.size(), 2u);
  EXPECT_TRUE(IsRejectedPassthroughContract(rejectedContracts, dtsHdMa));
  EXPECT_TRUE(IsRejectedPassthroughContract(rejectedContracts, dtsCore));
}

TEST(TestActiveAESinkPassthrough, DuplicateRejectionIsIdempotent)
{
  const auto dtsHdMa =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_MA), "TEST:raw");

  std::vector<SinkOutputContract> rejectedContracts;
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, dtsHdMa));
  EXPECT_FALSE(RememberRejectedPassthroughContract(rejectedContracts, dtsHdMa));

  ASSERT_EQ(rejectedContracts.size(), 1u);
  EXPECT_EQ(rejectedContracts.front(), dtsHdMa);
}

TEST(TestActiveAESinkPassthrough, CapabilityResetClearsAllRejectedContracts)
{
  const auto dtsHdMa =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_MA), "TEST:raw");
  const auto dtsCore =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_DTSHD_CORE), "TEST:raw");

  std::vector<SinkOutputContract> rejectedContracts;
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, dtsHdMa));
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, dtsCore));

  ClearRejectedPassthroughContracts(rejectedContracts);

  EXPECT_TRUE(rejectedContracts.empty());
  EXPECT_FALSE(IsRejectedPassthroughContract(rejectedContracts, dtsHdMa));
  EXPECT_FALSE(IsRejectedPassthroughContract(rejectedContracts, dtsCore));
}

TEST(TestActiveAESinkPassthrough, DecodedPcmCannotRetainRawContractIdentity)
{
  AEAudioFormat decodedPcm = Eac3Format();
  decodedPcm.m_dataFormat = AE_FMT_FLOATP;

  NormalizeStreamOutputContract(decodedPcm);
  const auto contract = MakeSinkOutputContract(decodedPcm, "TEST:pcm");
  EXPECT_EQ(contract.dataFormat, AE_FMT_FLOATP);
  EXPECT_EQ(decodedPcm.m_streamInfo.m_type, CAEStreamInfo::STREAM_TYPE_NULL);
  EXPECT_EQ(contract.streamType, CAEStreamInfo::STREAM_TYPE_NULL);
}

TEST(TestActiveAESinkPassthrough, StreamCreationWaitEnclosesSinkConfiguration)
{
  EXPECT_GT(STREAM_CREATE_REPLY_TIMEOUT, SINK_CONFIGURE_REPLY_TIMEOUT);
}

TEST(TestActiveAESinkPassthrough, RawActivationTimeoutTerminatesAsAtomicRollback)
{
  EXPECT_EQ(ResolveProvisionalStream(false, true),
            ProvisionalStreamResolution::ROLLED_BACK);
}

TEST(TestActiveAESinkPassthrough, SuccessfulRawActivationStillCommits)
{
  EXPECT_EQ(ResolveProvisionalStream(true, false),
            ProvisionalStreamResolution::COMMITTED);
}

TEST(TestActiveAESinkPassthrough, FailedPcmRestorationRemainsExplicit)
{
  EXPECT_EQ(ResolveProvisionalStream(false, false),
            ProvisionalStreamResolution::ROLLBACK_FAILED);
}

TEST(TestActiveAESinkPassthrough, InitSinkRawTimeoutRetainsOwnedConfigurationPayload)
{
  Protocol protocol("raw-config-timeout");
  SinkConfig config;
  config.format = Eac3Format();
  config.device = "PIPEWIRE:raw-endpoint";

  Message* reply = nullptr;
  EXPECT_FALSE(protocol.SendOutMessageSync(CSinkControlProtocol::CONFIGURE, &reply,
                                           std::chrono::milliseconds::zero(),
                                           new CPayloadWrap<SinkConfig>(config)));

  Message* pending = nullptr;
  ASSERT_TRUE(protocol.ReceiveOutMessage(&pending));
  auto* payload = static_cast<CPayloadWrap<SinkConfig>*>(pending->payloadObj.get());
  ASSERT_NE(payload, nullptr);
  EXPECT_EQ(payload->GetPlayload()->format.m_streamInfo.m_type,
            CAEStreamInfo::STREAM_TYPE_EAC3);
  EXPECT_EQ(payload->GetPlayload()->device, "PIPEWIRE:raw-endpoint");
  pending->Reply(CSinkControlProtocol::ERR);
  pending->Release();
}

TEST(TestActiveAESinkPassthrough, FailedRawAccountingIsUnavailableUntilPcmRestoration)
{
  CEngineStats stats;
  stats.Reset(48000, false);
  stats.InvalidateSink();
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);

  stats.Reset(48000, true);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
}

TEST(TestActiveAESinkPassthrough, StreamControlPurgeIsExactAndPreservesOrdering)
{
  Protocol protocol("stream-control-purge");
  auto* discarded = reinterpret_cast<CActiveAEStream*>(0x1000);
  auto* retained = reinterpret_cast<CActiveAEStream*>(0x2000);
  constexpr std::array signals{
      CActiveAEControlProtocol::STREAMAMP, CActiveAEControlProtocol::STREAMVOLUME,
      CActiveAEControlProtocol::STREAMRGAIN, CActiveAEControlProtocol::STREAMRESAMPLERATIO,
      CActiveAEControlProtocol::STREAMRESAMPLEMODE};

  for (const int signal : signals)
  {
    MsgStreamParameter removed{discarded, {}};
    MsgStreamParameter kept{retained, {}};
    protocol.SendOutMessage(signal, &removed, sizeof(removed));
    protocol.SendOutMessage(signal, &kept, sizeof(kept));
  }

  MsgStreamFFmpegInfo ffmpeg{discarded, 0, AV_MATRIX_ENCODING_NONE, AV_AUDIO_SERVICE_TYPE_MAIN};
  MsgStreamFade fade{discarded, 1.0f, 0.0f, 10};
  protocol.SendOutMessage(CActiveAEControlProtocol::STREAMFFMPEGINFO, &ffmpeg, sizeof(ffmpeg));
  protocol.SendOutMessage(CActiveAEControlProtocol::STREAMFADE, &fade, sizeof(fade));
  for (const int signal :
       {CActiveAEControlProtocol::PAUSESTREAM, CActiveAEControlProtocol::RESUMESTREAM,
        CActiveAEControlProtocol::FLUSHSTREAM})
    protocol.SendOutMessage(signal, &discarded, sizeof(discarded));

  EXPECT_EQ(protocol.PurgeIf([discarded](const Message& message)
                             { return ControlMessageReferencesStream(message, discarded); },
                             CActiveAEControlProtocol::ERR),
            signals.size() + 5);

  for (const int expectedSignal : signals)
  {
    Message* message = nullptr;
    ASSERT_TRUE(protocol.ReceiveOutMessage(&message));
    EXPECT_EQ(message->signal, expectedSignal);
    EXPECT_TRUE(ControlMessageReferencesStream(*message, retained));
    message->Release();
  }
  Message* message = nullptr;
  EXPECT_FALSE(protocol.ReceiveOutMessage(&message));
}

TEST(TestActiveAESinkPassthrough, StreamDataPurgeCoversSamplesDrainAndFree)
{
  Protocol protocol("stream-data-purge");
  auto* discarded = reinterpret_cast<CActiveAEStream*>(0x1000);
  auto* retained = reinterpret_cast<CActiveAEStream*>(0x2000);
  MsgStreamSample removedSample{nullptr, discarded};
  MsgStreamSample retainedSample{nullptr, retained};
  MsgStreamFree removedFree{discarded, false};

  protocol.SendOutMessage(CActiveAEDataProtocol::STREAMSAMPLE, &removedSample,
                          sizeof(removedSample));
  protocol.SendOutMessage(CActiveAEDataProtocol::STREAMSAMPLE, &retainedSample,
                          sizeof(retainedSample));
  protocol.SendOutMessage(CActiveAEDataProtocol::DRAINSTREAM, &discarded, sizeof(discarded));
  protocol.SendOutMessage(CActiveAEDataProtocol::FREESTREAM, &removedFree, sizeof(removedFree));

  EXPECT_EQ(protocol.PurgeIf([discarded](const Message& message)
                             { return DataMessageReferencesStream(message, discarded); },
                             CActiveAEDataProtocol::ERR),
            3u);

  Message* message = nullptr;
  ASSERT_TRUE(protocol.ReceiveOutMessage(&message));
  EXPECT_EQ(message->signal, CActiveAEDataProtocol::STREAMSAMPLE);
  EXPECT_TRUE(DataMessageReferencesStream(*message, retained));
  message->Release();
  EXPECT_FALSE(protocol.ReceiveOutMessage(&message));
}

TEST(TestActiveAESinkPassthrough, PurgedSynchronousStreamMessageCompletesWithError)
{
  Protocol protocol("stream-sync-purge");
  auto* discarded = reinterpret_cast<CActiveAEStream*>(0x1000);
  auto waiter = std::async(std::launch::async,
                           [&]
                           {
                             Message* reply = nullptr;
                             const bool received = protocol.SendOutMessageSync(
                                 CActiveAEControlProtocol::FLUSHSTREAM, &reply,
                                 std::chrono::seconds{5}, &discarded, sizeof(discarded));
                             const int signal = reply ? reply->signal : -1;
                             if (reply)
                               reply->Release();
                             return std::pair{received, signal};
                           });

  size_t purged = 0;
  while (purged == 0)
  {
    purged = protocol.PurgeIf([discarded](const Message& message)
                              { return ControlMessageReferencesStream(message, discarded); },
                              CActiveAEControlProtocol::ERR);
    std::this_thread::yield();
  }

  const auto [received, signal] = waiter.get();
  EXPECT_TRUE(received);
  EXPECT_EQ(signal, CActiveAEControlProtocol::ERR);
}


// ============================================================================
// A4_2A_REVOCABLE_SYNC_TESTS
// ============================================================================

TEST(TestActiveAESinkPassthrough, LifecycleRequestIdentityIsMonotonicAndGenerationQualified)
{
  CAEStreamLifecycleAuthority authority;

  const auto first = authority.BeginRequest();
  const auto second = authority.BeginRequest();

  ASSERT_TRUE(first.IsValid());
  ASSERT_TRUE(second.IsValid());

  EXPECT_NE(first.requestSequence, 0u);
  EXPECT_EQ(second.requestSequence, first.requestSequence + 1);
  EXPECT_EQ(first.lifecycleGeneration, second.lifecycleGeneration);

  EXPECT_FALSE(first.IsRevoked());
  EXPECT_FALSE(second.IsRevoked());

  authority.Revoke();

  EXPECT_TRUE(first.IsRevoked());
  EXPECT_TRUE(second.IsRevoked());

  const auto third = authority.BeginRequest();

  ASSERT_TRUE(third.IsValid());
  EXPECT_FALSE(third.IsRevoked());
  EXPECT_GT(third.lifecycleGeneration, second.lifecycleGeneration);
}


TEST(TestActiveAESinkPassthrough, InterruptibleSyncWaitDetachesImmediatelyOnLifecycleRevoke)
{
  Protocol protocol("a4.2a-interrupt");
  CAEStreamLifecycleAuthority authority;
  const auto request = authority.BeginRequest();

  auto waiter = std::async(
      std::launch::async,
      [&]
      {
        Message* reply = nullptr;

        const auto result = protocol.SendOutMessageSyncInterruptible(
            CActiveAEControlProtocol::FLUSHSTREAM,
            &reply,
            std::chrono::seconds{5},
            request.Event(),
            [&request] { return request.IsRevoked(); },
            nullptr,
            0);

        EXPECT_EQ(reply, nullptr);

        return result;
      });

  Message* pending = nullptr;

  while (!protocol.ReceiveOutMessage(&pending))
    std::this_thread::yield();

  ASSERT_NE(pending, nullptr);

  authority.Revoke();

  ASSERT_EQ(waiter.wait_for(std::chrono::seconds{1}),
            std::future_status::ready);

  EXPECT_EQ(waiter.get(), SyncWaitResult::INTERRUPTED);

  // The sender has detached, but receiver-side physical ownership remains.
  // A late reply is suppressed and the second Release() retires the message.
  EXPECT_TRUE(pending->Reply(CActiveAEControlProtocol::ACC));
  pending->Release();

  Message* unexpected = nullptr;
  EXPECT_FALSE(protocol.ReceiveInMessage(&unexpected));
}


TEST(TestActiveAESinkPassthrough, InterruptibleSyncWaitReplyWinsPublishedReplyVsRevokeRace)
{
  Protocol protocol("a4.2a-reply-wins");
  CAEStreamLifecycleAuthority authority;
  const auto request = authority.BeginRequest();

  auto waiter = std::async(
      std::launch::async,
      [&]
      {
        Message* reply = nullptr;

        const auto result = protocol.SendOutMessageSyncInterruptible(
            CActiveAEControlProtocol::FLUSHSTREAM,
            &reply,
            std::chrono::seconds{5},
            request.Event(),
            [&request] { return request.IsRevoked(); });

        const int signal = reply ? reply->signal : -1;

        if (reply)
          reply->Release();

        return std::pair{result, signal};
      });

  Message* pending = nullptr;

  while (!protocol.ReceiveOutMessage(&pending))
    std::this_thread::yield();

  ASSERT_NE(pending, nullptr);

  ASSERT_TRUE(pending->Reply(CActiveAEControlProtocol::ACC));
  authority.Revoke();
  pending->Release();

  ASSERT_EQ(waiter.wait_for(std::chrono::seconds{1}),
            std::future_status::ready);

  const auto [result, signal] = waiter.get();

  EXPECT_EQ(result, SyncWaitResult::REPLIED);
  EXPECT_EQ(signal, CActiveAEControlProtocol::ACC);
}


TEST(TestActiveAESinkPassthrough, StaleInterruptEventCannotRevokeNewerLifecycleGeneration)
{
  Protocol protocol("a4.2a-stale-event");
  CAEStreamLifecycleAuthority authority;

  // Leave a wake edge from the old generation pending.
  const auto oldRequest = authority.BeginRequest();
  authority.Revoke();
  EXPECT_TRUE(oldRequest.IsRevoked());

  // New request belongs to the new generation. The old event edge must not
  // grant revocation authority over it.
  const auto request = authority.BeginRequest();
  ASSERT_FALSE(request.IsRevoked());

  auto waiter = std::async(
      std::launch::async,
      [&]
      {
        Message* reply = nullptr;

        const auto result = protocol.SendOutMessageSyncInterruptible(
            CActiveAEControlProtocol::FLUSHSTREAM,
            &reply,
            std::chrono::seconds{5},
            request.Event(),
            [&request] { return request.IsRevoked(); });

        const int signal = reply ? reply->signal : -1;

        if (reply)
          reply->Release();

        return std::pair{result, signal};
      });

  Message* pending = nullptr;

  while (!protocol.ReceiveOutMessage(&pending))
    std::this_thread::yield();

  ASSERT_NE(pending, nullptr);

  // Give the waiter enough time to consume the stale event and prove that
  // it did not detach.
  EXPECT_EQ(waiter.wait_for(std::chrono::milliseconds{50}),
            std::future_status::timeout);

  ASSERT_TRUE(pending->Reply(CActiveAEControlProtocol::ACC));
  pending->Release();

  ASSERT_EQ(waiter.wait_for(std::chrono::seconds{1}),
            std::future_status::ready);

  const auto [result, signal] = waiter.get();

  EXPECT_EQ(result, SyncWaitResult::REPLIED);
  EXPECT_EQ(signal, CActiveAEControlProtocol::ACC);
}


TEST(TestActiveAESinkPassthrough, InterruptibleSyncTimeoutStillUsesDetachedTwoPartyLifetime)
{
  Protocol protocol("a4.2a-timeout");
  CAEStreamLifecycleAuthority authority;
  const auto request = authority.BeginRequest();

  Message* reply = nullptr;

  auto waiter = std::async(
      std::launch::async,
      [&]
      {
        return protocol.SendOutMessageSyncInterruptible(
            CActiveAEControlProtocol::FLUSHSTREAM,
            &reply,
            std::chrono::milliseconds{20},
            request.Event(),
            [&request] { return request.IsRevoked(); });
      });

  Message* pending = nullptr;

  while (!protocol.ReceiveOutMessage(&pending))
    std::this_thread::yield();

  ASSERT_NE(pending, nullptr);

  ASSERT_EQ(waiter.wait_for(std::chrono::seconds{1}),
            std::future_status::ready);

  EXPECT_EQ(waiter.get(), SyncWaitResult::TIMED_OUT);
  EXPECT_EQ(reply, nullptr);

  // Exactly as for ordinary SendOutMessageSync timeout, receiver completion
  // after sender detachment must remain safe.
  EXPECT_TRUE(pending->Reply(CActiveAEControlProtocol::ACC));
  pending->Release();
}


// ============================================================================
// A4_2B1_PHYSICAL_LIFECYCLE_TESTS
// ============================================================================

TEST(TestActiveAESinkPassthrough,
     RevokedFreeStreamWaitRetainsPhysicalDeletionPayload)
{
  Protocol protocol("a4.2b1-free");

  CAEStreamLifecycleAuthority authority;
  auto request = authority.BeginRequest();

  auto* expectedStream =
      reinterpret_cast<CActiveAEStream*>(0x1000);

  auto waiter = std::async(
      std::launch::async,
      [&]
      {
        MsgStreamFree freeRequest{
            expectedStream,
            false};

        Message* reply = nullptr;

        const auto result =
            protocol.SendOutMessageSyncInterruptible(
                CActiveAEDataProtocol::FREESTREAM,
                &reply,
                std::chrono::seconds{5},
                request.Event(),
                [&request]
                {
                  return request.IsRevoked();
                },
                &freeRequest,
                sizeof(freeRequest));

        if (reply)
          reply->Release();

        return result;
      });

  Message* pending = nullptr;

  while (!protocol.ReceiveOutMessage(&pending))
    std::this_thread::yield();

  ASSERT_NE(pending, nullptr);

  authority.Revoke();

  ASSERT_EQ(
      waiter.wait_for(std::chrono::seconds{1}),
      std::future_status::ready);

  EXPECT_EQ(
      waiter.get(),
      Actor::SyncWaitResult::INTERRUPTED);

  /*
   * The sender stack payload is gone, but ActorProtocol must retain its
   * copied physical FREESTREAM transaction.
   */
  const auto* copied =
      reinterpret_cast<const MsgStreamFree*>(pending->data);

  ASSERT_NE(copied, nullptr);
  EXPECT_EQ(copied->stream, expectedStream);
  EXPECT_FALSE(copied->finish);

  EXPECT_TRUE(
      pending->Reply(
          CActiveAEDataProtocol::ACC));

  pending->Release();
}


TEST(TestActiveAESinkPassthrough,
     RevokedDrainWaitRetainsStreamIdentityForReceiverRejection)
{
  Protocol protocol("a4.2b1-drain");

  CAEStreamLifecycleAuthority authority;
  auto request = authority.BeginRequest();

  auto* expectedStream =
      reinterpret_cast<CActiveAEStream*>(0x2000);

  auto waiter = std::async(
      std::launch::async,
      [&]
      {
        CActiveAEStream* drainStream =
            expectedStream;

        Message* reply = nullptr;

        const auto result =
            protocol.SendOutMessageSyncInterruptible(
                CActiveAEDataProtocol::DRAINSTREAM,
                &reply,
                std::chrono::seconds{5},
                request.Event(),
                [&request]
                {
                  return request.IsRevoked();
                },
                &drainStream,
                sizeof(drainStream));

        if (reply)
          reply->Release();

        return result;
      });

  Message* pending = nullptr;

  while (!protocol.ReceiveOutMessage(&pending))
    std::this_thread::yield();

  ASSERT_NE(pending, nullptr);

  authority.Revoke();

  ASSERT_EQ(
      waiter.wait_for(std::chrono::seconds{1}),
      std::future_status::ready);

  EXPECT_EQ(
      waiter.get(),
      Actor::SyncWaitResult::INTERRUPTED);

  const auto copiedStream =
      *reinterpret_cast<CActiveAEStream* const*>(
          pending->data);

  EXPECT_EQ(copiedStream, expectedStream);

  /*
   * Production ActiveAE applies the lifecycle-generation check before
   * m_drain mutation and therefore answers stale requests with ERR.
   */
  EXPECT_TRUE(
      pending->Reply(
          CActiveAEDataProtocol::ERR));

  pending->Release();
}


// ============================================================================
// A4_2B2A_NEWSTREAM_CONFIGURE_TESTS
// ============================================================================

TEST(TestActiveAESinkPassthrough,
     RevokedNewStreamMessageRetainsLifecyclePayloadAfterCallerDetach)
{
  Protocol protocol(
      "a4.2b2a-newstream");

  CAEStreamLifecycleAuthority authority;

  const auto request =
      authority.BeginRequest();

  MsgStreamNew transaction{};

  transaction.lifecycleRequest =
      request;

  auto waiter =
      std::async(
          std::launch::async,
          [&]
          {
            Message* reply =
                nullptr;

            const auto result =
                protocol.SendOutMessageSyncInterruptible(
                    CActiveAEDataProtocol::NEWSTREAM,
                    &reply,
                    std::chrono::seconds{5},
                    request.Event(),
                    [&request]
                    {
                      return request.IsRevoked();
                    },
                    new CPayloadWrap<
                        MsgStreamNew>(
                            transaction));

            if (reply)
              reply->Release();

            return result;
          });

  Message* pending =
      nullptr;

  while (!protocol.ReceiveOutMessage(
      &pending))
  {
    std::this_thread::yield();
  }

  ASSERT_NE(
      pending,
      nullptr);

  authority.Revoke();

  ASSERT_EQ(
      waiter.wait_for(
          std::chrono::seconds{1}),
      std::future_status::ready);

  EXPECT_EQ(
      waiter.get(),
      Actor::SyncWaitResult::INTERRUPTED);

  auto* wrapped =
      dynamic_cast<
          CPayloadWrap<
              MsgStreamNew>*>(
                  pending
                      ->payloadObj
                      .get());

  ASSERT_NE(
      wrapped,
      nullptr);

  const MsgStreamNew* retained =
      wrapped->GetPlayload();

  ASSERT_NE(
      retained,
      nullptr);

  EXPECT_EQ(
      retained
          ->lifecycleRequest
          .requestSequence,
      request.requestSequence);

  EXPECT_EQ(
      retained
          ->lifecycleRequest
          .lifecycleGeneration,
      request.lifecycleGeneration);

  EXPECT_TRUE(
      retained
          ->lifecycleRequest
          .IsRevoked());

  EXPECT_TRUE(
      pending->Reply(
          CActiveAEDataProtocol::ERR));

  pending->Release();
}


TEST(TestActiveAESinkPassthrough,
     RevokedSinkConfigureMessageRetainsLifecyclePayloadAfterCallerDetach)
{
  Protocol protocol(
      "a4.2b2a-configure");

  CAEStreamLifecycleAuthority authority;

  const auto request =
      authority.BeginRequest();

  SinkConfig config{};

  config.requestId =
      77;

  config.lifecycleRequest =
      request;

  auto waiter =
      std::async(
          std::launch::async,
          [&]
          {
            Message* reply =
                nullptr;

            const auto result =
                protocol.SendOutMessageSyncInterruptible(
                    CSinkControlProtocol::CONFIGURE,
                    &reply,
                    std::chrono::seconds{5},
                    request.Event(),
                    [&request]
                    {
                      return request.IsRevoked();
                    },
                    new CPayloadWrap<
                        SinkConfig>(
                            config));

            if (reply)
              reply->Release();

            return result;
          });

  Message* pending =
      nullptr;

  while (!protocol.ReceiveOutMessage(
      &pending))
  {
    std::this_thread::yield();
  }

  ASSERT_NE(
      pending,
      nullptr);

  authority.Revoke();

  ASSERT_EQ(
      waiter.wait_for(
          std::chrono::seconds{1}),
      std::future_status::ready);

  EXPECT_EQ(
      waiter.get(),
      Actor::SyncWaitResult::INTERRUPTED);

  auto* wrapped =
      dynamic_cast<
          CPayloadWrap<
              SinkConfig>*>(
                  pending
                      ->payloadObj
                      .get());

  ASSERT_NE(
      wrapped,
      nullptr);

  const SinkConfig* retained =
      wrapped->GetPlayload();

  ASSERT_NE(
      retained,
      nullptr);

  EXPECT_EQ(
      retained->requestId,
      77u);

  EXPECT_EQ(
      retained
          ->lifecycleRequest
          .requestSequence,
      request.requestSequence);

  EXPECT_EQ(
      retained
          ->lifecycleRequest
          .lifecycleGeneration,
      request.lifecycleGeneration);

  EXPECT_TRUE(
      retained
          ->lifecycleRequest
          .IsRevoked());

  EXPECT_TRUE(
      pending->Reply(
          CSinkControlProtocol::ERR));

  pending->Release();
}
