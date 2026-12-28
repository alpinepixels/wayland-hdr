/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEStream.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Engines/ActiveAE/AudioTransport.h"
#include "cores/AudioEngine/Interfaces/AEStreamLifecycle.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAESink.h"
#include "cores/AudioEngine/Engines/ActiveAE/AudioDiagnostics.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireStream.h"
#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <future>
#include <list>
#include <memory>
#include <optional>
#include <thread>

using namespace AE;
using namespace ActiveAE;

namespace
{
TEST(AudioDiagnosticsTest, ForensicTraceValueRequiresExactOne)
{
  EXPECT_FALSE(IsAudioForensicTraceValueEnabled(nullptr));
  EXPECT_FALSE(IsAudioForensicTraceValueEnabled(""));
  EXPECT_FALSE(IsAudioForensicTraceValueEnabled("0"));
  EXPECT_FALSE(IsAudioForensicTraceValueEnabled("false"));
  EXPECT_FALSE(IsAudioForensicTraceValueEnabled("true"));
  EXPECT_FALSE(IsAudioForensicTraceValueEnabled("banana"));
  EXPECT_TRUE(IsAudioForensicTraceValueEnabled("1"));
}

class CTestPreparedCursorSink final : public IAESink
{
public:
  const char* GetName() override { return "prepared-cursor-test"; }

  bool Initialize(AEAudioFormat& format, std::string& device) override { return true; }
  void Deinitialize() override {}
  double GetCacheTotal() override { return 0.0; }
  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override
  {
    return 0;
  }

  AESinkTransportResult TryAddPackets(uint8_t** data,
                                      unsigned int frames,
                                      unsigned int offset) override
  {
    if (m_prepared || frames == 0 || offset != 0)
      return {AESinkTransportStatus::ERROR, 0};

    m_prepared = true;
    return {AESinkTransportStatus::PREPARED,
            frames,
            AESinkPreparedRange{m_epoch, 0, frames}};
  }

  void GetDelay(AEDelayStatus& status) override
  {
    status.SetDelay(m_delaySeconds);
    // The fake sink advances only when the test supplies a cursor/delay.
    // Real host time must not consume this synthetic FIFO depth.
    status.maxcorrection = 0.0;
  }

  AESinkPhysicalTiming GetPhysicalTiming() override
  {
    AESinkPhysicalTiming timing;
    timing.cursor.epoch = m_epoch;
    timing.cursor.submittedThroughFrame = m_submittedThroughFrame;
    GetDelay(timing.delay);
    return timing;
  }

  void SetSubmittedThroughFrame(std::uint64_t submittedThroughFrame)
  {
    m_submittedThroughFrame = submittedThroughFrame;
  }

  void SetDelaySeconds(double delaySeconds) { m_delaySeconds = delaySeconds; }

  bool WasPrepared() const
  {
    return m_prepared;
  }

private:
  static constexpr std::uint64_t m_epoch{1};
  double m_delaySeconds{0.021};
  bool m_prepared{false};
  std::uint64_t m_submittedThroughFrame{0};
};

class CTestSinkGoneRecoverySink final : public IAESink
{
public:
  CTestSinkGoneRecoverySink(bool recover,
                            unsigned int* deinitializeCalls,
                            unsigned int* recoveryCalls)
    : m_recover(recover),
      m_deinitializeCallsOut(deinitializeCalls),
      m_recoveryCallsOut(recoveryCalls)
  {
  }

  const char* GetName() override { return "TEST"; }
  bool Initialize(AEAudioFormat& format, std::string& device) override { return true; }
  void Deinitialize() override
  {
    ++m_deinitializeCalls;
    ++*m_deinitializeCallsOut;
  }
  double GetCacheTotal() override { return 0.0; }
  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override
  {
    return 0;
  }

  AESinkTransportResult TryAddPackets(uint8_t** data,
                                      unsigned int frames,
                                      unsigned int offset) override
  {
    ++m_tryCalls;
    if (m_tryCalls == 1 && m_firstTransportStatus != AESinkTransportStatus::ACCEPTED)
      return {m_firstTransportStatus, 0};

    ++m_submissions;
    return {AESinkTransportStatus::ACCEPTED, frames};
  }

  void GetDelay(AEDelayStatus& status) override { status.SetDelay(m_delaySeconds); }

  bool RecoverFromSinkGone(std::string& deviceName) override
  {
    ++m_recoveryCalls;
    ++*m_recoveryCallsOut;
    if (m_recover)
      deviceName = "successor";
    return m_recover;
  }

  AESinkTopologyStatus ProbeTopology() override
  {
    ++m_probeCalls;
    return m_topologyStatus;
  }

  void SetTransportWakeup(CEvent* wakeup) override { m_wakeup = wakeup; }
  void SetVolume(float volume) override { m_volume = volume; }
  void SetFirstTransportStatus(AESinkTransportStatus status)
  {
    m_firstTransportStatus = status;
  }
  void SetDelaySeconds(double delaySeconds) { m_delaySeconds = delaySeconds; }

  unsigned int m_tryCalls{0};
  unsigned int m_submissions{0};
  unsigned int m_recoveryCalls{0};
  unsigned int m_probeCalls{0};
  unsigned int m_deinitializeCalls{0};
  CEvent* m_wakeup{nullptr};
  float m_volume{-1.0f};
  AESinkTopologyStatus m_topologyStatus{AESinkTopologyStatus::NOT_APPLICABLE};

private:
  bool m_recover;
  unsigned int* m_deinitializeCallsOut;
  unsigned int* m_recoveryCallsOut;
  AESinkTransportStatus m_firstTransportStatus{AESinkTransportStatus::SINK_GONE};
  double m_delaySeconds{0.0};
};

class CTestRealizationSink final : public IAESink
{
public:
  inline static bool s_failInitialize{false};
  inline static bool s_recover{true};

  const char* GetName() override { return "TEST-REALIZED"; }

  bool Initialize(AEAudioFormat& format, std::string& device) override
  {
    if (s_failInitialize)
      return false;

    format.m_dataFormat = AE_FMT_FLOAT;
    format.m_sampleRate = 48000;
    format.m_channelLayout = CAEChannelInfo{};
    format.m_channelLayout += AE_CH_FL;
    format.m_channelLayout += AE_CH_FR;
    format.m_frames = 480;
    format.m_frameSize = 8;
    device = "realized-device";
    return true;
  }

  void Deinitialize() override {}
  double GetCacheTotal() override { return 0.0; }
  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override
  {
    return frames;
  }
  void GetDelay(AEDelayStatus& status) override { status.SetDelay(0.0); }

  bool RecoverFromSinkGone(std::string& deviceName) override
  {
    if (!s_recover)
      return false;

    deviceName = "successor-device";
    return true;
  }

  bool Discard() override
  {
    ++m_discardEpoch;
    return true;
  }

  std::uint64_t DiscardEpoch() const { return m_discardEpoch; }

private:
  std::uint64_t m_discardEpoch{0};
};

class CTestActiveAESink : public CActiveAESink
{
public:
  explicit CTestActiveAESink(CEvent* event) : CActiveAESink(event)
  {
    CTestRealizationSink::s_failInitialize = false;
    CTestRealizationSink::s_recover = true;

    static const bool registered = []
    {
      AESinkRegEntry entry;
      entry.sinkName = "TEST";
      entry.createFunc = [](std::string& device, AEAudioFormat& format) {
        auto sink = std::make_unique<CTestRealizationSink>();
        if (!sink->Initialize(format, device))
          return std::unique_ptr<IAESink>{};
        return std::unique_ptr<IAESink>(std::move(sink));
      };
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

  void ConfigurePreparedTrueHdTransport(CEngineStats& stats)
  {
    auto sink = std::make_unique<CTestPreparedCursorSink>();
    m_preparedCursorSink = sink.get();
    m_sink = std::move(sink);

    m_stats = &stats;
    stats.Reset(192000, false);

    m_requestedFormat.m_dataFormat = AE_FMT_RAW;
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
    m_sinkFormat.m_sampleRate = 192000;
    m_sinkFormat.m_frames = 3840;
    m_sinkFormat.m_frameSize = 16;
    m_sinkFormat.m_streamInfo.m_type =
        CAEStreamInfo::STREAM_TYPE_TRUEHD;

    m_needIecPack = true;
  }

  void ConfigurePreparedIecTransport(CEngineStats& stats,
                                     CAEStreamInfo::DataType streamType,
                                     unsigned int sampleRate,
                                     unsigned int physicalFrames)
  {
    auto sink = std::make_unique<CTestPreparedCursorSink>();
    m_preparedCursorSink = sink.get();
    m_sink = std::move(sink);

    m_stats = &stats;
    stats.Reset(sampleRate, false);

    m_requestedFormat.m_dataFormat = AE_FMT_RAW;
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
    m_sinkFormat.m_sampleRate = sampleRate;
    m_sinkFormat.m_frames = physicalFrames;
    m_sinkFormat.m_frameSize = 16;
    m_sinkFormat.m_streamInfo.m_type = streamType;

    m_needIecPack = true;
  }

  void ConfigurePreparedDts512PackerTransport(CEngineStats& stats)
  {
    auto sink = std::make_unique<CTestPreparedCursorSink>();
    m_preparedCursorSink = sink.get();
    m_sink = std::move(sink);

    m_stats = &stats;
    stats.Reset(48000, false);

    m_requestedFormat.m_dataFormat = AE_FMT_RAW;
    m_requestedFormat.m_sampleRate = 48000;
    m_requestedFormat.m_streamInfo.m_type =
        CAEStreamInfo::STREAM_TYPE_DTS_512;

    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
    m_sinkFormat.m_sampleRate = 48000;
    m_sinkFormat.m_frames = 512;
    m_sinkFormat.m_frameSize = 4;
    m_sinkFormat.m_streamInfo.m_type =
        CAEStreamInfo::STREAM_TYPE_DTS_512;

    m_needIecPack = true;
    m_packer = std::make_unique<CAEBitstreamPacker>();
    m_swapState = NEED_BYTESWAP;
  }

  void ConfigurePreparedPcmTransport(CEngineStats& stats,
                                     unsigned int physicalFrames)
  {
    auto sink = std::make_unique<CTestPreparedCursorSink>();
    m_preparedCursorSink = sink.get();
    m_sink = std::move(sink);

    m_stats = &stats;
    stats.Reset(48000, true);

    m_requestedFormat.m_dataFormat = AE_FMT_FLOAT;
    m_sinkFormat.m_dataFormat = AE_FMT_FLOAT;
    m_sinkFormat.m_sampleRate = 48000;
    m_sinkFormat.m_frames = physicalFrames;
    m_sinkFormat.m_frameSize = 8;

    m_needIecPack = false;
  }

  void RetainPostIecTrueHdCarrier(CSampleBuffer* sample,
                                  unsigned int physicalFrames)
  {
    m_pendingTransport.emplace();
    auto& pending = *m_pendingTransport;
    pending.samples = sample;
    pending.streamId = sample->audioSubmissionStreamId;
    pending.generation = sample->audioSubmissionGeneration;
    pending.sequence = sample->audioSubmissionSequence;
    pending.submissionClass = sample->audioSubmissionClass;
    pending.totalPhysicalFrames = physicalFrames;
    pending.iecPacked = true;
    pending.packedData.assign(
        physicalFrames * m_sinkFormat.m_frameSize, 0);
  }

  void RetainRawCarrier(CSampleBuffer* sample,
                        unsigned int physicalFrames,
                        bool iecPacked)
  {
    m_pendingTransport.emplace();
    auto& pending = *m_pendingTransport;
    pending.samples = sample;
    pending.streamId = sample->audioSubmissionStreamId;
    pending.generation = sample->audioSubmissionGeneration;
    pending.sequence = sample->audioSubmissionSequence;
    pending.submissionClass = sample->audioSubmissionClass;
    pending.totalPhysicalFrames = physicalFrames;
    pending.iecPacked = iecPacked;
    if (iecPacked)
      pending.packedData.assign(physicalFrames * m_sinkFormat.m_frameSize, 0);
  }

  void RetainPcmCarrier(CSampleBuffer* sample,
                        unsigned int physicalFrames)
  {
    m_pendingTransport.emplace();
    auto& pending = *m_pendingTransport;
    pending.samples = sample;
    pending.streamId = sample->audioSubmissionStreamId;
    pending.generation = sample->audioSubmissionGeneration;
    pending.sequence = sample->audioSubmissionSequence;
    pending.submissionClass = sample->audioSubmissionClass;
    pending.totalPhysicalFrames = physicalFrames;
  }

  void RetainZeroCarrier(CSampleBuffer* sample)
  {
    m_pendingTransport.emplace();
    auto& pending = *m_pendingTransport;
    pending.samples = sample;
    pending.streamId = sample->audioSubmissionStreamId;
    pending.generation = sample->audioSubmissionGeneration;
    pending.sequence = sample->audioSubmissionSequence;
    pending.submissionClass = sample->audioSubmissionClass;
    pending.totalPhysicalFrames = 0;
  }

  unsigned int ServicePendingCarrier()
  {
    return OutputSamples(nullptr);
  }

  unsigned int SubmitSampleForTest(CSampleBuffer* sample)
  {
    return OutputSamples(sample);
  }

  void PrepareRetainedCarrier()
  {
    OutputSamples(nullptr);
  }

  void ReconcilePhysicalCursor(std::uint64_t submittedThroughFrame)
  {
    m_preparedCursorSink->SetSubmittedThroughFrame(submittedThroughFrame);
    ReconcilePreparedPhysicalCursor();
  }

  void SetPreparedCursorDelayForTest(double delaySeconds)
  {
    m_preparedCursorSink->SetDelaySeconds(delaySeconds);
  }

  bool WasPrepared() const
  {
    return m_preparedCursorSink &&
           m_preparedCursorSink->WasPrepared();
  }

  CTestSinkGoneRecoverySink* ConfigureSinkGoneRecovery(bool recover)
  {
    m_recoveryDeinitializeCalls = 0;
    m_recoveryCalls = 0;
    auto sink =
        std::make_unique<CTestSinkGoneRecoverySink>(
            recover, &m_recoveryDeinitializeCalls, &m_recoveryCalls);
    m_recoverySink = sink.get();
    m_sink = std::move(sink);
    m_device = "TEST:old";
    m_extError = false;
    return m_recoverySink;
  }

  Message* MakeSampleMessage(CSampleBuffer* sample)
  {
    auto* message = m_dataPort.GetMessage();
    message->signal = CSinkDataProtocol::SAMPLE;
    message->isOut = true;
    message->data = message->buffer;
    std::memcpy(message->data, &sample, sizeof(sample));
    message->payloadSize = sizeof(sample);
    return message;
  }

  void InstallTerminalTransport(CSampleBuffer* sample,
                                Message* message,
                                PendingAudioTransportState state,
                                unsigned int acceptedFrames = 0,
                                std::uint8_t submissionClass = 1)
  {
    m_pendingTransport.emplace();
    auto& pending = *m_pendingTransport;
    pending.samples = sample;
    pending.message = message;
    pending.streamId = 1;
    pending.generation = 2;
    pending.sequence = 3;
    pending.submissionClass = submissionClass;
    pending.totalPhysicalFrames = 12;
    pending.acceptedPhysicalFrames = acceptedFrames;
    pending.state = state;
  }

  void CompleteTerminalTransport()
  {
    static_cast<void>(CompletePendingTransport(0));
  }

  void CompleteTerminalTransport(Message* dispatchOwnedMessage)
  {
    static_cast<void>(CompletePendingTransport(0, dispatchOwnedMessage));
  }

  PendingTransportCompletionResult CompleteTerminalTransportResult()
  {
    return CompletePendingTransport(0);
  }

  PendingTransportCompletionResult CompleteTerminalTransportResult(
      Message* dispatchOwnedMessage)
  {
    return CompletePendingTransport(0, dispatchOwnedMessage);
  }

  void SetPendingDeferredMessageForTest(Message* message)
  {
    ASSERT_TRUE(m_pendingTransport.has_value());
    m_pendingTransport->deferredMessage = message;
  }

  void SetPendingStateForTest(PendingAudioTransportState state)
  {
    ASSERT_TRUE(m_pendingTransport.has_value());
    m_pendingTransport->state = state;
  }

  void SetExtErrorForTest(bool value) { m_extError = value; }

  void RequestTopologyRecoveryAndComplete()
  {
    m_pendingTransport->RequestTopologyRecovery();
    static_cast<void>(CompletePendingTransport(
        0, nullptr, nullptr, PendingTransportCompletionMode::TOPOLOGY_TRANSITION));
  }

  PendingTransportCompletionResult CompleteTopologyTransitionResult()
  {
    m_pendingTransport->RequestTopologyRecovery();
    return CompletePendingTransport(
        0, nullptr, nullptr, PendingTransportCompletionMode::TOPOLOGY_TRANSITION);
  }

  void RetireOldSinkDomainForTest()
  {
    RetireOldSinkDomain();
  }

  bool PreparedLedgerEmptyForTest() const
  {
    return m_preparedSpanLedger.Empty();
  }

  void AddPreparedSpanForTest()
  {
    PreparedAudioSpan span;
    span.epoch = 1;
    span.beginFrame = 0;
    span.endFrame = 1;
    span.streamId = 1;
    span.generation = 1;
    span.sequence = 1;
    span.submissionClass = 1;
    span.authority = std::make_shared<AudioSubmissionAuthority>();
    span.carrierOffsetFrames = 0;
    span.totalCarrierFrames = 1;
    span.carrierRate = 48000;
    ASSERT_TRUE(m_preparedSpanLedger.Append(span));
  }

  void SetTopologyStatus(AESinkTopologyStatus status)
  {
    m_recoverySink->m_topologyStatus = status;
  }

  void SetConfiguredPlayState()
  {
    m_state = 5; // S_TOP_CONFIGURED_PLAY
  }

  void DispatchTopologyChange(std::uint64_t transactionId = 1)
  {
    auto* message = m_controlPort.GetMessage();
    message->signal = CSinkControlProtocol::TOPOLOGYCHANGE;
    message->isOut = true;
    SinkTopologyRequest request;
    request.transactionId = transactionId;
    message->payloadObj = std::make_unique<CPayloadWrap<SinkTopologyRequest>>(request);
    StateMachine(message->signal, &m_controlPort, message);
    message->Release();
  }

  bool IsRetained(Message* message) const
  {
    return IsMessageRetained(message);
  }

  SinkTopologyResult ReceiveTopologyResult()
  {
    Message* message{nullptr};
    while (m_dataPort.ReceiveInMessage(&message))
    {
      if (message->signal != CSinkDataProtocol::TOPOLOGYRESULT)
      {
        message->Release();
        continue;
      }

      auto* payload = static_cast<CPayloadWrap<SinkTopologyResult>*>(message->payloadObj.get());
      EXPECT_NE(payload, nullptr);
      if (!payload || !payload->GetPlayload())
      {
        message->Release();
        ADD_FAILURE() << "invalid topology result";
        return {};
      }
      const SinkTopologyResult result = *payload->GetPlayload();
      message->Release();
      return result;
    }

    ADD_FAILURE() << "missing topology result";
    return {};
  }

  void CancelPendingTransport()
  {
    ReturnPendingTransport();
  }

  void ConfigureSynchronousPcmRecovery(CEngineStats& stats)
  {
    stats.Reset(48000, true);
    m_stats = &stats;
    m_requestedFormat.m_dataFormat = AE_FMT_FLOAT;
    m_sinkFormat.m_dataFormat = AE_FMT_FLOAT;
    m_sinkFormat.m_sampleRate = 48000;
    m_sinkFormat.m_frameSize = 8;
    m_sinkFormat.m_frames = 1;
    m_state = 5; // S_TOP_CONFIGURED_PLAY
  }

  void ConfigureRawTrueHdAccounting(CEngineStats& stats)
  {
    stats.Reset(192000, false);
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_sampleRate = 192000;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
    format.m_streamInfo.m_sampleRate = 192000;
    m_stats = &stats;
    m_requestedFormat = format;
    m_sinkFormat = format;
    m_state = 5; // S_TOP_CONFIGURED_PLAY
    stats.SetCurrentSinkFormat(format);
  }

  void ConfigureRawAc3Accounting(CEngineStats& stats)
  {
    stats.Reset(48000, false);
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_sampleRate = 48000;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
    format.m_streamInfo.m_sampleRate = 48000;
    m_stats = &stats;
    m_requestedFormat = format;
    m_sinkFormat = format;
    m_state = 5; // S_TOP_CONFIGURED_PLAY
    stats.SetCurrentSinkFormat(format);
  }

  void SetSinkFramesForTest(unsigned int frames) { m_sinkFormat.m_frames = frames; }

  void InstallDeferredTerminalTransport(Message* deferredMessage)
  {
    m_pendingTransport.emplace();
    auto& pending = *m_pendingTransport;
    pending.deferredMessage = deferredMessage;
    pending.streamId = 0;
    pending.generation = 0;
    pending.sequence = 0;
    pending.submissionClass = 0;
    pending.totalPhysicalFrames = 1;
    pending.state = PendingAudioTransportState::ACCEPTED;
  }

  void DispatchSample(Message* message)
  {
    StateMachine(message->signal, &m_dataPort, message);
    if (!m_bStateMachineSelfTrigger && !IsMessageRetained(message))
    {
      message->Release();
    }
  }

  void ContinueSelfTriggeredSample(Message* message)
  {
    ASSERT_TRUE(m_bStateMachineSelfTrigger);
    m_bStateMachineSelfTrigger = false;
    StateMachine(message->signal, &m_dataPort, message);
    if (!m_bStateMachineSelfTrigger && !IsMessageRetained(message))
      message->Release();
  }

  bool HasPendingTransportForTest() const { return m_pendingTransport.has_value(); }

  bool HasSelfTriggerForTest() const { return m_bStateMachineSelfTrigger; }

  bool HasTopologyDeferredMessageForTest() const
  {
    return m_topologyDeferredMessage != nullptr;
  }

  bool IsTopologyWaitingForTest() const
  {
    return m_topologyWaitingTransactionId.has_value();
  }

  bool TopologyOldDomainRetiredForTest() const
  {
    return m_topologyOldDomainRetired;
  }

  void DispatchTimeout()
  {
    auto* message = m_controlPort.GetMessage();
    message->signal = CSinkControlProtocol::TIMEOUT;
    StateMachine(message->signal, nullptr, message);
    message->Release();
  }

  void DispatchFlush()
  {
    auto* message = m_controlPort.GetMessage();
    message->signal = CSinkControlProtocol::FLUSH;
    StateMachine(message->signal, &m_controlPort, message);
    message->Release();
  }

  void DispatchUnconfigure()
  {
    auto* message = m_controlPort.GetMessage();
    message->signal = CSinkControlProtocol::UNCONFIGURE;
    StateMachine(message->signal, &m_controlPort, message);
    message->Release();
  }

  CSampleBuffer* PendingSamplesForTest() const
  {
    return m_pendingTransport ? m_pendingTransport->samples : nullptr;
  }

  Message* PendingMessageForTest() const
  {
    return m_pendingTransport ? m_pendingTransport->message : nullptr;
  }

  Message* PendingDeferredMessageForTest() const
  {
    return m_pendingTransport ? m_pendingTransport->deferredMessage : nullptr;
  }

  std::uint64_t PendingGenerationForTest() const
  {
    return m_pendingTransport ? m_pendingTransport->generation : 0;
  }

  std::uint64_t PendingSequenceForTest() const
  {
    return m_pendingTransport ? m_pendingTransport->sequence : 0;
  }

  std::uint8_t PendingClassForTest() const
  {
    return m_pendingTransport ? m_pendingTransport->submissionClass : 0;
  }

  bool HasSink() const { return m_sink != nullptr; }
  const std::string& DeviceName() const { return m_device; }
  int StateValue() const { return m_state; }
  CEvent* TransportWakeupEvent() { return &m_outMsgEvent; }
  unsigned int RecoveryDeinitializeCalls() const { return m_recoveryDeinitializeCalls; }
  unsigned int RecoveryCalls() const { return m_recoveryCalls; }
  void SetDeviceForTest(std::string device) { m_device = std::move(device); }

  void SeedCarrierRealizationStateForTest(bool needIecPack)
  {
    m_needIecPack = needIecPack;
    m_packer = needIecPack ? std::make_unique<CAEBitstreamPacker>() : nullptr;
    m_swapState = NEED_BYTESWAP;
  }

  void DeriveCarrierContractForTest(bool passthrough)
  {
    m_needIecPack = passthrough && NeedIECPacking();
    ResetPhysicalCarrierRealizationState();
  }

  void ConfigureRawRecoveryContractForTest(CEngineStats& stats)
  {
    m_stats = &stats;
    stats.Reset(192000, false);
    m_requestedFormat.m_dataFormat = AE_FMT_RAW;
    m_requestedFormat.m_sampleRate = 192000;
    m_requestedFormat.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
    m_sinkFormat.m_sampleRate = 192000;
    m_sinkFormat.m_frames = 3840;
    m_sinkFormat.m_frameSize = 16;
    m_sinkFormat.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
    m_needIecPack = true;
    m_extStreaming = true;
  }

  void ConfigureRawIecRecoveryContractForTest(
      CEngineStats& stats,
      CAEStreamInfo::DataType streamType,
      unsigned int sampleRate,
      unsigned int physicalFrames)
  {
    m_stats = &stats;
    stats.Reset(sampleRate, false);
    m_requestedFormat.m_dataFormat = AE_FMT_RAW;
    m_requestedFormat.m_sampleRate = sampleRate;
    m_requestedFormat.m_streamInfo.m_type = streamType;
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
    m_sinkFormat.m_sampleRate = sampleRate;
    m_sinkFormat.m_frames = physicalFrames;
    m_sinkFormat.m_frameSize = 16;
    m_sinkFormat.m_streamInfo.m_type = streamType;
    m_needIecPack = true;
    m_extStreaming = true;
  }

  const CAEBitstreamPacker* PackerForTest() const { return m_packer.get(); }
  int SwapStateForTest() const { return m_swapState; }
  const AEAudioFormat& RequestedFormatForTest() const { return m_requestedFormat; }
  const AEAudioFormat& SinkFormatForTest() const { return m_sinkFormat; }
  bool ExtStreamingForTest() const { return m_extStreaming; }

  bool RecoverSinkFromGoneForTest(std::string& deviceName)
  {
    return RecoverSinkFromGone(deviceName);
  }

  void ConfigurePhysicalRealizationForTest()
  {
    m_device = "TEST:configured-device";
    m_requestedFormat = {};
    m_requestedFormat.m_dataFormat = AE_FMT_FLOAT;
    m_requestedFormat.m_sampleRate = 48000;
    m_requestedFormat.m_frames = 480;
    m_requestedFormat.m_frameSize = 8;
    m_extError = false;
  }

  void OpenSinkForTest() { OpenSink(); }

  void PublishPhysicalOutputRealizationForTest() { PublishPhysicalOutputRealization(); }

  const PhysicalOutputRealization* PhysicalRealizationForTest() const
  {
    return m_physicalOutputRealization.get();
  }

  std::shared_ptr<const PhysicalOutputRealization> PhysicalRealizationSharedForTest() const
  {
    return m_physicalOutputRealization;
  }

  void SetSinkDelayForTest(double delaySeconds)
  {
    m_recoverySink->SetDelaySeconds(delaySeconds);
  }

  CTestRealizationSink* PhysicalSinkForTest() const
  {
    return dynamic_cast<CTestRealizationSink*>(m_sink.get());
  }

  static void SetPhysicalOpenFailureForTest(bool fail)
  {
    CTestRealizationSink::s_failInitialize = fail;
  }

  static void SetPhysicalRecoveryForTest(bool recover)
  {
    CTestRealizationSink::s_recover = recover;
  }

private:
  CTestPreparedCursorSink* m_preparedCursorSink{nullptr};
  CTestSinkGoneRecoverySink* m_recoverySink{nullptr};
  unsigned int m_recoveryDeinitializeCalls{0};
  unsigned int m_recoveryCalls{0};
};

class CTestEngineStats final : public CEngineStats
{
public:
  int BufferedSamples() const { return m_bufferedSamples; }
  unsigned int SinkSampleRate() const { return m_sinkSampleRate; }
  bool SinkAvailable() const { return m_sinkAvailable; }
  bool PcmOutput() const { return m_pcmOutput; }
  float SinkCacheTotal() const { return m_sinkCacheTotal; }
  float SinkLatency() const { return m_sinkLatency; }
  bool SinkNeedsIecPack() const { return m_sinkNeedIecPack; }
  std::size_t PresentationHistorySizeForTest() const
  {
    return m_audioPresentationTimeline
               ? m_audioPresentationTimeline->Size()
               : 0;
  }
  double PresentationHistoryCoverageForTest() const
  {
    return m_audioPresentationTimeline
               ? m_audioPresentationTimeline->PhysicalCoverageMs()
               : 0.0;
  }
  std::uint64_t PresentationHistoryStreamIdForTest() const
  {
    return m_audioPresentationTimeline
               ? m_audioPresentationTimeline->StreamId()
               : 0;
  }
  std::uint64_t PresentationHistoryGenerationForTest() const
  {
    return m_audioPresentationTimeline
               ? m_audioPresentationTimeline->Generation()
               : 0;
  }
  std::uint64_t PresentationHistoryTailSequenceForTest() const
  {
    return m_audioPresentationTimeline
               ? m_audioPresentationTimeline->TailSequence()
               : 0;
  }
  void SetPresentationFrontierDelayForTest(double delaySeconds)
  {
    m_audioPresentationFrontier.physicalDelay.SetDelay(delaySeconds);
  }
};

class CTestClock final : public IAEClockCallback
{
public:
  double GetClock() override { return 0.0; }
  std::uint64_t GetClockTimelineGeneration() const override { return timelineGeneration; }
  std::uint64_t timelineGeneration{1};
};

class CTestActiveAE final : public CActiveAE
{
public:
  unsigned int StreamIdGeneratorForTest() const { return m_streamIdGen; }

  auto CreateStreamForTest(AEAudioFormat format)
  {
    MsgStreamNew message{};
    message.format = format;

    // The engine owns the registered stream. Retire it
    // through the ordinary engine operation on every
    // test exit, including a fatal assertion.
    const auto retire = [this](CActiveAEStream* stream)
    {
      DiscardStream(stream);
    };

    return std::unique_ptr<CActiveAEStream, decltype(retire)>{
        CreateStream(&message), retire};
  }

  void ConfigureDemandDrivenBufferingForTest()
  {
    ConfigureDemandDrivenBuffering();
  }

  float TargetBufferLevelForTest() const { return m_targetBufferLevel; }

  CSampleBuffer* RunRawSyncStream(CActiveAEStream* stream)
  {
    m_mode = MODE_RAW;
    return SyncStream(stream);
  }

  void SeedTopologyArbitrationForTest(const TopologyArbitration& arbitration)
  {
    m_topologyArbitration = arbitration;
  }

  bool HasTopologyArbitrationForTest() const { return m_topologyArbitration.has_value(); }

  std::uint64_t TopologyTransactionIdForTest() const
  {
    return m_topologyArbitration ? m_topologyArbitration->transactionId : 0;
  }

  bool TopologyProbeInFlightForTest() const
  {
    return m_topologyArbitration && m_topologyArbitration->probeInFlight;
  }

  void FlushStreamForTest(CActiveAEStream* stream) { SFlushStream(stream); }

  void StartTopologyArbitrationForTest(TopologyChangeScope scope)
  {
    StartTopologyArbitration(scope);
  }

  void HandleTopologyResultForTest(const SinkTopologyResult& result)
  {
    HandleTopologyResult(result);
  }

  bool ReceiveSinkControlForTest(Message** message)
  {
    return m_sink.m_controlPort.ReceiveOutMessage(message);
  }

  CEvent* OutputEventForTest() { return &m_outMsgEvent; }

  void SetCurrentTransportContractForTest(const AEAudioFormat& format,
                                          const std::string& device)
  {
    m_sinkRequestFormat = format;
    if (format.m_dataFormat == AE_FMT_RAW)
      m_settings.passthroughdevice = device;
    else
      m_settings.device = device;
  }

  void UnconfigureSinkForTest() { UnconfigureSink(); }
};

class CTestSyncStream final : public CActiveAEStream
{
public:
  CTestSyncStream(AEAudioFormat format, CActiveAE* activeAE)
    : CActiveAEStream(&format, 1, activeAE)
  {
  }

  void Prepare(CSampleBuffer* sample, IAEClockCallback* clock, double error)
  {
    m_pClock = clock;
    m_processingBuffers =
        std::make_unique<CActiveAEStreamBuffers>(m_format, m_format, AE_QUALITY_DEFAULT);
    m_processingBuffers->m_outputSamples.push_back(sample);
    m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
    m_syncError.Flush(std::chrono::milliseconds{0});
    m_syncError.Add(error);
  }

  void PrepareRawStartup(CSampleBuffer* sample, IAEClockCallback* clock, double error)
  {
    m_pClock = clock;
    m_processingBuffers =
        std::make_unique<CActiveAEStreamBuffers>(m_format, m_format, AE_QUALITY_DEFAULT);
    m_processingBuffers->m_outputSamples.push_back(sample);
    m_syncState = CAESyncInfo::AESyncState::SYNC_MUTE;
    m_syncError.Flush(std::chrono::milliseconds{0});
    m_syncError.Add(error);
    m_lastSyncError = 0.0;
  }

  void SetRawSubmissionIdentityForTest(std::uint64_t generation, std::uint64_t sequence)
  {
    auto* sample = m_processingBuffers->m_outputSamples.front();
    sample->audioSubmissionGeneration = generation;
    sample->audioSubmissionSequence = sequence;
    sample->audioSubmissionStreamId = m_id;
  }

  CAESyncInfo::AESyncState SyncStateForTest() const { return m_syncState; }

  void PrepareForFlush(CEvent* outputEvent)
  {
    m_processingBuffers =
        std::make_unique<CActiveAEStreamBuffers>(m_format, m_format, AE_QUALITY_DEFAULT);
    m_streamPort =
        std::make_unique<CActiveAEDataProtocol>("stream", &m_inMsgEvent, outputEvent);
  }

  bool PrepareForSourceHandoff(CEvent* outputEvent)
  {
    m_inputBuffers = std::make_unique<CActiveAEBufferPool>(m_format);
    if (!m_inputBuffers->Create(1))
      return false;

    m_streamPort =
        std::make_unique<CActiveAEDataProtocol>("stream", &m_inMsgEvent, outputEvent);

    return QueueSourceBufferForTest();
  }

  bool QueueSourceBufferForTest()
  {
    auto* buffer = m_inputBuffers->GetFreeBuffer();
    if (!buffer)
      return false;

    m_streamPort->SendInMessage(
        CActiveAEDataProtocol::STREAMBUFFER, &buffer, sizeof(CSampleBuffer*));
    IncFreeBuffers();
    return true;
  }

  CSampleBuffer* TakeSourceBufferForTest()
  {
    Message* message{};
    if (!m_streamPort->ReceiveOutMessage(&message))
      return nullptr;

    CSampleBuffer* buffer{};
    if (message->signal == CActiveAEDataProtocol::STREAMSAMPLE)
      buffer = reinterpret_cast<MsgStreamSample*>(message->data)->buffer;
    message->Release();
    return buffer;
  }

  std::shared_ptr<AudioSubmissionAuthority> SubmissionAuthorityForTest() const
  {
    return m_audioSubmissionAuthority;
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

AEAudioFormat PcmPoolFormat(unsigned int frames, unsigned int sampleRate = 48000)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_FLOAT;
  format.m_sampleRate = sampleRate;
  format.m_channelLayout = AE_CH_LAYOUT_2_0;
  format.m_frames = frames;
  format.m_frameSize = 8;
  return format;
}

TEST(TestActiveAESinkPassthrough, StateMachineSelfTriggerStartsDisabled)
{
  CEvent event;
  CTestActiveAESink sink(&event);

  EXPECT_FALSE(sink.HasSelfTriggerForTest());
}

TEST(TestActiveAESinkPassthrough, SourceDescriptorIsStampedAtFreshOrdinal)
{
  CTestActiveAE activeAE;
  CEvent outputEvent;
  auto format = PcmPoolFormat(1);
  CTestSyncStream stream(format, &activeAE);
  ASSERT_TRUE(stream.PrepareForSourceHandoff(&outputEvent));

  auto descriptor =
      std::make_shared<const KODI::AUDIO::AudioSourceDescriptor>(
          KODI::AUDIO::AudioSourceDescriptor{
              {9, 17}, 1, std::nullopt, 2, std::nullopt, 48000, 32, std::nullopt});
  IAEStream::ExtData extData;
  extData.sourceDescriptor = descriptor;

  std::array<float, 2> samples{};
  const uint8_t* data[] = {
      reinterpret_cast<const uint8_t*>(samples.data())};
  const auto result = stream.TryAddData(data, 0, 1, &extData);

  ASSERT_EQ(result.status, IAEStream::DataStatus::ACCEPTED);
  ASSERT_EQ(result.frames, 1U);

  const auto source =
      stream.SubmissionAuthorityForTest()->ResolveSource({1, 1, 1, 1});
  ASSERT_TRUE(source.has_value());
  EXPECT_EQ(source->coverage.firstOrdinal, 1U);
  EXPECT_EQ(source->coverage.lastOrdinal, 1U);
  EXPECT_EQ(source->descriptor, *descriptor);
}

TEST(TestActiveAESinkPassthrough, PcmBoundedEac3SlicesRetainExactPresentation)
{
  for (const bool sameCall : {false, true})
  {
    SCOPED_TRACE(sameCall);
    CTestActiveAE activeAE;
    CEvent outputEvent;
    CTestSyncStream stream(PcmPoolFormat(1200), &activeAE);
    ASSERT_TRUE(stream.PrepareForSourceHandoff(&outputEvent));
    if (sameCall)
      ASSERT_TRUE(stream.QueueSourceBufferForTest());

    auto descriptor = std::make_shared<const KODI::AUDIO::AudioSourceDescriptor>(
        KODI::AUDIO::AudioSourceDescriptor{
            {9, 17}, 1, std::nullopt, 2, std::nullopt, 48000, 32, std::nullopt});
    IAEStream::ExtData ext;
    ext.sourceDescriptor = descriptor;
    ext.hasPresentationPts = true;
    ext.presentationPtsMs = 1000.0;
    ext.presentationDurationMs = 32.0;
    ext.presentationSourceFrames = 1536;
    std::array<float, 1536 * 2> samples{};
    const uint8_t* data[] = {reinterpret_cast<const uint8_t*>(samples.data())};

    const auto result = stream.TryAddData(data, 0, 1536, &ext);
    EXPECT_EQ(result.frames, sameCall ? 1536U : 1200U);
    EXPECT_EQ(result.status, sameCall ? IAEStream::DataStatus::ACCEPTED
                                     : IAEStream::DataStatus::WOULD_BLOCK);
    if (!sameCall)
    {
      ASSERT_TRUE(stream.QueueSourceBufferForTest());
      ext.presentationSourceOffset = 1200;
      const auto tail = stream.TryAddData(data, 1200, 336, &ext);
      EXPECT_EQ(tail.status, IAEStream::DataStatus::ACCEPTED);
      EXPECT_EQ(tail.frames, 336U);
    }

    auto* first = stream.TakeSourceBufferForTest();
    auto* second = stream.TakeSourceBufferForTest();
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(first->HasExactPcmPresentationInterval());
    ASSERT_TRUE(second->HasExactPcmPresentationInterval());
    EXPECT_FALSE(first->audioPresentationSourceComplete);
    EXPECT_FALSE(second->audioPresentationSourceComplete);
    EXPECT_EQ(first->audioPresentationSourceOffset, 0U);
    EXPECT_EQ(second->audioPresentationSourceOffset, 1200U);
    EXPECT_EQ(first->pkt->nb_samples, 1200);
    EXPECT_EQ(second->pkt->nb_samples, 336);
    EXPECT_EQ(second->audioSourceOrdinal, first->audioSourceOrdinal + 1);
    EXPECT_NE(first->audioSubmissionSequence, second->audioSubmissionSequence);
    EXPECT_DOUBLE_EQ(first->pcmPresentationStartPtsMs, 1000.0);
    EXPECT_DOUBLE_EQ(first->pcmPresentationEndPtsMs, 1025.0);
    EXPECT_DOUBLE_EQ(second->pcmPresentationStartPtsMs, 1025.0);
    EXPECT_DOUBLE_EQ(second->pcmPresentationEndPtsMs, 1032.0);
    const auto source = stream.SubmissionAuthorityForTest()->ResolveSource(
        {1, 1, first->audioSourceOrdinal, second->audioSourceOrdinal});
    ASSERT_TRUE(source);
    EXPECT_EQ(source->descriptor, *descriptor);

    ActiveAE::PcmTransformPresentationState state;
    ASSERT_TRUE(state.Ingest(*first, 25.0, 1.0, 1.0));
    ASSERT_TRUE(state.Ingest(*second, 7.0, 1.0, 1.0));
    EXPECT_DOUBLE_EQ(state.SourceIntervalForTest().pcmPresentationEndPtsMs, 1032.0);
    EXPECT_DOUBLE_EQ(state.PendingExpectedPhysicalMsForTest(), 32.0);
    EXPECT_FALSE(state.IsTainted());
    first->Return();
    second->Return();
  }
}

TEST(TestActiveAESinkPassthrough, PcmOwnedSliceRejectsInvalidGeometry)
{
  ActiveAE::CSampleBuffer sample{};
  sample.audioSubmissionAuthority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  sample.audioSubmissionStreamId = 1;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = 1;
  sample.audioSourceOrdinal = 1;
  sample.audioSubmissionClass = 1;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 32.0;
  sample.audioPresentationSourceFrames = 1536;
  sample.audioPresentationSourceOffset = 1200;
  sample.audioPresentationOwnedFrames = 336;
  EXPECT_FALSE(sample.SeedPcmPresentationIntervalFromSubmission());
  ASSERT_TRUE(sample.SeedPcmPresentationIntervalFromOwnedSlice(48000));
  EXPECT_DOUBLE_EQ(sample.pcmPresentationStartPtsMs, 1025.0);
  EXPECT_DOUBLE_EQ(sample.pcmPresentationEndPtsMs, 1032.0);
  sample.audioPresentationOwnedFrames = 337;
  EXPECT_FALSE(sample.SeedPcmPresentationIntervalFromOwnedSlice(48000));
  EXPECT_FALSE(sample.HasExactPcmPresentationInterval());
  sample.audioPresentationOwnedFrames = 336;
  EXPECT_FALSE(sample.SeedPcmPresentationIntervalFromOwnedSlice(0));
  EXPECT_FALSE(sample.SeedPcmPresentationIntervalFromOwnedSlice(44100));
  sample.audioPresentationHasPts = false;
  EXPECT_FALSE(sample.SeedPcmPresentationIntervalFromOwnedSlice(48000));
  sample.audioPresentationHasPts = true;
  sample.audioSubmissionClass = 0;
  EXPECT_FALSE(sample.SeedPcmPresentationIntervalFromOwnedSlice(48000));
  sample.audioSubmissionClass = 1;
  sample.audioSubmissionAuthority->generation.store(2);
  EXPECT_FALSE(sample.SeedPcmPresentationIntervalFromOwnedSlice(48000));
}

TEST(TestActiveAESinkPassthrough, FirstGeneratedStreamUsesNonZeroSourceDomain)
{
  CTestActiveAE activeAE;
  EXPECT_EQ(activeAE.StreamIdGeneratorForTest(), 1U);

  auto stream = activeAE.CreateStreamForTest(PcmPoolFormat(1));
  ASSERT_NE(stream.get(), nullptr);
  EXPECT_EQ(activeAE.StreamIdGeneratorForTest(), 2U);

  auto authority = std::make_shared<AudioSubmissionAuthority>();
  const AudioSourceOrdinalSpan firstStreamSpan{1, 1, 1, 1};
  ASSERT_TRUE(firstStreamSpan.IsValid());

  const KODI::AUDIO::AudioSourceDescriptor descriptor{
      {9, 17}, 1, std::nullopt, 2, std::nullopt, 48000, 32, std::nullopt};
  authority->RecordSourceDescriptor(
      firstStreamSpan.streamId,
      firstStreamSpan.submissionGeneration,
      firstStreamSpan.firstOrdinal,
      descriptor);

  const auto source = authority->ResolveSource(firstStreamSpan);
  ASSERT_TRUE(source.has_value());
  EXPECT_EQ(source->coverage.streamId, firstStreamSpan.streamId);
  EXPECT_EQ(source->coverage.submissionGeneration,
            firstStreamSpan.submissionGeneration);
  EXPECT_EQ(source->coverage.firstOrdinal, firstStreamSpan.firstOrdinal);
  EXPECT_EQ(source->coverage.lastOrdinal, firstStreamSpan.lastOrdinal);
  EXPECT_EQ(source->descriptor, descriptor);
}

void AddSinkSamples(CEngineStats& stats, int samples)
{
  const std::list<CActiveAEStream*> streams;
  stats.AddSamples(samples, streams);
}

AEAudioFormat Eac3Format()
{
  return RawFormat(CAEStreamInfo::STREAM_TYPE_EAC3);
}

PendingAudioTransport PendingTransport(std::uint64_t generation,
                                       std::uint64_t sequence,
                                       unsigned int totalFrames = 12)
{
  PendingAudioTransport transport;
  transport.streamId = 1;
  transport.generation = generation;
  transport.sequence = sequence;
  transport.submissionClass = 1;
  transport.totalPhysicalFrames = totalFrames;
  return transport;
}

std::unique_ptr<CSoundPacket> OwnershipTestPcmPacket()
{
  SampleConfig config{};
  config.fmt = AV_SAMPLE_FMT_FLT;
  config.bits_per_sample = 32;
  config.channels = 2;
  config.sample_rate = 48000;
  return std::make_unique<CSoundPacket>(config, 1);
}
} // unnamed namespace

// A6.5 retained physical transport is deliberately tested without PipeWire
// timing. These are the same production transition helpers used by the sink
// actor to preserve suffix identity across a capacity boundary.
TEST(TestActiveAESinkPassthrough, PendingTransportFullAcceptanceTerminatesOnce)
{
  auto transport = PendingTransport(7, 11);
  EXPECT_TRUE(transport.AdvanceAcceptedPrefix(12));
  EXPECT_EQ(transport.acceptedPhysicalFrames, 12U);
  EXPECT_EQ(transport.RemainingPhysicalFrames(), 0U);
  EXPECT_EQ(transport.state, PendingAudioTransportState::ACCEPTED);
  EXPECT_FALSE(transport.AdvanceAcceptedPrefix(1));
}

TEST(TestActiveAESinkPassthrough, PendingTransportWouldBlockRetainsExactSubmission)
{
  auto transport = PendingTransport(7, 11);
  const auto stream = transport.streamId;
  const auto generation = transport.generation;
  const auto sequence = transport.sequence;
  const AudioTransportAttempt attempt{AudioTransportAttemptStatus::WOULD_BLOCK, 0};

  EXPECT_EQ(attempt.acceptedFrames, 0U);
  EXPECT_EQ(transport.RemainingPhysicalFrames(), 12U);
  EXPECT_EQ(transport.streamId, stream);
  EXPECT_EQ(transport.generation, generation);
  EXPECT_EQ(transport.sequence, sequence);
  EXPECT_EQ(transport.state, PendingAudioTransportState::PENDING);
}

TEST(TestActiveAESinkPassthrough, SubMillisecondPcmPoolUsesExactFrameCoverage)
{
  CActiveAEBufferPool pool(PcmPoolFormat(40));

  ASSERT_TRUE(pool.Create(400));
  EXPECT_EQ(pool.m_allSamples.size(), 480U);
  EXPECT_EQ(pool.m_freeSamples.size(), 480U);
}

TEST(TestActiveAESinkPassthrough, IntegralPeriodPcmPoolPreservesExpectedCount)
{
  CActiveAEBufferPool pool(PcmPoolFormat(1200));

  ASSERT_TRUE(pool.Create(400));
  EXPECT_EQ(pool.m_allSamples.size(), 16U);
  EXPECT_EQ(pool.m_freeSamples.size(), 16U);
}

TEST(TestActiveAESinkPassthrough, FractionalMillisecondPcmPoolDoesNotRoundPeriodDown)
{
  CActiveAEBufferPool pool(PcmPoolFormat(1024));

  ASSERT_TRUE(pool.Create(400));
  EXPECT_EQ(pool.m_allSamples.size(), 19U);
  EXPECT_EQ(pool.m_freeSamples.size(), 19U);
}

TEST(TestActiveAESinkPassthrough, MinimumPoolDepthRemainsFive)
{
  CActiveAEBufferPool pool(PcmPoolFormat(1200));

  ASSERT_TRUE(pool.Create(1));
  EXPECT_EQ(pool.m_allSamples.size(), 5U);
  EXPECT_EQ(pool.m_freeSamples.size(), 5U);
}

TEST(TestActiveAESinkPassthrough, ZeroSampleRateFailsWithoutAllocating)
{
  CActiveAEBufferPool pool(PcmPoolFormat(40, 0));

  EXPECT_FALSE(pool.Create(400));
  EXPECT_TRUE(pool.m_allSamples.empty());
  EXPECT_TRUE(pool.m_freeSamples.empty());
}

TEST(TestActiveAESinkPassthrough, ZeroFramesFailsWithoutAllocating)
{
  CActiveAEBufferPool pool(PcmPoolFormat(0));

  EXPECT_FALSE(pool.Create(400));
  EXPECT_TRUE(pool.m_allSamples.empty());
  EXPECT_TRUE(pool.m_freeSamples.empty());
}

TEST(TestActiveAESinkPassthrough, RawPoolRetainsDurationBasedCount)
{
  CActiveAEBufferPool pool(RawFormat(CAEStreamInfo::STREAM_TYPE_AC3));

  ASSERT_TRUE(pool.Create(400));
  EXPECT_EQ(pool.m_allSamples.size(), 13U);
  EXPECT_EQ(pool.m_freeSamples.size(), 13U);
}

TEST(TestActiveAESinkPassthrough, InvalidRawDurationFailsWithoutAllocating)
{
  CActiveAEBufferPool pool(RawFormat(CAEStreamInfo::STREAM_TYPE_NULL));

  EXPECT_FALSE(pool.Create(400));
  EXPECT_TRUE(pool.m_allSamples.empty());
  EXPECT_TRUE(pool.m_freeSamples.empty());
}

TEST(TestActiveAESinkPassthrough, ResamplePoolPropagatesInvalidBaseCreation)
{
  const auto inputFormat = PcmPoolFormat(40);
  const auto outputFormat = PcmPoolFormat(0);
  CActiveAEBufferPoolResample pool(inputFormat, outputFormat, AE_QUALITY_DEFAULT);

  EXPECT_FALSE(pool.Create(400, false, false));
  EXPECT_TRUE(pool.m_allSamples.empty());
}

TEST(TestActiveAESinkPassthrough, AtempoPoolPropagatesInvalidBaseCreation)
{
  CActiveAEBufferPoolAtempo atempoPool(PcmPoolFormat(0));

  EXPECT_FALSE(atempoPool.Create(400));
  EXPECT_TRUE(atempoPool.m_allSamples.empty());
}

TEST(TestActiveAESinkPassthrough, TranscodeWorkingTargetUsesEncoderQuantum)
{
  AEAudioFormat encoderFormat;
  encoderFormat.m_frames = 1536;
  encoderFormat.m_sampleRate = 48000;

  EXPECT_FLOAT_EQ(
      CalculateStreamWorkingTarget(false, true, encoderFormat), 32.0f / 1000.0f);
}

TEST(TestActiveAESinkPassthrough, TranscodeWorkingTargetAccumulatesCompleteEncoderFrame)
{
  AEAudioFormat encoderFormat;
  encoderFormat.m_frames = 1536;
  encoderFormat.m_sampleRate = 48000;

  const float target = CalculateStreamWorkingTarget(false, true, encoderFormat);
  const float sourceChunk = 40.0f / 48000.0f;
  unsigned int accumulatedFrames = 0;
  float accumulatedTime = 0.0f;
  while (accumulatedTime < target)
  {
    accumulatedFrames += 40;
    accumulatedTime += sourceChunk;
  }

  EXPECT_EQ(accumulatedFrames, 1560U);
  EXPECT_GE(accumulatedFrames, encoderFormat.m_frames);
  EXPECT_GT(accumulatedFrames, 1000U);
}

TEST(TestActiveAESinkPassthrough, NonTranscodeWorkingTargetRemainsTwentyMilliseconds)
{
  AEAudioFormat encoderFormat;
  encoderFormat.m_frames = 1536;
  encoderFormat.m_sampleRate = 48000;

  EXPECT_FLOAT_EQ(
      CalculateStreamWorkingTarget(false, false, encoderFormat), 20.0f / 1000.0f);
}

TEST(TestActiveAESinkPassthrough, ResamplingWorkingTargetRemainsLargerThanEncoderQuantum)
{
  AEAudioFormat encoderFormat;
  encoderFormat.m_frames = 1536;
  encoderFormat.m_sampleRate = 48000;

  EXPECT_FLOAT_EQ(
      CalculateStreamWorkingTarget(true, true, encoderFormat), 100.0f / 1000.0f);
}

TEST(TestActiveAESinkPassthrough, InvalidEncoderGeometryFallsBackToBaseTarget)
{
  AEAudioFormat invalidEncoderFormat;

  EXPECT_FLOAT_EQ(
      CalculateStreamWorkingTarget(false, true, invalidEncoderFormat), 20.0f / 1000.0f);
  EXPECT_FLOAT_EQ(
      CalculateStreamWorkingTarget(false, true, AEAudioFormat{}), 20.0f / 1000.0f);
}

TEST(TestActiveAESinkPassthrough, EncoderWorkingTargetDoesNotChangeDownstreamWaterTarget)
{
  CTestActiveAE activeAE;
  activeAE.ConfigureDemandDrivenBufferingForTest();

  AEAudioFormat encoderFormat;
  encoderFormat.m_frames = 1536;
  encoderFormat.m_sampleRate = 48000;

  EXPECT_FLOAT_EQ(activeAE.TargetBufferLevelForTest(), 20.0f / 1000.0f);
  EXPECT_FLOAT_EQ(
      CalculateStreamWorkingTarget(false, true, encoderFormat), 32.0f / 1000.0f);
  EXPECT_FLOAT_EQ(activeAE.TargetBufferLevelForTest(), 20.0f / 1000.0f);
}

TEST(TestActiveAESinkPassthrough, ZeroRawCarrierRetiresSinkAccountingExactlyOnce)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureRawAc3Accounting(stats);
  sink.SetExtErrorForTest(false);

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_AC3);
  CActiveAEBufferPool pool(format);
  ASSERT_TRUE(pool.Create(100));
  auto* sample = pool.GetFreeBuffer();
  ASSERT_NE(sample, nullptr);
  sample->pkt->nb_samples = 0;

  AddSinkSamples(stats, 1);
  EXPECT_NEAR(stats.GetWaterLevel(), 0.032f, 0.0001f);

  sink.RetainZeroCarrier(sample);
  EXPECT_EQ(sink.ServicePendingCarrier(), 0U);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::RETIRED);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  EXPECT_EQ(sink.CompleteTerminalTransportResult().disposition,
            PendingTransportCompletionDisposition::NOT_COMPLETED);

  AEDelayStatus delay;
  stats.GetDelay(delay);
  EXPECT_FALSE(delay.IsValid());
  EXPECT_TRUE(sink.PreparedLedgerEmptyForTest());
  sample->Return();
}

TEST(TestActiveAESinkPassthrough, ZeroRawCarrierReportsQueuedBackendDelay)
{
  // A passthrough SYNC_ADJUST drop is a zero-carrier operation. The sink arms its next
  // silence timeout from the returned delay, so reporting zero would make it insert a pause
  // burst into the gap the drop just made.
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigurePreparedIecTransport(stats, CAEStreamInfo::STREAM_TYPE_AC3, 48000, 1536);
  sink.SetExtErrorForTest(false);

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_AC3);
  CActiveAEBufferPool pool(format);
  ASSERT_TRUE(pool.Create(100));
  auto* sample = pool.GetFreeBuffer();
  ASSERT_NE(sample, nullptr);
  sample->pkt->nb_samples = 0;
  sample->audioSubmissionClass = 3; // SYNC_ADJUST

  AddSinkSamples(stats, 1);
  sink.RetainZeroCarrier(sample);
  // CTestPreparedCursorSink reports 21 ms queued.
  EXPECT_EQ(sink.ServicePendingCarrier(), 21U);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  sample->Return();
}

TEST(TestActiveAESinkPassthrough, ZeroPcmCarrierDoesNotRetireRawAccounting)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureSynchronousPcmRecovery(stats);
  sink.SetExtErrorForTest(false);

  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_FLOAT;
  format.m_sampleRate = 48000;
  format.m_frameSize = 8;
  format.m_channelLayout = AE_CH_LAYOUT_2_0;
  format.m_frames = 12;
  CActiveAEBufferPool pool(format);
  CSampleBuffer sampleStorage;
  sampleStorage.pool = &pool;
  sampleStorage.pkt = OwnershipTestPcmPacket();
  sampleStorage.pkt->nb_samples = 0;
  auto* sample = &sampleStorage;

  AddSinkSamples(stats, 12);
  const float waterBefore = stats.GetWaterLevel();
  sink.RetainZeroCarrier(sample);
  EXPECT_EQ(sink.ServicePendingCarrier(), 0U);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), waterBefore);

  static_cast<void>(sink.CompleteTerminalTransportResult());
}

TEST(TestActiveAESinkPassthrough, RawNegativeSyncDropIsSyncAdjust)
{
  CTestActiveAE activeAE;
  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_AC3);
  CTestClock clock;
  CTestSyncStream stream(format, &activeAE);
  CSampleBuffer sample;
  sample.pkt = OwnershipTestPcmPacket();
  sample.pkt->nb_samples = 1536;
  sample.audioSubmissionClass = 1; // MEDIA
  stream.Prepare(&sample, &clock, -31.9);

  EXPECT_EQ(activeAE.RunRawSyncStream(&stream), nullptr);
  EXPECT_EQ(sample.pkt->nb_samples, 0);
  EXPECT_EQ(sample.audioSubmissionClass, 3U); // SYNC_ADJUST
}

TEST(TestActiveAESinkPassthrough, RawStartupCorrectionConvergesWithoutSeek)
{
  CTestActiveAE activeAE;
  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_EAC3);
  CTestClock clock;
  clock.timelineGeneration = 7;
  CTestSyncStream stream(format, &activeAE);
  CSampleBuffer sample;
  sample.pkt = OwnershipTestPcmPacket();
  sample.pkt->nb_samples = 1536;
  sample.audioSubmissionClass = 1; // MEDIA
  stream.PrepareRawStartup(&sample, &clock, -983.0);

  constexpr std::uint64_t streamGeneration = 12;
  unsigned int corrections = 0;
  for (std::uint64_t sequence = 1;
       sequence <= 64 &&
       stream.SyncStateForTest() != CAESyncInfo::AESyncState::SYNC_INSYNC;
       ++sequence)
  {
    stream.SetRawSubmissionIdentityForTest(streamGeneration, sequence);
    sample.audioSubmissionClass = 1; // next exact source MEDIA packet
    sample.pkt->nb_samples = 1536;
    static_cast<void>(activeAE.RunRawSyncStream(&stream));
    if (sample.audioSubmissionClass == 3)
      ++corrections;
  }

  EXPECT_EQ(clock.GetClockTimelineGeneration(), 7U);
  EXPECT_EQ(sample.audioSubmissionGeneration, streamGeneration);
  EXPECT_GT(sample.audioSubmissionSequence, 1U);
  EXPECT_GT(corrections, 0U);
  EXPECT_LT(corrections, 64U);
  EXPECT_EQ(stream.SyncStateForTest(), CAESyncInfo::AESyncState::SYNC_INSYNC);
  stream.SetRawSubmissionIdentityForTest(streamGeneration, 65);
  sample.audioSubmissionClass = 1;
  sample.pkt->nb_samples = 1536;
  static_cast<void>(activeAE.RunRawSyncStream(&stream));
  EXPECT_EQ(sample.audioSubmissionClass, 1U);
}

TEST(TestActiveAESinkPassthrough, SinkGoneRecoverySucceedsWithoutReplayingFailedSample)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  ASSERT_EQ(fake->TryAddPackets(nullptr, 12, 0).status, AESinkTransportStatus::SINK_GONE);

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::SINK_GONE);
  sink.CompleteTerminalTransport();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_TRUE(sink.HasSink());
  EXPECT_EQ(sink.DeviceName(), "TEST:successor");
  EXPECT_EQ(sink.StateValue(), 5); // S_TOP_CONFIGURED_PLAY
  EXPECT_EQ(fake->m_wakeup, sink.TransportWakeupEvent());
  EXPECT_FLOAT_EQ(fake->m_volume, 0.0f);

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  ASSERT_NE(reply, nullptr);
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  reply->Release();

  EXPECT_EQ(fake->TryAddPackets(nullptr, 12, 0).status, AESinkTransportStatus::ACCEPTED);
  EXPECT_EQ(fake->m_submissions, 1U);
}

TEST(TestActiveAESinkPassthrough, PhysicalOutputRealizationAbsentBeforeOpen)
{
  CEvent event;
  CTestActiveAESink sink(&event);

  EXPECT_EQ(sink.PhysicalRealizationForTest(), nullptr);
}

TEST(TestActiveAESinkPassthrough, NullSinkDoesNotMintPhysicalOutputRealization)
{
  CEvent event;
  CTestActiveAESink sink(&event);

  sink.PublishPhysicalOutputRealizationForTest();
  EXPECT_EQ(sink.PhysicalRealizationForTest(), nullptr);

  sink.ConfigurePhysicalRealizationForTest();
  sink.OpenSinkForTest();

  const auto* realization = sink.PhysicalRealizationForTest();
  ASSERT_NE(realization, nullptr);
  EXPECT_EQ(realization->incarnation, 1U);
}

TEST(TestActiveAESinkPassthrough, PhysicalOutputRealizationCapturesAcceptedFacts)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigurePhysicalRealizationForTest();
  CTestActiveAESink::SetPhysicalOpenFailureForTest(false);

  sink.OpenSinkForTest();

  const auto* realization = sink.PhysicalRealizationForTest();
  ASSERT_NE(realization, nullptr);
  EXPECT_NE(realization->incarnation, 0U);
  EXPECT_EQ(realization->backend, "TEST-REALIZED");
  EXPECT_EQ(realization->openedDevice, "TEST:realized-device");
  EXPECT_EQ(realization->format.m_dataFormat, AE_FMT_FLOAT);
  EXPECT_EQ(realization->format.m_sampleRate, 48000U);
  EXPECT_EQ(realization->format.m_frames, 480U);
  EXPECT_EQ(realization->format.m_frameSize, 8U);
}

TEST(TestActiveAESinkPassthrough, FailedPhysicalOpenDoesNotMintRealization)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigurePhysicalRealizationForTest();
  CTestActiveAESink::SetPhysicalOpenFailureForTest(true);

  sink.OpenSinkForTest();

  EXPECT_EQ(sink.PhysicalRealizationForTest(), nullptr);
  CTestActiveAESink::SetPhysicalOpenFailureForTest(false);
}

TEST(TestActiveAESinkPassthrough, ReopeningSamePhysicalFactsMintsNewIncarnation)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigurePhysicalRealizationForTest();
  CTestActiveAESink::SetPhysicalOpenFailureForTest(false);

  sink.OpenSinkForTest();
  const auto firstIncarnation = sink.PhysicalRealizationForTest()->incarnation;

  sink.OpenSinkForTest();
  const auto* reopened = sink.PhysicalRealizationForTest();
  ASSERT_NE(reopened, nullptr);
  EXPECT_EQ(reopened->backend, "TEST-REALIZED");
  EXPECT_EQ(reopened->openedDevice, "TEST:realized-device");
  EXPECT_NE(reopened->incarnation, firstIncarnation);
}

TEST(TestActiveAESinkPassthrough, TransportDiscardDoesNotMintNewIncarnation)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigurePhysicalRealizationForTest();
  CTestActiveAESink::SetPhysicalOpenFailureForTest(false);
  sink.OpenSinkForTest();

  const auto firstIncarnation = sink.PhysicalRealizationForTest()->incarnation;
  ASSERT_NE(sink.PhysicalSinkForTest(), nullptr);
  EXPECT_TRUE(sink.PhysicalSinkForTest()->Discard());
  EXPECT_EQ(sink.PhysicalSinkForTest()->DiscardEpoch(), 1U);
  ASSERT_NE(sink.PhysicalRealizationForTest(), nullptr);
  EXPECT_EQ(sink.PhysicalRealizationForTest()->incarnation, firstIncarnation);
}

TEST(TestActiveAESinkPassthrough, SuccessfulRecoveryMintsSuccessorIncarnation)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigurePhysicalRealizationForTest();
  CTestActiveAESink::SetPhysicalOpenFailureForTest(false);
  CTestActiveAESink::SetPhysicalRecoveryForTest(true);
  sink.OpenSinkForTest();

  const auto* first = sink.PhysicalRealizationForTest();
  ASSERT_NE(first, nullptr);
  const auto firstIncarnation = first->incarnation;
  auto* firstSink = sink.PhysicalSinkForTest();
  ASSERT_NE(firstSink, nullptr);

  std::string successor;
  ASSERT_TRUE(sink.RecoverSinkFromGoneForTest(successor));

  const auto* recovered = sink.PhysicalRealizationForTest();
  ASSERT_NE(recovered, nullptr);
  EXPECT_NE(recovered->incarnation, firstIncarnation);
  EXPECT_EQ(recovered->openedDevice, "TEST:successor-device");
  EXPECT_EQ(sink.PhysicalSinkForTest(), firstSink);
}

TEST(TestActiveAESinkPassthrough, FailedRecoveryLeavesNoPhysicalRealization)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigurePhysicalRealizationForTest();
  CTestActiveAESink::SetPhysicalOpenFailureForTest(false);
  CTestActiveAESink::SetPhysicalRecoveryForTest(false);
  sink.OpenSinkForTest();
  ASSERT_NE(sink.PhysicalRealizationForTest(), nullptr);

  std::string successor;
  EXPECT_FALSE(sink.RecoverSinkFromGoneForTest(successor));
  EXPECT_EQ(sink.PhysicalRealizationForTest(), nullptr);
  CTestActiveAESink::SetPhysicalRecoveryForTest(true);
}

TEST(TestActiveAESinkPassthrough, RetiringPhysicalSinkDomainRetiresRealization)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigurePhysicalRealizationForTest();
  CTestActiveAESink::SetPhysicalOpenFailureForTest(false);
  sink.OpenSinkForTest();
  ASSERT_NE(sink.PhysicalRealizationForTest(), nullptr);

  sink.RetireOldSinkDomainForTest();

  EXPECT_EQ(sink.PhysicalRealizationForTest(), nullptr);
}

TEST(TestActiveAESinkPassthrough, PhysicalRecoveryReinitializesCarrierRealizationState)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.SeedCarrierRealizationStateForTest(true);
  const auto* oldPacker = sink.PackerForTest();

  std::string successor;
  ASSERT_TRUE(sink.RecoverSinkFromGoneForTest(successor));
  EXPECT_NE(sink.PackerForTest(), oldPacker);
  EXPECT_NE(sink.PackerForTest(), nullptr);
  EXPECT_EQ(sink.SwapStateForTest(), 0); // CHECK_SWAP
  EXPECT_TRUE(sink.NeedIecPack());
}

TEST(TestActiveAESinkPassthrough, FailedPhysicalRecoveryDoesNotResetCarrierState)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(false);
  sink.SeedCarrierRealizationStateForTest(true);
  const auto* oldPacker = sink.PackerForTest();

  std::string successor;
  EXPECT_FALSE(sink.RecoverSinkFromGoneForTest(successor));
  EXPECT_EQ(sink.PackerForTest(), oldPacker);
  EXPECT_EQ(sink.SwapStateForTest(), 2); // NEED_BYTESWAP
}

TEST(TestActiveAESinkPassthrough, PcmConfigurationCannotRetainPriorIecPackingContract)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.SetDevices({Sink({Device("pcm", {})})});
  sink.SetDeviceForTest("TEST:pcm");
  sink.SeedCarrierRealizationStateForTest(true);

  sink.DeriveCarrierContractForTest(false);
  EXPECT_FALSE(sink.NeedIecPack());
  EXPECT_EQ(sink.PackerForTest(), nullptr);
  EXPECT_EQ(sink.SwapStateForTest(), 0); // CHECK_SWAP
}

TEST(TestActiveAESinkPassthrough, ExactPipewireSuccessorPreservesLogicalContract)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureRawRecoveryContractForTest(stats);
  sink.SeedCarrierRealizationStateForTest(true);
  const auto requestedFormat = sink.RequestedFormatForTest();
  const auto sinkFormat = sink.SinkFormatForTest();

  std::string successor;
  ASSERT_TRUE(sink.RecoverSinkFromGoneForTest(successor));
  EXPECT_EQ(sink.RequestedFormatForTest().m_dataFormat, requestedFormat.m_dataFormat);
  EXPECT_EQ(sink.RequestedFormatForTest().m_sampleRate, requestedFormat.m_sampleRate);
  EXPECT_EQ(sink.RequestedFormatForTest().m_streamInfo.m_type,
            requestedFormat.m_streamInfo.m_type);
  EXPECT_EQ(sink.SinkFormatForTest().m_dataFormat, sinkFormat.m_dataFormat);
  EXPECT_EQ(sink.SinkFormatForTest().m_sampleRate, sinkFormat.m_sampleRate);
  EXPECT_EQ(sink.SinkFormatForTest().m_frames, sinkFormat.m_frames);
  EXPECT_TRUE(sink.ExtStreamingForTest());
}

TEST(TestActiveAESinkPassthrough, SinkGoneRecoveryFailureSuspendsAndReturnsSample)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(false);
  ASSERT_EQ(fake->TryAddPackets(nullptr, 12, 0).status, AESinkTransportStatus::SINK_GONE);

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::SINK_GONE);
  sink.CompleteTerminalTransport();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(sink.RecoveryDeinitializeCalls(), 1U);
  EXPECT_FALSE(sink.HasSink());
  EXPECT_EQ(sink.StateValue(), 3); // S_TOP_CONFIGURED_SUSPEND

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  ASSERT_NE(reply, nullptr);
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, SinkGoneRecoveryIsNotUsedForOrdinaryError)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::ERROR);
  sink.CompleteTerminalTransport();

  EXPECT_EQ(sink.RecoveryCalls(), 0U);
  EXPECT_EQ(sink.RecoveryDeinitializeCalls(), 1U);
  EXPECT_FALSE(sink.HasSink());
  EXPECT_EQ(sink.StateValue(), 3); // S_TOP_CONFIGURED_SUSPEND

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  ASSERT_NE(reply, nullptr);
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, SinkGoneRecoveryIsSingleCallAndDropsPreparedPrefix)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::SINK_GONE, 7);
  sink.CompleteTerminalTransport();
  sink.CompleteTerminalTransport();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  ASSERT_NE(reply, nullptr);
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  reply->Release();
  EXPECT_FALSE(sink.m_dataPort.ReceiveInMessage(&reply));
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesSyntheticRetirement)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.InstallTerminalTransport(nullptr, nullptr, PendingAudioTransportState::ACCEPTED);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::RETIRED);
  EXPECT_TRUE(result.Retired());
  EXPECT_TRUE(result.SinkUsableForNextSample());
  EXPECT_FALSE(result.primaryMessageCompleted);
  EXPECT_FALSE(result.deferredContinuationStarted);
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesRealCallerCompletion)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::ACCEPTED);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::RETIRED);
  EXPECT_TRUE(result.primaryMessageCompleted);
  EXPECT_TRUE(result.SinkUsableForNextSample());

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesDeferredContinuation)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  sink.SetSinkFramesForTest(12);
  fake->SetFirstTransportStatus(AESinkTransportStatus::ACCEPTED);

  CSampleBuffer sample;
  sample.pkt = OwnershipTestPcmPacket();
  sample.pkt->nb_samples = 1;
  auto* deferred = sink.MakeSampleMessage(&sample);
  sink.InstallDeferredTerminalTransport(deferred);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::RETIRED);
  EXPECT_TRUE(result.deferredContinuationStarted);
  EXPECT_FALSE(result.primaryMessageCompleted);

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &sample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesError)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.InstallTerminalTransport(nullptr, nullptr, PendingAudioTransportState::ERROR);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::SINK_FAILED);
  EXPECT_FALSE(result.SinkUsableForNextSample());
  EXPECT_TRUE(result.OwnsNextState());
}

TEST(TestActiveAESinkPassthrough, ErrorWithDeferredDoesNotReplay)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);

  CSampleBuffer deferredSample;
  auto* deferred = sink.MakeSampleMessage(&deferredSample);
  sink.InstallDeferredTerminalTransport(deferred);
  sink.SetPendingStateForTest(PendingAudioTransportState::ERROR);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::SINK_FAILED);
  EXPECT_FALSE(result.deferredContinuationStarted);
  EXPECT_FALSE(result.SinkUsableForNextSample());
  EXPECT_TRUE(result.OwnsNextState());
  EXPECT_EQ(sink.RecoveryDeinitializeCalls(), 1U);
  EXPECT_FALSE(sink.HasSink());

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  ASSERT_NE(reply, nullptr);
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &deferredSample);
  reply->Release();
  EXPECT_FALSE(sink.m_dataPort.ReceiveInMessage(&reply));
}

TEST(TestActiveAESinkPassthrough, ExtErrorWithDeferredDoesNotReplay)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);

  CSampleBuffer deferredSample;
  auto* deferred = sink.MakeSampleMessage(&deferredSample);
  sink.InstallDeferredTerminalTransport(deferred);
  sink.SetExtErrorForTest(true);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::SINK_FAILED);
  EXPECT_FALSE(result.deferredContinuationStarted);
  EXPECT_FALSE(result.SinkUsableForNextSample());
  EXPECT_TRUE(result.OwnsNextState());
  EXPECT_EQ(sink.RecoveryDeinitializeCalls(), 1U);
  EXPECT_FALSE(sink.HasSink());

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &deferredSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, RevokedWithDeferredDoesNotReplay)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);

  CSampleBuffer deferredSample;
  auto* deferred = sink.MakeSampleMessage(&deferredSample);
  sink.InstallDeferredTerminalTransport(deferred);
  sink.SetPendingStateForTest(PendingAudioTransportState::REVOKED);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::REVOKED);
  EXPECT_FALSE(result.deferredContinuationStarted);
  EXPECT_FALSE(result.SinkUsableForNextSample());
  EXPECT_TRUE(result.OwnsNextState());
  EXPECT_EQ(fake->m_submissions, 0U);
  EXPECT_TRUE(sink.HasSink());

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &deferredSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, ErrorWithDeferredPreservesDispatchOwnership)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);

  CSampleBuffer deferredSample;
  auto* deferred = sink.MakeSampleMessage(&deferredSample);
  sink.InstallDeferredTerminalTransport(deferred);
  sink.SetPendingStateForTest(PendingAudioTransportState::ERROR);

  const auto result = sink.CompleteTerminalTransportResult(deferred);
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::SINK_FAILED);
  EXPECT_FALSE(result.deferredContinuationStarted);

  // The caller's dispatcher still owns this message reference.
  deferred->Release();

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &deferredSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, RevokedWithDeferredPreservesDispatchOwnership)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);

  CSampleBuffer deferredSample;
  auto* deferred = sink.MakeSampleMessage(&deferredSample);
  sink.InstallDeferredTerminalTransport(deferred);
  sink.SetPendingStateForTest(PendingAudioTransportState::REVOKED);

  const auto result = sink.CompleteTerminalTransportResult(deferred);
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::REVOKED);
  EXPECT_FALSE(result.deferredContinuationStarted);

  deferred->Release();

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &deferredSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesRevocation)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.InstallTerminalTransport(nullptr, nullptr, PendingAudioTransportState::REVOKED);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition, PendingTransportCompletionDisposition::REVOKED);
  EXPECT_TRUE(result.OwnsNextState());
  EXPECT_FALSE(result.SinkUsableForNextSample());
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesTopologyRecovery)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.InstallTerminalTransport(nullptr, nullptr, PendingAudioTransportState::SINK_GONE);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition,
            PendingTransportCompletionDisposition::TOPOLOGY_RECOVERED);
  EXPECT_TRUE(result.TopologyRecovered());
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesTopologyFailure)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(false);
  sink.InstallTerminalTransport(nullptr, nullptr, PendingAudioTransportState::SINK_GONE);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition,
            PendingTransportCompletionDisposition::TOPOLOGY_FAILED);
  EXPECT_FALSE(result.TopologyRecovered());
  EXPECT_TRUE(result.OwnsNextState());
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesTopologyWaiting)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.InstallTerminalTransport(nullptr, nullptr, PendingAudioTransportState::PENDING);

  const auto result = sink.CompleteTopologyTransitionResult();
  EXPECT_EQ(result.disposition,
            PendingTransportCompletionDisposition::TOPOLOGY_WAITING);
  EXPECT_FALSE(result.SinkUsableForNextSample());
  EXPECT_TRUE(result.OwnsNextState());
}

TEST(TestActiveAESinkPassthrough, CompletionResultDistinguishesNotCompleted)
{
  CEvent event;
  CTestActiveAESink sink(&event);

  const auto result = sink.CompleteTerminalTransportResult();
  EXPECT_EQ(result.disposition,
            PendingTransportCompletionDisposition::NOT_COMPLETED);
  EXPECT_FALSE(result.Retired());
}

TEST(TestActiveAESinkPassthrough, ForeignTerminalRealOwnerDoesNotDropNextSample)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);

  CSampleBuffer first;
  first.pkt = OwnershipTestPcmPacket();
  first.pkt->nb_samples = 1;
  first.audioSubmissionClass = 1;
  first.audioSubmissionGeneration = 1;
  first.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  sink.InstallTerminalTransport(&first, nullptr, PendingAudioTransportState::PENDING);

  CSampleBuffer next;
  next.pkt = OwnershipTestPcmPacket();
  next.pkt->nb_samples = 1;
  next.audioSubmissionClass = 1;
  next.audioSubmissionGeneration = 1;
  next.audioSubmissionSequence = 2;
  next.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  auto* message = sink.MakeSampleMessage(&next);
  sink.DispatchSample(message);

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_TRUE(sink.HasSelfTriggerForTest());
  sink.ContinueSelfTriggeredSample(message);

  EXPECT_EQ(fake->m_submissions, 1U);
  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &next);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, ForeignTerminalDeferredContinuationPreservesOrdering)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  sink.SetSinkFramesForTest(12);
  fake->SetFirstTransportStatus(AESinkTransportStatus::ACCEPTED);

  CSampleBuffer first;
  first.pkt = OwnershipTestPcmPacket();
  first.pkt->nb_samples = 1;
  sink.InstallTerminalTransport(&first, nullptr, PendingAudioTransportState::PENDING, 0, 0);

  CSampleBuffer deferredSample;
  deferredSample.pkt = OwnershipTestPcmPacket();
  deferredSample.pkt->nb_samples = 1;
  deferredSample.audioSubmissionClass = 1;
  deferredSample.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  auto* deferred = sink.MakeSampleMessage(&deferredSample);
  sink.SetPendingDeferredMessageForTest(deferred);

  CSampleBuffer currentSample;
  currentSample.pkt = OwnershipTestPcmPacket();
  currentSample.pkt->nb_samples = 1;
  currentSample.audioSubmissionClass = 1;
  currentSample.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  auto* current = sink.MakeSampleMessage(&currentSample);
  sink.DispatchSample(current);
  ASSERT_TRUE(sink.HasSelfTriggerForTest());
  sink.ContinueSelfTriggeredSample(current);

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &deferredSample);
  reply->Release();
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &currentSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, ForeignTerminalDeferredContinuationDoesNotOverwriteBoundedSlot)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  fake->SetFirstTransportStatus(AESinkTransportStatus::WOULD_BLOCK);

  CSampleBuffer owner;
  owner.pkt = OwnershipTestPcmPacket();
  owner.pkt->nb_samples = 1;
  sink.InstallTerminalTransport(&owner, nullptr, PendingAudioTransportState::PENDING, 0, 0);

  CSampleBuffer deferredSample;
  deferredSample.pkt = OwnershipTestPcmPacket();
  deferredSample.pkt->nb_samples = 1;
  auto* deferred = sink.MakeSampleMessage(&deferredSample);
  sink.SetPendingDeferredMessageForTest(deferred);

  CSampleBuffer currentSample;
  currentSample.pkt = OwnershipTestPcmPacket();
  currentSample.pkt->nb_samples = 1;
  auto* current = sink.MakeSampleMessage(&currentSample);
  sink.DispatchSample(current);

  EXPECT_EQ(sink.PendingDeferredMessageForTest(), deferred);
  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &currentSample);
  reply->Release();

  sink.CancelPendingTransport();
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &deferredSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, ForeignTerminalErrorDoesNotContinueIncomingSample)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  fake->SetFirstTransportStatus(AESinkTransportStatus::WOULD_BLOCK);

  CSampleBuffer ownerSample;
  ownerSample.pkt = OwnershipTestPcmPacket();
  ownerSample.pkt->nb_samples = 1;
  sink.InstallTerminalTransport(&ownerSample, nullptr, PendingAudioTransportState::ERROR, 0, 0);

  CSampleBuffer incomingSample;
  incomingSample.pkt = OwnershipTestPcmPacket();
  incomingSample.pkt->nb_samples = 1;
  auto* incoming = sink.MakeSampleMessage(&incomingSample);
  sink.DispatchSample(incoming);

  EXPECT_EQ(sink.RecoveryDeinitializeCalls(), 1U);
  EXPECT_FALSE(sink.HasSink());
  EXPECT_FALSE(sink.HasSelfTriggerForTest());

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &incomingSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, ForeignTerminalRevokedDoesNotContinueIncomingSample)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  fake->SetFirstTransportStatus(AESinkTransportStatus::WOULD_BLOCK);

  CSampleBuffer ownerSample;
  ownerSample.pkt = OwnershipTestPcmPacket();
  ownerSample.pkt->nb_samples = 1;
  sink.InstallTerminalTransport(&ownerSample, nullptr, PendingAudioTransportState::REVOKED, 0, 0);

  CSampleBuffer incomingSample;
  incomingSample.pkt = OwnershipTestPcmPacket();
  incomingSample.pkt->nb_samples = 1;
  auto* incoming = sink.MakeSampleMessage(&incomingSample);
  sink.DispatchSample(incoming);

  EXPECT_EQ(fake->m_submissions, 0U);
  EXPECT_EQ(sink.RecoveryCalls(), 0U);
  EXPECT_TRUE(sink.HasSink());
  EXPECT_FALSE(sink.HasSelfTriggerForTest());

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(*((CSampleBuffer**)reply->data), &incomingSample);
  reply->Release();
}

TEST(TestActiveAESinkPassthrough, SynchronousTerminalSampleHasSingleDispatcherRelease)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);

  CSampleBuffer sample;
  sample.pkt = OwnershipTestPcmPacket();
  sample.pkt->nb_samples = 1;
  sample.audioSubmissionStreamId = 1;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = 1;
  sample.audioSubmissionClass = 1;
  sample.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  Message* message = sink.MakeSampleMessage(&sample);

  // OutputSamples() makes the transport terminal during this dispatch. The
  // surrounding dispatcher remains the sole owner of message.
  sink.DispatchSample(message);

  EXPECT_EQ(fake->m_tryCalls, 1U);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(fake->m_submissions, 0U);

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  ASSERT_NE(reply, nullptr);
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  reply->Release();

  Message* first = sink.m_dataPort.GetMessage();
  Message* second = sink.m_dataPort.GetMessage();
  EXPECT_NE(first, second);
  first->Release();
  second->Release();
}

TEST(TestActiveAESinkPassthrough, RetainedSampleCompletionReleasesExactlyOnce)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  Message* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::SINK_GONE);

  // This models a later actor completion, not the original dispatch turn.
  sink.CompleteTerminalTransport();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  reply->Release();

  Message* released = sink.m_dataPort.GetMessage();
  EXPECT_EQ(released, message);
  released->Release();
}

TEST(TestActiveAESinkPassthrough, DeferredSynchronousTerminalSampleHasSingleRelease)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);

  CSampleBuffer sample;
  sample.pkt = OwnershipTestPcmPacket();
  sample.pkt->nb_samples = 1;
  sample.audioSubmissionStreamId = 1;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = 1;
  sample.audioSubmissionClass = 1;
  sample.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  Message* deferred = sink.MakeSampleMessage(&sample);
  sink.InstallDeferredTerminalTransport(deferred);

  // The nested SAMPLE is dispatch-owned by the recursive StateMachine call.
  sink.CompleteTerminalTransport();

  EXPECT_EQ(fake->m_tryCalls, 1U);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  reply->Release();

  Message* first = sink.m_dataPort.GetMessage();
  Message* second = sink.m_dataPort.GetMessage();
  EXPECT_NE(first, second);
  first->Release();
  second->Release();
}

TEST(TestActiveAESinkPassthrough, RetainedSampleCancellationReleasesExactlyOnce)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  Message* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::PENDING);

  sink.CancelPendingTransport();

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&reply));
  EXPECT_EQ(reply->signal, CSinkDataProtocol::RETURNSAMPLE);
  reply->Release();

  Message* released = sink.m_dataPort.GetMessage();
  EXPECT_EQ(released, message);
  released->Release();
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryRetainsSinkAndReturnsFailedSampleOnce)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.SetConfiguredPlayState();

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::PENDING, 7);
  sink.DispatchTopologyChange();

  EXPECT_EQ(fake->m_probeCalls, 1U);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_TRUE(sink.HasSink());
  EXPECT_EQ(sink.DeviceName(), "TEST:successor");

  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();

  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.transactionId, 1U);
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
  EXPECT_EQ(result.deviceName, "successor");
  EXPECT_EQ(fake->m_submissions, 0U);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionRetiresPendingRawSinkWaterExactlyOnce)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureRawTrueHdAccounting(stats);

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  CActiveAEBufferPool pool(format);
  ASSERT_TRUE(pool.Create(100));
  auto* sample = pool.GetFreeBuffer();
  ASSERT_NE(sample, nullptr);

  AddSinkSamples(stats, 1);
  EXPECT_NEAR(stats.GetWaterLevel(), 0.020f, 0.0001f);

  auto* message = sink.MakeSampleMessage(sample);
  sink.InstallTerminalTransport(sample, message, PendingAudioTransportState::PENDING);
  sink.RequestTopologyRecoveryAndComplete();

  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  EXPECT_TRUE(stats.GetWaterLevel() < 0.020f);

  AEDelayStatus delay;
  stats.GetDelay(delay);
  EXPECT_FALSE(delay.IsValid());

  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  ASSERT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  auto* returnedSample = *((CSampleBuffer**)returned->data);
  EXPECT_EQ(returnedSample, sample);
  returned->Release();
  sample->Return();

  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionDoesNotReretireAcceptedAccounting)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureRawTrueHdAccounting(stats);

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  CActiveAEBufferPool pool(format);
  ASSERT_TRUE(pool.Create(100));
  auto* sample = pool.GetFreeBuffer();
  ASSERT_NE(sample, nullptr);

  AddSinkSamples(stats, 1);
  AEDelayStatus invalidDelay;
  stats.UpdateSinkDelay(invalidDelay, 1);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);

  sink.InstallTerminalTransport(sample, nullptr, PendingAudioTransportState::ACCEPTED);
  sink.RequestTopologyRecoveryAndComplete();

  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  sample->Return();
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionDoesNotReretireErrorAccounting)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureRawTrueHdAccounting(stats);

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  CActiveAEBufferPool pool(format);
  ASSERT_TRUE(pool.Create(100));
  auto* sample = pool.GetFreeBuffer();
  ASSERT_NE(sample, nullptr);

  AddSinkSamples(stats, 1);
  AEDelayStatus invalidDelay;
  stats.UpdateSinkDelay(invalidDelay, 1);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);

  sink.InstallTerminalTransport(sample, nullptr, PendingAudioTransportState::ERROR);
  sink.RequestTopologyRecoveryAndComplete();

  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  sample->Return();
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionDoesNotRetireSyntheticAccounting)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureRawTrueHdAccounting(stats);

  AddSinkSamples(stats, 1);
  CSampleBuffer synthetic;
  sink.InstallTerminalTransport(&synthetic, nullptr, PendingAudioTransportState::PENDING);
  sink.RequestTopologyRecoveryAndComplete();

  EXPECT_NEAR(stats.GetWaterLevel(), 0.020f, 0.0001f);
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionWithoutPendingCarrierDoesNotMutateAccounting)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureRawTrueHdAccounting(stats);
  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.SetConfiguredPlayState();

  AddSinkSamples(stats, 1);
  EXPECT_NEAR(stats.GetWaterLevel(), 0.020f, 0.0001f);

  sink.DispatchTopologyChange();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_NEAR(stats.GetWaterLevel(), 0.020f, 0.0001f);
  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionRetiresOnlyPendingPcmSuffix)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureSynchronousPcmRecovery(stats);

  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_FLOAT;
  format.m_sampleRate = 48000;
  format.m_frameSize = 8;
  format.m_channelLayout = AE_CH_LAYOUT_2_0;
  format.m_frames = 12;
  CActiveAEBufferPool pool(format);
  CSampleBuffer sample;
  sample.pool = &pool;

  AddSinkSamples(stats, 12);
  AEDelayStatus invalidDelay;
  stats.UpdateSinkDelay(invalidDelay, 5);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 7.0f / 48000.0f);

  sink.InstallTerminalTransport(&sample, nullptr, PendingAudioTransportState::PENDING, 5);
  sink.RequestTopologyRecoveryAndComplete();

  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
}

TEST(TestActiveAESinkPassthrough, RepeatedTopologyTransitionDoesNotReretireSinkWater)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureRawTrueHdAccounting(stats);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  CActiveAEBufferPool pool(format);
  ASSERT_TRUE(pool.Create(100));
  auto* sample = pool.GetFreeBuffer();
  ASSERT_NE(sample, nullptr);
  AddSinkSamples(stats, 1);

  sink.InstallTerminalTransport(sample, nullptr, PendingAudioTransportState::PENDING);
  sink.DispatchTopologyChange(7);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition, SinkTopologyDisposition::TRANSITIONING);

  sample->Return();
  sink.DispatchTopologyChange(7);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition, SinkTopologyDisposition::TRANSITIONING);
  EXPECT_EQ(sink.RecoveryCalls(), 0U);
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryWithoutRetainedCarrierDoesNotFabricateOne)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(fake->m_submissions, 0U);
  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
}

TEST(TestActiveAESinkPassthrough, TopologyCurrentFallsBackWithoutLocalRecovery)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::CURRENT);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange();

  EXPECT_EQ(fake->m_probeCalls, 1U);
  EXPECT_EQ(sink.RecoveryCalls(), 0U);
  EXPECT_TRUE(sink.HasSink());
  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::FALLBACK);
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryFailureReturnsFallbackAndSuspends)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(false);
  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(sink.RecoveryDeinitializeCalls(), 1U);
  EXPECT_FALSE(sink.HasSink());
  EXPECT_EQ(sink.StateValue(), 3); // S_TOP_CONFIGURED_SUSPEND
  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::FALLBACK);
}

TEST(TestActiveAESinkPassthrough, TopologyFallbackScopePreservesFullDeviceChange)
{
  EXPECT_EQ(MergeTopologyChangeScope(TopologyChangeScope::DEVICE_COUNT,
                                     TopologyChangeScope::FULL_DEVICE_CHANGE),
            TopologyChangeScope::FULL_DEVICE_CHANGE);
  EXPECT_EQ(MergeTopologyChangeScope(TopologyChangeScope::FULL_DEVICE_CHANGE,
                                     TopologyChangeScope::DEVICE_COUNT),
            TopologyChangeScope::FULL_DEVICE_CHANGE);
  EXPECT_EQ(MergeTopologyChangeScope(TopologyChangeScope::DEVICE_COUNT,
                                     TopologyChangeScope::DEVICE_COUNT),
            TopologyChangeScope::DEVICE_COUNT);
}

TEST(TestActiveAESinkPassthrough, TopologyMatchingResultCompletesExactArbitration)
{
  TopologyArbitration arbitration{17, TopologyChangeScope::FULL_DEVICE_CHANGE};
  SinkTopologyResult result;
  result.transactionId = 17;
  result.disposition = SinkTopologyDisposition::RECOVERED;
  result.deviceName = "successor";

  EXPECT_TRUE(IsTopologyResultForArbitration(arbitration, result));
}

TEST(TestActiveAESinkPassthrough, TopologyStaleRecoveredResultDoesNotMatchCurrentArbitration)
{
  TopologyArbitration arbitration{2, TopologyChangeScope::FULL_DEVICE_CHANGE};
  SinkTopologyResult stale;
  stale.transactionId = 1;
  stale.disposition = SinkTopologyDisposition::RECOVERED;
  stale.deviceName = "stale-successor";

  EXPECT_FALSE(IsTopologyResultForArbitration(arbitration, stale));
  EXPECT_EQ(arbitration.transactionId, 2U);
}

TEST(TestActiveAESinkPassthrough, TopologyStaleFallbackResultDoesNotMatchCurrentArbitration)
{
  TopologyArbitration arbitration{9, TopologyChangeScope::DEVICE_COUNT};
  SinkTopologyResult stale;
  stale.transactionId = 8;
  stale.disposition = SinkTopologyDisposition::FALLBACK;

  EXPECT_FALSE(IsTopologyResultForArbitration(arbitration, stale));
  EXPECT_EQ(arbitration.scope, TopologyChangeScope::DEVICE_COUNT);
}

TEST(TestActiveAESinkPassthrough, CancelledTopologyArbitrationCannotCompleteNextTransaction)
{
  std::uint64_t nextId = 1;
  const auto firstId = AllocateTopologyArbitrationId(nextId);
  TopologyArbitration current{AllocateTopologyArbitrationId(nextId),
                              TopologyChangeScope::FULL_DEVICE_CHANGE};

  SinkTopologyResult stale;
  stale.transactionId = firstId;
  stale.disposition = SinkTopologyDisposition::RECOVERED;
  stale.deviceName = "cancelled-successor";

  EXPECT_FALSE(IsTopologyResultForArbitration(current, stale));
  EXPECT_EQ(current.transactionId, 2U);
}

TEST(TestActiveAESinkPassthrough, TopologyScopeUpgradeRetainsTransactionId)
{
  TopologyArbitration arbitration{23, TopologyChangeScope::DEVICE_COUNT};
  arbitration.scope = MergeTopologyChangeScope(arbitration.scope,
                                                TopologyChangeScope::FULL_DEVICE_CHANGE);

  EXPECT_EQ(arbitration.scope, TopologyChangeScope::FULL_DEVICE_CHANGE);
  EXPECT_EQ(arbitration.transactionId, 23U);
}

TEST(TestActiveAESinkPassthrough, DeviceCountEventWakesIdleTopologyArbitration)
{
  TopologyArbitration arbitration{37, TopologyChangeScope::DEVICE_COUNT, false, false};

  EXPECT_TRUE(ShouldStartTopologyArbitrationForDeviceCount(true, true));
  EXPECT_TRUE(NoteTopologyArbitrationEvent(arbitration, TopologyChangeScope::DEVICE_COUNT));
  EXPECT_EQ(arbitration.transactionId, 37U);
  EXPECT_TRUE(arbitration.probeInFlight);
  EXPECT_FALSE(arbitration.reprobeRequested);
}

TEST(TestActiveAESinkPassthrough, DeviceCountEventQueuesOneReprobeDuringTopologyProbe)
{
  TopologyArbitration arbitration{41, TopologyChangeScope::DEVICE_COUNT, true, false};

  EXPECT_TRUE(ShouldStartTopologyArbitrationForDeviceCount(true, true));
  EXPECT_FALSE(NoteTopologyArbitrationEvent(arbitration, TopologyChangeScope::DEVICE_COUNT));
  EXPECT_EQ(arbitration.transactionId, 41U);
  EXPECT_TRUE(arbitration.probeInFlight);
  EXPECT_TRUE(arbitration.reprobeRequested);

  EXPECT_TRUE(ConsumeTopologyTransition(arbitration));
  EXPECT_EQ(arbitration.transactionId, 41U);
  EXPECT_TRUE(arbitration.probeInFlight);
  EXPECT_FALSE(arbitration.reprobeRequested);
}

TEST(TestActiveAESinkPassthrough, DeviceCountEventPreservesExistingDeviceValidation)
{
  EXPECT_FALSE(ShouldStartTopologyArbitrationForDeviceCount(false, true));
}

TEST(TestActiveAESinkPassthrough, DeviceCountEventStartsArbitrationForMissingDevice)
{
  EXPECT_TRUE(ShouldStartTopologyArbitrationForDeviceCount(false, false));
}

TEST(TestActiveAESinkPassthrough, TopologyArbitrationIdsRemainStrictlyNewAfterCancellation)
{
  std::uint64_t nextId = 1;
  const auto firstId = AllocateTopologyArbitrationId(nextId);
  static_cast<void>(firstId); // The first arbitration is cancelled before a result.
  const auto secondId = AllocateTopologyArbitrationId(nextId);

  EXPECT_GT(secondId, firstId);
  EXPECT_EQ(firstId, 1U);
  EXPECT_EQ(secondId, 2U);
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionRetiresPendingCarrierUntilSuccessorAppears)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::PENDING, 7);
  sink.DispatchTopologyChange(41);

  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();

  auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.transactionId, 41U);
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::TRANSITIONING);
  EXPECT_EQ(sink.RecoveryCalls(), 0U);

  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.DispatchTopologyChange(41);
  result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.transactionId, 41U);
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionWithoutCarrierDoesNotFabricateOne)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange(42);
  auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::TRANSITIONING);
  EXPECT_EQ(sink.RecoveryCalls(), 0U);

  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.DispatchTopologyChange(42);
  result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(fake->m_submissions, 0U);
}

TEST(TestActiveAESinkPassthrough, TopologyWaitingDoesNotProduceSyntheticTimeoutTransport)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange(45);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::TRANSITIONING);

  sink.DispatchTimeout();

  EXPECT_EQ(fake->m_tryCalls, 0U);
  EXPECT_FALSE(sink.HasPendingTransportForTest());
}

TEST(TestActiveAESinkPassthrough, TopologyWaitingRemainsControlResponsive)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange(48);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::TRANSITIONING);

  sink.DispatchFlush();

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_controlPort.ReceiveInMessage(&reply));
  EXPECT_EQ(reply->signal, CSinkControlProtocol::ACC);
  reply->Release();
  EXPECT_FALSE(sink.HasPendingTransportForTest());
}

TEST(TestActiveAESinkPassthrough, TopologyWaitingDefersRealSampleWithoutSyntheticOwner)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange(46);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::TRANSITIONING);

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.DispatchSample(message);

  EXPECT_TRUE(sink.HasTopologyDeferredMessageForTest());
  EXPECT_FALSE(sink.HasPendingTransportForTest());
  sink.DispatchTimeout();
  EXPECT_EQ(fake->m_tryCalls, 0U);

  sink.CancelPendingTransport();
  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();
}

TEST(TestActiveAESinkPassthrough,
     TopologyTransitionFlushRevokesDeferredSampleAndStillAllowsRecovery)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  sink.AddPreparedSpanForTest();
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  constexpr std::uint64_t transactionId = 60;
  sink.DispatchTopologyChange(transactionId);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::TRANSITIONING);
  EXPECT_TRUE(sink.IsTopologyWaitingForTest());
  EXPECT_TRUE(sink.TopologyOldDomainRetiredForTest());
  EXPECT_TRUE(sink.PreparedLedgerEmptyForTest());

  auto authority = std::make_shared<AudioSubmissionAuthority>();
  ASSERT_EQ(authority->generation.load(std::memory_order_acquire), 1U);

  CSampleBuffer oldSample;
  oldSample.pkt = OwnershipTestPcmPacket();
  oldSample.pkt->nb_samples = 1;
  oldSample.audioSubmissionAuthority = authority;
  oldSample.audioSubmissionStreamId = 7;
  oldSample.audioSubmissionGeneration = 1;
  oldSample.audioSubmissionSequence = authority->AllocateSequence();
  oldSample.audioSubmissionClass = 1;
  auto* oldMessage = sink.MakeSampleMessage(&oldSample);
  sink.DispatchSample(oldMessage);

  EXPECT_TRUE(sink.HasTopologyDeferredMessageForTest());
  EXPECT_TRUE(sink.IsRetained(oldMessage));
  EXPECT_FALSE(sink.HasPendingTransportForTest());
  EXPECT_EQ(fake->m_submissions, 0U);

  // This is the engine ordering used by SFlushStream: revoke media first,
  // then let the sink perform receiver-owned FLUSH/discard work.
  EXPECT_EQ(authority->generation.fetch_add(1, std::memory_order_acq_rel), 1U);
  ASSERT_EQ(authority->generation.load(std::memory_order_acquire), 2U);
  sink.DispatchFlush();

  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*reinterpret_cast<CSampleBuffer**>(returned->data), &oldSample);
  returned->Release();
  EXPECT_FALSE(sink.m_dataPort.ReceiveInMessage(&returned));

  Message* flushReply{nullptr};
  ASSERT_TRUE(sink.m_controlPort.ReceiveInMessage(&flushReply));
  EXPECT_EQ(flushReply->signal, CSinkControlProtocol::ACC);
  flushReply->Release();

  EXPECT_FALSE(sink.HasTopologyDeferredMessageForTest());
  EXPECT_FALSE(sink.HasPendingTransportForTest());
  EXPECT_FALSE(sink.IsTopologyWaitingForTest());
  EXPECT_FALSE(sink.TopologyOldDomainRetiredForTest());
  EXPECT_TRUE(sink.PreparedLedgerEmptyForTest());
  CEngineStats::AudioPresentationFrontier oldFrontier;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(oldFrontier));
  EXPECT_FALSE(sink.IsRetained(oldMessage));
  EXPECT_EQ(fake->m_submissions, 0U);

  // Engine-owned transaction 60 may still reprobe after the sink-side media
  // carrier was cancelled. Recovery therefore succeeds without a carrier.
  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.DispatchTopologyChange(transactionId);
  const auto recovery = sink.ReceiveTopologyResult();
  EXPECT_EQ(recovery.transactionId, transactionId);
  EXPECT_EQ(recovery.disposition, SinkTopologyDisposition::RECOVERED);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(fake->m_submissions, 0U);

  fake->m_tryCalls = 1;
  CSampleBuffer currentSample;
  currentSample.pkt = OwnershipTestPcmPacket();
  currentSample.pkt->nb_samples = 1;
  currentSample.audioSubmissionAuthority = authority;
  currentSample.audioSubmissionStreamId = 7;
  currentSample.audioSubmissionGeneration = 2;
  currentSample.audioSubmissionSequence = authority->AllocateSequence();
  currentSample.audioSubmissionClass = 1;
  auto* currentMessage = sink.MakeSampleMessage(&currentSample);
  sink.DispatchSample(currentMessage);

  EXPECT_EQ(fake->m_submissions, 1U);
  EXPECT_FALSE(sink.HasPendingTransportForTest());
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*reinterpret_cast<CSampleBuffer**>(returned->data), &currentSample);
  returned->Release();
  EXPECT_FALSE(sink.m_dataPort.ReceiveInMessage(&returned));
}

TEST(TestActiveAESinkPassthrough,
     FlushDuringActiveTopologyArbitrationPreservesRouteRecovery)
{
  CTestActiveAE activeAE;
  auto format = PcmPoolFormat(1);
  CTestSyncStream stream(format, &activeAE);
  stream.PrepareForFlush(activeAE.OutputEventForTest());
  const auto authority = stream.SubmissionAuthorityForTest();
  ASSERT_EQ(authority->generation.load(std::memory_order_acquire), 1U);

  constexpr std::uint64_t transactionId = 71;
  activeAE.SeedTopologyArbitrationForTest(
      {transactionId, TopologyChangeScope::DEVICE_COUNT, false, false});

  activeAE.FlushStreamForTest(&stream);

  EXPECT_EQ(authority->generation.load(std::memory_order_acquire), 2U);
  ASSERT_TRUE(activeAE.HasTopologyArbitrationForTest());
  EXPECT_EQ(activeAE.TopologyTransactionIdForTest(), transactionId);

  SinkTopologyResult stale;
  stale.transactionId = transactionId - 1;
  stale.disposition = SinkTopologyDisposition::RECOVERED;
  stale.deviceName = "stale-successor";
  activeAE.HandleTopologyResultForTest(stale);
  ASSERT_TRUE(activeAE.HasTopologyArbitrationForTest());
  EXPECT_EQ(activeAE.TopologyTransactionIdForTest(), transactionId);

  activeAE.StartTopologyArbitrationForTest(TopologyChangeScope::DEVICE_COUNT);
  EXPECT_TRUE(activeAE.TopologyProbeInFlightForTest());
  Message* probe{nullptr};
  ASSERT_TRUE(activeAE.ReceiveSinkControlForTest(&probe));
  ASSERT_EQ(probe->signal, CSinkControlProtocol::TOPOLOGYCHANGE);
  auto* probePayload =
      static_cast<CPayloadWrap<SinkTopologyRequest>*>(probe->payloadObj.get());
  ASSERT_NE(probePayload, nullptr);
  ASSERT_NE(probePayload->GetPlayload(), nullptr);
  EXPECT_EQ(probePayload->GetPlayload()->transactionId, transactionId);
  probe->Release();

  SinkTopologyResult transitioning;
  transitioning.transactionId = transactionId;
  transitioning.disposition = SinkTopologyDisposition::TRANSITIONING;
  activeAE.HandleTopologyResultForTest(transitioning);
  ASSERT_TRUE(activeAE.HasTopologyArbitrationForTest());
  EXPECT_FALSE(activeAE.TopologyProbeInFlightForTest());

  activeAE.StartTopologyArbitrationForTest(TopologyChangeScope::DEVICE_COUNT);
  ASSERT_TRUE(activeAE.ReceiveSinkControlForTest(&probe));
  probePayload = static_cast<CPayloadWrap<SinkTopologyRequest>*>(probe->payloadObj.get());
  ASSERT_NE(probePayload, nullptr);
  ASSERT_NE(probePayload->GetPlayload(), nullptr);
  EXPECT_EQ(probePayload->GetPlayload()->transactionId, transactionId);
  probe->Release();

  // A matching recovered result is still owned by this same transaction;
  // the existing exact-result tests cover its terminal completion. The
  // important cross-authority property here is that FLUSH and reprobes never
  // allocate or replace transaction 71.
  SinkTopologyResult recovered;
  recovered.transactionId = transactionId;
  recovered.disposition = SinkTopologyDisposition::RECOVERED;
  recovered.deviceName = "successor";
  TopologyArbitration arbitration{transactionId, TopologyChangeScope::DEVICE_COUNT,
                                  true, false};
  EXPECT_TRUE(IsTopologyResultForArbitration(arbitration, recovered));
  EXPECT_TRUE(activeAE.HasTopologyArbitrationForTest());
  EXPECT_EQ(authority->generation.load(std::memory_order_acquire), 2U);
}

TEST(TestActiveAESinkPassthrough,
     TopologyTransitionTrueHdToPcmUsesCurrentContract)
{
  CTestActiveAE activeAE;
  auto authority = std::make_shared<AudioSubmissionAuthority>();

  auto oldRaw = RawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  oldRaw.m_sampleRate = 192000;
  CSampleBuffer oldSample;
  oldSample.audioSubmissionAuthority = authority;
  oldSample.audioSubmissionGeneration = 1;
  oldSample.audioSubmissionSequence = authority->AllocateSequence();
  oldSample.audioSubmissionClass = 1;

  constexpr std::uint64_t transactionId = 72;
  activeAE.SeedTopologyArbitrationForTest(
      {transactionId, TopologyChangeScope::DEVICE_COUNT, false, false});

  EXPECT_EQ(authority->generation.fetch_add(1, std::memory_order_acq_rel), 1U);
  ASSERT_TRUE(activeAE.HasTopologyArbitrationForTest());
  EXPECT_EQ(activeAE.TopologyTransactionIdForTest(), transactionId);
  EXPECT_NE(oldSample.audioSubmissionGeneration,
            authority->generation.load(std::memory_order_acquire));

  activeAE.StartTopologyArbitrationForTest(TopologyChangeScope::DEVICE_COUNT);
  Message* probe{nullptr};
  ASSERT_TRUE(activeAE.ReceiveSinkControlForTest(&probe));
  probe->Release();

  SinkTopologyResult transitioning;
  transitioning.transactionId = transactionId;
  transitioning.disposition = SinkTopologyDisposition::TRANSITIONING;
  activeAE.HandleTopologyResultForTest(transitioning);
  ASSERT_TRUE(activeAE.HasTopologyArbitrationForTest());
  EXPECT_FALSE(activeAE.TopologyProbeInFlightForTest());

  auto currentPcm = PcmPoolFormat(1);
  NormalizeStreamOutputContract(currentPcm);
  activeAE.SetCurrentTransportContractForTest(currentPcm, "TEST:old");

  activeAE.StartTopologyArbitrationForTest(TopologyChangeScope::DEVICE_COUNT);
  ASSERT_TRUE(activeAE.ReceiveSinkControlForTest(&probe));
  probe->Release();

  // The unresolved transaction carries no media contract. The current
  // reconfiguration is the sole source of successor admission requirements.
  const auto contract = MakeSinkOutputContract(currentPcm, "TEST:successor");
  EXPECT_EQ(contract.dataFormat, AE_FMT_FLOAT);
  EXPECT_EQ(contract.streamType, CAEStreamInfo::STREAM_TYPE_NULL);
  EXPECT_EQ(contract.device, "successor");
  EXPECT_NE(contract, MakeSinkOutputContract(oldRaw, "successor"));
  EXPECT_TRUE(activeAE.HasTopologyArbitrationForTest());
  EXPECT_EQ(activeAE.TopologyTransactionIdForTest(), transactionId);
}

TEST(TestActiveAESinkPassthrough,
     ShutdownDuringTopologyTransitionTerminatesBothAuthorities)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  constexpr std::uint64_t transactionId = 73;
  sink.DispatchTopologyChange(transactionId);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::TRANSITIONING);

  CSampleBuffer sample;
  sample.pkt = OwnershipTestPcmPacket();
  auto* deferred = sink.MakeSampleMessage(&sample);
  sink.DispatchSample(deferred);
  ASSERT_TRUE(sink.HasTopologyDeferredMessageForTest());

  sink.DispatchUnconfigure();

  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*reinterpret_cast<CSampleBuffer**>(returned->data), &sample);
  returned->Release();
  EXPECT_FALSE(sink.m_dataPort.ReceiveInMessage(&returned));

  Message* reply{nullptr};
  ASSERT_TRUE(sink.m_controlPort.ReceiveInMessage(&reply));
  EXPECT_EQ(reply->signal, CSinkControlProtocol::ACC);
  reply->Release();

  EXPECT_FALSE(sink.HasSink());
  EXPECT_FALSE(sink.HasPendingTransportForTest());
  EXPECT_FALSE(sink.HasTopologyDeferredMessageForTest());
  EXPECT_FALSE(sink.IsTopologyWaitingForTest());

  // A late topology result cannot reopen an unconfigured sink domain.
  sink.DispatchTopologyChange(transactionId);
  const auto lateSinkResult = sink.ReceiveTopologyResult();
  EXPECT_EQ(lateSinkResult.transactionId, transactionId);
  EXPECT_EQ(lateSinkResult.disposition, SinkTopologyDisposition::FALLBACK);
  EXPECT_FALSE(sink.HasSink());

  CTestActiveAE activeAE;
  activeAE.SeedTopologyArbitrationForTest(
      {transactionId, TopologyChangeScope::DEVICE_COUNT, false, false});
  auto responder = std::async(std::launch::async,
                              [&activeAE]
                              {
                                Message* request{nullptr};
                                while (!activeAE.ReceiveSinkControlForTest(&request))
                                  std::this_thread::yield();
                                const int signal = request->signal;
                                request->Reply(CSinkControlProtocol::ACC);
                                request->Release();
                                return signal;
                              });

  activeAE.UnconfigureSinkForTest();
  EXPECT_EQ(responder.get(), CSinkControlProtocol::UNCONFIGURE);
  EXPECT_FALSE(activeAE.HasTopologyArbitrationForTest());

  SinkTopologyResult lateEngineResult;
  lateEngineResult.transactionId = transactionId;
  lateEngineResult.disposition = SinkTopologyDisposition::RECOVERED;
  lateEngineResult.deviceName = "late-successor";
  activeAE.HandleTopologyResultForTest(lateEngineResult);
  EXPECT_FALSE(activeAE.HasTopologyArbitrationForTest());
}

TEST(TestActiveAESinkPassthrough, RealSampleCannotOwnNonterminalSyntheticTransport)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  fake->SetFirstTransportStatus(AESinkTransportStatus::WOULD_BLOCK);

  CSampleBuffer synthetic;
  synthetic.pkt = OwnershipTestPcmPacket();
  synthetic.pkt->nb_samples = 1;
  sink.InstallTerminalTransport(&synthetic, nullptr,
                                PendingAudioTransportState::PENDING, 0, 0);

  CSampleBuffer real;
  real.pkt = OwnershipTestPcmPacket();
  real.pkt->nb_samples = 1;
  real.audioSubmissionClass = 1;
  real.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  auto* message = sink.MakeSampleMessage(&real);
  sink.DispatchSample(message);

  ASSERT_TRUE(sink.HasPendingTransportForTest());
  EXPECT_EQ(sink.PendingSamplesForTest(), &synthetic);
  EXPECT_EQ(sink.PendingMessageForTest(), nullptr);
  EXPECT_EQ(sink.PendingDeferredMessageForTest(), message);
  EXPECT_EQ(sink.RecoveryCalls(), 0U);

  sink.CancelPendingTransport();
  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();
}

TEST(TestActiveAESinkPassthrough, RealSampleCannotOwnTerminalSyntheticTransport)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);

  CSampleBuffer synthetic;
  synthetic.pkt = OwnershipTestPcmPacket();
  synthetic.pkt->nb_samples = 1;
  sink.InstallTerminalTransport(&synthetic, nullptr,
                                PendingAudioTransportState::PENDING, 0, 0);

  CSampleBuffer real;
  real.pkt = OwnershipTestPcmPacket();
  real.pkt->nb_samples = 1;
  real.audioSubmissionClass = 1;
  real.audioSubmissionGeneration = 1;
  real.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  auto* message = sink.MakeSampleMessage(&real);
  sink.DispatchSample(message);

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(fake->m_submissions, 0U);
  EXPECT_TRUE(sink.HasSelfTriggerForTest());

  sink.ContinueSelfTriggeredSample(message);

  EXPECT_EQ(fake->m_submissions, 1U);
  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*((CSampleBuffer**)returned->data), &real);
  returned->Release();
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryDeferredMediaBecomesFirstPostRecoveryMediaOwner)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  fake->SetFirstTransportStatus(AESinkTransportStatus::WOULD_BLOCK);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange(47);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::TRANSITIONING);

  CSampleBuffer real;
  real.pkt = OwnershipTestPcmPacket();
  real.pkt->nb_samples = 1;
  real.audioSubmissionStreamId = 0;
  real.audioSubmissionGeneration = 1;
  real.audioSubmissionSequence = 89;
  real.audioSubmissionClass = 1;
  real.audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  auto* message = sink.MakeSampleMessage(&real);
  sink.DispatchSample(message);
  EXPECT_TRUE(sink.HasTopologyDeferredMessageForTest());
  EXPECT_FALSE(sink.HasPendingTransportForTest());

  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.DispatchTopologyChange(47);

  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_EQ(fake->m_submissions, 0U);
  EXPECT_TRUE(sink.HasPendingTransportForTest());
  EXPECT_EQ(sink.PendingSamplesForTest(), &real);
  EXPECT_EQ(sink.PendingGenerationForTest(), 1U);
  EXPECT_EQ(sink.PendingSequenceForTest(), 89U);
  EXPECT_EQ(sink.PendingClassForTest(), 1U);
  EXPECT_EQ(sink.PendingMessageForTest(), message);

  sink.CancelPendingTransport();
  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*((CSampleBuffer**)returned->data), &real);
  returned->Release();
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryDeferredRawWaterReturnsToZero)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureRawTrueHdAccounting(stats);
  sink.SetSinkFramesForTest(1);
  fake->SetFirstTransportStatus(AESinkTransportStatus::WOULD_BLOCK);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  CActiveAEBufferPool pool(format);
  ASSERT_TRUE(pool.Create(4));

  auto* old = pool.GetFreeBuffer();
  ASSERT_NE(old, nullptr);
  old->pkt->nb_samples = 1;
  old->audioSubmissionGeneration = 1;
  old->audioSubmissionSequence = 88;
  old->audioSubmissionClass = 1;
  AddSinkSamples(stats, 1);
  ASSERT_GT(stats.GetWaterLevel(), 0.0f);
  sink.InstallTerminalTransport(old, nullptr, PendingAudioTransportState::PENDING);

  sink.DispatchTopologyChange(49);
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  old->Return();
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::TRANSITIONING);

  auto* real = pool.GetFreeBuffer();
  ASSERT_NE(real, nullptr);
  real->pkt->nb_samples = 1;
  real->audioSubmissionStreamId = 0;
  real->audioSubmissionGeneration = 1;
  real->audioSubmissionSequence = 89;
  real->audioSubmissionClass = 1;
  real->audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  AddSinkSamples(stats, 1);
  auto* message = sink.MakeSampleMessage(real);
  sink.DispatchSample(message);

  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.DispatchTopologyChange(49);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition,
            SinkTopologyDisposition::RECOVERED);
  ASSERT_TRUE(sink.HasPendingTransportForTest());
  EXPECT_EQ(sink.PendingSequenceForTest(), 89U);
  EXPECT_EQ(sink.PendingClassForTest(), 1U);
  EXPECT_NEAR(stats.GetWaterLevel(), 0.020f, 0.0001f);

  sink.DispatchTimeout();
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*((CSampleBuffer**)returned->data), real);
  returned->Release();
  real->Return();

  auto* next = pool.GetFreeBuffer();
  ASSERT_NE(next, nullptr);
  next->pkt->nb_samples = 1;
  next->audioSubmissionStreamId = 0;
  next->audioSubmissionGeneration = 1;
  next->audioSubmissionSequence = 90;
  next->audioSubmissionClass = 1;
  next->audioSubmissionAuthority = std::make_shared<AudioSubmissionAuthority>();
  AddSinkSamples(stats, 1);
  sink.DispatchSample(sink.MakeSampleMessage(next));
  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), 0.0f);
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  EXPECT_EQ(*((CSampleBuffer**)returned->data), next);
  returned->Release();
  next->Return();
}

TEST(TestActiveAESinkPassthrough, TopologyTransitionHoldsDeferredSampleUntilRecovery)
{
  CEvent event;
  CEngineStats stats;
  CTestActiveAESink sink(&event);
  auto* fake = sink.ConfigureSinkGoneRecovery(true);
  sink.ConfigureSynchronousPcmRecovery(stats);
  fake->m_tryCalls = 1;
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange(43);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition, SinkTopologyDisposition::TRANSITIONING);

  CSampleBuffer sample;
  sample.pkt = OwnershipTestPcmPacket();
  sample.pkt->nb_samples = 1;
  auto* deferred = sink.MakeSampleMessage(&sample);
  sink.DispatchSample(deferred);
  EXPECT_TRUE(sink.IsRetained(deferred));

  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.DispatchTopologyChange(43);

  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();

  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
  EXPECT_EQ(fake->m_submissions, 1U);
  EXPECT_FALSE(sink.IsRetained(deferred));

}

TEST(TestActiveAESinkPassthrough, TopologyTransitionReturnsDeferredSampleOnFailure)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(false);
  sink.SetTopologyStatus(AESinkTopologyStatus::TRANSITIONING);
  sink.SetConfiguredPlayState();

  sink.DispatchTopologyChange(44);
  EXPECT_EQ(sink.ReceiveTopologyResult().disposition, SinkTopologyDisposition::TRANSITIONING);

  auto* deferred = sink.MakeSampleMessage(nullptr);
  sink.DispatchSample(deferred);
  EXPECT_TRUE(sink.IsRetained(deferred));

  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.DispatchTopologyChange(44);

  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();

  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::FALLBACK);
  EXPECT_FALSE(sink.IsRetained(deferred));
  EXPECT_EQ(sink.RecoveryCalls(), 1U);

}

TEST(TestActiveAESinkPassthrough, TopologyEventDuringProbeLatchesOneSameIdReprobe)
{
  TopologyArbitration arbitration{51, TopologyChangeScope::DEVICE_COUNT, true, false};

  EXPECT_FALSE(NoteTopologyArbitrationEvent(arbitration, TopologyChangeScope::DEVICE_COUNT));
  EXPECT_FALSE(NoteTopologyArbitrationEvent(arbitration,
                                             TopologyChangeScope::FULL_DEVICE_CHANGE));
  EXPECT_EQ(arbitration.transactionId, 51U);
  EXPECT_EQ(arbitration.scope, TopologyChangeScope::FULL_DEVICE_CHANGE);
  EXPECT_TRUE(arbitration.reprobeRequested);

  EXPECT_TRUE(ConsumeTopologyTransition(arbitration));
  EXPECT_EQ(arbitration.transactionId, 51U);
  EXPECT_TRUE(arbitration.probeInFlight);
  EXPECT_FALSE(arbitration.reprobeRequested);
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryDispositionPreservesTransportTerminalFact)
{
  auto pending = PendingTransport(8, 13);
  pending.acceptedPhysicalFrames = 7;
  pending.Terminate(PendingAudioTransportState::ACCEPTED);
  pending.RequestTopologyRecovery();

  EXPECT_TRUE(pending.IsTerminal());
  EXPECT_FALSE(pending.IsRetryable());
  EXPECT_EQ(pending.state, PendingAudioTransportState::ACCEPTED);
  EXPECT_EQ(pending.acceptedPhysicalFrames, 7U);
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryDispositionRetiresPendingTransportWithoutRewritingIt)
{
  auto pending = PendingTransport(8, 14);
  pending.RequestTopologyRecovery();

  EXPECT_TRUE(pending.IsTerminal());
  EXPECT_FALSE(pending.IsRetryable());
  EXPECT_EQ(pending.state, PendingAudioTransportState::PENDING);
  EXPECT_EQ(pending.acceptedPhysicalFrames, 0U);
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryDispositionOverridesPriorErrorOnlyForCompletion)
{
  auto pending = PendingTransport(8, 15);
  pending.Terminate(PendingAudioTransportState::ERROR);
  pending.RequestTopologyRecovery();

  EXPECT_TRUE(pending.IsTerminal());
  EXPECT_FALSE(pending.IsRetryable());
  EXPECT_EQ(pending.state, PendingAudioTransportState::ERROR);
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryRetiresAlreadyAcceptedCarrier)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.SetConfiguredPlayState();

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::ACCEPTED);
  sink.DispatchTopologyChange();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_TRUE(sink.HasSink());
  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();
  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
}

TEST(TestActiveAESinkPassthrough, TopologyRecoveryRetiresAlreadyErroredCarrier)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureSinkGoneRecovery(true);
  sink.SetTopologyStatus(AESinkTopologyStatus::REPLACED);
  sink.SetConfiguredPlayState();

  auto* message = sink.MakeSampleMessage(nullptr);
  sink.InstallTerminalTransport(nullptr, message, PendingAudioTransportState::ERROR);
  sink.DispatchTopologyChange();

  EXPECT_EQ(sink.RecoveryCalls(), 1U);
  EXPECT_TRUE(sink.HasSink());
  Message* returned{nullptr};
  ASSERT_TRUE(sink.m_dataPort.ReceiveInMessage(&returned));
  EXPECT_EQ(returned->signal, CSinkDataProtocol::RETURNSAMPLE);
  returned->Release();
  const auto result = sink.ReceiveTopologyResult();
  EXPECT_EQ(result.disposition, SinkTopologyDisposition::RECOVERED);
}

TEST(TestActiveAESinkPassthrough, PendingTransportPartialRetainsExactSuffix)
{
  auto transport = PendingTransport(7, 11);
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(5));
  EXPECT_EQ(transport.acceptedPhysicalFrames, 5U);
  EXPECT_EQ(transport.RemainingPhysicalFrames(), 7U);
  EXPECT_EQ(transport.generation, 7U);
  EXPECT_EQ(transport.sequence, 11U);
  EXPECT_EQ(transport.state, PendingAudioTransportState::PENDING);
}

TEST(TestActiveAESinkPassthrough, PendingTransportPartialPartialAcceptedHasNoDuplicatePrefix)
{
  auto transport = PendingTransport(9, 15);
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(3));
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(4));
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(5));
  EXPECT_EQ(transport.acceptedPhysicalFrames, 12U);
  EXPECT_EQ(transport.RemainingPhysicalFrames(), 0U);
  EXPECT_EQ(transport.state, PendingAudioTransportState::ACCEPTED);
  EXPECT_EQ(transport.sequence, 15U);
}

TEST(TestActiveAESinkPassthrough, PendingTransportWouldBlockThenAcceptedKeepsIdentity)
{
  auto transport = PendingTransport(3, 5);
  const AudioTransportAttempt blocked{AudioTransportAttemptStatus::WOULD_BLOCK, 0};
  EXPECT_EQ(blocked.acceptedFrames, 0U);
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(12));
  EXPECT_EQ(transport.generation, 3U);
  EXPECT_EQ(transport.sequence, 5U);
  EXPECT_EQ(transport.state, PendingAudioTransportState::ACCEPTED);
}

TEST(TestActiveAESinkPassthrough, PendingTransportWouldBlockGenerationRevokeCancelsSuffix)
{
  auto transport = PendingTransport(4, 8);
  transport.Terminate(PendingAudioTransportState::REVOKED);
  EXPECT_EQ(transport.state, PendingAudioTransportState::REVOKED);
  EXPECT_FALSE(transport.AdvanceAcceptedPrefix(1));
  EXPECT_EQ(transport.acceptedPhysicalFrames, 0U);
}

TEST(TestActiveAESinkPassthrough, PendingTransportPartialGenerationRevokePreservesHistoricalPrefix)
{
  auto transport = PendingTransport(4, 8);
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(5));
  transport.Terminate(PendingAudioTransportState::REVOKED);
  EXPECT_EQ(transport.acceptedPhysicalFrames, 5U);
  EXPECT_EQ(transport.RemainingPhysicalFrames(), 7U);
  EXPECT_FALSE(transport.AdvanceAcceptedPrefix(1));
}

TEST(TestActiveAESinkPassthrough, PendingTransportInFlightCompletionAfterRevokeCannotBecomeAccepted)
{
  auto transport = PendingTransport(4, 8);
  transport.Terminate(PendingAudioTransportState::REVOKED);
  EXPECT_FALSE(transport.AdvanceAcceptedPrefix(12));
  EXPECT_EQ(transport.state, PendingAudioTransportState::REVOKED);
}

TEST(TestActiveAESinkPassthrough, PendingTransportWouldBlockDoesNotBlockControlTransition)
{
  auto transport = PendingTransport(4, 8);
  const AudioTransportAttempt blocked{AudioTransportAttemptStatus::WOULD_BLOCK, 0};
  ASSERT_EQ(blocked.status, AudioTransportAttemptStatus::WOULD_BLOCK);
  transport.Terminate(PendingAudioTransportState::REVOKED); // FLUSH/reset control transition
  EXPECT_TRUE(transport.IsTerminal());
  EXPECT_EQ(transport.state, PendingAudioTransportState::REVOKED);
}

TEST(TestActiveAESinkPassthrough, PendingTransportCapacityWakeRetriesSameSubmissionWithoutNewSample)
{
  auto transport = PendingTransport(12, 34);
  CEvent capacity;
  const auto stream = transport.streamId;
  const auto generation = transport.generation;
  const auto sequence = transport.sequence;

  // First bounded attempt cannot dequeue a PipeWire buffer. No new SAMPLE is
  // introduced before Process() later consumes the capacity wake.
  const AudioTransportAttempt firstAttempt{AudioTransportAttemptStatus::WOULD_BLOCK, 0};
  EXPECT_EQ(firstAttempt.status, AudioTransportAttemptStatus::WOULD_BLOCK);
  EXPECT_TRUE(transport.IsRetryable());
  // PipeWire Process publishes capacity and returns before this actor-owned
  // bounded retry acquires the PipeWire loop and queues this exact transport.
  KODI::PIPEWIRE::PublishTransportCapacity(&capacity);
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));

  // This is the exact retained record, not a recreated submission.
  ASSERT_TRUE(transport.IsRetryable());
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(12));
  EXPECT_EQ(transport.streamId, stream);
  EXPECT_EQ(transport.generation, generation);
  EXPECT_EQ(transport.sequence, sequence);
  EXPECT_EQ(transport.state, PendingAudioTransportState::ACCEPTED);
}

TEST(TestActiveAESinkPassthrough, PendingTransportCapacityWakeBeforeWaitIsNotLost)
{
  auto transport = PendingTransport(12, 35);
  CEvent capacity;

  // CEvent retains a signal made in the attempt-to-wait gap. This guards the
  // precise edge which previously left a retained suffix with no retry path.
  capacity.Set();
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
  ASSERT_TRUE(transport.IsRetryable());
  EXPECT_TRUE(transport.AdvanceAcceptedPrefix(12));
}

TEST(TestActiveAESinkPassthrough, PendingTransportSpuriousCapacityWakesDoNotAdvanceOrSpin)
{
  auto transport = PendingTransport(12, 36);
  CEvent capacity;

  // A coalesced wake schedules one bounded attempt. A repeated WOULD_BLOCK
  // leaves the suffix intact and consumes the edge; another attempt requires
  // a fresh capacity wake. There is no periodic fallback timeout.
  capacity.Set();
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
  EXPECT_EQ(transport.acceptedPhysicalFrames, 0U);
  EXPECT_TRUE(transport.IsRetryable());
  EXPECT_FALSE(capacity.Wait(std::chrono::milliseconds{0}));
  EXPECT_EQ(transport.RemainingPhysicalFrames(), 12U);
}

TEST(TestActiveAESinkPassthrough, PendingTransportWouldBlockStaysDormantUntilFreshCapacity)
{
  auto transport = PendingTransport(12, 361);
  CEvent capacity;
  unsigned int boundedAttempts = 0;

  // The initial TryAddPackets() has already returned WOULD_BLOCK.  Waiting
  // without an event must make no second backend attempt.
  EXPECT_FALSE(capacity.Wait(std::chrono::milliseconds{0}));
  EXPECT_EQ(boundedAttempts, 0U);
  EXPECT_TRUE(transport.IsRetryable());

  // A Process publication allows exactly one actor-owned retry.  Model that
  // retry as another WOULD_BLOCK: it must retain the exact submission and
  // consume the capacity edge rather than polling it again.
  KODI::PIPEWIRE::PublishTransportCapacity(&capacity);
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
  ++boundedAttempts;
  EXPECT_TRUE(transport.IsRetryable());
  EXPECT_EQ(transport.acceptedPhysicalFrames, 0U);
  EXPECT_FALSE(capacity.Wait(std::chrono::milliseconds{0}));
  EXPECT_EQ(boundedAttempts, 1U);

  // Only the next capacity publication permits the next bounded attempt.
  KODI::PIPEWIRE::PublishTransportCapacity(&capacity);
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
  ++boundedAttempts;
  EXPECT_TRUE(transport.AdvanceAcceptedPrefix(12));
  EXPECT_EQ(boundedAttempts, 2U);
  EXPECT_EQ(transport.state, PendingAudioTransportState::ACCEPTED);
}

TEST(TestActiveAESinkPassthrough, PendingTransportWouldBlockPartialAcceptedUsesExactSuffix)
{
  auto transport = PendingTransport(12, 37);
  CEvent capacity;

  EXPECT_TRUE(transport.IsRetryable()); // first attempt: WOULD_BLOCK
  capacity.Set();
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
  ASSERT_TRUE(transport.AdvanceAcceptedPrefix(5)); // retry: PARTIAL
  EXPECT_EQ(transport.RemainingPhysicalFrames(), 7U);
  capacity.Set();
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
  EXPECT_TRUE(transport.AdvanceAcceptedPrefix(7)); // retry: ACCEPTED
  EXPECT_EQ(transport.state, PendingAudioTransportState::ACCEPTED);
}

TEST(TestActiveAESinkPassthrough, StartupSyncMuteWakeCompletesBeforeNextMediaSubmission)
{
  auto preRoll = PendingTransport(0, 0, 3840);
  preRoll.submissionClass = 0;
  auto syncMute = PendingTransport(1, 1, 3840);
  syncMute.submissionClass = 2;
  auto media = PendingTransport(1, 2, 61440);
  CEvent capacity;

  ASSERT_TRUE(preRoll.AdvanceAcceptedPrefix(3840));
  EXPECT_EQ(preRoll.state, PendingAudioTransportState::ACCEPTED);

  // The startup pause carrier becomes pending after WOULD_BLOCK. Its capacity
  // wake must return from Process and service this exact object without a
  // further data message or a PipeWire Accept acknowledgement.
  ASSERT_TRUE(syncMute.IsRetryable());
  KODI::PIPEWIRE::PublishTransportCapacity(&capacity);
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds{0}));
  ASSERT_TRUE(syncMute.AdvanceAcceptedPrefix(3840));
  EXPECT_EQ(syncMute.state, PendingAudioTransportState::ACCEPTED);

  // Terminal class-2 transport cannot monopolize the sink: the next exact
  // class-1 MEDIA operation is independently physically submit-able.
  EXPECT_EQ(media.submissionClass, 1U);
  EXPECT_TRUE(media.AdvanceAcceptedPrefix(61440));
  EXPECT_EQ(media.state, PendingAudioTransportState::ACCEPTED);
}

TEST(TestActiveAESinkPassthrough, PendingSyncMuteAndDeferredMediaFlushRevokeIndependently)
{
  auto syncMute = PendingTransport(1, 1, 3840);
  syncMute.submissionClass = 2;
  auto deferredMedia = PendingTransport(1, 2, 61440);

  // FLUSH is control-first: it revokes a retained pause carrier and the
  // separately held next MEDIA owner without accepting either suffix.
  syncMute.Terminate(PendingAudioTransportState::REVOKED);
  deferredMedia.Terminate(PendingAudioTransportState::REVOKED);
  EXPECT_FALSE(syncMute.AdvanceAcceptedPrefix(1));
  EXPECT_FALSE(deferredMedia.AdvanceAcceptedPrefix(1));
  EXPECT_EQ(syncMute.state, PendingAudioTransportState::REVOKED);
  EXPECT_EQ(deferredMedia.state, PendingAudioTransportState::REVOKED);
}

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

TEST(TestActiveAESinkPassthrough, TranscodeUsesCurrentAuthorizedEac3Preference)
{
  const auto type = ResolveTranscodePassthroughType(
      {AERawCapabilityState::CURRENT_SUPPORTED, 12},
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 12});

  ASSERT_TRUE(type);
  EXPECT_EQ(*type, CAEStreamInfo::STREAM_TYPE_EAC3);
}

TEST(TestActiveAESinkPassthrough, RejectedEac3TranscodeCanUseCurrentAuthorizedAc3)
{
  const auto eac3Contract =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_EAC3), "TEST:raw");
  const auto ac3Contract =
      MakeSinkOutputContract(RawFormat(CAEStreamInfo::STREAM_TYPE_AC3), "TEST:raw");
  std::vector<SinkOutputContract> rejectedContracts;
  ASSERT_TRUE(RememberRejectedPassthroughContract(rejectedContracts, eac3Contract));
  EXPECT_TRUE(IsRejectedPassthroughContract(rejectedContracts, eac3Contract));
  EXPECT_FALSE(IsRejectedPassthroughContract(rejectedContracts, ac3Contract));

  const auto type = ResolveTranscodePassthroughType(
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 12},
      {AERawCapabilityState::CURRENT_SUPPORTED, 12});

  ASSERT_TRUE(type);
  EXPECT_EQ(*type, CAEStreamInfo::STREAM_TYPE_AC3);
}

TEST(TestActiveAESinkPassthrough, RejectedTranscodeContractsFallBackToDecodedPcm)
{
  EXPECT_FALSE(ResolveTranscodePassthroughType(
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 12},
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 12}));
}

TEST(TestActiveAESinkPassthrough, TranscodeCannotCombineCapabilityGenerations)
{
  EXPECT_FALSE(ResolveTranscodePassthroughType(
      {AERawCapabilityState::CURRENT_UNSUPPORTED, 12},
      {AERawCapabilityState::CURRENT_SUPPORTED, 13}));
}

TEST(TestActiveAESinkPassthrough, NonCurrentTranscodeCapabilitiesFallBackToDecodedPcm)
{
  EXPECT_FALSE(ResolveTranscodePassthroughType(
      {AERawCapabilityState::NON_CURRENT, 12},
      {AERawCapabilityState::CURRENT_SUPPORTED, 12}));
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

TEST(TestActiveAESinkPassthrough, ReconfigureRequestsCoalesceDuringReconfiguration)
{
  bool pending{false};

  pending = true;
  pending = true;
  pending = true;

  EXPECT_TRUE(TakePendingReconfigure(pending));
  EXPECT_FALSE(pending);
  EXPECT_FALSE(TakePendingReconfigure(pending));
}

TEST(TestActiveAESinkPassthrough, ErrorRecoveryConsumesPendingReconfigureOnce)
{
  bool pending{true};

  EXPECT_TRUE(TakePendingReconfigure(pending));
  EXPECT_FALSE(pending);
  EXPECT_FALSE(TakePendingReconfigure(pending));
}

TEST(TestActiveAESinkPassthrough, ObsoletePublicationCannotAuthoriseNewerGeneration)
{
  EXPECT_FALSE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::CURRENT_SUPPORTED, 7}, 8));
  EXPECT_TRUE(IsAERawCapabilityAuthoritative(
      {AERawCapabilityState::CURRENT_SUPPORTED, 8}, 8));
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


// A6_C2B_FRONTIER_POLICY_TESTS

namespace
{

ActiveAE::AudioFrontierControlDecision LockAudioFrontierPolicy(
    ActiveAE::AudioFrontierControlPolicy& policy,
    std::uint64_t generation = 1,
    double baselineMs = 100.0)
{
  policy.Observe(generation, 1, baselineMs);
  policy.Observe(generation, 2, baselineMs);
  policy.Observe(generation, 3, baselineMs);

  return policy.Observe(
      generation,
      4,
      baselineMs);
}

} // unnamed namespace


TEST(TestAudioFrontierControlPolicy, DefaultIsNoFrontier)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  EXPECT_EQ(
      policy.GetState(),
      ActiveAE::AudioFrontierControlState::NO_FRONTIER);

  EXPECT_EQ(policy.GetGeneration(), 0U);
}


TEST(TestAudioFrontierControlPolicy, FirstFrontierAcquiresWithoutCorrection)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  const auto d =
      policy.Observe(7, 10, 172.5);

  EXPECT_EQ(
      d.state,
      ActiveAE::AudioFrontierControlState::ACQUIRING);

  EXPECT_EQ(
      d.transition,
      ActiveAE::AudioFrontierControlTransition::NEW_FRONTIER);

  EXPECT_FALSE(d.locked);
  EXPECT_EQ(d.acquireCount, 1U);
  EXPECT_DOUBLE_EQ(d.controlErrorMs, 0.0);
}


TEST(TestAudioFrontierControlPolicy, FourCoherentSamplesLock)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  policy.Observe(1, 1, 100.0);
  policy.Observe(1, 2, 101.0);
  policy.Observe(1, 3, 99.0);

  const auto d =
      policy.Observe(1, 4, 100.0);

  EXPECT_EQ(
      d.state,
      ActiveAE::AudioFrontierControlState::LOCKED);

  EXPECT_EQ(
      d.transition,
      ActiveAE::AudioFrontierControlTransition::LOCKED);

  EXPECT_TRUE(d.locked);
  EXPECT_EQ(d.acquireCount, 4U);
  EXPECT_NEAR(d.baselineMs, 100.0, 0.000001);
  EXPECT_NEAR(d.controlErrorMs, 0.0, 0.000001);
}


TEST(TestAudioFrontierControlPolicy, AcquisitionJumpRestartsWithoutCorrection)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  policy.Observe(1, 1, 100.0);
  policy.Observe(1, 2, 100.5);

  const auto d =
      policy.Observe(1, 3, 110.0);

  EXPECT_EQ(
      d.state,
      ActiveAE::AudioFrontierControlState::ACQUIRING);

  EXPECT_EQ(
      d.transition,
      ActiveAE::AudioFrontierControlTransition::ACQUIRE_RESTART);

  EXPECT_EQ(d.acquireCount, 1U);
  EXPECT_DOUBLE_EQ(d.controlErrorMs, 0.0);
}


TEST(TestAudioFrontierControlPolicy, LockedSmallDriftIsExactCorrection)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  ASSERT_TRUE(
      LockAudioFrontierPolicy(policy).locked);

  const auto d =
      policy.Observe(1, 5, 105.0);

  EXPECT_TRUE(d.locked);

  EXPECT_EQ(
      d.transition,
      ActiveAE::AudioFrontierControlTransition::NONE);

  EXPECT_NEAR(d.stepMs, 5.0, 0.000001);
  EXPECT_NEAR(d.controlErrorMs, 5.0, 0.000001);
}


TEST(TestAudioFrontierControlPolicy, LockedLargeStepReacquires)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  ASSERT_TRUE(
      LockAudioFrontierPolicy(policy).locked);

  const auto d =
      policy.Observe(1, 5, 109.0);

  EXPECT_EQ(
      d.state,
      ActiveAE::AudioFrontierControlState::ACQUIRING);

  EXPECT_EQ(
      d.transition,
      ActiveAE::AudioFrontierControlTransition::DISCONTINUITY);

  EXPECT_FALSE(d.locked);
  EXPECT_DOUBLE_EQ(d.controlErrorMs, 0.0);
}


TEST(TestAudioFrontierControlPolicy, LockedLargeAccumulatedDriftReacquires)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  ASSERT_TRUE(
      LockAudioFrontierPolicy(policy).locked);

  std::uint64_t seq = 5;

  for (int i = 1; i <= 11; ++i)
  {
    const auto d =
        policy.Observe(
            1,
            seq++,
            100.0 +
                7.0 *
                static_cast<double>(i));

    ASSERT_TRUE(d.locked);
  }

  const auto d =
      policy.Observe(
          1,
          seq,
          184.0);

  EXPECT_EQ(
      d.state,
      ActiveAE::AudioFrontierControlState::ACQUIRING);

  EXPECT_EQ(
      d.transition,
      ActiveAE::AudioFrontierControlTransition::DISCONTINUITY);

  EXPECT_DOUBLE_EQ(d.controlErrorMs, 0.0);
}


TEST(TestAudioFrontierControlPolicy, GenerationChangeReacquires)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  ASSERT_TRUE(
      LockAudioFrontierPolicy(
          policy,
          1,
          100.0).locked);

  const auto d =
      policy.Observe(
          2,
          1,
          189.0);

  EXPECT_EQ(
      d.previousState,
      ActiveAE::AudioFrontierControlState::LOCKED);

  EXPECT_EQ(
      d.state,
      ActiveAE::AudioFrontierControlState::ACQUIRING);

  EXPECT_EQ(
      d.transition,
      ActiveAE::AudioFrontierControlTransition::NEW_FRONTIER);

  EXPECT_EQ(policy.GetGeneration(), 2U);
  EXPECT_DOUBLE_EQ(d.controlErrorMs, 0.0);
}


TEST(TestAudioFrontierControlPolicy, ResetRevokesAllAuthority)
{
  ActiveAE::AudioFrontierControlPolicy policy;

  ASSERT_TRUE(
      LockAudioFrontierPolicy(policy).locked);

  policy.Reset();

  EXPECT_EQ(
      policy.GetState(),
      ActiveAE::AudioFrontierControlState::NO_FRONTIER);

  EXPECT_EQ(policy.GetGeneration(), 0U);
  EXPECT_EQ(policy.GetSequence(), 0U);
  EXPECT_EQ(policy.GetAcquireCount(), 0U);
  EXPECT_DOUBLE_EQ(policy.GetBaselineMs(), 0.0);
}


// A6.5_RT02B2B1_PREPARED_SPAN_LEDGER
//
// These tests qualify only immutable PREPARED identity/provenance retention.
//
// They deliberately do NOT manufacture:
//   - physical receipt;
//   - presentation authority;
//   - backend timing.

TEST(TestActiveAESinkPassthrough,
     PreparedSpanLedgerRetainsIdentityAndProvenanceBeyondCallerLifetime)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      7,
      std::memory_order_release);

  std::weak_ptr<ActiveAE::AudioSubmissionAuthority>
      weakAuthority = authority;

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;
  span.beginFrame = 100;
  span.endFrame = 140;

  span.streamId = 9;
  span.generation = 7;
  span.sequence = 11;
  span.submissionClass = 1;

  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 100;
  span.carrierRate = 192000;

  span.presentation.hasPts = true;
  span.presentation.startPtsMs = 12000.0;
  span.presentation.durationMs = 100.0;

  span.presentation.sourceOffset = 0;
  span.presentation.sourceFrames = 640;
  span.presentation.ownedFrames = 640;

  span.presentation.sourceComplete = true;
  span.presentation.iecPacked = true;
  span.presentation.presentationCandidate = true;

  ASSERT_TRUE(ledger.Append(span));

  // Drop the construction-side references.
  //
  // The ledger must remain completely independent of CSampleBuffer lifetime.
  span = {};
  authority.reset();

  EXPECT_FALSE(weakAuthority.expired());

  const auto* stored = ledger.Front();
  ASSERT_NE(stored, nullptr);

  EXPECT_EQ(stored->epoch, 1U);

  EXPECT_EQ(stored->beginFrame, 100U);
  EXPECT_EQ(stored->endFrame, 140U);

  EXPECT_EQ(stored->streamId, 9U);
  EXPECT_EQ(stored->generation, 7U);
  EXPECT_EQ(stored->sequence, 11U);

  EXPECT_EQ(
      stored->submissionClass,
      1U);

  ASSERT_TRUE(stored->authority);

  EXPECT_EQ(
      stored->authority->generation.load(
          std::memory_order_acquire),
      7U);

  EXPECT_EQ(
      stored->carrierOffsetFrames,
      0U);

  EXPECT_EQ(
      stored->totalCarrierFrames,
      100U);

  EXPECT_EQ(
      stored->carrierRate,
      192000U);

  EXPECT_TRUE(
      stored->presentation.hasPts);

  EXPECT_DOUBLE_EQ(
      stored->presentation.startPtsMs,
      12000.0);

  EXPECT_DOUBLE_EQ(
      stored->presentation.durationMs,
      100.0);

  EXPECT_TRUE(
      stored->presentation.sourceComplete);

  EXPECT_TRUE(
      stored->presentation.iecPacked);

  EXPECT_TRUE(
      stored->presentation.presentationCandidate);
}

TEST(TestActiveAESinkPassthrough,
     PreparedSpanLedgerTracksExactMultiRangeCarrierOffsets)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      4,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan first;

  first.epoch = 1;

  first.beginFrame = 100;
  first.endFrame = 140;

  first.streamId = 3;
  first.generation = 4;
  first.sequence = 8;
  first.submissionClass = 1;

  first.authority = authority;

  first.carrierOffsetFrames = 0;
  first.totalCarrierFrames = 100;
  first.carrierRate = 192000;

  ActiveAE::PreparedAudioSpan second = first;

  second.beginFrame = 140;
  second.endFrame = 200;

  second.carrierOffsetFrames = 40;

  ActiveAE::PreparedAudioSpan next = first;

  next.beginFrame = 200;
  next.endFrame = 220;

  next.sequence = 9;

  next.carrierOffsetFrames = 0;
  next.totalCarrierFrames = 20;

  ASSERT_TRUE(ledger.Append(first));
  ASSERT_TRUE(ledger.Append(second));
  ASSERT_TRUE(ledger.Append(next));

  EXPECT_EQ(
      ledger.Size(),
      3U);

  const auto* tail = ledger.Back();
  ASSERT_NE(tail, nullptr);

  EXPECT_EQ(
      tail->beginFrame,
      200U);

  EXPECT_EQ(
      tail->endFrame,
      220U);

  EXPECT_EQ(
      tail->carrierOffsetFrames,
      0U);

  EXPECT_EQ(
      tail->sequence,
      9U);
}

TEST(TestActiveAESinkPassthrough,
     PreparedSpanLedgerLongPhysicalProgressRemainsBounded)
{
  ActiveAE::PreparedAudioSpanLedger ledger;
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(1, std::memory_order_release);

  constexpr std::uint64_t spanCount = 50000;
  constexpr std::size_t outstandingWindow = 32;
  constexpr std::uint64_t spanFrames = 8;
  std::size_t maximumDepth = 0;

  const auto makeSpan = [&](std::uint64_t index)
  {
    ActiveAE::PreparedAudioSpan span;
    span.epoch = 1;
    span.beginFrame = index * spanFrames;
    span.endFrame = span.beginFrame + spanFrames;
    span.streamId = 4;
    span.generation = 1;
    span.sequence = index + 1;
    span.submissionClass = 1;
    span.authority = authority;
    span.carrierOffsetFrames = 0;
    span.totalCarrierFrames = spanFrames;
    span.carrierRate = 48000;
    return span;
  };

  for (std::uint64_t i = 0; i < outstandingWindow; ++i)
  {
    ASSERT_TRUE(ledger.Append(makeSpan(i)));
    maximumDepth = std::max(maximumDepth, ledger.Size());
  }

  ASSERT_EQ(ledger.Size(), outstandingWindow);

  const auto expectReceipt = [](const ActiveAE::PhysicalAudioReceipt& receipt,
                                std::uint64_t sequence,
                                std::uint64_t beginFrame,
                                std::uint64_t endFrame,
                                unsigned int carrierBeginFrame,
                                unsigned int carrierEndFrame)
  {
    EXPECT_EQ(receipt.sequence, sequence);
    EXPECT_EQ(receipt.beginFrame, beginFrame);
    EXPECT_EQ(receipt.endFrame, endFrame);
    EXPECT_EQ(receipt.carrierBeginFrame, carrierBeginFrame);
    EXPECT_EQ(receipt.carrierEndFrame, carrierEndFrame);
  };

  constexpr std::uint64_t retireBeforeAppend = spanCount - outstandingWindow;
  for (std::uint64_t retired = 0; retired < retireBeforeAppend; ++retired)
  {
    const auto* oldest = ledger.Front();
    ASSERT_NE(oldest, nullptr);
    ASSERT_EQ(oldest->sequence, retired + 1);

    const std::uint64_t beginFrame = oldest->beginFrame;
    const std::uint64_t endFrame = oldest->endFrame;
    const bool partialFirst = retired % 3 == 0;

    if (partialFirst)
    {
      const auto partial = ledger.ReconcilePhysicalCursor(
          1, beginFrame + spanFrames / 2);
      ASSERT_EQ(partial.size(), 1U);
      expectReceipt(*partial.begin(), retired + 1, beginFrame,
                    beginFrame + spanFrames / 2, 0, spanFrames / 2);
      EXPECT_EQ(ledger.Size(), outstandingWindow);
    }

    const auto complete = ledger.ReconcilePhysicalCursor(1, endFrame);
    ASSERT_EQ(complete.size(), 1U);
    expectReceipt(*complete.begin(), retired + 1,
                  beginFrame + (partialFirst ? spanFrames / 2 : 0), endFrame,
                  partialFirst ? spanFrames / 2 : 0, spanFrames);
    EXPECT_EQ(ledger.Size(), outstandingWindow - 1);

    ASSERT_TRUE(ledger.Append(makeSpan(outstandingWindow + retired)));
    EXPECT_EQ(ledger.Size(), outstandingWindow);
    maximumDepth = std::max(maximumDepth, ledger.Size());
  }

  ASSERT_EQ(ledger.Size(), outstandingWindow);

  for (std::uint64_t retired = retireBeforeAppend; retired < spanCount; ++retired)
  {
    const auto* oldest = ledger.Front();
    ASSERT_NE(oldest, nullptr);
    ASSERT_EQ(oldest->sequence, retired + 1);

    const std::uint64_t beginFrame = oldest->beginFrame;
    const std::uint64_t endFrame = oldest->endFrame;
    const auto complete = ledger.ReconcilePhysicalCursor(1, endFrame);
    ASSERT_EQ(complete.size(), 1U);
    expectReceipt(*complete.begin(), retired + 1, beginFrame, endFrame, 0, spanFrames);
  }

  EXPECT_EQ(maximumDepth, outstandingWindow);
  EXPECT_TRUE(ledger.Empty());
}

TEST(TestActiveAESinkPassthrough,
     PreparedSpanLedgerRejectsBrokenAbsoluteOrCarrierOrdering)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      5,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan first;

  first.epoch = 1;

  first.beginFrame = 0;
  first.endFrame = 20;

  first.streamId = 2;
  first.generation = 5;
  first.sequence = 6;
  first.submissionClass = 1;

  first.authority = authority;

  first.carrierOffsetFrames = 0;
  first.totalCarrierFrames = 40;
  first.carrierRate = 192000;

  ASSERT_TRUE(ledger.Append(first));

  auto overlap = first;

  overlap.beginFrame = 19;
  overlap.endFrame = 30;

  overlap.carrierOffsetFrames = 20;

  EXPECT_FALSE(
      ledger.Append(overlap));

  auto gap = first;

  gap.beginFrame = 21;
  gap.endFrame = 30;

  gap.carrierOffsetFrames = 20;

  EXPECT_FALSE(
      ledger.Append(gap));

  auto wrongOffset = first;

  wrongOffset.beginFrame = 20;
  wrongOffset.endFrame = 40;

  wrongOffset.carrierOffsetFrames = 5;

  EXPECT_FALSE(
      ledger.Append(wrongOffset));

  auto syntheticCandidate = first;

  syntheticCandidate.beginFrame = 20;
  syntheticCandidate.endFrame = 40;

  syntheticCandidate.streamId = 0;
  syntheticCandidate.generation = 0;
  syntheticCandidate.sequence = 0;

  syntheticCandidate.submissionClass = 0;

  syntheticCandidate.authority.reset();

  syntheticCandidate.carrierOffsetFrames = 0;

  syntheticCandidate.presentation.presentationCandidate =
      true;

  EXPECT_FALSE(
      ledger.Append(syntheticCandidate));

  EXPECT_EQ(
      ledger.Size(),
      1U);
}

TEST(TestActiveAESinkPassthrough,
     PreparedSpanLedgerDiscardEpochDropsObsoleteSpansWithoutReusingAbsoluteFrames)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      2,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan oldSpan;

  oldSpan.epoch = 1;

  oldSpan.beginFrame = 0;
  oldSpan.endFrame = 8;

  oldSpan.streamId = 1;
  oldSpan.generation = 1;
  oldSpan.sequence = 1;
  oldSpan.submissionClass = 1;

  oldSpan.authority = authority;

  oldSpan.carrierOffsetFrames = 0;
  oldSpan.totalCarrierFrames = 8;
  oldSpan.carrierRate = 192000;

  ActiveAE::PreparedAudioSpan newSpan;

  newSpan.epoch = 2;

  newSpan.beginFrame = 8;
  newSpan.endFrame = 16;

  newSpan.streamId = 1;
  newSpan.generation = 2;
  newSpan.sequence = 2;
  newSpan.submissionClass = 1;

  newSpan.authority = authority;

  newSpan.carrierOffsetFrames = 0;
  newSpan.totalCarrierFrames = 8;
  newSpan.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(oldSpan));

  ASSERT_TRUE(
      ledger.Append(newSpan));

  ASSERT_EQ(
      ledger.Size(),
      2U);

  EXPECT_EQ(
      ledger.DropBeforeEpoch(2),
      1U);

  ASSERT_EQ(
      ledger.Size(),
      1U);

  const auto* remaining =
      ledger.Front();

  ASSERT_NE(
      remaining,
      nullptr);

  EXPECT_EQ(
      remaining->epoch,
      2U);

  EXPECT_EQ(
      remaining->beginFrame,
      8U);

  EXPECT_EQ(
      remaining->endFrame,
      16U);
}


// A6.5_RT02B2B2_PHYSICAL_RECEIPT_RECONCILIATION

TEST(TestActiveAESinkPassthrough,
     PreparedSpanLedgerAcceptsOwnedStreamZeroDomain)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;
  span.beginFrame = 0;
  span.endFrame = 8;

  span.streamId = 1;
  span.generation = 1;
  span.sequence = 1;
  span.submissionClass = 1;

  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 8;
  span.carrierRate = 192000;

  EXPECT_TRUE(
      ledger.Append(span));
}

TEST(TestActiveAESinkPassthrough,
     PreparedSpanContinuationSurvivesEarlierPhysicalRetirement)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan first;

  first.epoch = 1;
  first.beginFrame = 0;
  first.endFrame = 40;

  first.streamId = 3;
  first.generation = 7;
  first.sequence = 11;
  first.submissionClass = 1;

  first.authority = authority;

  first.carrierOffsetFrames = 0;
  first.totalCarrierFrames = 100;
  first.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(first));

  const auto firstReceipts =
      ledger.ReconcilePhysicalCursor(
          1,
          40);

  ASSERT_EQ(
      firstReceipts.size(),
      1U);

  EXPECT_TRUE(
      ledger.Empty());

  ActiveAE::PreparedAudioSpan second =
      first;

  second.beginFrame = 40;
  second.endFrame = 100;

  second.carrierOffsetFrames = 40;

  // This must remain valid even though the first span was physically retired
  // before the second bounded PREPARED attempt occurred.
  EXPECT_TRUE(
      ledger.Append(second));
}

TEST(TestActiveAESinkPassthrough,
     PreparedSpanPartialCursorProducesExactPhysicalReceipt)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;

  span.beginFrame = 100;
  span.endFrame = 140;

  span.streamId = 4;
  span.generation = 9;
  span.sequence = 12;
  span.submissionClass = 1;

  span.authority = authority;
  auto realization = std::make_shared<ActiveAE::PhysicalOutputRealization>();
  realization->incarnation = 41;
  span.outputRealization = realization;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 40;
  span.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(span));

  const auto first =
      ledger.ReconcilePhysicalCursor(
          1,
          120);

  ASSERT_EQ(
      first.size(),
      1U);

  EXPECT_EQ(
      first[0].beginFrame,
      100U);

  EXPECT_EQ(
      first[0].endFrame,
      120U);

  EXPECT_EQ(
      first[0].carrierBeginFrame,
      0U);

  EXPECT_EQ(
      first[0].carrierEndFrame,
      20U);
  EXPECT_EQ(first[0].outputRealization, realization);

  const auto second =
      ledger.ReconcilePhysicalCursor(
          1,
          130);

  ASSERT_EQ(
      second.size(),
      1U);

  EXPECT_EQ(
      second[0].beginFrame,
      120U);

  EXPECT_EQ(
      second[0].endFrame,
      130U);

  EXPECT_EQ(
      second[0].carrierBeginFrame,
      20U);

  EXPECT_EQ(
      second[0].carrierEndFrame,
      30U);
  EXPECT_EQ(second[0].outputRealization, realization);

  // Same cursor cannot duplicate an already-issued physical receipt.
  EXPECT_TRUE(
      ledger.ReconcilePhysicalCursor(
          1,
          130).empty());
}

TEST(TestActiveAESinkPassthrough,
     PhysicalCursorCrossesPreparedSubmissionBoundariesExactly)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan first;

  first.epoch = 1;
  first.beginFrame = 0;
  first.endFrame = 40;

  first.streamId = 2;
  first.generation = 5;
  first.sequence = 10;
  first.submissionClass = 1;

  first.authority = authority;

  first.carrierOffsetFrames = 0;
  first.totalCarrierFrames = 100;
  first.carrierRate = 192000;

  ActiveAE::PreparedAudioSpan second =
      first;

  second.beginFrame = 40;
  second.endFrame = 100;
  second.carrierOffsetFrames = 40;

  ActiveAE::PreparedAudioSpan next =
      first;

  next.beginFrame = 100;
  next.endFrame = 120;

  next.sequence = 11;
  next.carrierOffsetFrames = 0;
  next.totalCarrierFrames = 20;

  ASSERT_TRUE(
      ledger.Append(first));

  ASSERT_TRUE(
      ledger.Append(second));

  ASSERT_TRUE(
      ledger.Append(next));

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          110);

  ASSERT_EQ(
      receipts.size(),
      3U);

  EXPECT_EQ(
      receipts[0].sequence,
      10U);

  EXPECT_EQ(
      receipts[0].carrierBeginFrame,
      0U);

  EXPECT_EQ(
      receipts[0].carrierEndFrame,
      40U);

  EXPECT_EQ(
      receipts[1].sequence,
      10U);

  EXPECT_EQ(
      receipts[1].carrierBeginFrame,
      40U);

  EXPECT_EQ(
      receipts[1].carrierEndFrame,
      100U);

  EXPECT_EQ(
      receipts[2].sequence,
      11U);

  EXPECT_EQ(
      receipts[2].carrierBeginFrame,
      0U);

  EXPECT_EQ(
      receipts[2].carrierEndFrame,
      10U);
}

TEST(TestActiveAESinkPassthrough,
     DiscardEpochCannotReceiptObsoletePreparedSpan)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan oldSpan;

  oldSpan.epoch = 1;
  oldSpan.beginFrame = 0;
  oldSpan.endFrame = 8;

  oldSpan.streamId = 1;
  oldSpan.generation = 1;
  oldSpan.sequence = 1;
  oldSpan.submissionClass = 1;

  oldSpan.authority = authority;

  oldSpan.carrierOffsetFrames = 0;
  oldSpan.totalCarrierFrames = 8;
  oldSpan.carrierRate = 192000;

  ActiveAE::PreparedAudioSpan newSpan =
      oldSpan;

  newSpan.epoch = 2;

  newSpan.beginFrame = 8;
  newSpan.endFrame = 16;

  newSpan.generation = 2;
  newSpan.sequence = 2;

  ASSERT_TRUE(
      ledger.Append(oldSpan));

  ASSERT_TRUE(
      ledger.Append(newSpan));

  // Epoch 2 cursor invalidates epoch 1 preparation. At the discard boundary
  // submittedThroughFrame has not yet crossed any new-generation carrier.
  EXPECT_TRUE(
      ledger.ReconcilePhysicalCursor(
          2,
          8).empty());

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          2,
          16);

  ASSERT_EQ(
      receipts.size(),
      1U);

  EXPECT_EQ(
      receipts[0].epoch,
      2U);

  EXPECT_EQ(
      receipts[0].generation,
      2U);

  EXPECT_EQ(
      receipts[0].beginFrame,
      8U);

  EXPECT_EQ(
      receipts[0].endFrame,
      16U);
}

TEST(TestActiveAESinkPassthrough,
     StalePhysicalCursorCannotDuplicateReceipt)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 3;

  span.beginFrame = 100;
  span.endFrame = 140;

  span.streamId = 1;
  span.generation = 3;
  span.sequence = 8;
  span.submissionClass = 1;

  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 40;
  span.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(span));

  ASSERT_EQ(
      ledger.ReconcilePhysicalCursor(
          3,
          125).size(),
      1U);

  // Regressing observation in the same epoch cannot recreate [100,125).
  EXPECT_TRUE(
      ledger.ReconcilePhysicalCursor(
          3,
          110).empty());

  const auto next =
      ledger.ReconcilePhysicalCursor(
          3,
          130);

  ASSERT_EQ(
      next.size(),
      1U);

  EXPECT_EQ(
      next[0].beginFrame,
      125U);

  EXPECT_EQ(
      next[0].endFrame,
      130U);
}

TEST(TestActiveAESinkPassthrough,
     PhysicalReceiptRetainsGenerationAuthorityAfterPreparedOwnerRetires)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      7,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;

  span.beginFrame = 0;
  span.endFrame = 16;

  span.streamId = 1;
  span.generation = 7;
  span.sequence = 4;
  span.submissionClass = 1;

  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 16;
  span.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(span));

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          16);

  ASSERT_EQ(
      receipts.size(),
      1U);

  ASSERT_TRUE(
      receipts[0].authority);

  EXPECT_EQ(
      receipts[0].authority->generation.load(
          std::memory_order_acquire),
      7U);

  // Revocation after physical completion remains visible through the retained
  // authority token. B2B3 will use this exact fact before presentation publish.
  authority->generation.store(
      8,
      std::memory_order_release);

  EXPECT_EQ(
      receipts[0].generation,
      7U);

  EXPECT_EQ(
      receipts[0].authority->generation.load(
          std::memory_order_acquire),
      8U);
}


// A6.5_RT02B2B3_PHYSICAL_FRONTIER

TEST(TestActiveAESinkPassthrough,
     PhysicalTimingRequiresCursorAndDelay)
{
  AESinkPhysicalTiming timing;

  EXPECT_FALSE(
      timing.IsValid());

  timing.cursor.epoch = 1;
  timing.cursor.submittedThroughFrame = 100;

  EXPECT_FALSE(
      timing.IsValid());

  timing.delay.SetDelay(0.050);

  EXPECT_TRUE(
      timing.IsValid());
}

TEST(TestActiveAESinkPassthrough,
     PhysicalReceiptProjectsLogicalCarrierPrefixNotReceiptLength)
{
  ActiveAE::PhysicalAudioReceipt receipt;

  receipt.epoch = 1;

  receipt.beginFrame = 86096;
  receipt.endFrame = 88000;

  receipt.streamId = 1;
  receipt.generation = 7;
  receipt.sequence = 9;
  receipt.submissionClass = 1;

  receipt.authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  receipt.carrierBeginFrame = 4096;
  receipt.carrierEndFrame = 6000;

  receipt.totalCarrierFrames = 15360;
  receipt.carrierRate = 192000;

  receipt.presentation.hasPts = true;
  receipt.presentation.startPtsMs = 1000.0;
  receipt.presentation.durationMs = 80.0;
  receipt.presentation.sourceComplete = true;
  receipt.presentation.iecPacked = true;
  receipt.presentation.projection =
      ActiveAE::AudioPresentationProjection::
          PHYSICAL_RATE_LINEAR;

  receipt.presentation.presentationCandidate = true;

  ASSERT_TRUE(
      receipt.IsValid());

  EXPECT_EQ(
      receipt.FrameCount(),
      1904U);

  EXPECT_EQ(
      receipt.AcceptedCarrierFrames(),
      6000U);

  EXPECT_NEAR(
      receipt.PhysicalReceiptDurationMs(),
      1904.0 * 1000.0 / 192000.0,
      0.000001);

  // Authoritative end PTS is based on the complete logical carrier prefix:
  //
  // 6000 / 192000 s = 31.25 ms
  EXPECT_NEAR(
      receipt.AcceptedEndPtsMs(),
      1031.25,
      0.000001);
}

TEST(TestActiveAESinkPassthrough,
     OnlyPhysicalCursorTailReceiptOwnsTiming)
{
  ActiveAE::PhysicalAudioReceipt first;

  first.epoch = 1;
  first.beginFrame = 0;
  first.endFrame = 100;

  first.streamId = 1;
  first.generation = 1;
  first.sequence = 1;
  first.submissionClass = 1;

  first.authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  first.carrierBeginFrame = 0;
  first.carrierEndFrame = 100;
  first.totalCarrierFrames = 100;
  first.carrierRate = 192000;

  ActiveAE::PhysicalAudioReceipt second =
      first;

  second.beginFrame = 100;
  second.endFrame = 120;
  second.sequence = 2;

  second.carrierBeginFrame = 0;
  second.carrierEndFrame = 20;
  second.totalCarrierFrames = 20;

  constexpr std::uint64_t cursorEnd = 120;

  EXPECT_FALSE(
      first.OwnsTimingAt(cursorEnd));

  EXPECT_TRUE(
      second.OwnsTimingAt(cursorEnd));
}

TEST(TestActiveAESinkPassthrough,
     PhysicalReceiptGenerationMatchIsRequiredForOwnedMedia)
{
  ActiveAE::PhysicalAudioReceipt receipt;

  receipt.epoch = 1;
  receipt.beginFrame = 0;
  receipt.endFrame = 8;

  receipt.streamId = 0;
  receipt.generation = 7;
  receipt.sequence = 3;
  receipt.submissionClass = 1;

  receipt.authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  receipt.carrierBeginFrame = 0;
  receipt.carrierEndFrame = 8;
  receipt.totalCarrierFrames = 8;
  receipt.carrierRate = 192000;

  ASSERT_TRUE(
      receipt.IsValid());

  EXPECT_TRUE(
      receipt.MatchesGeneration(7));

  EXPECT_FALSE(
      receipt.MatchesGeneration(8));

  EXPECT_FALSE(
      receipt.MatchesGeneration(0));
}

TEST(TestActiveAESinkPassthrough,
     SyntheticPhysicalReceiptNeverProjectsMediaFrontier)
{
  ActiveAE::PhysicalAudioReceipt receipt;

  receipt.epoch = 1;
  receipt.beginFrame = 0;
  receipt.endFrame = 8;

  receipt.submissionClass = 0;

  receipt.carrierBeginFrame = 0;
  receipt.carrierEndFrame = 8;
  receipt.totalCarrierFrames = 8;
  receipt.carrierRate = 192000;

  ASSERT_TRUE(
      receipt.IsValid());

  EXPECT_FALSE(
      receipt.IsMedia());

  EXPECT_TRUE(
      receipt.MatchesGeneration(0));

  EXPECT_FALSE(
      receipt.presentation.presentationCandidate);
}


// A6.5_RT02B2B4_RACE_QUALIFICATION
//
// Destructive/race qualification for the B2B3 authority cutover.
//
// These cases do not create a competing presentation model.
// They exercise the same:
//   PreparedAudioSpanLedger
//   PhysicalAudioReceipt
//   AudioSubmissionAuthority
//   AESinkPhysicalTiming
// contracts used by production.

TEST(TestActiveAESinkPassthrough,
     RevokeBetweenPrepareAndPhysicalReceiptCannotAuthorizeMedia)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      7,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;

  span.beginFrame = 0;
  span.endFrame = 16;

  span.streamId = 1;
  span.generation = 7;
  span.sequence = 1;
  span.submissionClass = 1;

  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 16;
  span.carrierRate = 192000;

  span.presentation.hasPts = true;
  span.presentation.startPtsMs = 1000.0;
  span.presentation.durationMs =
      16.0 * 1000.0 / 192000.0;

  span.presentation.sourceComplete = true;
  span.presentation.iecPacked = true;
  span.presentation.presentationCandidate = true;

  ASSERT_TRUE(
      ledger.Append(span));

  // Logical revoke happens after PREPARED ownership but before the physical
  // cursor crosses that carrier.
  authority->generation.store(
      8,
      std::memory_order_release);

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          16);

  ASSERT_EQ(
      receipts.size(),
      1U);

  const auto& receipt =
      receipts.front();

  ASSERT_TRUE(
      receipt.authority);

  EXPECT_EQ(
      receipt.generation,
      7U);

  const auto currentGeneration =
      receipt.authority->generation.load(
          std::memory_order_acquire);

  EXPECT_EQ(
      currentGeneration,
      8U);

  // Physical queueing remains a historical fact, but generation 7 can never
  // regain MEDIA presentation authority.
  EXPECT_FALSE(
      receipt.MatchesGeneration(
          currentGeneration));

  EXPECT_TRUE(
      receipt.IsMedia());

  EXPECT_TRUE(
      receipt.presentation.presentationCandidate);
}

TEST(TestActiveAESinkPassthrough,
     RevokeAfterPhysicalReceiptBeforePolicyCannotRegainAuthority)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      3,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;

  span.beginFrame = 100;
  span.endFrame = 108;

  span.streamId = 1;
  span.generation = 3;
  span.sequence = 9;
  span.submissionClass = 1;

  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 8;
  span.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(span));

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          108);

  ASSERT_EQ(
      receipts.size(),
      1U);

  const auto receipt =
      receipts.front();

  ASSERT_TRUE(
      receipt.MatchesGeneration(
          3));

  // Model the precise race:
  //
  //   RT physically queued carrier
  //   actor obtained the immutable receipt
  //   logical reset revoked the generation
  //   presentation policy has not run yet
  authority->generation.store(
      4,
      std::memory_order_release);

  const auto currentGeneration =
      receipt.authority->generation.load(
          std::memory_order_acquire);

  EXPECT_EQ(
      currentGeneration,
      4U);

  EXPECT_FALSE(
      receipt.MatchesGeneration(
          currentGeneration));

  EXPECT_EQ(
      receipt.generation,
      3U);

  EXPECT_TRUE(
      receipt.OwnsTimingAt(
          108));
}

TEST(TestActiveAESinkPassthrough,
     DiscardEpochAcrossSeveralPreparedSpansReceiptsOnlyNewGeneration)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      1,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan oldFirst;

  oldFirst.epoch = 1;

  oldFirst.beginFrame = 0;
  oldFirst.endFrame = 8;

  oldFirst.streamId = 1;
  oldFirst.generation = 1;
  oldFirst.sequence = 1;
  oldFirst.submissionClass = 1;

  oldFirst.authority = authority;

  oldFirst.carrierOffsetFrames = 0;
  oldFirst.totalCarrierFrames = 8;
  oldFirst.carrierRate = 192000;

  ActiveAE::PreparedAudioSpan oldSecond =
      oldFirst;

  oldSecond.beginFrame = 8;
  oldSecond.endFrame = 16;

  oldSecond.sequence = 2;

  ASSERT_TRUE(
      ledger.Append(oldFirst));

  ASSERT_TRUE(
      ledger.Append(oldSecond));

  // Reset/discard revokes all old prepared ownership.
  authority->generation.store(
      2,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan current;

  current.epoch = 2;

  // Absolute coordinates never rewind across discard.
  current.beginFrame = 16;
  current.endFrame = 24;

  current.streamId = 1;
  current.generation = 2;
  current.sequence = 3;
  current.submissionClass = 1;

  current.authority = authority;

  current.carrierOffsetFrames = 0;
  current.totalCarrierFrames = 8;
  current.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(current));

  // Cursor jumps directly into epoch 2.
  //
  // Both obsolete epoch-1 spans must disappear without manufacturing a
  // receipt for either one.
  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          2,
          24);

  ASSERT_EQ(
      receipts.size(),
      1U);

  EXPECT_EQ(
      receipts[0].epoch,
      2U);

  EXPECT_EQ(
      receipts[0].generation,
      2U);

  EXPECT_EQ(
      receipts[0].sequence,
      3U);

  EXPECT_EQ(
      receipts[0].beginFrame,
      16U);

  EXPECT_EQ(
      receipts[0].endFrame,
      24U);

  EXPECT_TRUE(
      receipts[0].MatchesGeneration(
          authority->generation.load(
              std::memory_order_acquire)));

  EXPECT_TRUE(
      ledger.Empty());
}

TEST(TestActiveAESinkPassthrough,
     PhysicalCursorCrossingMediaSyntheticMediaPreservesAuthorityOrder)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  authority->generation.store(
      5,
      std::memory_order_release);

  ActiveAE::PreparedAudioSpan firstMedia;

  firstMedia.epoch = 1;

  firstMedia.beginFrame = 0;
  firstMedia.endFrame = 8;

  firstMedia.streamId = 1;
  firstMedia.generation = 5;
  firstMedia.sequence = 1;
  firstMedia.submissionClass = 1;

  firstMedia.authority = authority;

  firstMedia.carrierOffsetFrames = 0;
  firstMedia.totalCarrierFrames = 8;
  firstMedia.carrierRate = 192000;

  ActiveAE::PreparedAudioSpan synthetic;

  synthetic.epoch = 1;

  synthetic.beginFrame = 8;
  synthetic.endFrame = 12;

  synthetic.streamId = 0;
  synthetic.generation = 0;
  synthetic.sequence = 0;
  synthetic.submissionClass = 0;

  synthetic.carrierOffsetFrames = 0;
  synthetic.totalCarrierFrames = 4;
  synthetic.carrierRate = 192000;

  ActiveAE::PreparedAudioSpan secondMedia;

  secondMedia.epoch = 1;

  secondMedia.beginFrame = 12;
  secondMedia.endFrame = 20;

  secondMedia.streamId = 1;
  secondMedia.generation = 5;
  secondMedia.sequence = 2;
  secondMedia.submissionClass = 1;

  secondMedia.authority = authority;

  secondMedia.carrierOffsetFrames = 0;
  secondMedia.totalCarrierFrames = 8;
  secondMedia.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(firstMedia));

  ASSERT_TRUE(
      ledger.Append(synthetic));

  ASSERT_TRUE(
      ledger.Append(secondMedia));

  constexpr std::uint64_t cursorEnd =
      20;

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          cursorEnd);

  ASSERT_EQ(
      receipts.size(),
      3U);

  // Exact FIFO order must survive receipt reconciliation.
  EXPECT_TRUE(
      receipts[0].IsMedia());

  EXPECT_FALSE(
      receipts[1].IsMedia());

  EXPECT_TRUE(
      receipts[2].IsMedia());

  EXPECT_EQ(
      receipts[0].sequence,
      1U);

  EXPECT_EQ(
      receipts[2].sequence,
      2U);

  // Synthetic physical output sits between the two MEDIA owners.
  EXPECT_EQ(
      receipts[1].submissionClass,
      0U);

  // One physical timing observation belongs only to the receipt that terminates
  // exactly at the physical cursor head.
  EXPECT_FALSE(
      receipts[0].OwnsTimingAt(
          cursorEnd));

  EXPECT_FALSE(
      receipts[1].OwnsTimingAt(
          cursorEnd));

  EXPECT_TRUE(
      receipts[2].OwnsTimingAt(
          cursorEnd));

  EXPECT_TRUE(
      receipts[0].MatchesGeneration(
          5));

  EXPECT_TRUE(
      receipts[2].MatchesGeneration(
          5));
}

TEST(TestActiveAESinkPassthrough,
     PhysicalCursorMayExistWhenPhysicalTimingIsUnavailable)
{
  AESinkPhysicalTiming timing;

  timing.cursor.epoch = 3;
  timing.cursor.submittedThroughFrame = 4096;

  // This models any rejected timing observation, including PipeWire's wrapped
  // frame guards. Physical receipt remains knowable while timing authority is
  // unavailable.
  timing.delay.Invalidate();

  EXPECT_TRUE(
      timing.cursor.IsValid());

  EXPECT_FALSE(
      timing.delay.IsValid());

  EXPECT_FALSE(
      timing.IsValid());
}


// A6.5_SYNTHETIC_PREPARED_CARRIER_BOUNDARY

TEST(TestActiveAESinkPassthrough,
     ConsecutiveCompleteSyntheticCarriersMayRestartAtZero)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  ActiveAE::PreparedAudioSpan first;

  first.epoch = 1;
  first.beginFrame = 0;
  first.endFrame = 8;

  first.streamId = 0;
  first.generation = 0;
  first.sequence = 0;
  first.submissionClass = 0;

  first.carrierOffsetFrames = 0;
  first.totalCarrierFrames = 8;
  first.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(first));

  ActiveAE::PreparedAudioSpan second =
      first;

  second.beginFrame = 8;
  second.endFrame = 16;

  // Same 0/0/0/class-0 identity, but this is a new independent synthetic
  // realised carrier.
  second.carrierOffsetFrames = 0;

  ASSERT_TRUE(
      ledger.Append(second));

  EXPECT_EQ(
      ledger.Size(),
      2U);

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          16);

  ASSERT_EQ(
      receipts.size(),
      2U);

  EXPECT_EQ(
      receipts[0].beginFrame,
      0U);

  EXPECT_EQ(
      receipts[0].endFrame,
      8U);

  EXPECT_EQ(
      receipts[0].carrierBeginFrame,
      0U);

  EXPECT_EQ(
      receipts[0].carrierEndFrame,
      8U);

  EXPECT_EQ(
      receipts[1].beginFrame,
      8U);

  EXPECT_EQ(
      receipts[1].endFrame,
      16U);

  // Most important boundary proof:
  //
  // receipt 2 is another carrier [0,8), not continuation [8,16).
  EXPECT_EQ(
      receipts[1].carrierBeginFrame,
      0U);

  EXPECT_EQ(
      receipts[1].carrierEndFrame,
      8U);

  EXPECT_FALSE(
      receipts[0].IsMedia());

  EXPECT_FALSE(
      receipts[1].IsMedia());
}

TEST(TestActiveAESinkPassthrough,
     IncompleteSyntheticCarrierCannotRestartAtZero)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  ActiveAE::PreparedAudioSpan first;

  first.epoch = 1;
  first.beginFrame = 0;
  first.endFrame = 4;

  first.streamId = 0;
  first.generation = 0;
  first.sequence = 0;
  first.submissionClass = 0;

  first.carrierOffsetFrames = 0;
  first.totalCarrierFrames = 8;
  first.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(first));

  ActiveAE::PreparedAudioSpan invalidRestart =
      first;

  invalidRestart.beginFrame = 4;
  invalidRestart.endFrame = 8;

  // Previous logical carrier still owns [4,8). Starting another class-0
  // carrier from zero here would hide an unfinished carrier.
  invalidRestart.carrierOffsetFrames = 0;

  EXPECT_FALSE(
      ledger.Append(invalidRestart));

  EXPECT_EQ(
      ledger.Size(),
      1U);
}

TEST(TestActiveAESinkPassthrough,
     SyntheticCarrierExactContinuationSurvivesPhysicalRetirement)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  ActiveAE::PreparedAudioSpan first;

  first.epoch = 1;
  first.beginFrame = 0;
  first.endFrame = 4;

  first.streamId = 0;
  first.generation = 0;
  first.sequence = 0;
  first.submissionClass = 0;

  first.carrierOffsetFrames = 0;
  first.totalCarrierFrames = 8;
  first.carrierRate = 192000;

  ASSERT_TRUE(
      ledger.Append(first));

  const auto firstReceipts =
      ledger.ReconcilePhysicalCursor(
          1,
          4);

  ASSERT_EQ(
      firstReceipts.size(),
      1U);

  EXPECT_TRUE(
      ledger.Empty());

  ActiveAE::PreparedAudioSpan suffix =
      first;

  suffix.beginFrame = 4;
  suffix.endFrame = 8;

  suffix.carrierOffsetFrames = 4;

  // Preparation-tail continuity is retained even though the first span has
  // already left the outstanding receipt deque.
  ASSERT_TRUE(
      ledger.Append(suffix));

  const auto suffixReceipts =
      ledger.ReconcilePhysicalCursor(
          1,
          8);

  ASSERT_EQ(
      suffixReceipts.size(),
      1U);

  EXPECT_EQ(
      suffixReceipts[0].carrierBeginFrame,
      4U);

  EXPECT_EQ(
      suffixReceipts[0].carrierEndFrame,
      8U);
}


// A6.6_01A_PCM_PROVENANCE_HYGIENE

TEST(TestActiveAESinkPassthrough,
     RecycledSampleBufferClearsAllSubmissionAndPresentationProvenance)
{
  ActiveAE::CSampleBuffer sample{};

  sample.audioSubmissionAuthority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  sample.audioSubmissionStreamId = 7;
  sample.audioSubmissionGeneration = 8;
  sample.audioSubmissionSequence = 9;
  sample.audioSourceOrdinal = 10;
  sample.audioSubmissionClass = 1;

  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 20.0;
  sample.audioPresentationSourceOffset = 3;
  sample.audioPresentationSourceFrames = 960;
  sample.audioPresentationOwnedFrames = 480;
  sample.audioPresentationSourceComplete = true;

  sample.ClearAudioSubmissionProvenance();

  EXPECT_FALSE(sample.audioSubmissionAuthority);
  EXPECT_EQ(sample.audioSubmissionStreamId, 0U);
  EXPECT_EQ(sample.audioSubmissionGeneration, 0U);
  EXPECT_EQ(sample.audioSubmissionSequence, 0U);
  EXPECT_EQ(sample.audioSourceOrdinal, 0U);
  EXPECT_EQ(sample.audioSubmissionClass, 0U);

  EXPECT_FALSE(sample.audioPresentationHasPts);
  EXPECT_DOUBLE_EQ(sample.audioPresentationStartPtsMs, 0.0);
  EXPECT_DOUBLE_EQ(sample.audioPresentationDurationMs, 0.0);
  EXPECT_EQ(sample.audioPresentationSourceOffset, 0U);
  EXPECT_EQ(sample.audioPresentationSourceFrames, 0U);
  EXPECT_EQ(sample.audioPresentationOwnedFrames, 0U);
  EXPECT_FALSE(sample.audioPresentationSourceComplete);
}


// A6.6_01B1_PCM_INTERVAL_PROVENANCE

TEST(TestActiveAESinkPassthrough,
     PcmIntervalSeedsFromExactWholeMediaSubmission)
{
  ActiveAE::CSampleBuffer sample{};

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  sample.audioSubmissionAuthority =
      authority;

  // Stream zero is valid.
  sample.audioSubmissionStreamId = 0;
  sample.audioSubmissionGeneration = 7;
  sample.audioSubmissionSequence = 12;
  sample.audioSourceOrdinal = 4;
  sample.audioSubmissionClass = 1;

  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 20.0;
  sample.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      sample.SeedPcmPresentationIntervalFromSubmission());

  ASSERT_TRUE(
      sample.HasExactPcmPresentationInterval());

  EXPECT_EQ(
      sample.pcmPresentationAuthority,
      authority);

  EXPECT_EQ(
      sample.pcmPresentationStreamId,
      0U);

  EXPECT_EQ(
      sample.pcmPresentationGeneration,
      7U);

  EXPECT_EQ(
      sample.pcmPresentationFirstSourceOrdinal,
      4U);

  EXPECT_EQ(
      sample.pcmPresentationLastSourceOrdinal,
      4U);

  EXPECT_DOUBLE_EQ(
      sample.pcmPresentationStartPtsMs,
      1000.0);

  EXPECT_DOUBLE_EQ(
      sample.pcmPresentationEndPtsMs,
      1020.0);
}

TEST(TestActiveAESinkPassthrough,
     PcmIntervalMergesContiguousSourceOrdinalsInSameGeneration)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer first{};
  first.audioSubmissionAuthority = authority;
  first.audioSubmissionStreamId = 4;
  first.audioSubmissionGeneration = 9;
  first.audioSubmissionSequence = 30;
  first.audioSourceOrdinal = 30;
  first.audioSubmissionClass = 1;
  first.audioPresentationHasPts = true;
  first.audioPresentationStartPtsMs = 5000.0;
  first.audioPresentationDurationMs = 20.0;
  first.audioPresentationSourceComplete = true;

  ActiveAE::CSampleBuffer second{};
  second.audioSubmissionAuthority = authority;
  second.audioSubmissionStreamId = 4;
  second.audioSubmissionGeneration = 9;
  second.audioSubmissionSequence = 31;
  second.audioSourceOrdinal = 31;
  second.audioSubmissionClass = 1;
  second.audioPresentationHasPts = true;
  second.audioPresentationStartPtsMs = 5020.0;
  second.audioPresentationDurationMs = 20.0;
  second.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      first.SeedPcmPresentationIntervalFromSubmission());

  ASSERT_TRUE(
      second.SeedPcmPresentationIntervalFromSubmission());

  ASSERT_TRUE(
      first.MergeExactPcmPresentationIntervalFrom(
          second,
          0.001));

  EXPECT_EQ(
      first.pcmPresentationFirstSourceOrdinal,
      30U);

  EXPECT_EQ(
      first.pcmPresentationLastSourceOrdinal,
      31U);

  EXPECT_DOUBLE_EQ(
      first.pcmPresentationStartPtsMs,
      5000.0);

  EXPECT_DOUBLE_EQ(
      first.pcmPresentationEndPtsMs,
      5040.0);
}

TEST(TestActiveAESinkPassthrough,
     PcmIntervalCopyPreservesIntervalButNotTransportIdentity)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 3;
  source.audioSubmissionGeneration = 5;
  source.audioSubmissionSequence = 17;
  source.audioSourceOrdinal = 17;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 2000.0;
  source.audioPresentationDurationMs = 10.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::CSampleBuffer realised{};

  ASSERT_TRUE(
      realised.CopyExactPcmPresentationIntervalFrom(
          source));

  ASSERT_TRUE(
      realised.HasExactPcmPresentationInterval());

  // Deliberate architecture boundary:
  //
  // PCM interval provenance is NOT transport submission identity.
  EXPECT_FALSE(
      realised.audioSubmissionAuthority);

  EXPECT_EQ(
      realised.audioSubmissionGeneration,
      0U);

  EXPECT_EQ(
      realised.audioSubmissionSequence,
      0U);

  EXPECT_EQ(
      realised.pcmPresentationAuthority,
      authority);

  EXPECT_EQ(
      realised.pcmPresentationFirstSourceOrdinal,
      17U);

  EXPECT_EQ(
      realised.pcmPresentationLastSourceOrdinal,
      17U);
}

TEST(TestActiveAESinkPassthrough,
     PcmIntervalRejectsGapOrOverlapAndFailsClosed)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto configureSample =
      [&](ActiveAE::CSampleBuffer& sample,
          std::uint64_t sequence,
          double pts)
      {
        sample.audioSubmissionAuthority = authority;
        sample.audioSubmissionStreamId = 2;
        sample.audioSubmissionGeneration = 6;
        sample.audioSubmissionSequence = sequence;
        sample.audioSourceOrdinal = sequence;
        sample.audioSubmissionClass = 1;

        sample.audioPresentationHasPts = true;
        sample.audioPresentationStartPtsMs = pts;
        sample.audioPresentationDurationMs = 20.0;
        sample.audioPresentationSourceComplete = true;

        EXPECT_TRUE(
            sample.SeedPcmPresentationIntervalFromSubmission());
      };

  {
    ActiveAE::CSampleBuffer first{};
    ActiveAE::CSampleBuffer gap{};

    configureSample(
        first,
        10,
        1000.0);

    configureSample(
        gap,
        11,
        1021.0);

    EXPECT_FALSE(
        first.MergeExactPcmPresentationIntervalFrom(
            gap,
            0.001));

    EXPECT_FALSE(
        first.HasExactPcmPresentationInterval());
  }

  {
    ActiveAE::CSampleBuffer first{};
    ActiveAE::CSampleBuffer overlap{};

    configureSample(
        first,
        10,
        1000.0);

    configureSample(
        overlap,
        11,
        1019.0);

    EXPECT_FALSE(
        first.MergeExactPcmPresentationIntervalFrom(
            overlap,
            0.001));

    EXPECT_FALSE(
        first.HasExactPcmPresentationInterval());
  }
}

TEST(TestActiveAESinkPassthrough,
     PcmIntervalRejectsGenerationAuthorityOrSequenceDiscontinuity)
{
  auto authorityA =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  auto authorityB =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto configureSample =
      [](ActiveAE::CSampleBuffer& sample,
         const std::shared_ptr<
             ActiveAE::AudioSubmissionAuthority>& authority,
         std::uint64_t generation,
         std::uint64_t sequence,
         double pts)
      {
        sample.audioSubmissionAuthority = authority;
        sample.audioSubmissionStreamId = 5;
        sample.audioSubmissionGeneration = generation;
        sample.audioSubmissionSequence = sequence;
        sample.audioSourceOrdinal = sequence;
        sample.audioSubmissionClass = 1;

        sample.audioPresentationHasPts = true;
        sample.audioPresentationStartPtsMs = pts;
        sample.audioPresentationDurationMs = 20.0;
        sample.audioPresentationSourceComplete = true;

        EXPECT_TRUE(
            sample.SeedPcmPresentationIntervalFromSubmission());
      };

  {
    ActiveAE::CSampleBuffer first{};
    ActiveAE::CSampleBuffer newGeneration{};

    configureSample(
        first,
        authorityA,
        3,
        20,
        1000.0);

    configureSample(
        newGeneration,
        authorityA,
        4,
        21,
        1020.0);

    EXPECT_FALSE(
        first.MergeExactPcmPresentationIntervalFrom(
            newGeneration,
            0.001));

    EXPECT_FALSE(
        first.HasExactPcmPresentationInterval());
  }

  {
    ActiveAE::CSampleBuffer first{};
    ActiveAE::CSampleBuffer otherAuthority{};

    configureSample(
        first,
        authorityA,
        3,
        20,
        1000.0);

    configureSample(
        otherAuthority,
        authorityB,
        3,
        21,
        1020.0);

    EXPECT_FALSE(
        first.MergeExactPcmPresentationIntervalFrom(
            otherAuthority,
            0.001));

    EXPECT_FALSE(
        first.HasExactPcmPresentationInterval());
  }

  {
    ActiveAE::CSampleBuffer first{};
    ActiveAE::CSampleBuffer skippedSequence{};

    configureSample(
        first,
        authorityA,
        3,
        20,
        1000.0);

    configureSample(
        skippedSequence,
        authorityA,
        3,
        22,
        1020.0);

    EXPECT_FALSE(
        first.MergeExactPcmPresentationIntervalFrom(
            skippedSequence,
            0.001));

    EXPECT_FALSE(
        first.HasExactPcmPresentationInterval());
  }
}

TEST(TestActiveAESinkPassthrough,
     PcmIntervalRejectsSyntheticIncompletePtsLessOrUnownedSource)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto configureValidMedia =
      [&](ActiveAE::CSampleBuffer& sample)
      {
        sample.audioSubmissionAuthority = authority;
        sample.audioSubmissionStreamId = 1;
        sample.audioSubmissionGeneration = 2;
        sample.audioSubmissionSequence = 3;
        sample.audioSourceOrdinal = 3;
        sample.audioSubmissionClass = 1;

        sample.audioPresentationHasPts = true;
        sample.audioPresentationStartPtsMs = 1000.0;
        sample.audioPresentationDurationMs = 20.0;
        sample.audioPresentationSourceComplete = true;
      };

  {
    ActiveAE::CSampleBuffer synthetic{};

    configureValidMedia(
        synthetic);

    synthetic.audioSubmissionClass = 0;

    EXPECT_FALSE(
        synthetic.SeedPcmPresentationIntervalFromSubmission());
  }

  {
    ActiveAE::CSampleBuffer incomplete{};

    configureValidMedia(
        incomplete);

    incomplete.audioPresentationSourceComplete = false;

    EXPECT_FALSE(
        incomplete.SeedPcmPresentationIntervalFromSubmission());
  }

  {
    ActiveAE::CSampleBuffer noPts{};

    configureValidMedia(
        noPts);

    noPts.audioPresentationHasPts = false;

    EXPECT_FALSE(
        noPts.SeedPcmPresentationIntervalFromSubmission());
  }

  {
    ActiveAE::CSampleBuffer missingSourceOrdinal{};

    configureValidMedia(
        missingSourceOrdinal);

    missingSourceOrdinal.audioSourceOrdinal = 0;

    EXPECT_FALSE(
        missingSourceOrdinal.SeedPcmPresentationIntervalFromSubmission());
  }
}

TEST(TestActiveAESinkPassthrough,
     ProvenanceClearAlsoClearsPcmPresentationInterval)
{
  ActiveAE::CSampleBuffer sample{};

  sample.pcmPresentationIntervalState = 1;

  sample.pcmPresentationAuthority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  sample.pcmPresentationStreamId = 8;
  sample.pcmPresentationGeneration = 9;
  sample.pcmPresentationFirstSourceOrdinal = 10;
  sample.pcmPresentationLastSourceOrdinal = 11;
  sample.pcmPresentationStartPtsMs = 1000.0;
  sample.pcmPresentationEndPtsMs = 1040.0;

  sample.ClearAudioSubmissionProvenance();

  EXPECT_FALSE(
      sample.HasExactPcmPresentationInterval());

  EXPECT_FALSE(
      sample.pcmPresentationAuthority);

  EXPECT_EQ(
      sample.pcmPresentationIntervalState,
      0U);

  EXPECT_EQ(
      sample.pcmPresentationGeneration,
      0U);

  EXPECT_EQ(
      sample.pcmPresentationFirstSourceOrdinal,
      0U);

  EXPECT_EQ(
      sample.pcmPresentationLastSourceOrdinal,
      0U);

  EXPECT_DOUBLE_EQ(
      sample.pcmPresentationStartPtsMs,
      0.0);

  EXPECT_DOUBLE_EQ(
      sample.pcmPresentationEndPtsMs,
      0.0);
}


// A6.6_01B2_RESAMPLER_PROVENANCE

TEST(TestActiveAESinkPassthrough,
     PcmResamplerStateProjectsRealisedFramesNotSourceDuration)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 4;
  source.audioSubmissionGeneration = 7;
  source.audioSubmissionSequence = 20;
  source.audioSourceOrdinal = 20;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 1000.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmResamplerPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          source,
          source.pcmPresentationEndPtsMs -
              source.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  ActiveAE::CSampleBuffer output{};

  // 480 frames at 48 kHz = exactly 10 ms.
  ASSERT_TRUE(
      state.AppendOutput(
          output,
          480,
          48000,
          0.05));

  ASSERT_TRUE(
      output.HasExactPcmPresentationInterval());

  EXPECT_EQ(
      output.pcmPresentationIntervalState,
      2U);

  EXPECT_DOUBLE_EQ(
      output.pcmPresentationStartPtsMs,
      1000.0);

  EXPECT_DOUBLE_EQ(
      output.pcmPresentationEndPtsMs,
      1010.0);

  // Source interval was 20 ms, but only 10 ms was actually realised.
  EXPECT_NE(
      output.pcmPresentationEndPtsMs,
      source.pcmPresentationEndPtsMs);
}

TEST(TestActiveAESinkPassthrough,
     PcmResamplerStatePreservesTailOutputWithoutCurrentInput)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 1;
  source.audioSubmissionGeneration = 3;
  source.audioSubmissionSequence = 8;
  source.audioSourceOrdinal = 8;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 5000.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmResamplerPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          source,
          source.pcmPresentationEndPtsMs -
              source.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer tail{};

  ASSERT_TRUE(
      state.AppendOutput(
          first,
          480,
          48000,
          0.05));

  // No second Ingest() here. This models FFmpeg buffered output with
  // in == nullptr.
  ASSERT_TRUE(
      state.AppendOutput(
          tail,
          480,
          48000,
          0.05));

  EXPECT_DOUBLE_EQ(
      first.pcmPresentationStartPtsMs,
      5000.0);

  EXPECT_DOUBLE_EQ(
      first.pcmPresentationEndPtsMs,
      5010.0);

  EXPECT_DOUBLE_EQ(
      tail.pcmPresentationStartPtsMs,
      5010.0);

  EXPECT_DOUBLE_EQ(
      tail.pcmPresentationEndPtsMs,
      5020.0);

  EXPECT_DOUBLE_EQ(
      state.NextOutputPtsMs(),
      5020.0);
}

TEST(TestActiveAESinkPassthrough,
     PcmResamplerStateMergesDirectSourceOrdinalContinuity)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto configure =
      [&](ActiveAE::CSampleBuffer& sample,
          std::uint64_t sequence,
          double pts)
      {
        sample.audioSubmissionAuthority = authority;
        sample.audioSubmissionStreamId = 9;
        sample.audioSubmissionGeneration = 4;
        sample.audioSubmissionSequence = sequence;
        sample.audioSourceOrdinal = sequence;
        sample.audioSubmissionClass = 1;

        sample.audioPresentationHasPts = true;
        sample.audioPresentationStartPtsMs = pts;
        sample.audioPresentationDurationMs = 20.0;
        sample.audioPresentationSourceComplete = true;

        ASSERT_TRUE(
            sample.SeedPcmPresentationIntervalFromSubmission());
      };

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer second{};

  configure(first, 30, 1000.0);
  configure(second, 31, 1020.0);

  ActiveAE::PcmResamplerPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          first,
          first.pcmPresentationEndPtsMs -
              first.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  ASSERT_TRUE(
      state.Ingest(
          second,
          second.pcmPresentationEndPtsMs -
              second.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  const auto& ancestry =
      state.SourceIntervalForTest();

  EXPECT_EQ(
      ancestry.pcmPresentationFirstSourceOrdinal,
      30U);

  EXPECT_EQ(
      ancestry.pcmPresentationLastSourceOrdinal,
      31U);

  EXPECT_DOUBLE_EQ(
      ancestry.pcmPresentationStartPtsMs,
      1000.0);

  EXPECT_DOUBLE_EQ(
      ancestry.pcmPresentationEndPtsMs,
      1040.0);
}

TEST(TestActiveAESinkPassthrough,
     PcmResamplerStateRejectsDirectSourceOrdinalGapAndStaysTainted)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto configure =
      [&](ActiveAE::CSampleBuffer& sample,
          std::uint64_t sequence,
          double pts)
      {
        sample.audioSubmissionAuthority = authority;
        sample.audioSubmissionStreamId = 2;
        sample.audioSubmissionGeneration = 5;
        sample.audioSubmissionSequence = sequence;
        sample.audioSourceOrdinal = sequence;
        sample.audioSubmissionClass = 1;

        sample.audioPresentationHasPts = true;
        sample.audioPresentationStartPtsMs = pts;
        sample.audioPresentationDurationMs = 20.0;
        sample.audioPresentationSourceComplete = true;

        ASSERT_TRUE(
            sample.SeedPcmPresentationIntervalFromSubmission());
      };

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer skipped{};
  ActiveAE::CSampleBuffer later{};

  configure(first, 10, 1000.0);
  configure(skipped, 12, 1020.0);
  configure(later, 13, 1040.0);

  ActiveAE::PcmResamplerPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          first,
          first.pcmPresentationEndPtsMs -
              first.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  EXPECT_FALSE(
      state.Ingest(
          skipped,
          skipped.pcmPresentationEndPtsMs -
              skipped.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  EXPECT_TRUE(
      state.IsTainted());

  // An incompatible operation has already entered this filter lifetime.
  // It may not silently reacquire authority.
  EXPECT_FALSE(
      state.Ingest(
          later,
          later.pcmPresentationEndPtsMs -
              later.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  state.Reset();

  EXPECT_FALSE(
      state.IsTainted());

  EXPECT_TRUE(
      state.Ingest(
          later,
          later.pcmPresentationEndPtsMs -
              later.pcmPresentationStartPtsMs,
          1.0,
          0.05));
}

TEST(TestActiveAESinkPassthrough,
     PcmResamplerStateAcceptsContiguousTransformedIntervalsWithOverlappingAncestry)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer second{};

  first.pcmPresentationIntervalState = 2;
  first.pcmPresentationAuthority = authority;
  first.pcmPresentationStreamId = 6;
  first.pcmPresentationGeneration = 8;
  first.pcmPresentationFirstSourceOrdinal = 40;
  first.pcmPresentationLastSourceOrdinal = 42;
  first.pcmPresentationStartPtsMs = 2000.0;
  first.pcmPresentationEndPtsMs = 2010.0;

  second.pcmPresentationIntervalState = 2;
  second.pcmPresentationAuthority = authority;
  second.pcmPresentationStreamId = 6;
  second.pcmPresentationGeneration = 8;

  // Overlap is legal for ancestry diagnostics after an upstream buffered
  // transform. Presentation time itself remains exactly contiguous.
  second.pcmPresentationFirstSourceOrdinal = 41;
  second.pcmPresentationLastSourceOrdinal = 43;
  second.pcmPresentationStartPtsMs = 2010.0;
  second.pcmPresentationEndPtsMs = 2020.0;

  ASSERT_TRUE(
      first.HasExactPcmPresentationInterval());

  ASSERT_TRUE(
      second.HasExactPcmPresentationInterval());

  ActiveAE::PcmResamplerPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          first,
          first.pcmPresentationEndPtsMs -
              first.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  ASSERT_TRUE(
      state.Ingest(
          second,
          second.pcmPresentationEndPtsMs -
              second.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  const auto& ancestry =
      state.SourceIntervalForTest();

  EXPECT_EQ(
      ancestry.pcmPresentationFirstSourceOrdinal,
      40U);

  EXPECT_EQ(
      ancestry.pcmPresentationLastSourceOrdinal,
      43U);

  EXPECT_DOUBLE_EQ(
      ancestry.pcmPresentationEndPtsMs,
      2020.0);
}

TEST(TestActiveAESinkPassthrough,
     PcmResamplerOutputRemainsSeparateFromTransportIdentity)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 3;
  source.audioSubmissionGeneration = 4;
  source.audioSubmissionSequence = 5;
  source.audioSourceOrdinal = 5;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 100.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmResamplerPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          source,
          source.pcmPresentationEndPtsMs -
              source.pcmPresentationStartPtsMs,
          1.0,
          0.05));

  ActiveAE::CSampleBuffer output{};

  ASSERT_TRUE(
      state.AppendOutput(
          output,
          960,
          48000,
          0.05));

  ASSERT_TRUE(
      output.HasExactPcmPresentationInterval());

  // B2 explicitly does NOT mint transport authority.
  EXPECT_FALSE(
      output.audioSubmissionAuthority);

  EXPECT_EQ(
      output.audioSubmissionStreamId,
      0U);

  EXPECT_EQ(
      output.audioSubmissionGeneration,
      0U);

  EXPECT_EQ(
      output.audioSubmissionSequence,
      0U);

  EXPECT_EQ(
      output.audioSubmissionClass,
      0U);
}


// A6.6_01B2C_TRANSFORM_TIME_MAPPING

TEST(TestActiveAESinkPassthrough,
     PcmTransformRatioAboveOneSeparatesPhysicalAndMediaTime)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 4;
  source.audioSubmissionGeneration = 7;
  source.audioSubmissionSequence = 50;
  source.audioSourceOrdinal = 50;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 1000.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmTransformPresentationState state;

  // 20 ms physical input at RR=2 expects 40 ms physical output.
  ASSERT_TRUE(
      state.Ingest(
          source,
          20.0,
          2.0,
          0.05));

  EXPECT_NEAR(
      state.PendingExpectedPhysicalMsForTest(),
      40.0,
      1.0e-9);

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer second{};

  // First 20 ms physical output represents only half of MEDIA time.
  ASSERT_TRUE(
      state.AppendOutput(
          first,
          960,
          48000,
          0.05));

  EXPECT_NEAR(
      first.pcmPresentationStartPtsMs,
      1000.0,
      1.0e-9);

  EXPECT_NEAR(
      first.pcmPresentationEndPtsMs,
      1010.0,
      1.0e-9);

  ASSERT_TRUE(
      state.AppendOutput(
          second,
          960,
          48000,
          0.05));

  EXPECT_NEAR(
      second.pcmPresentationStartPtsMs,
      1010.0,
      1.0e-9);

  EXPECT_NEAR(
      second.pcmPresentationEndPtsMs,
      1020.0,
      1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     PcmTransformRatioBelowOneConsumesMediaFasterThanPhysicalTime)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 2;
  source.audioSubmissionGeneration = 3;
  source.audioSubmissionSequence = 60;
  source.audioSourceOrdinal = 60;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 5000.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmTransformPresentationState state;

  // 20 ms input at RR=0.5 expects 10 ms physical output.
  ASSERT_TRUE(
      state.Ingest(
          source,
          20.0,
          0.5,
          0.05));

  ActiveAE::CSampleBuffer output{};

  ASSERT_TRUE(
      state.AppendOutput(
          output,
          480,
          48000,
          0.05));

  EXPECT_NEAR(
      output.pcmPresentationStartPtsMs,
      5000.0,
      1.0e-9);

  EXPECT_NEAR(
      output.pcmPresentationEndPtsMs,
      5020.0,
      1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     PcmTransformChangingRatioUsesPerInputPhysicalBudget)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto configure =
      [&](ActiveAE::CSampleBuffer& sample,
          std::uint64_t sequence,
          double pts)
      {
        sample.audioSubmissionAuthority = authority;
        sample.audioSubmissionStreamId = 8;
        sample.audioSubmissionGeneration = 9;
        sample.audioSubmissionSequence = sequence;
        sample.audioSourceOrdinal = sequence;
        sample.audioSubmissionClass = 1;

        sample.audioPresentationHasPts = true;
        sample.audioPresentationStartPtsMs = pts;
        sample.audioPresentationDurationMs = 10.0;
        sample.audioPresentationSourceComplete = true;

        ASSERT_TRUE(
            sample.SeedPcmPresentationIntervalFromSubmission());
      };

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer second{};

  configure(first, 70, 1000.0);
  configure(second, 71, 1010.0);

  ActiveAE::PcmTransformPresentationState state;

  // Expected physical budgets:
  //
  // first  = 10.0 * 1.01 = 10.1 ms
  // second = 10.0 * 0.99 =  9.9 ms
  //
  // total = 20 ms.
  ASSERT_TRUE(
      state.Ingest(
          first,
          10.0,
          1.01,
          0.05));

  ASSERT_TRUE(
      state.Ingest(
          second,
          10.0,
          0.99,
          0.05));

  ActiveAE::CSampleBuffer outA{};
  ActiveAE::CSampleBuffer outB{};

  ASSERT_TRUE(
      state.AppendOutput(
          outA,
          480,
          48000,
          0.05));

  EXPECT_NEAR(
      outA.pcmPresentationStartPtsMs,
      1000.0,
      1.0e-9);

  EXPECT_NEAR(
      outA.pcmPresentationEndPtsMs,
      1000.0 + (10.0 * 10.0 / 10.1),
      1.0e-6);

  ASSERT_TRUE(
      state.AppendOutput(
          outB,
          480,
          48000,
          0.05));

  EXPECT_NEAR(
      outB.pcmPresentationEndPtsMs,
      1020.0,
      1.0e-6);

  EXPECT_NEAR(
      state.PendingExpectedPhysicalMsForTest(),
      0.0,
      1.0e-6);
}

TEST(TestActiveAESinkPassthrough,
     PcmTransformSupportsMediaDurationDifferentFromInputPhysicalDuration)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer input{};

  // Model output from an upstream exact time transform:
  // 20 ms of MEDIA represented by 10 ms of physical PCM.
  input.pcmPresentationIntervalState = 2;
  input.pcmPresentationAuthority = authority;
  input.pcmPresentationStreamId = 5;
  input.pcmPresentationGeneration = 6;
  input.pcmPresentationFirstSourceOrdinal = 80;
  input.pcmPresentationLastSourceOrdinal = 81;
  input.pcmPresentationStartPtsMs = 2000.0;
  input.pcmPresentationEndPtsMs = 2020.0;

  ASSERT_TRUE(
      input.HasExactPcmPresentationInterval());

  ActiveAE::PcmTransformPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          input,
          10.0,
          1.0,
          0.05));

  ActiveAE::CSampleBuffer output{};

  ASSERT_TRUE(
      state.AppendOutput(
          output,
          480,
          48000,
          0.05));

  EXPECT_NEAR(
      output.pcmPresentationStartPtsMs,
      2000.0,
      1.0e-9);

  EXPECT_NEAR(
      output.pcmPresentationEndPtsMs,
      2020.0,
      1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     PcmTransformRejectsPhysicalOutputBeyondOwnedBudget)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 7;
  source.audioSubmissionGeneration = 8;
  source.audioSubmissionSequence = 90;
  source.audioSourceOrdinal = 90;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 100.0;
  source.audioPresentationDurationMs = 10.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmTransformPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          source,
          10.0,
          1.0,
          0.05));

  ActiveAE::CSampleBuffer output{};

  // 600 @ 48 kHz = 12.5 ms: materially larger than the
  // owned 10 ms physical-transform budget.
  EXPECT_FALSE(
      state.AppendOutput(
          output,
          600,
          48000,
          0.05));

  EXPECT_FALSE(
      output.HasExactPcmPresentationInterval());
}

TEST(TestActiveAESinkPassthrough,
     PcmTransformDirectSourceOrdinalContinuitySurvivesEarlierMerge)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto configure =
      [&](ActiveAE::CSampleBuffer& sample,
          std::uint64_t sequence,
          double pts)
      {
        sample.audioSubmissionAuthority = authority;
        sample.audioSubmissionStreamId = 11;
        sample.audioSubmissionGeneration = 12;
        sample.audioSubmissionSequence = sequence;
        sample.audioSourceOrdinal = sequence;
        sample.audioSubmissionClass = 1;

        sample.audioPresentationHasPts = true;
        sample.audioPresentationStartPtsMs = pts;
        sample.audioPresentationDurationMs = 10.0;
        sample.audioPresentationSourceComplete = true;

        ASSERT_TRUE(
            sample.SeedPcmPresentationIntervalFromSubmission());
      };

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer second{};
  ActiveAE::CSampleBuffer skippedThird{};

  configure(first, 100, 1000.0);
  configure(second, 101, 1010.0);

  // PTS is contiguous but direct source ordinal 102 is deliberately absent.
  configure(skippedThird, 103, 1020.0);

  ActiveAE::PcmTransformPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          first,
          10.0,
          1.0,
          0.05));

  ASSERT_TRUE(
      state.Ingest(
          second,
          10.0,
          1.0,
          0.05));

  EXPECT_FALSE(
      state.Ingest(
          skippedThird,
          10.0,
          1.0,
          0.05));

  EXPECT_TRUE(
      state.IsTainted());
}


// A6.6_01B3_ATEMPO_PROVENANCE

TEST(TestActiveAESinkPassthrough,
     PcmAtempoTempoTwoMapsTenPhysicalMsToTwentyMediaMs)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 2;
  source.audioSubmissionGeneration = 3;
  source.audioSubmissionSequence = 10;
  source.audioSourceOrdinal = 10;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 1000.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmTransformPresentationState state;

  constexpr double tempo = 2.0;

  ASSERT_TRUE(
      state.Ingest(
          source,
          20.0,
          1.0 / tempo,
          0.05));

  ActiveAE::CSampleBuffer output{};

  // 10 ms physical output at tempo 2 represents 20 ms MEDIA.
  ASSERT_TRUE(
      state.AppendOutput(
          output,
          480,
          48000,
          0.05));

  EXPECT_NEAR(
      output.pcmPresentationStartPtsMs,
      1000.0,
      1.0e-9);

  EXPECT_NEAR(
      output.pcmPresentationEndPtsMs,
      1020.0,
      1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     PcmAtempoTempoHalfMapsFortyPhysicalMsToTwentyMediaMs)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 3;
  source.audioSubmissionGeneration = 4;
  source.audioSubmissionSequence = 20;
  source.audioSourceOrdinal = 20;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 5000.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmTransformPresentationState state;

  constexpr double tempo = 0.5;

  ASSERT_TRUE(
      state.Ingest(
          source,
          20.0,
          1.0 / tempo,
          0.05));

  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer second{};

  ASSERT_TRUE(
      state.AppendOutput(
          first,
          960,
          48000,
          0.05));

  EXPECT_NEAR(
      first.pcmPresentationStartPtsMs,
      5000.0,
      1.0e-9);

  EXPECT_NEAR(
      first.pcmPresentationEndPtsMs,
      5010.0,
      1.0e-9);

  // No second input: this is the buffered atempo-tail case.
  ASSERT_TRUE(
      state.AppendOutput(
          second,
          960,
          48000,
          0.05));

  EXPECT_NEAR(
      second.pcmPresentationStartPtsMs,
      5010.0,
      1.0e-9);

  EXPECT_NEAR(
      second.pcmPresentationEndPtsMs,
      5020.0,
      1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     PcmAtempoAcceptsUpstreamTransformedMediaPhysicalSplit)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer input{};

  // Upstream transform:
  //   MEDIA interval = 20 ms
  //   actual physical PCM input to atempo = 40 ms.
  input.pcmPresentationIntervalState = 2;
  input.pcmPresentationAuthority = authority;
  input.pcmPresentationStreamId = 5;
  input.pcmPresentationGeneration = 6;
  input.pcmPresentationFirstSourceOrdinal = 30;
  input.pcmPresentationLastSourceOrdinal = 31;
  input.pcmPresentationStartPtsMs = 2000.0;
  input.pcmPresentationEndPtsMs = 2020.0;

  ASSERT_TRUE(
      input.HasExactPcmPresentationInterval());

  ActiveAE::PcmTransformPresentationState state;

  constexpr double tempo = 2.0;

  ASSERT_TRUE(
      state.Ingest(
          input,
          40.0,
          1.0 / tempo,
          0.05));

  ActiveAE::CSampleBuffer output{};

  // 40 ms physical input compressed by tempo 2 => 20 ms output.
  ASSERT_TRUE(
      state.AppendOutput(
          output,
          960,
          48000,
          0.05));

  EXPECT_NEAR(
      output.pcmPresentationStartPtsMs,
      2000.0,
      1.0e-9);

  EXPECT_NEAR(
      output.pcmPresentationEndPtsMs,
      2020.0,
      1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     PcmAtempoOutputNeverAcquiresTransportSubmissionIdentity)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer source{};

  source.audioSubmissionAuthority = authority;
  source.audioSubmissionStreamId = 7;
  source.audioSubmissionGeneration = 8;
  source.audioSubmissionSequence = 40;
  source.audioSourceOrdinal = 40;
  source.audioSubmissionClass = 1;

  source.audioPresentationHasPts = true;
  source.audioPresentationStartPtsMs = 3000.0;
  source.audioPresentationDurationMs = 20.0;
  source.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      source.SeedPcmPresentationIntervalFromSubmission());

  ActiveAE::PcmTransformPresentationState state;

  ASSERT_TRUE(
      state.Ingest(
          source,
          20.0,
          0.5,
          0.05));

  ActiveAE::CSampleBuffer output{};

  ASSERT_TRUE(
      state.AppendOutput(
          output,
          480,
          48000,
          0.05));

  ASSERT_TRUE(
      output.HasExactPcmPresentationInterval());

  EXPECT_FALSE(
      output.audioSubmissionAuthority);

  EXPECT_EQ(
      output.audioSubmissionStreamId,
      0U);

  EXPECT_EQ(
      output.audioSubmissionGeneration,
      0U);

  EXPECT_EQ(
      output.audioSubmissionSequence,
      0U);

  EXPECT_EQ(
      output.audioSubmissionClass,
      0U);
}



// A6.6_01C_TEST_PCM_PACKET_FACTORY
//
// Construct the same kind of ordinary interleaved float PCM storage that
// ActiveAE buffer pools use. These tests exercise ownership metadata rather
// than sample contents, but CSoundPacket still requires a valid allocation
// configuration.
static std::unique_ptr<ActiveAE::CSoundPacket>
MakeA66IdentityTestPcmPacket(unsigned int channels = 2,
                             int maxSamples = 960)
{
  SampleConfig config{};

  config.fmt = AV_SAMPLE_FMT_FLT;
  config.bits_per_sample = 32;
  config.dither_bits = 0;
  config.channel_layout = 0;
  config.channels = channels;
  config.sample_rate = 48000;

  // Keep real storage available even for the empty-carrier test; that test
  // explicitly sets nb_samples to zero after construction.
  return std::make_unique<ActiveAE::CSoundPacket>(
      config,
      maxSamples);
}


// A6.6_SOURCE_LINEAGE_REGRESSION
//
// A realised PCM carrier consumes a fresh transport-operation sequence from
// the same authority as source MEDIA. That transport allocation must not make
// the next consecutive source MEDIA operation discontinuous to the PCM
// transform.
TEST(TestActiveAESinkPassthrough,
     PcmTransformRealisedMintDoesNotBreakSubsequentSourceMediaContinuity)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto initialiseSource =
      [&authority](ActiveAE::CSampleBuffer& source,
                   double startPtsMs)
      {
        source.pkt = MakeA66IdentityTestPcmPacket();
        source.pkt->nb_samples = 480;

        source.audioSubmissionAuthority = authority;
        source.audioSubmissionStreamId = 1;
        source.audioSubmissionGeneration = 1;
        source.audioSubmissionSequence =
            authority->AllocateSequence();
        source.audioSourceOrdinal =
            authority->AllocateSourceOrdinal();
        source.audioSubmissionClass = 1; // source MEDIA

        source.audioPresentationHasPts = true;
        source.audioPresentationStartPtsMs = startPtsMs;
        source.audioPresentationDurationMs = 10.0;
        source.audioPresentationSourceComplete = true;

        return source.SeedPcmPresentationIntervalFromSubmission();
      };

  ActiveAE::PcmTransformPresentationState state;

  ActiveAE::CSampleBuffer firstSource{};
  ASSERT_TRUE(initialiseSource(firstSource, 1000.0));
  ASSERT_EQ(firstSource.audioSubmissionSequence, 1U);
  ASSERT_EQ(firstSource.audioSourceOrdinal, 1U);
  ASSERT_EQ(firstSource.pcmPresentationFirstSourceOrdinal, 1U);
  ASSERT_EQ(firstSource.pcmPresentationLastSourceOrdinal, 1U);

  ASSERT_TRUE(
      state.Ingest(
          firstSource,
          10.0,
          1.0,
          ActiveAE::kPcmPresentationTimestampQuantizationToleranceMs));

  ActiveAE::CSampleBuffer realised{};
  realised.pkt = MakeA66IdentityTestPcmPacket();
  realised.pkt->nb_samples = 480;

  ASSERT_TRUE(
      state.AppendOutput(
          realised,
          480,
          48000,
          ActiveAE::kPcmPresentationTimestampQuantizationToleranceMs));

  const auto realisedFirstSourceOrdinal =
      realised.pcmPresentationFirstSourceOrdinal;
  const auto realisedLastSourceOrdinal =
      realised.pcmPresentationLastSourceOrdinal;

  ASSERT_TRUE(realised.MintRealisedPcmMediaSubmission());
  ASSERT_EQ(realised.audioSubmissionSequence, 2U);
  ASSERT_EQ(realised.audioSourceOrdinal, 0U);
  ASSERT_EQ(realised.pcmPresentationFirstSourceOrdinal,
            realisedFirstSourceOrdinal);
  ASSERT_EQ(realised.pcmPresentationLastSourceOrdinal,
            realisedLastSourceOrdinal);

  ActiveAE::CSampleBuffer secondSource{};
  ASSERT_TRUE(initialiseSource(secondSource, 1010.0));

  // Transport sequence 2 belongs to the realised carrier. The next source
  // MEDIA operation is therefore transport sequence 3, but is still the next
  // source operation and must remain strictly continuous to this transform.
  ASSERT_EQ(secondSource.audioSubmissionSequence, 3U);
  ASSERT_EQ(secondSource.audioSourceOrdinal, 2U);
  ASSERT_EQ(secondSource.pcmPresentationFirstSourceOrdinal, 2U);
  ASSERT_EQ(secondSource.pcmPresentationLastSourceOrdinal, 2U);

  EXPECT_TRUE(
      state.Ingest(
          secondSource,
          10.0,
          1.0,
          ActiveAE::kPcmPresentationTimestampQuantizationToleranceMs));
  EXPECT_FALSE(state.IsTainted());
}

TEST(TestActiveAESinkPassthrough,
     DecodedPcm512FrameSinkBufferPathKeepsSourceLineageAcrossRealisedMints)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  AEAudioFormat inputFormat{};
  inputFormat.m_dataFormat = AE_FMT_FLOAT;
  inputFormat.m_sampleRate = 48000;
  inputFormat.m_channelLayout = AE_CH_LAYOUT_5_1;
  inputFormat.m_frameSize = 6 * sizeof(float);
  inputFormat.m_frames = 512;

  AEAudioFormat sinkFormat = inputFormat;
  sinkFormat.m_frames = 1200;

  // Match the production m_sinkBuffers construction: ordinary 48 kHz 5.1
  // F32 into a 1,200-frame sink carrier allocation. The frame-count mismatch
  // creates the real CActiveAEBufferPoolResample/FFmpeg transform path.
  ActiveAE::CActiveAEBufferPoolResample sinkBuffers{
      inputFormat, sinkFormat, AE_QUALITY_MID};
  ASSERT_TRUE(sinkBuffers.Create(100, true, false));

  constexpr unsigned int sourceFrames = 512;
  constexpr unsigned int sampleRate = 48000;
  constexpr double sourceDurationMs =
      static_cast<double>(sourceFrames) * 1000.0 /
      static_cast<double>(sampleRate);

  std::uint64_t previousSourceTransportSequence = 0;
  bool sawTransportGapBetweenSources = false;

  for (std::uint64_t operation = 1; operation <= 64; ++operation)
  {
    ActiveAE::CSampleBuffer source{};
    source.pkt = MakeA66IdentityTestPcmPacket(6, sourceFrames);
    source.pkt->nb_samples = sourceFrames;
    source.centerMixLevel = M_SQRT1_2;

    for (int plane = 0; plane < source.pkt->planes; ++plane)
      std::memset(source.pkt->data[plane], 0, source.pkt->linesize);

    source.audioSubmissionAuthority = authority;
    source.audioSubmissionStreamId = 1;
    source.audioSubmissionGeneration =
        authority->generation.load(std::memory_order_acquire);
    source.audioSubmissionSequence = authority->AllocateSequence();
    source.audioSourceOrdinal = authority->AllocateSourceOrdinal();
    source.audioSubmissionClass = 1; // source MEDIA

    // Model a 1 ms decoder timestamp grid while preserving exact 512/48 kHz
    // MEDIA duration. Consecutive quantisation error stays within the existing
    // 1 ms continuity tolerance and must not stretch the canonical timeline.
    source.audioPresentationHasPts = true;
    source.audioPresentationStartPtsMs =
        1000.0 + std::round(
                     static_cast<double>(operation - 1) * sourceDurationMs);
    source.audioPresentationDurationMs = sourceDurationMs;
    source.audioPresentationSourceOffset = 0;
    source.audioPresentationSourceFrames = sourceFrames;
    source.audioPresentationOwnedFrames = sourceFrames;
    source.audioPresentationSourceComplete = true;

    ASSERT_TRUE(source.SeedPcmPresentationIntervalFromSubmission())
        << "source operation " << operation;
    ASSERT_EQ(source.audioSourceOrdinal, operation);
    ASSERT_EQ(source.pcmPresentationFirstSourceOrdinal, operation);
    ASSERT_EQ(source.pcmPresentationLastSourceOrdinal, operation);

    if (previousSourceTransportSequence != 0 &&
        source.audioSubmissionSequence >
            previousSourceTransportSequence + 1)
    {
      sawTransportGapBetweenSources = true;
    }
    previousSourceTransportSequence = source.audioSubmissionSequence;

    // Process and mint before allocating the next source operation. This is
    // the runtime ordering that exposed the sequence-domain collision.
    sinkBuffers.m_inputSamples.push_back(&source);
    ASSERT_TRUE(sinkBuffers.ResampleBuffers())
        << "source operation " << operation;
    ASSERT_EQ(sinkBuffers.m_outputSamples.size(), 1U)
        << "source operation " << operation;

    ActiveAE::CSampleBuffer* realised =
        sinkBuffers.m_outputSamples.front();
    sinkBuffers.m_outputSamples.pop_front();

    ASSERT_NE(realised, nullptr);
    ASSERT_TRUE(realised->HasExactPcmPresentationInterval())
        << "source operation " << operation;
    ASSERT_EQ(realised->pcmPresentationIntervalState, 2U);
    ASSERT_EQ(realised->pcmPresentationFirstSourceOrdinal, operation);
    ASSERT_EQ(realised->pcmPresentationLastSourceOrdinal, operation);
    ASSERT_EQ(realised->audioSubmissionSequence, 0U);
    ASSERT_EQ(realised->audioSourceOrdinal, 0U);

    const auto firstSourceOrdinal =
        realised->pcmPresentationFirstSourceOrdinal;
    const auto lastSourceOrdinal =
        realised->pcmPresentationLastSourceOrdinal;

    ASSERT_TRUE(realised->MintRealisedPcmMediaSubmission())
        << "source operation " << operation;
    ASSERT_GT(realised->audioSubmissionSequence,
              source.audioSubmissionSequence);
    ASSERT_EQ(realised->audioSubmissionClass, 1U);
    ASSERT_EQ(realised->audioSourceOrdinal, 0U);
    ASSERT_EQ(realised->pcmPresentationFirstSourceOrdinal,
              firstSourceOrdinal);
    ASSERT_EQ(realised->pcmPresentationLastSourceOrdinal,
              lastSourceOrdinal);

    realised->Return();
  }

  EXPECT_TRUE(sawTransportGapBetweenSources);
}

// A6.6_R1C_DTS_PCM_TIMESTAMP_CONTINUITY

TEST(TestActiveAESinkPassthrough,
     PcmTransformDts512FrameTimestampJitterPreservesSampleExactTimeline)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  constexpr unsigned int sampleRate = 48000;
  constexpr unsigned int sourceFrames = 512;
  constexpr double sourceDurationMs =
      static_cast<double>(sourceFrames) * 1000.0 /
      static_cast<double>(sampleRate);

  // Observed DTS starts from the 1 ms source clock. In particular, this
  // includes the real 64 -> 76 ms step and several later 12 ms steps. The
  // deliberately alternating 10/11 ms cadence accumulates raw-vs-canonical
  // drift while every local observed transition remains quantisation-valid.
  constexpr std::size_t operationCount = 128;
  std::array<double, operationCount> observedStarts{};
  observedStarts[0] = 0.0;
  observedStarts[1] = 11.0;
  observedStarts[2] = 21.0;
  observedStarts[3] = 32.0;
  observedStarts[4] = 43.0;
  observedStarts[5] = 53.0;
  observedStarts[6] = 64.0;
  observedStarts[7] = 76.0;

  for (std::size_t i = 8; i < observedStarts.size(); ++i)
  {
    const std::size_t previousIndex = i - 1;
    const bool twelveMsStep =
        previousIndex == 14 || previousIndex == 50 || previousIndex == 86;
    const double observedStep =
        twelveMsStep
            ? 12.0
            : (previousIndex % 2 == 0 ? 11.0 : 10.0);
    observedStarts[i] = observedStarts[i - 1] + observedStep;
  }

  const auto initialiseSource =
      [&authority, sourceDurationMs, sourceFrames](ActiveAE::CSampleBuffer& source,
                   std::uint64_t sourceOrdinal,
                   double startPtsMs)
      {
        source.pkt = MakeA66IdentityTestPcmPacket(2, sourceFrames);
        source.pkt->nb_samples = sourceFrames;

        source.audioSubmissionAuthority = authority;
        source.audioSubmissionStreamId = 17;
        source.audioSubmissionGeneration =
            authority->generation.load(std::memory_order_acquire);
        source.audioSubmissionSequence = authority->AllocateSequence();
        source.audioSourceOrdinal = sourceOrdinal;
        source.audioSubmissionClass = 1; // source MEDIA

        source.audioPresentationHasPts = true;
        source.audioPresentationStartPtsMs = startPtsMs;
        source.audioPresentationDurationMs = sourceDurationMs;
        source.audioPresentationSourceOffset = 0;
        source.audioPresentationSourceFrames = sourceFrames;
        source.audioPresentationOwnedFrames = sourceFrames;
        source.audioPresentationSourceComplete = true;

        return source.SeedPcmPresentationIntervalFromSubmission();
      };

  ActiveAE::PcmTransformPresentationState state;
  double maximumRawCanonicalDriftMs = 0.0;

  for (std::size_t i = 0; i < observedStarts.size(); ++i)
  {
    ActiveAE::CSampleBuffer source{};
    ASSERT_TRUE(
        initialiseSource(
            source,
            static_cast<std::uint64_t>(i + 1),
            observedStarts[i]));

    ASSERT_TRUE(
        state.Ingest(
            source,
            sourceDurationMs,
            1.0,
            ActiveAE::kPcmPresentationTimestampQuantizationToleranceMs))
        << "source operation " << (i + 1)
        << " observed start " << observedStarts[i];

    ActiveAE::CSampleBuffer output{};
    ASSERT_TRUE(
        state.AppendOutput(
            output,
            sourceFrames,
            sampleRate,
            ActiveAE::kPcmPresentationTimestampQuantizationToleranceMs))
        << "source operation " << (i + 1);

    const double expectedStart =
        static_cast<double>(i) * sourceDurationMs;
    const double expectedEnd =
        static_cast<double>(i + 1) * sourceDurationMs;
    const double rawCanonicalDriftMs =
        observedStarts[i] - expectedStart;
    if (std::abs(rawCanonicalDriftMs) > maximumRawCanonicalDriftMs)
      maximumRawCanonicalDriftMs = std::abs(rawCanonicalDriftMs);

    EXPECT_TRUE(output.HasExactPcmPresentationInterval());
    EXPECT_EQ(output.pcmPresentationFirstSourceOrdinal, i + 1);
    EXPECT_EQ(output.pcmPresentationLastSourceOrdinal, i + 1);
    EXPECT_NEAR(output.pcmPresentationStartPtsMs, expectedStart, 1.0e-9);
    EXPECT_NEAR(output.pcmPresentationEndPtsMs, expectedEnd, 1.0e-9);
    EXPECT_FALSE(state.IsTainted());
  }

  EXPECT_NEAR(
      state.NextOutputPtsMs(),
      static_cast<double>(observedStarts.size()) * sourceDurationMs,
      1.0e-9);
  EXPECT_GT(maximumRawCanonicalDriftMs, 2.0);
  EXPECT_FALSE(state.IsTainted());
}

TEST(TestActiveAESinkPassthrough,
     PcmTransformDts512FrameGenuinePtsDiscontinuityFailsClosed)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  constexpr unsigned int sampleRate = 48000;
  constexpr unsigned int sourceFrames = 512;
  constexpr double sourceDurationMs =
      static_cast<double>(sourceFrames) * 1000.0 /
      static_cast<double>(sampleRate);

  const auto initialiseSource =
      [&authority, sourceDurationMs, sourceFrames](ActiveAE::CSampleBuffer& source,
                   std::uint64_t sourceOrdinal,
                   double startPtsMs)
      {
        source.pkt = MakeA66IdentityTestPcmPacket(2, sourceFrames);
        source.pkt->nb_samples = sourceFrames;

        source.audioSubmissionAuthority = authority;
        source.audioSubmissionStreamId = 18;
        source.audioSubmissionGeneration =
            authority->generation.load(std::memory_order_acquire);
        source.audioSubmissionSequence = authority->AllocateSequence();
        source.audioSourceOrdinal = sourceOrdinal;
        source.audioSubmissionClass = 1; // source MEDIA

        source.audioPresentationHasPts = true;
        source.audioPresentationStartPtsMs = startPtsMs;
        source.audioPresentationDurationMs = sourceDurationMs;
        source.audioPresentationSourceOffset = 0;
        source.audioPresentationSourceFrames = sourceFrames;
        source.audioPresentationOwnedFrames = sourceFrames;
        source.audioPresentationSourceComplete = true;

        return source.SeedPcmPresentationIntervalFromSubmission();
      };

  ActiveAE::PcmTransformPresentationState state;
  ActiveAE::CSampleBuffer first{};
  ActiveAE::CSampleBuffer discontinuous{};

  ASSERT_TRUE(initialiseSource(first, 1, 0.0));
  ASSERT_TRUE(initialiseSource(discontinuous, 2, 40.0));

  ASSERT_TRUE(
      state.Ingest(
          first,
          sourceDurationMs,
          1.0,
          ActiveAE::kPcmPresentationTimestampQuantizationToleranceMs));

  // Ordinal, authority, stream, generation, completeness, frame count, and
  // sample rate are all valid; only the large timestamp shift is discontinuous.
  EXPECT_FALSE(
      state.Ingest(
          discontinuous,
          sourceDurationMs,
          1.0,
          ActiveAE::kPcmPresentationTimestampQuantizationToleranceMs));
  EXPECT_TRUE(state.IsTainted());
}

TEST(TestActiveAESinkPassthrough,
     PreparedTrueHdProvenanceProjectsPhysicalReceiptEndPts)
{
  // This reproduces the production boundary after IEC packing: the original
  // CSampleBuffer still owns source provenance while the retained carrier is
  // admitted as PREPARED, then physical cursor progress creates the receipt.
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;

  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(12, std::memory_order_release);

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 61440;

  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 0;
  sample.audioSubmissionGeneration = 12;
  sample.audioSubmissionSequence = 1987;
  sample.audioSubmissionClass = 1; // MEDIA

  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 5542358.0;
  sample.audioPresentationDurationMs = 20.0;
  sample.audioPresentationSourceOffset = 0;
  sample.audioPresentationSourceFrames = 61440;
  sample.audioPresentationOwnedFrames = 61440;
  sample.audioPresentationSourceComplete = true;

  sink.ConfigurePreparedTrueHdTransport(stats);
  sink.PublishPhysicalOutputRealizationForTest();
  const auto* expectedRealization = sink.PhysicalRealizationForTest();
  ASSERT_NE(expectedRealization, nullptr);
  // Keep the current physical head inside the one retained carrier so this
  // test exercises head-correlated output provenance rather than the
  // deliberate fail-closed absence beyond retained history.
  sink.SetPreparedCursorDelayForTest(0.010);
  sink.RetainPostIecTrueHdCarrier(&sample, 3840);
  sink.PrepareRetainedCarrier();

  // No physical receipt exists until the independent sink cursor crosses the
  // exact PREPARED carrier.
  sink.ReconcilePhysicalCursor(3840);

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));

  EXPECT_EQ(
      frontier.projection,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  EXPECT_EQ(frontier.acceptedCarrierFrames, 3840U);
  EXPECT_EQ(frontier.totalCarrierFrames, 3840U);
  EXPECT_EQ(frontier.carrierRate, 192000U);

  EXPECT_NEAR(frontier.sourceDurationMs, 20.0, 1.0e-9);
  EXPECT_NEAR(frontier.acceptedEndPtsMs, 5542378.0, 1.0e-9);
  EXPECT_NEAR(frontier.presentationHeadPtsMs, 5542368.0, 1.0e-9);
  EXPECT_EQ(frontier.outputRealization.get(), expectedRealization);
  EXPECT_TRUE(frontier.iecPacked);
}

TEST(TestActiveAESinkPassthrough,
     PreparedDts512ProvenanceProjectsPhysicalReceiptEndPts)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;
  sink.ConfigurePreparedIecTransport(
      stats, CAEStreamInfo::STREAM_TYPE_DTS_512, 48000, 512);
  sink.PublishPhysicalOutputRealizationForTest();
  const auto expectedRealization = sink.PhysicalRealizationSharedForTest();
  ASSERT_NE(expectedRealization, nullptr);

  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(13, std::memory_order_release);

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 512;
  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 9;
  sample.audioSubmissionGeneration = 13;
  sample.audioSubmissionSequence = 2004;
  sample.audioSourceOrdinal = 1;
  sample.audioSubmissionClass = 1;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 512.0 * 1000.0 / 48000.0;
  sample.audioPresentationSourceOffset = 0;
  sample.audioPresentationSourceFrames = 512;
  sample.audioPresentationOwnedFrames = 512;
  sample.audioPresentationSourceComplete = true;

  sink.SetPreparedCursorDelayForTest(0.005);
  sink.RetainPostIecTrueHdCarrier(&sample, 512);
  sink.PrepareRetainedCarrier();
  sink.ReconcilePhysicalCursor(512);

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
  EXPECT_EQ(frontier.projection,
            ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  EXPECT_TRUE(frontier.presentationHeadPtsMs > 1005.0);
  EXPECT_TRUE(frontier.presentationHeadPtsMs < 1006.0);
  EXPECT_EQ(frontier.streamId, 9U);
  EXPECT_EQ(frontier.generation, 13U);
  EXPECT_EQ(frontier.sequence, 2004U);
  ASSERT_TRUE(frontier.sourceSpan.IsValid());
  EXPECT_EQ(frontier.sourceSpan.firstOrdinal, 1U);
  EXPECT_EQ(frontier.sourceSpan.lastOrdinal, 1U);
  EXPECT_EQ(frontier.outputRealization, expectedRealization);
  EXPECT_TRUE(frontier.iecPacked);
}

TEST(TestActiveAESinkPassthrough,
     PreparedDts512PackerPathProjectsRealisedPhysicalReceipt)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;
  sink.ConfigurePreparedDts512PackerTransport(stats);
  sink.PublishPhysicalOutputRealizationForTest();
  const auto expectedRealization = sink.PhysicalRealizationSharedForTest();
  ASSERT_NE(expectedRealization, nullptr);

  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(18, std::memory_order_release);

  ActiveAE::CSampleBuffer sample{};
  // PackDTS_512 accepts an unpacked payload up to the DTS frame payload
  // limit. The sink derives the retained 512-frame carrier from its packed
  // byte size; the test does not pre-construct that carrier.
  sample.pkt = MakeA66IdentityTestPcmPacket(2, 504);
  sample.pkt->nb_samples = 504;
  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 18;
  sample.audioSubmissionGeneration = 18;
  sample.audioSubmissionSequence = 2010;
  sample.audioSourceOrdinal = 6;
  sample.audioSubmissionClass = 1;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 6000.0;
  sample.audioPresentationDurationMs = 512.0 * 1000.0 / 48000.0;
  sample.audioPresentationSourceOffset = 0;
  sample.audioPresentationSourceFrames = 512;
  sample.audioPresentationOwnedFrames = 512;
  sample.audioPresentationSourceComplete = true;

  sink.SetPreparedCursorDelayForTest(0.005);
  sink.SubmitSampleForTest(&sample);

  ASSERT_NE(sink.PackerForTest(), nullptr);
  ASSERT_GT(sink.PackerForTest()->GetSize(), 0U);
  EXPECT_EQ(sink.PackerForTest()->GetSize() /
                sink.SinkFormatForTest().m_frameSize,
            512U);

  sink.ReconcilePhysicalCursor(512);

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
  EXPECT_EQ(frontier.totalCarrierFrames, 512U);
  EXPECT_EQ(frontier.carrierRate, 48000U);
  EXPECT_EQ(frontier.projection,
            ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  EXPECT_EQ(frontier.streamId, 18U);
  EXPECT_EQ(frontier.generation, 18U);
  EXPECT_EQ(frontier.sequence, 2010U);
  ASSERT_TRUE(frontier.sourceSpan.IsValid());
  EXPECT_EQ(frontier.sourceSpan.firstOrdinal, 6U);
  EXPECT_EQ(frontier.sourceSpan.lastOrdinal, 6U);
  EXPECT_EQ(frontier.outputRealization, expectedRealization);
  EXPECT_TRUE(frontier.iecPacked);
}

TEST(TestActiveAESinkPassthrough,
     SynchronousRawOutputPreservesExactRealizationAndIecPacking)
{
  const auto exercisePhysicalWrite = [](bool iecPacked) {
    CEvent event;
    CTestActiveAESink sink(&event);
    auto* backend = sink.ConfigureSinkGoneRecovery(true);
    ActiveAE::CEngineStats stats;
    sink.ConfigureRawRecoveryContractForTest(stats);
    sink.PublishPhysicalOutputRealizationForTest();
    const auto expectedRealization = sink.PhysicalRealizationSharedForTest();
    ASSERT_NE(expectedRealization, nullptr);

    backend->SetFirstTransportStatus(AESinkTransportStatus::ACCEPTED);
    sink.SetSinkDelayForTest(0.010);

    auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
    authority->generation.store(13, std::memory_order_release);

    ActiveAE::CSampleBuffer sample{};
    sample.pkt = MakeA66IdentityTestPcmPacket();
    sample.pkt->nb_samples = 61440;
    sample.audioSubmissionAuthority = authority;
    sample.audioSubmissionStreamId = 9;
    sample.audioSubmissionGeneration = 13;
    sample.audioSubmissionSequence = iecPacked ? 2001 : 2002;
    sample.audioSubmissionClass = 1; // MEDIA
    sample.audioPresentationHasPts = true;
    sample.audioPresentationStartPtsMs = 5542358.0;
    sample.audioPresentationDurationMs = 20.0;
    sample.audioPresentationSourceOffset = 0;
    sample.audioPresentationSourceFrames = 61440;
    sample.audioPresentationOwnedFrames = 61440;
    sample.audioPresentationSourceComplete = true;

    sink.RetainRawCarrier(&sample, 3840, iecPacked);
    sink.PrepareRetainedCarrier();

    ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
    ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
    EXPECT_EQ(frontier.outputRealization, expectedRealization);
    EXPECT_EQ(frontier.iecPacked, iecPacked);
  };

  exercisePhysicalWrite(true);
}

TEST(TestActiveAESinkPassthrough,
     SynchronousDts512ProvenanceProjectsPhysicalReceiptEndPts)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* backend = sink.ConfigureSinkGoneRecovery(true);
  ActiveAE::CEngineStats stats;
  sink.ConfigureRawIecRecoveryContractForTest(
      stats, CAEStreamInfo::STREAM_TYPE_DTS_512, 48000, 512);
  sink.PublishPhysicalOutputRealizationForTest();
  const auto expectedRealization = sink.PhysicalRealizationSharedForTest();
  ASSERT_NE(expectedRealization, nullptr);

  backend->SetFirstTransportStatus(AESinkTransportStatus::ACCEPTED);
  sink.SetSinkDelayForTest(0.005);

  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(14, std::memory_order_release);

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 512;
  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 10;
  sample.audioSubmissionGeneration = 14;
  sample.audioSubmissionSequence = 2005;
  sample.audioSourceOrdinal = 2;
  sample.audioSubmissionClass = 1;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 2000.0;
  sample.audioPresentationDurationMs = 512.0 * 1000.0 / 48000.0;
  sample.audioPresentationSourceOffset = 0;
  sample.audioPresentationSourceFrames = 512;
  sample.audioPresentationOwnedFrames = 512;
  sample.audioPresentationSourceComplete = true;

  sink.RetainRawCarrier(&sample, 512, true);
  sink.PrepareRetainedCarrier();

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
  EXPECT_EQ(frontier.projection,
            ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  EXPECT_TRUE(frontier.presentationHeadPtsMs > 2005.0);
  EXPECT_TRUE(frontier.presentationHeadPtsMs < 2006.0);
  EXPECT_EQ(frontier.streamId, 10U);
  EXPECT_EQ(frontier.generation, 14U);
  EXPECT_EQ(frontier.sequence, 2005U);
  EXPECT_EQ(frontier.outputRealization, expectedRealization);
  EXPECT_TRUE(frontier.iecPacked);
}

TEST(TestActiveAESinkPassthrough,
     IecPhysicalQualificationRejectsIncompleteSourceOrDuration)
{
  const auto exercise = [](bool sourceComplete, unsigned int sourceOffset,
                            unsigned int ownedFrames, double durationMs) {
    CEvent event;
    CTestActiveAESink sink(&event);
    ActiveAE::CEngineStats stats;
    sink.ConfigurePreparedIecTransport(
        stats, CAEStreamInfo::STREAM_TYPE_DTS_512, 48000, 512);

    auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
    authority->generation.store(15, std::memory_order_release);

    ActiveAE::CSampleBuffer sample{};
    sample.pkt = MakeA66IdentityTestPcmPacket();
    sample.pkt->nb_samples = 512;
    sample.audioSubmissionAuthority = authority;
    sample.audioSubmissionStreamId = 11;
    sample.audioSubmissionGeneration = 15;
    sample.audioSubmissionSequence = 2006;
    sample.audioSourceOrdinal = 3;
    sample.audioSubmissionClass = 1;
    sample.audioPresentationHasPts = true;
    sample.audioPresentationStartPtsMs = 3000.0;
    sample.audioPresentationDurationMs = durationMs;
    sample.audioPresentationSourceOffset = sourceOffset;
    sample.audioPresentationSourceFrames = 512;
    sample.audioPresentationOwnedFrames = ownedFrames;
    sample.audioPresentationSourceComplete = sourceComplete;

    sink.SetPreparedCursorDelayForTest(0.005);
    sink.RetainPostIecTrueHdCarrier(&sample, 512);
    sink.PrepareRetainedCarrier();
    sink.ReconcilePhysicalCursor(512);

    ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
    EXPECT_FALSE(stats.GetAudioPresentationFrontier(frontier));
  };

  exercise(false, 0, 512, 512.0 * 1000.0 / 48000.0);
  exercise(true, 1, 512, 512.0 * 1000.0 / 48000.0);
  exercise(true, 0, 511, 512.0 * 1000.0 / 48000.0);
  exercise(true, 0, 512, 20.0);
}

TEST(TestActiveAESinkPassthrough,
     NonMediaSubmissionCannotGainIecPhysicalPresentationAuthority)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;
  sink.ConfigurePreparedIecTransport(
      stats, CAEStreamInfo::STREAM_TYPE_DTS_512, 48000, 512);

  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(16, std::memory_order_release);

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 512;
  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 12;
  sample.audioSubmissionGeneration = 16;
  sample.audioSubmissionSequence = 2007;
  sample.audioSourceOrdinal = 4;
  sample.audioSubmissionClass = 2;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 4000.0;
  sample.audioPresentationDurationMs = 512.0 * 1000.0 / 48000.0;
  sample.audioPresentationSourceOffset = 0;
  sample.audioPresentationSourceFrames = 512;
  sample.audioPresentationOwnedFrames = 512;
  sample.audioPresentationSourceComplete = true;

  sink.SetPreparedCursorDelayForTest(0.005);
  sink.RetainPostIecTrueHdCarrier(&sample, 512);
  sink.PrepareRetainedCarrier();
  sink.ReconcilePhysicalCursor(512);

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(frontier));
}

TEST(TestActiveAESinkPassthrough,
     RawWithoutKodiIecPackingCannotGainIecPhysicalPresentationAuthority)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* backend = sink.ConfigureSinkGoneRecovery(true);
  ActiveAE::CEngineStats stats;
  sink.ConfigureRawIecRecoveryContractForTest(
      stats, CAEStreamInfo::STREAM_TYPE_DTS_512, 48000, 512);
  sink.SeedCarrierRealizationStateForTest(false);
  sink.PublishPhysicalOutputRealizationForTest();

  backend->SetFirstTransportStatus(AESinkTransportStatus::ACCEPTED);
  sink.SetSinkDelayForTest(0.005);

  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(17, std::memory_order_release);
  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 512;
  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 13;
  sample.audioSubmissionGeneration = 17;
  sample.audioSubmissionSequence = 2008;
  sample.audioSourceOrdinal = 5;
  sample.audioSubmissionClass = 1;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 5000.0;
  sample.audioPresentationDurationMs = 512.0 * 1000.0 / 48000.0;
  sample.audioPresentationSourceOffset = 0;
  sample.audioPresentationSourceFrames = 512;
  sample.audioPresentationOwnedFrames = 512;
  sample.audioPresentationSourceComplete = true;

  sink.RetainRawCarrier(&sample, 512, true);
  sink.PrepareRetainedCarrier();

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(frontier));
}

TEST(TestActiveAESinkPassthrough,
     RecoveredSynchronousRawOutputUsesSuccessorRealization)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  auto* backend = sink.ConfigureSinkGoneRecovery(true);
  ActiveAE::CEngineStats stats;
  sink.ConfigureRawRecoveryContractForTest(stats);
  sink.PublishPhysicalOutputRealizationForTest();
  const auto predecessor = sink.PhysicalRealizationSharedForTest();
  ASSERT_NE(predecessor, nullptr);

  std::string successorDevice;
  ASSERT_TRUE(sink.RecoverSinkFromGoneForTest(successorDevice));
  const auto successor = sink.PhysicalRealizationSharedForTest();
  ASSERT_NE(successor, nullptr);
  EXPECT_NE(successor, predecessor);

  backend->SetFirstTransportStatus(AESinkTransportStatus::ACCEPTED);
  sink.SetSinkDelayForTest(0.010);

  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  authority->generation.store(14, std::memory_order_release);

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 61440;
  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 10;
  sample.audioSubmissionGeneration = 14;
  sample.audioSubmissionSequence = 2003;
  sample.audioSubmissionClass = 1; // MEDIA
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 5542378.0;
  sample.audioPresentationDurationMs = 20.0;
  sample.audioPresentationSourceOffset = 0;
  sample.audioPresentationSourceFrames = 61440;
  sample.audioPresentationOwnedFrames = 61440;
  sample.audioPresentationSourceComplete = true;

  sink.RetainRawCarrier(&sample, 3840, true);
  sink.PrepareRetainedCarrier();

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
  EXPECT_EQ(frontier.outputRealization, successor);
  EXPECT_NE(frontier.outputRealization, predecessor);
  EXPECT_TRUE(frontier.iecPacked);
}


// A6.6_03A3C_REALISED_PCM_PRESENTATION

TEST(TestActiveAESinkPassthrough,
     DecodedPcmQuantizedTimestampHandoffMintsMediaBeforePrepared)
{
  // This is the live TrueHD-to-PCM shape: FFmpeg emits consecutive 40-frame
  // 48 kHz blocks, while the source PTS is representable only in milliseconds.
  // The first two intervals are 0.166667 ms apart at their boundary even
  // though their authority, generation and source ordinals are consecutive.
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  const auto initialiseSource =
      [&authority](ActiveAE::CSampleBuffer& source,
                   double startPtsMs)
      {
        source.pkt = MakeA66IdentityTestPcmPacket();
        source.pkt->nb_samples = 40;
        source.centerMixLevel = M_SQRT1_2;

        source.audioSubmissionAuthority = authority;
        source.audioSubmissionStreamId = 1;
        source.audioSubmissionGeneration = 1;
        source.audioSubmissionSequence = authority->AllocateSequence();
        source.audioSourceOrdinal = authority->AllocateSourceOrdinal();
        source.audioSubmissionClass = 1; // source MEDIA

        source.audioPresentationHasPts = true;
        source.audioPresentationStartPtsMs = startPtsMs;
        source.audioPresentationDurationMs =
            40.0 * 1000.0 / 48000.0;
        source.audioPresentationSourceComplete = true;

        return source.SeedPcmPresentationIntervalFromSubmission();
      };

  AEAudioFormat inputFormat{};
  inputFormat.m_dataFormat = AE_FMT_FLOAT;
  inputFormat.m_sampleRate = 48000;
  inputFormat.m_channelLayout = AE_CH_LAYOUT_2_0;
  inputFormat.m_frameSize = 8;
  inputFormat.m_frames = 40;

  AEAudioFormat outputFormat = inputFormat;
  outputFormat.m_frames = 1200;

  // This uses the actual CActiveAEBufferPoolResample production call path.
  // The output-size difference forces its FFmpeg resampler and the exact
  // PcmTransformPresentationState that owns the live PCM provenance seam.
  ActiveAE::CActiveAEBufferPoolResample resampler{
      inputFormat, outputFormat, AE_QUALITY_MID};
  ASSERT_TRUE(resampler.Create(100, false, false));
  resampler.FillBuffer();

  constexpr double physicalDurationMs =
      40.0 * 1000.0 / 48000.0;

  // This is the pre-fix production seam. A 0.05 ms tolerance rejects the
  // second 1 ms-grid boundary, taints the transform, and leaves final mint
  // with class NONE. The full 25 ms sink carrier proves that the repair also
  // preserves the exact 40/48 kHz timeline rather than accumulating 1 ms
  // timestamp ticks as MEDIA duration.
  // SWR retains one sample of conversion latency. The thirty-first source
  // block releases the preceding exact 1,200-frame realised carrier.
  for (unsigned int i = 0; i < 31; ++i)
  {
    ActiveAE::CSampleBuffer source{};

    // ceil(i * 5 / 6) is the concrete 1 ms PTS grid for 40-frame
    // 48 kHz blocks: 0, 1, 2, 3, 4, 5, 5, 6, ... . This is the cadence
    // recorded from the decoded TrueHD PCM path, including its repeated PTS.
    const double quantizedStartPtsMs =
        1000.0 + static_cast<double>((i * 5 + 5) / 6);

    ASSERT_TRUE(initialiseSource(source, quantizedStartPtsMs));

    resampler.m_inputSamples.push_back(&source);
    ASSERT_TRUE(resampler.ResampleBuffers());
  }

  ASSERT_GE(resampler.m_outputSamples.size(), 1U);
  ActiveAE::CSampleBuffer* realised =
      resampler.m_outputSamples.front();
  resampler.m_outputSamples.pop_front();

  ASSERT_EQ(realised->pkt->nb_samples, 1200);
  ASSERT_TRUE(realised->HasExactPcmPresentationInterval());
  ASSERT_TRUE(realised->MintRealisedPcmMediaSubmission());

  // The exact same freshly minted carrier crosses PREPARED and becomes a
  // MEDIA_INTERVAL_LINEAR physical frontier; no identity is made by the sink.
  EXPECT_EQ(realised->audioSubmissionStreamId, 1U);
  EXPECT_EQ(realised->audioSubmissionGeneration, 1U);
  EXPECT_EQ(realised->audioSubmissionSequence, 32U);
  EXPECT_EQ(realised->audioSubmissionClass, 1U);

  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;
  sink.ConfigurePreparedPcmTransport(stats, 1200);
  sink.RetainPcmCarrier(realised, 1200);
  sink.PrepareRetainedCarrier();
  sink.ReconcilePhysicalCursor(1200);

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));

  EXPECT_EQ(frontier.streamId, 1U);
  EXPECT_EQ(frontier.generation, 1U);
  EXPECT_EQ(frontier.sequence, 32U);
  EXPECT_EQ(frontier.sourceSpan.streamId, 1U);
  EXPECT_EQ(frontier.sourceSpan.submissionGeneration, 1U);
  EXPECT_EQ(frontier.sourceSpan.firstOrdinal, 1U);
  EXPECT_EQ(frontier.sourceSpan.lastOrdinal, 30U);
  EXPECT_EQ(
      frontier.projection,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  EXPECT_NEAR(frontier.acceptedEndPtsMs,
              1000.0 + 30.0 * physicalDurationMs,
              1.0e-9);
}


TEST(TestActiveAESinkPassthrough,
     PreparedExactRealisedPcmProjectsMediaIntervalFrontier)
{
  // This follows the production PCM boundary: source provenance first seeds
  // an exact interval, final carrier realisation mints a fresh MEDIA
  // submission, and only PREPARED-to-physical progress grants authority.
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 4800;

  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 7;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = authority->AllocateSequence();
  sample.audioSourceOrdinal = authority->AllocateSourceOrdinal();
  sample.audioSubmissionClass = 1; // source MEDIA

  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 200.0;
  sample.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      sample.SeedPcmPresentationIntervalFromSubmission());

  ASSERT_TRUE(
      sample.MintRealisedPcmMediaSubmission());

  // The transformed carrier has a fresh identity and deliberately does not
  // claim the old decoder-frame ownership contract.
  EXPECT_EQ(sample.audioSubmissionSequence, 2U);
  EXPECT_FALSE(sample.audioPresentationSourceComplete);
  EXPECT_EQ(sample.audioPresentationSourceFrames, 0U);

  sink.ConfigurePreparedPcmTransport(stats, 4800);
  sink.RetainPcmCarrier(&sample, 4800);
  sink.PrepareRetainedCarrier();
  sink.ReconcilePhysicalCursor(4800);

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));

  EXPECT_EQ(
      frontier.projection,
      ActiveAE::AudioPresentationProjection::
          MEDIA_INTERVAL_LINEAR);

  EXPECT_EQ(frontier.streamId, 7U);
  EXPECT_EQ(frontier.generation, 1U);
  EXPECT_EQ(frontier.sequence, 2U);
  EXPECT_NEAR(frontier.acceptedEndPtsMs, 1200.0, 1.0e-9);

  // The test sink has 21 ms physical delay. The exact realised interval is
  // 200 MEDIA ms over 100 physical ms, so the authoritative head is 1158 ms.
  EXPECT_NEAR(frontier.presentationHeadPtsMs, 1158.0, 0.25);
}


TEST(TestActiveAESinkPassthrough,
     PreparedStaleRealisedPcmCannotBecomePresentationCandidate)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 4800;

  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 7;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = authority->AllocateSequence();
  sample.audioSourceOrdinal = authority->AllocateSourceOrdinal();
  sample.audioSubmissionClass = 1;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 200.0;
  sample.audioPresentationSourceComplete = true;

  ASSERT_TRUE(sample.SeedPcmPresentationIntervalFromSubmission());
  ASSERT_TRUE(sample.MintRealisedPcmMediaSubmission());

  // Revocation after the fresh carrier is minted but before PREPARED must
  // prevent even the physical write, let alone presentation authority.
  authority->generation.fetch_add(
      1,
      std::memory_order_acq_rel);

  sink.ConfigurePreparedPcmTransport(stats, 4800);
  sink.RetainPcmCarrier(&sample, 4800);
  sink.PrepareRetainedCarrier();

  EXPECT_FALSE(sink.WasPrepared());

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(frontier));
}


TEST(TestActiveAESinkPassthrough,
     PreparedPcmWithoutExactIntervalCannotBecomePresentationCandidate)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 4800;

  // A provenance-empty or tainted carrier cannot mint a realised MEDIA
  // identity. It may still cross the physical sink as class NONE, but that
  // physical fact must remain non-MEDIA.
  ASSERT_FALSE(sample.HasExactPcmPresentationInterval());
  ASSERT_FALSE(sample.MintRealisedPcmMediaSubmission());

  sink.ConfigurePreparedPcmTransport(stats, 4800);
  sink.RetainPcmCarrier(&sample, 4800);
  sink.PrepareRetainedCarrier();
  sink.ReconcilePhysicalCursor(4800);

  ASSERT_TRUE(sink.WasPrepared());

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(frontier));
}


TEST(TestActiveAESinkPassthrough,
     PreparedSyntheticPcmCannotBecomeMediaPresentationCandidate)
{
  CEvent event;
  CTestActiveAESink sink(&event);
  ActiveAE::CEngineStats stats;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer sample{};
  sample.pkt = MakeA66IdentityTestPcmPacket();
  sample.pkt->nb_samples = 4800;

  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 7;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = authority->AllocateSequence();
  sample.audioSourceOrdinal = authority->AllocateSourceOrdinal();
  sample.audioSubmissionClass = 1;
  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 200.0;
  sample.audioPresentationSourceComplete = true;

  ASSERT_TRUE(sample.SeedPcmPresentationIntervalFromSubmission());
  ASSERT_TRUE(sample.MintRealisedPcmMediaSubmission());

  // A later synthetic operation may never reuse the exact PCM interval to
  // become MEDIA presentation authority.
  sample.audioSubmissionClass = 2; // SYNC_MUTE

  sink.ConfigurePreparedPcmTransport(stats, 4800);
  sink.RetainPcmCarrier(&sample, 4800);
  sink.PrepareRetainedCarrier();
  sink.ReconcilePhysicalCursor(4800);

  ASSERT_TRUE(sink.WasPrepared());

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(frontier));
}

// A6.6_01C_REALISED_PCM_IDENTITY

TEST(TestActiveAESinkPassthrough,
     AudioSubmissionAuthoritySequenceNeverRewindsAcrossGeneration)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  EXPECT_EQ(
      authority->AllocateSequence(),
      1U);

  EXPECT_EQ(
      authority->AllocateSequence(),
      2U);

  authority->generation.fetch_add(
      1,
      std::memory_order_acq_rel);

  // Generation revokes authority but sequence remains lifetime-monotonic.
  EXPECT_EQ(
      authority->AllocateSequence(),
      3U);
}

TEST(TestActiveAESinkPassthrough,
     AudioSubmissionAuthoritySourceOrdinalNeverRewindsAcrossGeneration)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  EXPECT_EQ(authority->AllocateSourceOrdinal(), 1U);
  EXPECT_EQ(authority->AllocateSourceOrdinal(), 2U);

  // Transport allocations are an independent namespace and cannot disturb
  // source-MEDIA lineage.
  EXPECT_EQ(authority->AllocateSequence(), 1U);
  EXPECT_EQ(authority->AllocateSequence(), 2U);

  authority->generation.fetch_add(
      1,
      std::memory_order_acq_rel);

  EXPECT_EQ(authority->AllocateSourceOrdinal(), 3U);
}

TEST(TestActiveAESinkPassthrough,
     RealisedPcmCarrierGetsFreshSequenceNotSourceSequence)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer sample{};

  sample.pkt =
      MakeA66IdentityTestPcmPacket();

  sample.pkt->nb_samples = 960;
  sample.pkt->config.sample_rate = 48000;

  const auto sourceSequence =
      authority->AllocateSequence();
  const auto sourceOrdinal =
      authority->AllocateSourceOrdinal();

  sample.audioSubmissionAuthority =
      authority;

  sample.audioSubmissionStreamId = 0;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = sourceSequence;
  sample.audioSourceOrdinal = sourceOrdinal;
  sample.audioSubmissionClass = 1;

  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 1000.0;
  sample.audioPresentationDurationMs = 20.0;
  sample.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      sample.SeedPcmPresentationIntervalFromSubmission());

  ASSERT_TRUE(
      sample.MintRealisedPcmMediaSubmission());

  EXPECT_EQ(
      sourceSequence,
      1U);

  EXPECT_EQ(
      sample.audioSubmissionSequence,
      2U);

  EXPECT_EQ(sourceOrdinal, 1U);

  EXPECT_EQ(
      sample.audioSourceOrdinal,
      0U);

  EXPECT_EQ(
      sample.pcmPresentationFirstSourceOrdinal,
      sourceOrdinal);

  EXPECT_EQ(
      sample.pcmPresentationLastSourceOrdinal,
      sourceOrdinal);

  EXPECT_EQ(
      sample.audioSubmissionClass,
      1U);

  EXPECT_EQ(
      sample.audioSubmissionAuthority,
      authority);

  EXPECT_EQ(
      sample.audioSubmissionStreamId,
      0U);

  EXPECT_EQ(
      sample.audioSubmissionGeneration,
      1U);

  EXPECT_TRUE(
      sample.audioPresentationHasPts);

  EXPECT_DOUBLE_EQ(
      sample.audioPresentationStartPtsMs,
      1000.0);

  EXPECT_DOUBLE_EQ(
      sample.audioPresentationDurationMs,
      20.0);

  EXPECT_EQ(
      sample.audioPresentationSourceFrames,
      0U);

  EXPECT_FALSE(
      sample.audioPresentationSourceComplete);
}

TEST(TestActiveAESinkPassthrough,
     RealisedPcmCarrierStripsInheritedIdentityWhenIntervalIsComposite)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer sample{};

  sample.pkt =
      MakeA66IdentityTestPcmPacket();

  sample.pkt->nb_samples = 480;
  sample.pkt->config.sample_rate = 48000;

  sample.audioSubmissionAuthority = authority;
  sample.audioSubmissionStreamId = 7;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence = 99;
  sample.audioSubmissionClass = 1;

  // No exact PCM interval: model mixing / GUI / sync contamination.
  EXPECT_FALSE(
      sample.HasExactPcmPresentationInterval());

  EXPECT_FALSE(
      sample.MintRealisedPcmMediaSubmission());

  EXPECT_FALSE(
      sample.audioSubmissionAuthority);

  EXPECT_EQ(
      sample.audioSubmissionStreamId,
      0U);

  EXPECT_EQ(
      sample.audioSubmissionGeneration,
      0U);

  EXPECT_EQ(
      sample.audioSubmissionSequence,
      0U);

  EXPECT_EQ(
      sample.audioSubmissionClass,
      0U);
}

TEST(TestActiveAESinkPassthrough,
     RevokeBeforeRealisedPcmHandoffPreventsCarrierMint)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer sample{};

  sample.pkt =
      MakeA66IdentityTestPcmPacket();

  sample.pkt->nb_samples = 480;
  sample.pkt->config.sample_rate = 48000;

  sample.audioSubmissionAuthority =
      authority;

  sample.audioSubmissionStreamId = 3;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence =
      authority->AllocateSequence();
  sample.audioSourceOrdinal =
      authority->AllocateSourceOrdinal();

  sample.audioSubmissionClass = 1;

  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 5000.0;
  sample.audioPresentationDurationMs = 10.0;
  sample.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      sample.SeedPcmPresentationIntervalFromSubmission());

  // Seek/reset/flush revokes the interval before final carrier handoff.
  authority->generation.fetch_add(
      1,
      std::memory_order_acq_rel);

  EXPECT_FALSE(
      sample.MintRealisedPcmMediaSubmission());

  EXPECT_FALSE(
      sample.audioSubmissionAuthority);

  EXPECT_EQ(
      sample.audioSubmissionGeneration,
      0U);

  EXPECT_EQ(
      sample.audioSubmissionSequence,
      0U);

  EXPECT_EQ(
      sample.audioSourceOrdinal,
      0U);

  EXPECT_EQ(
      sample.audioSubmissionClass,
      0U);

  EXPECT_FALSE(
      sample.HasExactPcmPresentationInterval());
}

TEST(TestActiveAESinkPassthrough,
     RealisedPcmMintRejectsEmptyCarrierWithoutConsumingSequence)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CSampleBuffer sample{};

  sample.pkt =
      MakeA66IdentityTestPcmPacket();

  sample.pkt->nb_samples = 0;
  sample.pkt->config.sample_rate = 48000;

  sample.audioSubmissionAuthority =
      authority;

  sample.audioSubmissionStreamId = 1;
  sample.audioSubmissionGeneration = 1;
  sample.audioSubmissionSequence =
      authority->AllocateSequence();
  sample.audioSourceOrdinal =
      authority->AllocateSourceOrdinal();

  sample.audioSubmissionClass = 1;

  sample.audioPresentationHasPts = true;
  sample.audioPresentationStartPtsMs = 100.0;
  sample.audioPresentationDurationMs = 10.0;
  sample.audioPresentationSourceComplete = true;

  ASSERT_TRUE(
      sample.SeedPcmPresentationIntervalFromSubmission());

  EXPECT_FALSE(
      sample.MintRealisedPcmMediaSubmission());

  // Only the original source submission consumed a sequence.
  EXPECT_EQ(
      authority->AllocateSequence(),
      2U);
}


// A6.6_02_PCM_RT_TRANSPORT

TEST(TestActiveAESinkPassthrough,
     PreparedLedgerAcceptsRealisedPcmAsNonCandidatePhysicalFact)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;

  span.beginFrame = 100;
  span.endFrame = 580;

  span.streamId = 1;
  span.generation = 1;
  span.sequence =
      authority->AllocateSequence();

  span.submissionClass = 1; // MEDIA
  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 480;
  span.carrierRate = 48000;

  span.presentation.hasPts = true;
  span.presentation.startPtsMs = 1000.0;
  span.presentation.durationMs = 10.0;

  // A6.6-02 proves physical transport only.
  //
  // PCM frontier eligibility is deliberately deferred to A6.6-03.
  span.presentation.presentationCandidate = false;

  ASSERT_TRUE(
      ledger.Append(span));

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          580);

  ASSERT_EQ(
      receipts.size(),
      1U);

  const auto& receipt =
      receipts.front();

  EXPECT_TRUE(
      receipt.IsMedia());

  EXPECT_TRUE(
      receipt.MatchesGeneration(
          authority->generation.load(
              std::memory_order_acquire)));

  EXPECT_EQ(
      receipt.streamId,
      1U);

  EXPECT_EQ(
      receipt.generation,
      1U);

  EXPECT_EQ(
      receipt.carrierBeginFrame,
      0U);

  EXPECT_EQ(
      receipt.carrierEndFrame,
      480U);

  EXPECT_EQ(
      receipt.totalCarrierFrames,
      480U);

  EXPECT_EQ(
      receipt.carrierRate,
      48000U);

  EXPECT_FALSE(
      receipt.presentation.presentationCandidate);
}


// A6.6_03A2_PRESENTATION_PROJECTION

TEST(TestActiveAESinkPassthrough,
     PhysicalReceiptMediaIntervalProjectionSeparatesPhysicalAndMediaTime)
{
  ActiveAE::PhysicalAudioReceipt receipt;

  receipt.epoch = 1;

  // This receipt crosses the first 480 physical frames.
  receipt.beginFrame = 1000;
  receipt.endFrame = 1480;

  receipt.streamId = 1;
  receipt.generation = 3;
  receipt.sequence = 10;
  receipt.submissionClass = 1;

  receipt.authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  receipt.carrierBeginFrame = 0;
  receipt.carrierEndFrame = 480;

  // Complete realised PCM carrier:
  //
  //   960 @ 48 kHz = 20 ms PHYSICAL
  //
  // but the exact processed MEDIA interval is 40 ms.
  receipt.totalCarrierFrames = 960;
  receipt.carrierRate = 48000;

  receipt.presentation.hasPts = true;
  receipt.presentation.startPtsMs = 1000.0;
  receipt.presentation.durationMs = 40.0;

  receipt.presentation.projection =
      ActiveAE::AudioPresentationProjection::
          MEDIA_INTERVAL_LINEAR;

  ASSERT_TRUE(
      receipt.IsValid());

  // Receipt slice = 480 / 48000 = 10 ms PHYSICAL.
  EXPECT_NEAR(
      receipt.PhysicalReceiptDurationMs(),
      10.0,
      1.0e-9);

  // Accepted carrier prefix = 50% of complete carrier.
  EXPECT_EQ(
      receipt.AcceptedCarrierFrames(),
      480U);

  // 50% of the exact 40 ms MEDIA interval = 20 ms MEDIA.
  EXPECT_NEAR(
      receipt.AcceptedMediaDurationMs(),
      20.0,
      1.0e-9);

  EXPECT_NEAR(
      receipt.AcceptedEndPtsMs(),
      1020.0,
      1.0e-9);

  // This is deliberately NOT the carrier-rate answer:
  // start + 10 physical ms would have been 1010 ms.
  EXPECT_NE(
      receipt.AcceptedEndPtsMs(),
      1010.0);
}

TEST(TestActiveAESinkPassthrough,
     PhysicalReceiptMediaProjectionUsesCompleteCarrierPrefixNotReceiptSlice)
{
  ActiveAE::PhysicalAudioReceipt receipt;

  receipt.epoch = 1;

  // Second physical receipt slice of one carrier.
  receipt.beginFrame = 5000;
  receipt.endFrame = 5240;

  receipt.streamId = 2;
  receipt.generation = 4;
  receipt.sequence = 11;
  receipt.submissionClass = 1;

  receipt.authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  receipt.carrierBeginFrame = 240;
  receipt.carrierEndFrame = 480;
  receipt.totalCarrierFrames = 960;
  receipt.carrierRate = 48000;

  receipt.presentation.hasPts = true;
  receipt.presentation.startPtsMs = 2000.0;
  receipt.presentation.durationMs = 40.0;

  receipt.presentation.projection =
      ActiveAE::AudioPresentationProjection::
          MEDIA_INTERVAL_LINEAR;

  ASSERT_TRUE(
      receipt.IsValid());

  // This individual receipt is only 5 ms physical.
  EXPECT_NEAR(
      receipt.PhysicalReceiptDurationMs(),
      5.0,
      1.0e-9);

  // But the physical head has crossed 480 / 960 = 50% of the
  // COMPLETE logical carrier, therefore 20 ms MEDIA.
  EXPECT_NEAR(
      receipt.AcceptedMediaDurationMs(),
      20.0,
      1.0e-9);

  EXPECT_NEAR(
      receipt.AcceptedEndPtsMs(),
      2020.0,
      1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     PhysicalReceiptProjectionNoneCannotManufactureMediaPts)
{
  ActiveAE::PhysicalAudioReceipt receipt;

  receipt.epoch = 1;
  receipt.beginFrame = 0;
  receipt.endFrame = 480;

  receipt.streamId = 3;
  receipt.generation = 5;
  receipt.sequence = 12;
  receipt.submissionClass = 1;

  receipt.authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  receipt.carrierBeginFrame = 0;
  receipt.carrierEndFrame = 480;
  receipt.totalCarrierFrames = 480;
  receipt.carrierRate = 48000;

  receipt.presentation.hasPts = true;
  receipt.presentation.startPtsMs = 3000.0;
  receipt.presentation.durationMs = 10.0;

  ASSERT_EQ(
      receipt.presentation.projection,
      ActiveAE::AudioPresentationProjection::NONE);

  ASSERT_TRUE(
      receipt.IsValid());

  EXPECT_NEAR(
      receipt.PhysicalReceiptDurationMs(),
      10.0,
      1.0e-9);

  EXPECT_DOUBLE_EQ(
      receipt.AcceptedMediaDurationMs(),
      0.0);

  EXPECT_DOUBLE_EQ(
      receipt.AcceptedEndPtsMs(),
      0.0);
}

TEST(TestActiveAESinkPassthrough,
     PreparedLedgerPreservesMediaProjectionWithoutGrantingCandidate)
{
  ActiveAE::PreparedAudioSpanLedger ledger;

  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PreparedAudioSpan span;

  span.epoch = 1;

  span.beginFrame = 100;
  span.endFrame = 1060;

  span.streamId = 4;
  span.generation = 1;
  span.sequence = 13;
  span.submissionClass = 1;

  span.authority = authority;

  span.carrierOffsetFrames = 0;
  span.totalCarrierFrames = 960;
  span.carrierRate = 48000;

  span.presentation.hasPts = true;
  span.presentation.startPtsMs = 4000.0;
  span.presentation.durationMs = 40.0;

  span.presentation.projection =
      ActiveAE::AudioPresentationProjection::
          MEDIA_INTERVAL_LINEAR;

  // Representation exists, but A6.6-03A2 still does NOT make PCM
  // presentation-authoritative.
  span.presentation.presentationCandidate = false;

  ASSERT_TRUE(
      ledger.Append(span));

  const auto receipts =
      ledger.ReconcilePhysicalCursor(
          1,
          580);

  ASSERT_EQ(
      receipts.size(),
      1U);

  const auto& receipt =
      receipts.front();

  EXPECT_EQ(
      receipt.presentation.projection,
      ActiveAE::AudioPresentationProjection::
          MEDIA_INTERVAL_LINEAR);

  EXPECT_FALSE(
      receipt.presentation.presentationCandidate);

  EXPECT_EQ(
      receipt.AcceptedCarrierFrames(),
      480U);

  EXPECT_NEAR(
      receipt.AcceptedMediaDurationMs(),
      20.0,
      1.0e-9);

  EXPECT_NEAR(
      receipt.AcceptedEndPtsMs(),
      4020.0,
      1.0e-9);
}


// A6.6_03A3A_POST_PHYSICAL_TIMELINE

namespace
{

std::shared_ptr<const ActiveAE::PhysicalOutputRealization> MakeA3bOutputRealization(
    std::uint64_t incarnation)
{
  auto realization = std::make_shared<ActiveAE::PhysicalOutputRealization>();
  realization->incarnation = incarnation;
  realization->backend = "A3B-TEST";
  realization->openedDevice = "a3b-test-device";
  realization->format.m_dataFormat = AE_FMT_FLOAT;
  realization->format.m_sampleRate = 48000;
  return realization;
}

ActiveAE::PhysicalAudioReceipt
MakeA66PostPhysicalReceipt(
    const std::shared_ptr<
        ActiveAE::AudioSubmissionAuthority>& authority,
    std::uint64_t absoluteBeginFrame,
    std::uint64_t absoluteEndFrame,
    std::uint64_t sequence,
    unsigned int carrierBeginFrame,
    unsigned int carrierEndFrame,
    unsigned int totalCarrierFrames,
    unsigned int carrierRate,
    double mediaStartPtsMs,
    double mediaDurationMs,
    ActiveAE::AudioPresentationProjection projection)
{
  ActiveAE::PhysicalAudioReceipt receipt;

  receipt.epoch = 1;

  receipt.beginFrame =
      absoluteBeginFrame;

  receipt.endFrame =
      absoluteEndFrame;

  receipt.streamId = 7;
  receipt.generation = 1;
  receipt.sequence = sequence;
  receipt.submissionClass = 1; // MEDIA

  receipt.authority =
      authority;

  receipt.carrierBeginFrame =
      carrierBeginFrame;

  receipt.carrierEndFrame =
      carrierEndFrame;

  receipt.totalCarrierFrames =
      totalCarrierFrames;

  receipt.carrierRate =
      carrierRate;

  receipt.presentation.hasPts = true;

  receipt.presentation.startPtsMs =
      mediaStartPtsMs;

  receipt.presentation.durationMs =
      mediaDurationMs;

  receipt.presentation.projection =
      projection;

  receipt.presentation.presentationCandidate =
      true;

  receipt.presentation.sourceSpan =
      {receipt.streamId, receipt.generation, 40, 42};

  return receipt;
}

ActiveAE::CEngineStats::AudioPresentationFrontier
MakeA66StatsFrontierFromReceipt(
    const ActiveAE::PhysicalAudioReceipt& receipt,
    double physicalDelaySeconds)
{
  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;

  frontier.valid = true;
  frontier.streamId = receipt.streamId;
  frontier.generation = receipt.generation;
  frontier.sequence = receipt.sequence;
  frontier.sourceSpan = receipt.presentation.sourceSpan;
  frontier.outputRealization = receipt.outputRealization;
  frontier.iecPacked = receipt.presentation.iecPacked;

  frontier.acceptedCarrierFrames =
      receipt.AcceptedCarrierFrames();

  frontier.totalCarrierFrames =
      receipt.totalCarrierFrames;

  frontier.carrierRate = receipt.carrierRate;

  frontier.sourceDurationMs =
      receipt.presentation.durationMs;

  frontier.acceptedEndPtsMs =
      receipt.AcceptedEndPtsMs();

  frontier.physicalDelay.SetDelay(
      physicalDelaySeconds);

  frontier.projection =
      receipt.presentation.projection;

  return frontier;
}

KODI::AUDIO::AudioSourceDescriptor MakeA66SourceDescriptor(
    std::int64_t selectedStreamUniqueId,
    std::int32_t codec)
{
  KODI::AUDIO::AudioSourceDescriptor descriptor;
  descriptor.selectedStream = {3, selectedStreamUniqueId};
  descriptor.codec = codec;
  return descriptor;
}

void RecordA66Source(
    const std::shared_ptr<ActiveAE::AudioSubmissionAuthority>& authority,
    std::uint64_t sourceOrdinal,
    std::int64_t selectedStreamUniqueId,
    std::int32_t codec)
{
  authority->RecordSourceDescriptor(
      7, 1, sourceOrdinal,
      MakeA66SourceDescriptor(selectedStreamUniqueId, codec));
}

TEST(TestActiveAESinkPassthrough,
     PresentationHeadLineageFollowsOlderPhysicalSpan)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  older.presentation.sourceSpan = {7, 1, 40, 40};
  older.outputRealization = MakeA3bOutputRealization(71);
  older.presentation.iecPacked = false;

  auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1020.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  newer.presentation.sourceSpan = {7, 1, 41, 42};
  newer.outputRealization = MakeA3bOutputRealization(72);
  newer.presentation.iecPacked = true;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, true);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(older));
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(newer));

  auto frontier = MakeA66StatsFrontierFromReceipt(newer, 0.015);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(result));

  EXPECT_NEAR(result.presentationHeadPtsMs, 1010.0, 0.25);
  EXPECT_EQ(result.sourceSpan.firstOrdinal, 40U);
  EXPECT_EQ(result.sourceSpan.lastOrdinal, 40U);
  EXPECT_EQ(result.sourceAuthority, authority);
  EXPECT_EQ(result.outputRealization, older.outputRealization);
  EXPECT_FALSE(result.iecPacked);
}

TEST(TestActiveAESinkPassthrough,
     PresentationHeadLineageUsesNewerSpanAtPhysicalBoundary)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  older.presentation.sourceSpan = {7, 1, 40, 40};
  older.outputRealization = MakeA3bOutputRealization(73);

  auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1020.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  newer.presentation.sourceSpan = {7, 1, 41, 42};
  newer.outputRealization = MakeA3bOutputRealization(74);
  newer.presentation.iecPacked = true;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, true);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(older));
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(newer));

  auto frontier = MakeA66StatsFrontierFromReceipt(newer, 0.010);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(result));

  EXPECT_NEAR(result.presentationHeadPtsMs, 1020.0, 0.25);
  EXPECT_EQ(result.sourceSpan.firstOrdinal, 41U);
  EXPECT_EQ(result.sourceSpan.lastOrdinal, 42U);
  EXPECT_EQ(result.sourceAuthority, authority);
  EXPECT_EQ(result.outputRealization, newer.outputRealization);
  EXPECT_TRUE(result.iecPacked);
}

TEST(TestActiveAESinkPassthrough,
     PhysicalRateHeadLineageFollowsOlderPhysicalSpan)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  older.presentation.sourceSpan = {7, 1, 50, 50};
  older.outputRealization = MakeA3bOutputRealization(75);

  auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1010.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  newer.presentation.sourceSpan = {7, 1, 51, 51};
  newer.outputRealization = MakeA3bOutputRealization(76);
  newer.presentation.iecPacked = true;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(older));
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(newer));

  auto frontier = MakeA66StatsFrontierFromReceipt(newer, 0.015);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(result));

  EXPECT_NEAR(result.presentationHeadPtsMs, 1005.0, 0.25);
  EXPECT_EQ(result.sourceSpan.firstOrdinal, 50U);
  EXPECT_EQ(result.sourceSpan.lastOrdinal, 50U);
  EXPECT_EQ(result.sourceAuthority, authority);
  EXPECT_EQ(result.outputRealization, older.outputRealization);
  EXPECT_FALSE(result.iecPacked);
}

TEST(TestActiveAESinkPassthrough,
     PhysicalRateFrontierRemainsValidWithoutSourceLineage)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();

  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 2000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  receipt.presentation.sourceSpan = {};

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));

  auto frontier = MakeA66StatsFrontierFromReceipt(receipt, 0.005);
  frontier.sourceSpan = {};
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(result));
  EXPECT_FALSE(result.sourceSpan.IsValid());
  EXPECT_EQ(result.sourceAuthority, authority);
  EXPECT_NEAR(result.presentationHeadPtsMs, 2005.0, 0.25);
}

TEST(TestActiveAESinkPassthrough,
     PresentedAudioSourceResolvesThroughProjectedAuthority)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  RecordA66Source(authority, 40, 7, 100);
  RecordA66Source(authority, 41, 8, 101);

  auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  older.presentation.sourceSpan = {7, 1, 40, 40};

  auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1020.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  newer.presentation.sourceSpan = {7, 1, 41, 41};

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, true);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(older));
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(newer));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(newer, 0.015)));

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));

  const auto source = stats.ResolvePresentedAudioSource(frontier);
  ASSERT_TRUE(source);
  EXPECT_EQ(source->coverage.streamId, frontier.sourceSpan.streamId);
  EXPECT_EQ(source->coverage.submissionGeneration,
            frontier.sourceSpan.submissionGeneration);
  EXPECT_EQ(source->coverage.firstOrdinal, frontier.sourceSpan.firstOrdinal);
  EXPECT_EQ(source->coverage.lastOrdinal, frontier.sourceSpan.lastOrdinal);
  EXPECT_EQ(source->descriptor.codec, 100);
  EXPECT_EQ(frontier.sourceAuthority, authority);

  auto transportSequenceVariant = frontier;
  transportSequenceVariant.sequence = 99;
  const auto sameSource =
      stats.ResolvePresentedAudioSource(transportSequenceVariant);
  ASSERT_TRUE(sameSource);
  EXPECT_EQ(sameSource->descriptor.codec, 100);
}

TEST(TestActiveAESinkPassthrough,
     PresentedAudioSourceDoesNotUseNewerAuthority)
{
  auto olderAuthority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  auto newerAuthority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  RecordA66Source(olderAuthority, 40, 7, 100);
  RecordA66Source(newerAuthority, 40, 7, 200);

  auto receipt = MakeA66PostPhysicalReceipt(
      olderAuthority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  receipt.presentation.sourceSpan =
      {receipt.streamId, receipt.generation, 40, 40};

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
  ASSERT_EQ(frontier.sourceAuthority, olderAuthority);

  const auto source = stats.ResolvePresentedAudioSource(frontier);
  ASSERT_TRUE(source);
  EXPECT_EQ(source->descriptor.codec, 100);
  EXPECT_NE(frontier.sourceAuthority, newerAuthority);
}

TEST(TestActiveAESinkPassthrough,
     PresentedAudioSourceFailsWithoutResolvedMetadata)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  const auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
  ASSERT_TRUE(frontier.sourceSpan.IsValid());
  ASSERT_TRUE(frontier.sourceAuthority);
  EXPECT_FALSE(stats.ResolvePresentedAudioSource(frontier));
}

TEST(TestActiveAESinkPassthrough,
     PresentedAudioSourceFailsAfterAuthorityRevocation)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  RecordA66Source(authority, 40, 7, 100);
  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  receipt.presentation.sourceSpan =
      {receipt.streamId, receipt.generation, 40, 40};

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  ActiveAE::CEngineStats::AudioPresentationFrontier frontier;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(frontier));
  ASSERT_TRUE(stats.ResolvePresentedAudioSource(frontier));

  authority->generation.fetch_add(1, std::memory_order_acq_rel);
  EXPECT_FALSE(stats.ResolvePresentedAudioSource(frontier));
}

TEST(TestActiveAESinkPassthrough,
     AudioPresentationInfoRequiresExactCurrentFrontier)
{
  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);

  KODI::AUDIO::AudioPresentationInfo info;
  EXPECT_FALSE(stats.GetAudioPresentationInfo(info));
}

TEST(TestActiveAESinkPassthrough,
     AudioPresentationInfoCopiesQualifiedHeadSource)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  RecordA66Source(authority, 40, 7, 100);

  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  receipt.presentation.sourceSpan =
      {receipt.streamId, receipt.generation, 40, 40};

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  EXPECT_NEAR(info.presentationHeadPtsMs, 1005.0, 0.25);
  ASSERT_TRUE(info.source);
  EXPECT_EQ(info.source->codec, 100);
  EXPECT_EQ(info.source->selectedStream.demuxerId, 3);
  EXPECT_EQ(info.source->selectedStream.uniqueId, 7);
}

TEST(TestActiveAESinkPassthrough,
     AudioPresentationInfoMayOmitUnavailableSourceMetadata)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  EXPECT_FALSE(info.source);
  EXPECT_FALSE(info.output);
  EXPECT_NEAR(info.presentationHeadPtsMs, 1005.0, 0.25);
}

TEST(TestActiveAESinkPassthrough, AudioPresentationInfoCopiesRealizedPcmOutput)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  auto realization = std::make_shared<ActiveAE::PhysicalOutputRealization>();
  realization->backend = "PCM-BACKEND";
  realization->openedDevice = "pcm-device";
  realization->format.m_dataFormat = AE_FMT_FLOAT;
  realization->format.m_sampleRate = 48000;
  realization->format.m_channelLayout += AE_CH_FL;
  realization->format.m_channelLayout += AE_CH_FR;
  realization->format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  receipt.outputRealization = realization;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.output);
  EXPECT_EQ(info.output->route, KODI::AUDIO::AudioOutputRoute::PCM);
  EXPECT_EQ(info.output->backend, "PCM-BACKEND");
  EXPECT_EQ(info.output->device, "pcm-device");
  EXPECT_EQ(info.output->sinkDataFormat, KODI::AUDIO::AudioOutputDataFormat::FLOAT);
  EXPECT_EQ(info.output->sinkSampleRate, 48000U);
  EXPECT_EQ(info.output->sinkChannelCount, 2U);
  ASSERT_TRUE(info.output->sinkChannelLayout);
  EXPECT_EQ(*info.output->sinkChannelLayout,
            CAEUtil::GetAVChannelMask(AE_CH_FL) | CAEUtil::GetAVChannelMask(AE_CH_FR));
  EXPECT_FALSE(info.output->encodedStreamType);
  EXPECT_FALSE(info.output->encodedSampleRate);
  EXPECT_FALSE(info.output->encodedChannelCount);
}

TEST(TestActiveAESinkPassthrough, AudioPresentationInfoOmitsEmptyPcmChannelLayout)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  auto realization = std::make_shared<ActiveAE::PhysicalOutputRealization>();
  realization->format.m_dataFormat = AE_FMT_FLOAT;
  realization->format.m_sampleRate = 48000;
  receipt.outputRealization = realization;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.output);
  EXPECT_EQ(info.output->route, KODI::AUDIO::AudioOutputRoute::PCM);
  EXPECT_EQ(info.output->sinkChannelCount, 0U);
  EXPECT_FALSE(info.output->sinkChannelLayout);
}

TEST(TestActiveAESinkPassthrough, AudioPresentationInfoCopiesRealizedRawOutput)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  auto realization = std::make_shared<ActiveAE::PhysicalOutputRealization>();
  realization->backend = "RAW-BACKEND";
  realization->openedDevice = "raw-device";
  realization->format.m_dataFormat = AE_FMT_RAW;
  realization->format.m_sampleRate = 48000;
  realization->format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  realization->format.m_streamInfo.m_sampleRate = 48000;
  realization->format.m_streamInfo.m_channels = 2;
  receipt.outputRealization = realization;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.output);
  EXPECT_EQ(info.output->route, KODI::AUDIO::AudioOutputRoute::RAW);
  EXPECT_EQ(info.output->sinkDataFormat, KODI::AUDIO::AudioOutputDataFormat::RAW);
  ASSERT_TRUE(info.output->encodedStreamType);
  EXPECT_EQ(*info.output->encodedStreamType,
            KODI::AUDIO::AudioOutputStreamType::AC3);
  EXPECT_EQ(info.output->encodedSampleRate, 48000U);
  EXPECT_EQ(info.output->encodedChannelCount, 2U);
  EXPECT_FALSE(info.output->sinkChannelLayout);
}

TEST(TestActiveAESinkPassthrough,
     AudioPresentationInfoCopiesIecPackedOutputWithPrecedence)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  auto realization = std::make_shared<ActiveAE::PhysicalOutputRealization>();
  realization->backend = "IEC-BACKEND";
  realization->openedDevice = "iec-device";
  realization->format.m_dataFormat = AE_FMT_FLOAT;
  realization->format.m_sampleRate = 192000;
  realization->format.m_channelLayout += AE_CH_FL;
  realization->format.m_channelLayout += AE_CH_FR;
  realization->format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  realization->format.m_streamInfo.m_sampleRate = 192000;
  realization->format.m_streamInfo.m_channels = 2;
  receipt.outputRealization = realization;
  receipt.presentation.iecPacked = true;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.output);
  EXPECT_EQ(info.output->route, KODI::AUDIO::AudioOutputRoute::IEC_PACKED);
  EXPECT_EQ(info.output->sinkDataFormat, KODI::AUDIO::AudioOutputDataFormat::FLOAT);
  EXPECT_EQ(info.output->encodedStreamType,
            std::optional<KODI::AUDIO::AudioOutputStreamType>{
                KODI::AUDIO::AudioOutputStreamType::TRUEHD});
  EXPECT_EQ(info.output->encodedSampleRate, 192000U);
  EXPECT_EQ(info.output->encodedChannelCount, 2U);
  EXPECT_FALSE(info.output->sinkChannelLayout);
}

TEST(TestActiveAESinkPassthrough,
     AudioPresentationInfoFollowsHeadInsteadOfNewestSubmission)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  RecordA66Source(authority, 40, 7, 100);
  RecordA66Source(authority, 41, 8, 101);

  auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  older.presentation.sourceSpan = {7, 1, 40, 40};
  older.outputRealization = MakeA3bOutputRealization(91);
  older.presentation.iecPacked = false;
  auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1020.0, 20.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  newer.presentation.sourceSpan = {7, 1, 41, 41};
  newer.outputRealization = MakeA3bOutputRealization(92);
  newer.presentation.iecPacked = true;

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, true);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(older));
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(newer));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(newer, 0.015)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.source);
  EXPECT_EQ(info.source->codec, 100);
  ASSERT_TRUE(info.output);
  EXPECT_EQ(info.output->route, KODI::AUDIO::AudioOutputRoute::PCM);
  EXPECT_EQ(info.output->backend, "A3B-TEST");

  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(newer, 0.005)));
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.source);
  EXPECT_EQ(info.source->codec, 101);
  ASSERT_TRUE(info.output);
  EXPECT_EQ(info.output->route, KODI::AUDIO::AudioOutputRoute::IEC_PACKED);
  EXPECT_EQ(info.output->backend, "A3B-TEST");
  EXPECT_NEAR(info.presentationHeadPtsMs, 1030.0, 0.25);
}

TEST(TestActiveAESinkPassthrough,
     AudioPresentationInfoInvalidatesOnSourceAuthorityRevoke)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  RecordA66Source(authority, 40, 7, 100);
  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 20.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  receipt.presentation.sourceSpan =
      {receipt.streamId, receipt.generation, 40, 40};

  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(
      MakeA66StatsFrontierFromReceipt(receipt, 0.005)));

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.source);

  authority->generation.fetch_add(1, std::memory_order_acq_rel);
  EXPECT_FALSE(stats.GetAudioPresentationInfo(info));
  EXPECT_FALSE(info.source);
  EXPECT_FALSE(info.output);
  EXPECT_DOUBLE_EQ(info.presentationHeadPtsMs, 0.0);
}

TEST(TestActiveAESinkPassthrough,
     PreparedPcmPhysicalChunksRetainLogicalCarrierLineage)
{
  ActiveAE::PreparedAudioSpan prepared;
  prepared.epoch = 1;
  prepared.beginFrame = 0;
  prepared.endFrame = 960;
  prepared.streamId = 7;
  prepared.generation = 1;
  prepared.sequence = 9001;
  prepared.submissionClass = 1;
  prepared.authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  prepared.carrierOffsetFrames = 0;
  prepared.totalCarrierFrames = 960;
  prepared.carrierRate = 48000;
  prepared.presentation.sourceSpan = {7, 1, 40, 42};

  ActiveAE::PreparedAudioSpanLedger ledger;
  ASSERT_TRUE(ledger.Append(prepared));

  const auto first = ledger.ReconcilePhysicalCursor(1, 480);
  ASSERT_EQ(first.size(), 1U);
  const auto second = ledger.ReconcilePhysicalCursor(1, 960);
  ASSERT_EQ(second.size(), 1U);

  EXPECT_EQ(first.front().presentation.sourceSpan.firstOrdinal, 40U);
  EXPECT_EQ(first.front().presentation.sourceSpan.lastOrdinal, 42U);
  EXPECT_EQ(second.front().presentation.sourceSpan.firstOrdinal, 40U);
  EXPECT_EQ(second.front().presentation.sourceSpan.lastOrdinal, 42U);
}

} // namespace

TEST(TestActiveAESinkPassthrough,
     LateOldGenerationReceiptAfterTopologyFlushCannotPublish)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  ActiveAE::CEngineStats stats;
  stats.Reset(48000, false);

  auto oldReceipt = MakeA66PostPhysicalReceipt(
      authority, 0, 1920, 1, 0, 1920, 1920, 48000, 5000.0, 40.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  oldReceipt.outputRealization = MakeA3bOutputRealization(81);
  oldReceipt.presentation.iecPacked = true;
  const auto oldFrontier = MakeA66StatsFrontierFromReceipt(oldReceipt, 0.005);

  // Incarnation A and generation G1 are retired independently. The old
  // physical fact may arrive later, but neither observation nor publication
  // can make it authoritative in the successor/G2 domain.
  EXPECT_EQ(authority->generation.fetch_add(1, std::memory_order_acq_rel), 1U);
  stats.RetirePhysicalSinkDomain();
  EXPECT_FALSE(stats.ObserveAudioPresentationPhysicalReceipt(oldReceipt));
  EXPECT_FALSE(stats.PublishAudioPresentationFrontier(oldFrontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier published;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(published));

  auto currentReceipt = oldReceipt;
  currentReceipt.epoch = 2;
  currentReceipt.generation = 2;
  currentReceipt.sequence = 2;
  currentReceipt.presentation.startPtsMs = 6000.0;
  currentReceipt.outputRealization = MakeA3bOutputRealization(82);
  currentReceipt.presentation.iecPacked = false;
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(currentReceipt));

  const auto currentFrontier =
      MakeA66StatsFrontierFromReceipt(currentReceipt, 0.005);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(currentFrontier));
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(published));
  EXPECT_EQ(published.generation, 2U);
  EXPECT_EQ(published.sequence, 2U);
  EXPECT_EQ(published.outputRealization, currentReceipt.outputRealization);
  EXPECT_FALSE(published.iecPacked);
}

TEST(TestActiveAESinkPassthrough, PhysicalSinkDomainRetirementInvalidatesDynamicDelay)
{
  CTestEngineStats stats;
  stats.Reset(48000, true);

  AEDelayStatus delay;
  delay.SetDelay(0.025);
  stats.UpdateSinkDelay(delay, 0);

  AEDelayStatus before;
  stats.GetDelay(before);
  ASSERT_TRUE(before.IsValid());

  stats.RetirePhysicalSinkDomain();

  AEDelayStatus after;
  stats.GetDelay(after);
  EXPECT_FALSE(after.IsValid());
}

TEST(TestActiveAESinkPassthrough, PhysicalSinkDomainRetirementClearsPresentationHistory)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  CTestEngineStats stats;
  stats.Reset(48000, false);

  auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 1920, 1, 0, 1920, 1920, 48000, 5000.0, 40.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  receipt.outputRealization = MakeA3bOutputRealization(83);
  receipt.presentation.iecPacked = true;
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  auto frontier = MakeA66StatsFrontierFromReceipt(receipt, 0.005);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier before;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(before));
  EXPECT_EQ(before.outputRealization, receipt.outputRealization);
  EXPECT_TRUE(before.iecPacked);

  KODI::AUDIO::AudioPresentationInfo info;
  ASSERT_TRUE(stats.GetAudioPresentationInfo(info));
  ASSERT_TRUE(info.output);

  stats.RetirePhysicalSinkDomain();

  ActiveAE::CEngineStats::AudioPresentationFrontier after;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(after));
  EXPECT_FALSE(stats.GetAudioPresentationInfo(info));
  EXPECT_FALSE(info.output);
}

TEST(TestActiveAESinkPassthrough,
     PhysicalSinkDomainRetirementDoesNotCreateDiscardBarrier)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  CTestEngineStats stats;
  stats.Reset(48000, false);
  stats.RetirePhysicalSinkDomain();

  const auto successor = MakeA66PostPhysicalReceipt(
      authority, 0, 1920, 1, 0, 1920, 1920, 48000, 5000.0, 40.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(successor));

  const auto frontier = MakeA66StatsFrontierFromReceipt(successor, 0.005);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;
  EXPECT_TRUE(stats.GetAudioPresentationFrontier(result));
}

TEST(TestActiveAESinkPassthrough,
     PhysicalSinkDomainRetirementPreservesExistingDiscardBarrier)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  CTestEngineStats stats;
  stats.Reset(48000, false);
  stats.InvalidateSinkDelay();
  stats.RetirePhysicalSinkDomain();

  const auto successor = MakeA66PostPhysicalReceipt(
      authority, 0, 1920, 1, 0, 1920, 1920, 48000, 5000.0, 40.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  EXPECT_FALSE(stats.ObserveAudioPresentationPhysicalReceipt(successor));

  stats.ConfirmAudioPresentationDiscard(true);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(successor));
  const auto frontier = MakeA66StatsFrontierFromReceipt(successor, 0.005);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;
  EXPECT_TRUE(stats.GetAudioPresentationFrontier(result));
}

TEST(TestActiveAESinkPassthrough,
     PhysicalSinkDomainRetirementPreservesLogicalSinkContract)
{
  CTestEngineStats stats;
  stats.Reset(192000, false);

  auto format = RawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  format.m_sampleRate = 192000;
  format.m_streamInfo.m_sampleRate = 192000;
  stats.SetCurrentSinkFormat(format);
  stats.SetSinkCacheTotal(7.5f);
  stats.SetSinkLatency(2.5f);
  stats.SetSinkNeedIec(true);
  stats.SetSuspended(true);
  AddSinkSamples(stats, 1);

  const auto beforeWater = stats.GetWaterLevel();
  const auto beforeMaxDelay = stats.GetMaxDelay();
  const auto beforeFormat = stats.GetCurrentSinkFormat();
  const auto beforeBuffered = stats.BufferedSamples();
  const auto beforeSampleRate = stats.SinkSampleRate();
  const auto beforeAvailable = stats.SinkAvailable();
  const auto beforePcm = stats.PcmOutput();
  const auto beforeCache = stats.SinkCacheTotal();
  const auto beforeLatency = stats.SinkLatency();
  const auto beforeNeedIec = stats.SinkNeedsIecPack();

  stats.RetirePhysicalSinkDomain();

  EXPECT_FLOAT_EQ(stats.GetWaterLevel(), beforeWater);
  EXPECT_FLOAT_EQ(stats.GetMaxDelay(), beforeMaxDelay);
  EXPECT_EQ(stats.GetCurrentSinkFormat().m_dataFormat, beforeFormat.m_dataFormat);
  EXPECT_EQ(stats.GetCurrentSinkFormat().m_sampleRate, beforeFormat.m_sampleRate);
  EXPECT_EQ(stats.BufferedSamples(), beforeBuffered);
  EXPECT_EQ(stats.SinkSampleRate(), beforeSampleRate);
  EXPECT_EQ(stats.SinkAvailable(), beforeAvailable);
  EXPECT_EQ(stats.PcmOutput(), beforePcm);
  EXPECT_FLOAT_EQ(stats.SinkCacheTotal(), beforeCache);
  EXPECT_FLOAT_EQ(stats.SinkLatency(), beforeLatency);
  EXPECT_EQ(stats.SinkNeedsIecPack(), beforeNeedIec);
  EXPECT_TRUE(stats.IsSuspended());
}

TEST(TestActiveAESinkPassthrough, RetireOldSinkDomainUsesPhysicalDomainRetirement)
{
  CEvent event;
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  CTestEngineStats stats;
  CTestActiveAESink sink(&event);
  sink.ConfigurePreparedPcmTransport(stats, 1200);
  sink.AddPreparedSpanForTest();
  ASSERT_FALSE(sink.PreparedLedgerEmptyForTest());

  AEDelayStatus delay;
  delay.SetDelay(0.025);
  stats.UpdateSinkDelay(delay, 0);

  const auto receipt = MakeA66PostPhysicalReceipt(
      authority, 0, 1920, 1, 0, 1920, 1920, 48000, 5000.0, 40.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));
  auto frontier = MakeA66StatsFrontierFromReceipt(receipt, 0.005);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

  sink.RetireOldSinkDomainForTest();

  EXPECT_TRUE(sink.PreparedLedgerEmptyForTest());
  AEDelayStatus retiredDelay;
  stats.GetDelay(retiredDelay);
  EXPECT_FALSE(retiredDelay.IsValid());
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(frontier));

  const auto successor = MakeA66PostPhysicalReceipt(
      authority, 1920, 3840, 2, 0, 1920, 1920, 48000, 5040.0, 40.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  EXPECT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(successor));
}


TEST(TestActiveAESinkPassthrough,
     StatsFrontierMediaIntervalUsesVariableRatioPhysicalHistory)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CEngineStats stats;

  stats.Reset(
      48000,
      false);

  const auto carrierA =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          960,
          1,
          0,
          960,
          960,
          48000,
          1000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  const auto carrierB =
      MakeA66PostPhysicalReceipt(
          authority,
          960,
          1920,
          2,
          0,
          960,
          960,
          48000,
          1040.0,
          10.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          carrierA));

  ASSERT_TRUE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          carrierB));

  const auto frontier =
      MakeA66StatsFrontierFromReceipt(
          carrierB,
          0.030);

  ASSERT_TRUE(
      stats.PublishAudioPresentationFrontier(
          frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;

  ASSERT_TRUE(
      stats.GetAudioPresentationFrontier(
          result));

  // 30 ms physical delay crosses from carrier B (10 ms MEDIA) into
  // carrier A (40 ms MEDIA), yielding MEDIA PTS 1020 ms.
  EXPECT_NEAR(
      result.presentationHeadPtsMs,
      1020.0,
      0.25);
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineLongSequenceRemainsBoundedWithoutDiagnostics)
{
  auto authority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  CTestEngineStats stats;
  stats.Reset(48000, false);

  constexpr std::uint64_t carrierCount = 10000;
  constexpr std::uint64_t carrierFrames = 960;
  constexpr double physicalDurationMs = 20.0;
  std::size_t maximumDepth = 0;
  double mediaPtsMs = 1000.0;

  for (std::uint64_t i = 0; i < carrierCount; ++i)
  {
    const double mediaDurationMs = i % 2 == 0 ? 40.0 : 10.0;
    const auto receipt = MakeA66PostPhysicalReceipt(
        authority, i * carrierFrames, (i + 1) * carrierFrames, i + 1, 0,
        carrierFrames, carrierFrames, 48000, mediaPtsMs, mediaDurationMs,
        ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);

    ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(receipt));

    const auto frontier = MakeA66StatsFrontierFromReceipt(
        receipt, i == 0 ? physicalDurationMs / 1000.0 : 0.04);

    // Publish is the semantic retirement boundary. No diagnostic frontier
    // read is used to keep this history bounded.
    ASSERT_TRUE(stats.PublishAudioPresentationFrontier(frontier));

    maximumDepth = std::max(maximumDepth,
                            stats.PresentationHistorySizeForTest());
    EXPECT_LE(stats.PresentationHistorySizeForTest(), 2U);
    EXPECT_LE(stats.PresentationHistoryCoverageForTest(), 60.0 + 1.0e-9);

    mediaPtsMs += mediaDurationMs;
  }

  EXPECT_EQ(maximumDepth, 2U);
  EXPECT_EQ(stats.PresentationHistorySizeForTest(), 2U);
  EXPECT_NEAR(stats.PresentationHistoryCoverageForTest(), 40.0, 1.0e-9);
}

TEST(TestActiveAESinkPassthrough,
     StatsFrontierPhysicalRatePreservesLegacyTrueHdResult)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CEngineStats stats;

  stats.Reset(
      192000,
      false);

  const auto trueHd =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          3840,
          1,
          0,
          3840,
          3840,
          192000,
          2000.0,
          20.0,
          ActiveAE::AudioPresentationProjection::
              PHYSICAL_RATE_LINEAR);

  ASSERT_TRUE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          trueHd));

  const auto frontier =
      MakeA66StatsFrontierFromReceipt(
          trueHd,
          0.005);

  ASSERT_TRUE(
      stats.PublishAudioPresentationFrontier(
          frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;

  ASSERT_TRUE(
      stats.GetAudioPresentationFrontier(
          result));

  EXPECT_NEAR(
      result.presentationHeadPtsMs,
      2015.0,
      0.25);
}


TEST(TestActiveAESinkPassthrough,
     ExpiredPhysicalFrontierReadPreservesTimelineForNextReceipt)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  CTestEngineStats stats;
  stats.Reset(48000, false);

  auto first = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  first.outputRealization = MakeA3bOutputRealization(101);

  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(first));
  auto firstFrontier = MakeA66StatsFrontierFromReceipt(first, 0.005);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(firstFrontier));

  ASSERT_EQ(stats.PresentationHistorySizeForTest(), 1U);
  const auto streamId = stats.PresentationHistoryStreamIdForTest();
  const auto generation = stats.PresentationHistoryGenerationForTest();
  const auto tailSequence = stats.PresentationHistoryTailSequenceForTest();

  stats.SetPresentationFrontierDelayForTest(0.0);

  ActiveAE::CEngineStats::AudioPresentationFrontier expired;
  EXPECT_FALSE(stats.GetAudioPresentationFrontier(expired));
  EXPECT_EQ(stats.PresentationHistorySizeForTest(), 1U);
  EXPECT_EQ(stats.PresentationHistoryStreamIdForTest(), streamId);
  EXPECT_EQ(stats.PresentationHistoryGenerationForTest(), generation);
  EXPECT_EQ(stats.PresentationHistoryTailSequenceForTest(), tailSequence);

  auto next = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1010.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  next.presentation.sourceSpan = {next.streamId, next.generation, 43, 43};
  next.outputRealization = MakeA3bOutputRealization(102);

  ASSERT_TRUE(stats.ObserveAudioPresentationPhysicalReceipt(next));
  EXPECT_EQ(stats.PresentationHistorySizeForTest(), 2U);

  auto nextFrontier = MakeA66StatsFrontierFromReceipt(next, 0.005);
  ASSERT_TRUE(stats.PublishAudioPresentationFrontier(nextFrontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier recovered;
  ASSERT_TRUE(stats.GetAudioPresentationFrontier(recovered));
  EXPECT_EQ(recovered.sequence, 2U);
  EXPECT_EQ(recovered.sourceSpan.firstOrdinal, 43U);
  EXPECT_EQ(recovered.sourceSpan.lastOrdinal, 43U);
  EXPECT_EQ(recovered.outputRealization, next.outputRealization);
}


TEST(TestActiveAESinkPassthrough,
     StatsFrontierMediaIntervalFailsClosedWithoutEnoughHistory)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CEngineStats stats;

  stats.Reset(
      48000,
      false);

  const auto carrier =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          960,
          1,
          0,
          960,
          960,
          48000,
          1000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          carrier));

  const auto frontier =
      MakeA66StatsFrontierFromReceipt(
          carrier,
          0.025);

  EXPECT_FALSE(
      stats.PublishAudioPresentationFrontier(
          frontier));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;

  EXPECT_FALSE(
      stats.GetAudioPresentationFrontier(
          result));
}


TEST(TestActiveAESinkPassthrough,
     StatsFrontierPhysicalDiscardClearsProjectionTimeline)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CEngineStats stats;

  stats.Reset(
      48000,
      false);

  const auto carrier =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          1920,
          1,
          0,
          1920,
          1920,
          48000,
          5000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          carrier));

  const auto frontier =
      MakeA66StatsFrontierFromReceipt(
          carrier,
          0.005);

  ASSERT_TRUE(
      stats.PublishAudioPresentationFrontier(
          frontier));

  stats.InvalidateSinkDelay();
  stats.ConfirmAudioPresentationDiscard(
      true);

  ActiveAE::CEngineStats::AudioPresentationFrontier result;

  EXPECT_FALSE(
      stats.GetAudioPresentationFrontier(
          result));

  EXPECT_FALSE(
      stats.PublishAudioPresentationFrontier(
          frontier));
}


TEST(TestActiveAESinkPassthrough,
     StatsFrontierNonMediaReceiptDestroysProjectionAuthority)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CEngineStats stats;

  stats.Reset(
      48000,
      false);

  const auto media =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          1920,
          1,
          0,
          1920,
          1920,
          48000,
          5000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          media));

  const auto frontier =
      MakeA66StatsFrontierFromReceipt(
          media,
          0.005);

  ASSERT_TRUE(
      stats.PublishAudioPresentationFrontier(
          frontier));

  auto nonMedia = media;

  nonMedia.sequence = 2;
  nonMedia.submissionClass = 2; // SYNC_MUTE
  nonMedia.presentation.presentationCandidate = false;
  nonMedia.presentation.projection =
      ActiveAE::AudioPresentationProjection::NONE;

  EXPECT_FALSE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          nonMedia));

  ActiveAE::CEngineStats::AudioPresentationFrontier result;

  EXPECT_FALSE(
      stats.GetAudioPresentationFrontier(
          result));

  EXPECT_FALSE(
      stats.PublishAudioPresentationFrontier(
          frontier));
}


TEST(TestActiveAESinkPassthrough,
     StatsFrontierGenerationRevokeCannotReuseProjectionHistory)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::CEngineStats stats;

  stats.Reset(
      48000,
      false);

  const auto media =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          1920,
          1,
          0,
          1920,
          1920,
          48000,
          5000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      stats.ObserveAudioPresentationPhysicalReceipt(
          media));

  const auto frontier =
      MakeA66StatsFrontierFromReceipt(
          media,
          0.005);

  ASSERT_TRUE(
      stats.PublishAudioPresentationFrontier(
          frontier));

  authority->generation.fetch_add(
      1,
      std::memory_order_acq_rel);

  ActiveAE::CEngineStats::AudioPresentationFrontier result;

  EXPECT_FALSE(
      stats.GetAudioPresentationFrontier(
          result));

  auto nextGenerationFrontier = frontier;

  nextGenerationFrontier.generation = 2;
  nextGenerationFrontier.sequence = 2;

  EXPECT_FALSE(
      stats.PublishAudioPresentationFrontier(
          nextGenerationFrontier));
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineMapsVariableRatiosAcrossCarrierBoundary)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PostPhysicalPresentationTimeline timeline;

  // Carrier A:
  //
  //   20 ms PHYSICAL
  //   40 ms MEDIA
  //
  // MEDIA [1000,1040)
  const auto carrierA =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          960,
          1,
          0,
          960,
          960,
          48000,
          1000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  // Carrier B:
  //
  //   20 ms PHYSICAL
  //   10 ms MEDIA
  //
  // MEDIA [1040,1050)
  const auto carrierB =
      MakeA66PostPhysicalReceipt(
          authority,
          960,
          1920,
          2,
          0,
          960,
          960,
          48000,
          1040.0,
          10.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      timeline.Append(carrierA));

  ASSERT_TRUE(
      timeline.Append(carrierB));

  ASSERT_EQ(
      timeline.Size(),
      2U);

  EXPECT_NEAR(
      timeline.PhysicalCoverageMs(),
      40.0,
      1.0e-9);

  ActiveAE::PresentationHeadProjection headProjection;

  // Physical delay = 30 ms.
  //
  // Walk backward:
  //
  //   all 20 physical ms of B
  //       -> 10 MEDIA ms
  //
  //   last 10 physical ms of A
  //       -> 20 MEDIA ms
  //
  // Tail MEDIA PTS = 1050.
  //
  // Exact presentation head:
  //
  //       1050 - 10 - 20 = 1020 ms
  ASSERT_TRUE(
      timeline.ProjectPresentationHead(
          30.0,
          headProjection));

  EXPECT_NEAR(
      headProjection.presentationHeadPtsMs,
      1020.0,
      1.0e-9);

  // Newest-carrier scalar projection would incorrectly yield:
  //
  //     1050 - (30 * 0.5) = 1035
  EXPECT_NE(
      headProjection.presentationHeadPtsMs,
      1035.0);
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelinePreservesTrueHdPhysicalRateMapping)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PostPhysicalPresentationTimeline timeline;

  // 3840 carrier frames @ 192 kHz = 20 ms.
  const auto receipt =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          3840,
          1,
          0,
          3840,
          3840,
          192000,
          2000.0,
          20.0,
          ActiveAE::AudioPresentationProjection::
              PHYSICAL_RATE_LINEAR);

  ASSERT_TRUE(
      timeline.Append(receipt));

  ActiveAE::PresentationHeadProjection headProjection;

  ASSERT_TRUE(
      timeline.ProjectPresentationHead(
          5.0,
          headProjection));

  EXPECT_NEAR(
      headProjection.presentationHeadPtsMs,
      2015.0,
      1.0e-9);
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineAllowsPhysicalRatePositiveMediaQuantisationGap)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  ActiveAE::PostPhysicalPresentationTimeline timeline;

  auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  older.presentation.sourceSpan = {7, 1, 60, 60};

  auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1011.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  newer.presentation.sourceSpan = {7, 1, 61, 61};

  ASSERT_TRUE(timeline.Append(older));
  ASSERT_TRUE(timeline.Append(newer));

  ASSERT_NE(timeline.Tail(), nullptr);
  EXPECT_DOUBLE_EQ(timeline.Tail()->mediaStartPtsMs, 1011.0);
  EXPECT_DOUBLE_EQ(timeline.Tail()->mediaEndPtsMs, 1021.0);

  ActiveAE::PresentationHeadProjection projection;
  ASSERT_TRUE(timeline.ProjectPresentationHead(5.0, projection));
  EXPECT_NEAR(projection.presentationHeadPtsMs, 1016.0, 1.0e-9);
  EXPECT_EQ(projection.sourceSpan.firstOrdinal, 61U);
  EXPECT_EQ(projection.sourceSpan.lastOrdinal, 61U);

  ASSERT_TRUE(timeline.ProjectPresentationHead(15.0, projection));
  EXPECT_NEAR(projection.presentationHeadPtsMs, 1005.0, 1.0e-9);
  EXPECT_EQ(projection.sourceSpan.firstOrdinal, 60U);
  EXPECT_EQ(projection.sourceSpan.lastOrdinal, 60U);
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineAllowsPhysicalRateNegativeMediaQuantisationOverlap)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  ActiveAE::PostPhysicalPresentationTimeline timeline;

  auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  older.presentation.sourceSpan = {7, 1, 70, 70};

  auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1009.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  newer.presentation.sourceSpan = {7, 1, 71, 71};

  ASSERT_TRUE(timeline.Append(older));
  ASSERT_TRUE(timeline.Append(newer));

  ASSERT_NE(timeline.Tail(), nullptr);
  EXPECT_DOUBLE_EQ(timeline.Tail()->mediaStartPtsMs, 1009.0);
  EXPECT_DOUBLE_EQ(timeline.Tail()->mediaEndPtsMs, 1019.0);

  ActiveAE::PresentationHeadProjection projection;
  ASSERT_TRUE(timeline.ProjectPresentationHead(5.0, projection));
  EXPECT_NEAR(projection.presentationHeadPtsMs, 1014.0, 1.0e-9);
  EXPECT_EQ(projection.sourceSpan.firstOrdinal, 71U);
  EXPECT_EQ(projection.sourceSpan.lastOrdinal, 71U);

  ASSERT_TRUE(timeline.ProjectPresentationHead(15.0, projection));
  EXPECT_NEAR(projection.presentationHeadPtsMs, 1005.0, 1.0e-9);
  EXPECT_EQ(projection.sourceSpan.firstOrdinal, 70U);
  EXPECT_EQ(projection.sourceSpan.lastOrdinal, 70U);
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineRejectsLargeMediaIntervalDiscontinuity)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  ActiveAE::PostPhysicalPresentationTimeline timeline;

  const auto older = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1100.0, 10.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);
  const auto newer = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1111.0, 10.0,
      ActiveAE::AudioPresentationProjection::MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(timeline.Append(older));
  EXPECT_FALSE(timeline.Append(newer));
  EXPECT_TRUE(timeline.Empty());
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineRejectsGenerationMismatch)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  ActiveAE::PostPhysicalPresentationTimeline timeline;

  const auto first = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  auto replacement = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 2, 0, 480, 480, 48000, 1010.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  replacement.generation = 2;

  ASSERT_TRUE(timeline.Append(first));
  EXPECT_FALSE(timeline.Append(replacement));
  EXPECT_TRUE(timeline.Empty());
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineRejectsAuthorityMismatch)
{
  auto firstAuthority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  auto replacementAuthority =
      std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  ActiveAE::PostPhysicalPresentationTimeline timeline;

  const auto first = MakeA66PostPhysicalReceipt(
      firstAuthority, 0, 480, 1, 0, 480, 480, 48000, 1000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  const auto replacement = MakeA66PostPhysicalReceipt(
      replacementAuthority, 480, 960, 2, 0, 480, 480, 48000, 1010.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  ASSERT_TRUE(timeline.Append(first));
  EXPECT_FALSE(timeline.Append(replacement));
  EXPECT_TRUE(timeline.Empty());
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineRejectsSequenceRegression)
{
  auto authority = std::make_shared<ActiveAE::AudioSubmissionAuthority>();
  ActiveAE::PostPhysicalPresentationTimeline timeline;

  const auto first = MakeA66PostPhysicalReceipt(
      authority, 0, 480, 2, 0, 480, 480, 48000, 1000.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);
  const auto replacement = MakeA66PostPhysicalReceipt(
      authority, 480, 960, 1, 0, 480, 480, 48000, 1010.0, 10.0,
      ActiveAE::AudioPresentationProjection::PHYSICAL_RATE_LINEAR);

  ASSERT_TRUE(timeline.Append(first));
  EXPECT_FALSE(timeline.Append(replacement));
  EXPECT_TRUE(timeline.Empty());
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineProjectsFragmentedCarrierExactly)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PostPhysicalPresentationTimeline timeline;

  // One 20 ms PHYSICAL carrier represents 40 ms MEDIA.
  //
  // First physical receipt:
  //   carrier [0,480)
  //
  // Second physical receipt:
  //   carrier [480,960)
  //
  // Both fragments share the same realised-carrier sequence.
  const auto first =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          480,
          1,
          0,
          480,
          960,
          48000,
          3000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  const auto second =
      MakeA66PostPhysicalReceipt(
          authority,
          480,
          960,
          1,
          480,
          960,
          960,
          48000,
          3000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      timeline.Append(first));

  ASSERT_TRUE(
      timeline.Append(second));

  ActiveAE::PresentationHeadProjection headProjection;

  // Tail is MEDIA 3040.
  //
  // 15 ms physical backward:
  //   10 ms through second receipt -> 20 MEDIA ms
  //    5 ms through first receipt  -> 10 MEDIA ms
  //
  // Head = 3010.
  ASSERT_TRUE(
      timeline.ProjectPresentationHead(
          15.0,
          headProjection));

  EXPECT_NEAR(
      headProjection.presentationHeadPtsMs,
      3010.0,
      1.0e-9);
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineFailsClosedWhenDelayExceedsHistory)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PostPhysicalPresentationTimeline timeline;

  const auto receipt =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          960,
          1,
          0,
          960,
          960,
          48000,
          4000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      timeline.Append(receipt));

  ASSERT_NEAR(
      timeline.PhysicalCoverageMs(),
      20.0,
      1.0e-9);

  ActiveAE::PresentationHeadProjection headProjection;
  headProjection.presentationHeadPtsMs = 12345.0;

  EXPECT_FALSE(
      timeline.ProjectPresentationHead(
          25.0,
          headProjection));

  EXPECT_DOUBLE_EQ(
      headProjection.presentationHeadPtsMs,
      0.0);
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelineDiscontinuityClearsOldAuthority)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PostPhysicalPresentationTimeline timeline;

  const auto first =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          960,
          1,
          0,
          960,
          960,
          48000,
          5000.0,
          20.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      timeline.Append(first));

  ASSERT_FALSE(
      timeline.Empty());

  auto discontinuous =
      MakeA66PostPhysicalReceipt(
          authority,
          1200, // physical gap: previous ended at 960
          2160,
          2,
          0,
          960,
          960,
          48000,
          5020.0,
          20.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  EXPECT_FALSE(
      timeline.Append(
          discontinuous));

  // Fail closed:
  // old physically-projected history may not remain authoritative
  // across an unknown physical interval.
  EXPECT_TRUE(
      timeline.Empty());
}


TEST(TestActiveAESinkPassthrough,
     PostPhysicalTimelinePrunesOnlyPlayedHistory)
{
  auto authority =
      std::make_shared<
          ActiveAE::AudioSubmissionAuthority>();

  ActiveAE::PostPhysicalPresentationTimeline timeline;

  const auto first =
      MakeA66PostPhysicalReceipt(
          authority,
          0,
          960,
          1,
          0,
          960,
          960,
          48000,
          6000.0,
          40.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  const auto second =
      MakeA66PostPhysicalReceipt(
          authority,
          960,
          1920,
          2,
          0,
          960,
          960,
          48000,
          6040.0,
          10.0,
          ActiveAE::AudioPresentationProjection::
              MEDIA_INTERVAL_LINEAR);

  ASSERT_TRUE(
      timeline.Append(first));

  ASSERT_TRUE(
      timeline.Append(second));

  // With only 10 ms physical delay behind the tail, presentation head
  // is inside the newest span. The older span is already behind playback.
  ASSERT_TRUE(
      timeline.PrunePlayedPrefix(
          10.0));

  EXPECT_EQ(
      timeline.Size(),
      1U);

  EXPECT_EQ(
      timeline.TailSequence(),
      2U);

  ActiveAE::PresentationHeadProjection headProjection;

  ASSERT_TRUE(
      timeline.ProjectPresentationHead(
          10.0,
          headProjection));

  // B maps 20 ms physical -> 10 ms MEDIA.
  //
  // Tail 6050 - 5 MEDIA = 6045.
  EXPECT_NEAR(
      headProjection.presentationHeadPtsMs,
      6045.0,
      1.0e-9);
}
