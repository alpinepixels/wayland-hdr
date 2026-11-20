/*
 *  Copyright (C) 2010-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AEStreamLifecycle.h"
#include "cores/AudioEngine/Engines/ActiveAE/AudioTransport.h"
#include "cores/AudioEngine/Engines/ActiveAE/PhysicalOutputRealization.h"

#include "cores/AudioEngine/AESinkFactory.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AESink.h"
#include "threads/Event.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "utils/ActorProtocol.h"

#include <memory>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

class CAEBitstreamPacker;

namespace ActiveAE
{
using namespace Actor;

class CEngineStats;

struct SinkConfig
{
  AEAudioFormat format;
  CEngineStats* stats{nullptr};
  std::string device;
  uint64_t requestId{0};
  AEStreamLifecycleRequest lifecycleRequest;
};

struct SinkReply
{
  AEAudioFormat format;
  const std::string* device;
  float cacheTotal;
  float latency;
  bool hasVolume;
};

enum class SinkTopologyDisposition
{
  RECOVERED,
  TRANSITIONING,
  FALLBACK,
};

struct SinkTopologyRequest
{
  std::uint64_t transactionId{0};
};

struct SinkTopologyResult
{
  std::uint64_t transactionId{0};
  SinkTopologyDisposition disposition{SinkTopologyDisposition::FALLBACK};
  std::string deviceName;
};

enum class PendingTransportCompletionDisposition
{
  NOT_COMPLETED,
  RETIRED,
  SINK_FAILED,
  REVOKED,
  TOPOLOGY_WAITING,
  TOPOLOGY_RECOVERED,
  TOPOLOGY_FAILED,
};

struct PendingTransportCompletionResult
{
  PendingTransportCompletionDisposition disposition{
      PendingTransportCompletionDisposition::NOT_COMPLETED};
  bool primaryMessageCompleted{false};
  bool deferredContinuationStarted{false};

  bool Retired() const
  {
    return disposition == PendingTransportCompletionDisposition::RETIRED;
  }

  bool SinkUsableForNextSample() const
  {
    return Retired() ||
           disposition == PendingTransportCompletionDisposition::TOPOLOGY_RECOVERED;
  }

  bool TopologyRecovered() const
  {
    return disposition == PendingTransportCompletionDisposition::TOPOLOGY_RECOVERED;
  }

  bool OwnsNextState() const
  {
    return disposition == PendingTransportCompletionDisposition::SINK_FAILED ||
           disposition == PendingTransportCompletionDisposition::REVOKED ||
           disposition == PendingTransportCompletionDisposition::TOPOLOGY_WAITING ||
           disposition == PendingTransportCompletionDisposition::TOPOLOGY_FAILED;
  }
};

class CSinkControlProtocol : public Protocol
{
public:
  CSinkControlProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    CONFIGURE,
    UNCONFIGURE,
    STREAMING,
    APPFOCUSED,
    RESERVE,
    VOLUME,
    FLUSH,
    TIMEOUT,
    SETSILENCETIMEOUT,
    SETNOISETYPE,
    TOPOLOGYCHANGE,
  };
  enum InSignal
  {
    ACC,
    ERR,
    // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
    TRANSIENT,
    STATS,
  };
};

class CSinkDataProtocol : public Protocol
{
public:
  CSinkDataProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    SAMPLE = 0,
    DRAIN,
  };
  enum InSignal
  {
    RETURNSAMPLE,
    ACC,
    TOPOLOGYRESULT,
  };
};

class CActiveAESink : private CThread
{
public:
  explicit CActiveAESink(CEvent *inMsgEvent);
  ~CActiveAESink();

  void EnumerateSinkList(bool force, std::string driver);
  void EnumerateOutputDevices(AEDeviceList &devices, bool passthrough);
  std::string ValidateOuputDevice(const std::string& device, bool passthrough) const;
  void Start();
  void Dispose();
  AEDeviceType GetDeviceType(const std::string &device);
  bool HasPassthroughDevice();
  bool SupportsFormat(const std::string &device, AEAudioFormat &format);
  bool DeviceExist(std::string driver, const std::string& device);
  bool NeedIecPack() const { return m_needIecPack; }
  CSinkControlProtocol m_controlPort;
  CSinkDataProtocol m_dataPort;

protected:
  enum class PendingTransportCompletionMode
  {
    NORMAL,
    TOPOLOGY_TRANSITION,
  };

  void OnStartup() override;
  void Process() override;
  void OnExit() override;
  void StateMachine(int signal, Protocol* port, Message* msg);
  void PrintSinks(std::string& driver);
  void GetDeviceFriendlyName(const std::string& device);
  void OpenSink();
  void CloseSink(bool drain = true);
  void ReturnBuffers();
  void ReturnPendingTransport();
  PendingTransportCompletionResult CompletePendingTransport(
      unsigned int delayMs,
      Message* dispatchOwnedMessage = nullptr,
      std::string* recoveredDevice = nullptr,
      PendingTransportCompletionMode mode = PendingTransportCompletionMode::NORMAL);
  bool RecoverSinkFromGone(std::string& deviceName);
  void RetireOldSinkDomain();
  void ReturnTopologyDeferredSample();
  void ProcessTopologyDeferredSample();
  bool IsMessageRetained(Message* message) const;
  void SendTopologyResult(std::uint64_t transactionId,
                          SinkTopologyDisposition disposition,
                          const std::string& deviceName = {});

  // A6.5_RT02B2B2_PHYSICAL_RECEIPT_RECONCILIATION
  //
  // Actor-side only. Reads the sink's independently published physical cursor
  // and reconciles it against immutable PREPARED ownership.
  void ReconcilePreparedPhysicalCursor();

  bool HasPendingTransport() const { return m_pendingTransport.has_value(); }
  void SetSilenceTimer();
  bool NeedIECPacking();
  void ResetPhysicalCarrierRealizationState();

  void PublishPhysicalOutputRealization();
  void RetirePhysicalOutputRealization();

  unsigned int OutputSamples(CSampleBuffer* samples);
  void SwapInit(CSampleBuffer* samples);

  void GenerateNoise();

  CEvent m_outMsgEvent;
  CEvent *m_inMsgEvent;
  int m_state;
  bool m_bStateMachineSelfTrigger{false};
  std::chrono::milliseconds m_extTimeout;
  std::chrono::minutes m_silenceTimeOut{std::chrono::minutes::zero()};
  bool m_extError;
  // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
  bool m_sinkOpenTransientTopology{false};
  std::chrono::milliseconds m_extSilenceTimeout;
  bool m_extAppFocused;
  bool m_extStreaming;
  bool m_extReserved{false};
  std::chrono::duration<double> m_reservedCacheTotal{};
  std::chrono::duration<double> m_reservedLatency{};
  XbmcThreads::EndTime<> m_extSilenceTimer;

  CSampleBuffer m_sampleOfSilence;
  enum
  {
    CHECK_SWAP,
    NEED_CONVERT,
    NEED_BYTESWAP,
    SKIP_SWAP,
  } m_swapState;

  std::string m_deviceFriendlyName;
  std::string m_device;
  mutable CCriticalSection m_sinkInfoLock;
  std::vector<AE::AESinkInfo> m_sinkInfoList;
  std::unique_ptr<IAESink> m_sink;
  AEAudioFormat m_sinkFormat, m_requestedFormat;
  CEngineStats *m_stats;
  float m_volume;
  int m_sinkLatency;
  std::unique_ptr<CAEBitstreamPacker> m_packer;
  bool m_needIecPack{false};
  bool m_streamNoise;

  std::uint64_t m_nextPhysicalOutputIncarnation{1};
  std::shared_ptr<const PhysicalOutputRealization> m_physicalOutputRealization;

  // The actor owns this record after it receives SAMPLE and until its exact
  // physical suffix has been accepted or explicitly cancelled.  The retained
  // message is the sole path that returns a pooled CSampleBuffer.
  struct RetainedPendingTransport : PendingAudioTransport
  {
    CSampleBuffer* samples{nullptr};
    Message* message{nullptr};
    // The idle-state pre-roll may itself be pending. The SAMPLE which caused
    // that pre-roll is deferred separately: it is not the owner of the
    // synthetic transport and must be submitted after pre-roll completion.
    Message* deferredMessage{nullptr};
    std::vector<uint8_t> packedData;
    bool iecPacked{false};
  };
  std::optional<RetainedPendingTransport> m_pendingTransport;
  std::optional<std::uint64_t> m_topologyWaitingTransactionId;
  bool m_topologyOldDomainRetired{false};
  Message* m_topologyDeferredMessage{nullptr};

  // PREPARED ownership survives CSampleBuffer return until the sink's
  // physical cursor proves exactly which carrier prefix crossed RT queueing.
  PreparedAudioSpanLedger m_preparedSpanLedger;
};

}
