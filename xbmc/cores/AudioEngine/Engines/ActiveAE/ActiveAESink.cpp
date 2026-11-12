/*
 *  Copyright (C) 2010-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAESink.h"

#include "ActiveAE.h"
#include "AudioDiagnostics.h"
#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Sinks/AESinkNULL.h"
#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "utils/EndianSwap.h"
#include "utils/FlightRecorder.h"
#include "utils/MemUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <bit>
#include <new> // for std::bad_alloc
#include <optional>
#include <sstream>

using namespace AE;
using namespace ActiveAE;
using namespace std::chrono_literals;

namespace
{
std::optional<AudioSourceOrdinalSpan> GetExactSourceOrdinalSpan(
    const CSampleBuffer& sample)
{
  if (sample.HasExactPcmPresentationInterval())
  {
    AudioSourceOrdinalSpan span{sample.pcmPresentationStreamId,
                                sample.pcmPresentationGeneration,
                                sample.pcmPresentationFirstSourceOrdinal,
                                sample.pcmPresentationLastSourceOrdinal};
    if (span.IsValid())
      return span;
  }

  if (sample.audioSubmissionClass == 1 &&
      sample.audioSubmissionAuthority)
  {
    AudioSourceOrdinalSpan span{sample.audioSubmissionStreamId,
                                sample.audioSubmissionGeneration,
                                sample.audioSourceOrdinal,
                                sample.audioSourceOrdinal};
    if (span.IsValid())
      return span;
  }

  return std::nullopt;
}

bool QualifiesExactIecPhysicalRate(
    bool isMedia,
    bool iecPacked,
    bool hasPts,
    bool sourceComplete,
    unsigned int sourceOffset,
    unsigned int sourceFrames,
    unsigned int ownedFrames,
    double sourceDurationMs,
    unsigned int totalFrames,
    unsigned int carrierRate,
    std::optional<unsigned int> acceptedFrames = std::nullopt)
{
  if (!isMedia || !iecPacked || !hasPts || !sourceComplete || sourceOffset != 0 ||
      sourceFrames == 0 || ownedFrames != sourceFrames || totalFrames == 0 ||
      carrierRate == 0 ||
      (acceptedFrames && (*acceptedFrames == 0 || *acceptedFrames > totalFrames)))
  {
    return false;
  }

  const double carrierDurationMs =
      static_cast<double>(totalFrames) * 1000.0 /
      static_cast<double>(carrierRate);
  const double durationToleranceMs =
      std::max(sourceDurationMs * 0.01, 0.25);

  return sourceDurationMs > 0.0 &&
         carrierDurationMs + durationToleranceMs >= sourceDurationMs &&
         sourceDurationMs + durationToleranceMs >= carrierDurationMs;
}
} // unnamed namespace

CActiveAESink::CActiveAESink(CEvent* inMsgEvent)
  : CThread("AESink"),
    m_controlPort("SinkControlPort", inMsgEvent, &m_outMsgEvent),
    m_dataPort("SinkDataPort", inMsgEvent, &m_outMsgEvent),
    m_sink(nullptr),
    m_packer(nullptr)
{
  m_inMsgEvent = inMsgEvent;
  m_stats = nullptr;
  m_volume = 0.0;
  m_streamNoise = true;
}

CActiveAESink::~CActiveAESink() = default;

void CActiveAESink::Start()
{
  if (!IsRunning())
  {
    Create();
    SetPriority(ThreadPriority::ABOVE_NORMAL);
  }
}

void CActiveAESink::Dispose()
{
  // A6.11: revoke retained transport and discard the receiver-owned physical
  // queue before joining the actor. This is a control transition, never EOF
  // drain, and bounded PipeWire transport cannot hold it behind capacity.
  if (IsRunning())
  {
    Message* reply = nullptr;
    if (m_controlPort.SendOutMessageSync(CSinkControlProtocol::FLUSH, &reply, 1s))
      reply->Release();
  }

  m_bStop = true;
  m_outMsgEvent.Set();
  StopThread();
  ReturnPendingTransport();
  m_controlPort.Purge();
  m_dataPort.Purge();

  CloseSink();

  m_sampleOfSilence.pkt.reset();

  m_packer.reset();

  CAESinkFactory::Cleanup();
}

AEDeviceType CActiveAESink::GetDeviceType(const std::string &device)
{
  std::unique_lock lock(m_sinkInfoLock);
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);

  for (auto itt = m_sinkInfoList.begin(); itt != m_sinkInfoList.end(); ++itt)
  {
    for (AEDeviceInfoList::iterator itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
    {
      CAEDeviceInfo& info = *itt2;
      if (info.m_deviceName == dev.name)
        return info.m_deviceType;
    }
  }
  return AE_DEVTYPE_PCM;
}

bool CActiveAESink::HasPassthroughDevice()
{
  std::unique_lock lock(m_sinkInfoLock);
  for (auto itt = m_sinkInfoList.begin(); itt != m_sinkInfoList.end(); ++itt)
  {
    for (AEDeviceInfoList::iterator itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
    {
      CAEDeviceInfo& info = *itt2;
      if (info.m_deviceType != AE_DEVTYPE_PCM && !info.m_streamTypes.empty())
        return true;
    }
  }
  return false;
}

bool CActiveAESink::SupportsFormat(const std::string &device, AEAudioFormat &format)
{
  std::unique_lock lock(m_sinkInfoLock);
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);

  for (auto itt = m_sinkInfoList.begin(); itt != m_sinkInfoList.end(); ++itt)
  {
    if (dev.driver == itt->m_sinkName)
    {
      for (auto itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
      {
        CAEDeviceInfo& info = *itt2;
        if (info.m_deviceName == dev.name)
        {
          bool isRaw = format.m_dataFormat == AE_FMT_RAW;
          bool formatExists = false;

          // PCM sample rate
          unsigned int samplerate = format.m_sampleRate;

          if (isRaw && info.m_wantsIECPassthrough)
          {
            switch (format.m_streamInfo.m_type)
            {
              case CAEStreamInfo::STREAM_TYPE_EAC3:
                samplerate = 192000;
                break;

              case CAEStreamInfo::STREAM_TYPE_TRUEHD:
                if (format.m_streamInfo.m_sampleRate == 48000 || format.m_streamInfo.m_sampleRate == 96000 || format.m_streamInfo.m_sampleRate == 192000)
                  samplerate = 192000;
                else
                  samplerate = 176400;
                break;

              case CAEStreamInfo::STREAM_TYPE_DTSHD:
              case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
                samplerate = 192000;
                break;

              default:
                break;
            }
            AEDataTypeList::iterator iit3;
            iit3 = find(info.m_streamTypes.begin(), info.m_streamTypes.end(), format.m_streamInfo.m_type);
            formatExists = (iit3 != info.m_streamTypes.end());
          }
          else if (isRaw && !info.m_wantsIECPassthrough)
          {
            samplerate = 48000;
            AEDataTypeList::iterator iit3;
            iit3 = find(info.m_streamTypes.begin(), info.m_streamTypes.end(), format.m_streamInfo.m_type);
            formatExists = (iit3 != info.m_streamTypes.end());
          }
          else // PCM case
          {
            AEDataFormatList::iterator itt3;
            itt3 = find(info.m_dataFormats.begin(), info.m_dataFormats.end(), format.m_dataFormat);
            formatExists = (itt3 != info.m_dataFormats.end());
          }

          // check if samplerate is available
          if (formatExists)
          {
            AESampleRateList::iterator itt4;
            itt4 = find(info.m_sampleRates.begin(), info.m_sampleRates.end(), samplerate);
            return itt4 != info.m_sampleRates.end();
          }
          else // format is not existent
          {
            return false;
          }
        }
      }
    }
  }
  return false;
}

bool CActiveAESink::NeedIECPacking()
{
  if (m_extReserved)
    return true;

  std::unique_lock lock(m_sinkInfoLock);
  const AESinkDevice dev = CAESinkFactory::ParseDevice(m_device);

  for (auto itt = m_sinkInfoList.begin(); itt != m_sinkInfoList.end(); ++itt)
  {
    if (dev.driver == itt->m_sinkName)
    {
      for (auto itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
      {
        CAEDeviceInfo& info = *itt2;
        if (info.m_deviceName == dev.name)
        {
          return info.m_wantsIECPassthrough;
        }
      }
    }
  }
  return true;
}

void CActiveAESink::ResetPhysicalCarrierRealizationState()
{
  if (m_needIecPack)
    m_packer = std::make_unique<CAEBitstreamPacker>();
  else
    m_packer.reset();

  m_swapState = CHECK_SWAP;
}

bool CActiveAESink::DeviceExist(std::string driver, const std::string& device)
{
  std::unique_lock lock(m_sinkInfoLock);
  if (driver.empty() && m_sink)
    driver = m_sink->GetName();

  for (const auto& itt : m_sinkInfoList)
  {
    if (itt.m_sinkName != driver)
      continue;

    for (const CAEDeviceInfo& info : itt.m_deviceInfoList)
    {
      if (info.m_deviceName == device)
        return true;
    }
  }
  return false;
}

enum SINK_STATES
{
  S_TOP = 0,                      // 0
  S_TOP_UNCONFIGURED,             // 1
  S_TOP_CONFIGURED,               // 2
  S_TOP_CONFIGURED_SUSPEND,       // 3
  S_TOP_CONFIGURED_IDLE,          // 4
  S_TOP_CONFIGURED_PLAY,          // 5
  S_TOP_CONFIGURED_SILENCE,       // 6
};

int SINK_parentStates[] = {
    -1,
    0, //TOP_UNCONFIGURED
    0, //TOP_CONFIGURED
    2, //TOP_CONFIGURED_SUSPEND
    2, //TOP_CONFIGURED_IDLE
    2, //TOP_CONFIGURED_PLAY
    2, //TOP_CONFIGURED_SILENCE
};

void CActiveAESink::StateMachine(int signal, Protocol *port, Message *msg)
{
  // A6.5_RT02B2B2_PHYSICAL_RECEIPT_RECONCILIATION
  //
  // Physical progress is observed on the actor side before the next state
  // transition. This never runs in PipeWire Process().
  ReconcilePreparedPhysicalCursor();

  if (port == &m_dataPort && signal == CSinkDataProtocol::SAMPLE &&
      m_topologyWaitingTransactionId)
  {
    if (!m_topologyDeferredMessage)
    {
      m_topologyDeferredMessage = msg;
      CLog::Log(LOGDEBUG,
                "AUDIOTOPOLOGY sample deferred while transaction={} awaits successor",
                *m_topologyWaitingTransactionId);
      return;
    }

    // Keep the convergence boundary bounded. A second SAMPLE cannot enter a
    // dead sink and is returned immediately; the first deferred SAMPLE remains
    // owned until the topology transaction succeeds or is cancelled.
    CSampleBuffer* samples = *((CSampleBuffer**)msg->data);
    msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
    return;
  }

  if (port == nullptr && m_pendingTransport && m_pendingTransport->IsRetryable())
  {
    // A6.5_ASYNC_COMPLETION_CONTINUATION
    //
    // A retained physical suffix completes outside the original SAMPLE actor
    // turn. Preserve the delay returned by the final bounded backend attempt
    // so terminal completion can execute the same continuation that the
    // synchronous SAMPLE path would have executed.
    const unsigned int delay = OutputSamples(nullptr);

    if (m_pendingTransport && m_pendingTransport->IsTerminal())
      // Asynchronous retained-suffix completion consumes the result through
      // its side effects; the actor is not deciding a caller continuation here.
      static_cast<void>(CompletePendingTransport(delay, msg));

    return;
  }

  // Once the old physical sink domain has been retired, topology convergence
  // is event-driven. In particular, an ordinary playback timeout must not
  // create synthetic transport against the dead/transitioning sink.
  if (port == nullptr && signal == CSinkControlProtocol::TIMEOUT &&
      m_topologyWaitingTransactionId)
  {
    return;
  }

  for (int state = m_state; ; state = SINK_parentStates[state])
  {
    switch (state)
    {
    case S_TOP: // TOP
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CSinkControlProtocol::CONFIGURE:
        {
          auto* payload =
              static_cast<
                  CPayloadWrap<SinkConfig>*>(
                      msg->payloadObj.get());

          SinkConfig* data =
              payload
                  ? payload->GetPlayload()
                  : nullptr;

          if (!data)
          {
            msg->Reply(
                CSinkControlProtocol::ERR);

            return;
          }

          const AEStreamLifecycleRequest
              lifecycleRequest =
                  data->lifecycleRequest;

          /*
           * A queued stale CONFIGURE has no physical authority.
           */
          if (lifecycleRequest.IsValid() &&
              lifecycleRequest.IsRevoked())
          {
            msg->Reply(
                CSinkControlProtocol::ERR);

            return;
          }

          m_requestedFormat =
              data->format;

          m_stats =
              data->stats;

          m_device =
              data->device;

          m_extError = false;
          m_extSilenceTimer.Set(0ms);
          m_extStreaming = false;

          ReturnBuffers();

          /*
           * OpenSink is receiver-owned physical work.
           */
          OpenSink();

          /*
           * Lifecycle may have changed while OpenSink ran. Contain that
           * physical result locally before replying.
           */
          if (lifecycleRequest.IsValid() &&
              lifecycleRequest.IsRevoked())
          {
            if (m_sink)
            {
              m_sink->Deinitialize();
              m_sink.reset();
              RetirePhysicalOutputRealization();
            }

            m_state =
                S_TOP_UNCONFIGURED;

            m_extTimeout = 0ms;

            msg->Reply(
                CSinkControlProtocol::ERR);

            return;
          }

          if (!m_extError)
          {
            SinkReply reply;
            reply.format =
                m_sinkFormat;
            reply.device = &m_device;
            //! @todo
            //! use max raw packet size, for now use max size of an IEC packed packet
            //! maxIECPpacket > maxRawPacket
            //! for raw packets frameSize is set to 1

            if (m_requestedFormat.m_dataFormat ==
                AE_FMT_RAW)
            {
              reply.format.m_frames =
                  61440;
            }

            reply.cacheTotal =
                m_sink->GetCacheTotal();

            reply.latency =
                m_sink->GetLatency();

            reply.hasVolume =
                m_sink->HasVolume();

            m_state =
                S_TOP_CONFIGURED_IDLE;

            m_extTimeout =
                10s;

            m_sinkLatency =
                static_cast<int64_t>(
                    reply.latency * 1000);

            msg->Reply(
                CSinkControlProtocol::ACC,
                &reply,
                sizeof(SinkReply));
          }
          else
          {
            m_state =
                S_TOP_UNCONFIGURED;

            if (m_sinkOpenTransientTopology)
            {
              CLog::Log(
                  LOGDEBUG,
                  "A7SINK configure-result request={} "
                  "result=transient-topology",
                  data->requestId);

              msg->Reply(
                  CSinkControlProtocol::TRANSIENT);
            }
            else
            {
              msg->Reply(
                  CSinkControlProtocol::ERR);
            }
          }

          return;
        }

        case CSinkControlProtocol::UNCONFIGURE:
          ReturnBuffers();
          CloseSink();
          m_state = S_TOP_UNCONFIGURED;
          msg->Reply(CSinkControlProtocol::ACC);
          return;

        case CSinkControlProtocol::FLUSH:
        {
          // A6_PHYSICAL_DISCARD
          //
          // FLUSH means obsolete presentation, not natural completion.
          ReturnBuffers();

          // A6_DELAY_STATUS_VALIDITY
          //
          // Any FLUSH invalidates physical timing authority even when this
          // control path was reached outside single-stream SFlushStream.
          //
          // A FLUSH can also arrive before CONFIGURE has bound CEngineStats.
          // In that lifecycle state there is no published sink timing to
          // invalidate. Never dereference the intentionally-null m_stats.
          if (m_stats)
          {
            m_stats->InvalidateSinkDelay();
          }
          else
          {
            CLog::Log(
                LOGDEBUG,
                "AUDIOFRONTIER timing-invalidate-skipped "
                "reason=no-stats lifecycle=pre-configure");
          }

          bool discarded = true;

          bool beforeValid = false;
          bool afterValid = false;

          double beforeDelayMs = 0.0;
          double afterDelayMs = 0.0;

          const char* sinkName = "none";

          if (m_sink)
          {
            sinkName = m_sink->GetName();

            AEDelayStatus beforeStatus;
            m_sink->GetDelay(beforeStatus);

            beforeValid =
                beforeStatus.IsValid();

            if (beforeValid)
            {
              beforeDelayMs =
                  beforeStatus.GetDelay() *
                  1000.0;
            }

            discarded =
                m_sink->Discard();

            // PipeWire discard advances the physical receipt epoch. Reconcile
            // immediately so obsolete PREPARED ownership cannot survive into
            // the next generation.
            ReconcilePreparedPhysicalCursor();

            AEDelayStatus afterStatus;
            m_sink->GetDelay(afterStatus);

            afterValid =
                afterStatus.IsValid();

            if (afterValid)
            {
              afterDelayMs =
                  afterStatus.GetDelay() *
                  1000.0;
            }
          }

          // A6_C1_FRONTIER_DISCARD_BARRIER
          //
          // SFlushStream revoked the logical generation first.  Only this
          // receiver-owned physical completion may reopen frontier
          // acquisition for the new generation.
          if (m_stats)
            m_stats->ConfirmAudioPresentationDiscard(discarded);

          CLog::Log(
              LOGDEBUG,
              "AUDIOFRONTIER physical-discard sink={} result={} "
              "beforeValid={} beforeDelayMs={:.6f} "
              "afterValid={} afterDelayMs={:.6f}",
              sinkName,
              discarded,
              beforeValid,
              beforeDelayMs,
              afterValid,
              afterDelayMs);

          msg->Reply(CSinkControlProtocol::ACC);
          return;
        }

        case CSinkControlProtocol::APPFOCUSED:
          m_extAppFocused = *(bool*)msg->data;
          SetSilenceTimer();
          m_extTimeout = 0ms;
          return;

        case CSinkControlProtocol::RESERVE:
        {
          const bool reserve = *reinterpret_cast<bool*>(msg->data);

          if (reserve != m_extReserved)
          {
            m_extReserved = reserve;

            ReturnPendingTransport();
            RetireOldSinkDomain();
            CloseSink(false);

            if (m_state == S_TOP_CONFIGURED_IDLE ||
                m_state == S_TOP_CONFIGURED_PLAY ||
                m_state == S_TOP_CONFIGURED_SILENCE)
            {
              m_state = S_TOP_CONFIGURED_SUSPEND;
              m_extTimeout = 0ms;
            }
          }

          msg->Reply(CSinkControlProtocol::ACC);
          return;
        }

        case CSinkControlProtocol::STREAMING:
          m_extStreaming = *(bool*)msg->data;
          return;

        case CSinkControlProtocol::SETSILENCETIMEOUT:
          m_silenceTimeOut = std::chrono::minutes(*reinterpret_cast<int*>(msg->data));
          return;

        case CSinkControlProtocol::SETNOISETYPE:
          m_streamNoise = *(bool*)msg->data;
          return;

        case CSinkControlProtocol::TOPOLOGYCHANGE:
        {
          auto* payload =
              static_cast<CPayloadWrap<SinkTopologyRequest>*>(msg->payloadObj.get());
          const auto* request = payload ? payload->GetPlayload() : nullptr;
          const std::uint64_t transactionId = request ? request->transactionId : 0;

          const AESinkTopologyStatus topology =
              m_sink ? m_sink->ProbeTopology() : AESinkTopologyStatus::NOT_APPLICABLE;
          if (topology == AESinkTopologyStatus::TRANSITIONING)
          {
            if (!m_topologyWaitingTransactionId)
            {
              m_topologyWaitingTransactionId = transactionId;
              if (m_pendingTransport)
              {
                m_pendingTransport->RequestTopologyRecovery();
                // The topology handler owns this completion disposition: this
                // path must retire the old domain and enter topology waiting.
                static_cast<void>(CompletePendingTransport(
                    0, nullptr, nullptr, PendingTransportCompletionMode::TOPOLOGY_TRANSITION));
              }
              else
              {
                RetireOldSinkDomain();
              }
              m_topologyOldDomainRetired = true;
              CLog::Log(LOGDEBUG,
                        "AUDIOTOPOLOGY sink transaction={} old-domain-retired waiting=true",
                        transactionId);
            }
            SendTopologyResult(transactionId, SinkTopologyDisposition::TRANSITIONING);
            return;
          }

          if (topology != AESinkTopologyStatus::REPLACED)
          {
            SendTopologyResult(transactionId, SinkTopologyDisposition::FALLBACK);
            return;
          }

          if (m_topologyWaitingTransactionId)
          {
            if (*m_topologyWaitingTransactionId != transactionId)
            {
              SendTopologyResult(transactionId, SinkTopologyDisposition::FALLBACK);
              return;
            }

            std::string successorDevice;
            if (RecoverSinkFromGone(successorDevice))
            {
              m_topologyWaitingTransactionId.reset();
              ProcessTopologyDeferredSample();
              SendTopologyResult(transactionId, SinkTopologyDisposition::RECOVERED,
                                 successorDevice);
            }
            else
            {
              ReturnTopologyDeferredSample();
              SendTopologyResult(transactionId, SinkTopologyDisposition::FALLBACK);
            }
            return;
          }

          if (m_pendingTransport)
          {
            // Topology replacement invalidates every old-domain pending
            // carrier, including a terminal synthetic owner which has not
            // yet passed through completion.
            m_pendingTransport->RequestTopologyRecovery();

            if (m_pendingTransport->IsTerminal())
            {
              std::string successorDevice;
              const auto completion =
                  CompletePendingTransport(0, nullptr, &successorDevice);
              if (completion.TopologyRecovered())
                SendTopologyResult(transactionId, SinkTopologyDisposition::RECOVERED,
                                   successorDevice);
              else
                SendTopologyResult(transactionId, SinkTopologyDisposition::FALLBACK);
            }
            return;
          }

          std::string successorDevice;
          if (RecoverSinkFromGone(successorDevice))
            SendTopologyResult(transactionId, SinkTopologyDisposition::RECOVERED,
                               successorDevice);
          else
            SendTopologyResult(transactionId, SinkTopologyDisposition::FALLBACK);
          return;
        }

        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::DRAIN:
          msg->Reply(CSinkDataProtocol::ACC);
          m_state = S_TOP_UNCONFIGURED;
          m_extTimeout = 0ms;
          return;
        default:
          break;
        }
      }
      {
        std::string portName = port == nullptr ? "timer" : port->portName;
        CLog::Log(LOGWARNING,
                  "CActiveAESink::{} - signal: {} form port: {} not handled for state: {}",
                  __FUNCTION__, signal, portName, m_state);
      }
      return;

    case S_TOP_UNCONFIGURED:
      if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          m_extTimeout = 1000ms;
          return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::SAMPLE:
          CSampleBuffer *samples;
          samples = *((CSampleBuffer**)msg->data);
          CThread::Sleep(std::chrono::milliseconds(1000 * samples->pkt->nb_samples /
                                                   samples->pkt->config.sample_rate));
          msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
          m_extTimeout = 0ms;
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CSinkControlProtocol::STREAMING:
          m_extStreaming = *(bool*)msg->data;
          SetSilenceTimer();
          if (!m_extSilenceTimer.IsTimePast())
          {
            m_state = S_TOP_CONFIGURED_SILENCE;
          }
          m_extTimeout = 0ms;
          return;
        case CSinkControlProtocol::VOLUME:
          m_volume = *(float*)msg->data;
          m_sink->SetVolume(m_volume);
          return;

        case CSinkControlProtocol::SETNOISETYPE:
        {
          bool streamNoise = *(bool*)msg->data;
          if (streamNoise != m_streamNoise)
          {
            m_streamNoise = streamNoise;
            GenerateNoise();
          }
        }
        return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::DRAIN:
          m_sink->Drain();
          msg->Reply(CSinkDataProtocol::ACC);
          m_state = S_TOP_CONFIGURED_IDLE;
          m_extTimeout = 10s;
          return;
        case CSinkDataProtocol::SAMPLE:
          CSampleBuffer *samples;
          unsigned int delay;
          samples = *((CSampleBuffer**)msg->data);
          delay = OutputSamples(samples);
          if (m_pendingTransport && !m_pendingTransport->IsTerminal())
          {
            // A data SAMPLE can be the message which follows a pending
            // synthetic idle pre-roll. It is not owned by that pre-roll:
            // retain it separately and submit its exact MEDIA payload only
            // after the synthetic transport has terminated.
            if (m_pendingTransport->samples == samples)
              m_pendingTransport->message = msg;
            else
            {
              if (m_pendingTransport->deferredMessage &&
                  m_pendingTransport->deferredMessage != msg)
              {
                CLog::Log(LOGERROR,
                          "AUDIOTRANSPORT invariant: deferred SAMPLE capacity exceeded");
                msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples,
                           sizeof(CSampleBuffer*));
                return;
              }
              m_pendingTransport->deferredMessage = msg;
            }
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
            return;
          }
          if (m_pendingTransport)
          {
            const bool callerOwnsPending = m_pendingTransport->samples == samples;
            if (m_pendingTransport->IsTerminal())
            {
              if (callerOwnsPending)
              {
                m_pendingTransport->message = msg;
                // The current dispatcher owns msg; completion only replies it.
                static_cast<void>(CompletePendingTransport(delay, msg));
              }
              else
              {
                // The terminal pending carrier is a different owner (most
                // commonly synthetic pre-roll). It must be completed without
                // attaching the caller's SAMPLE message to it. Replay the
                // exact caller message only after that foreign owner is gone.
                const auto completion = CompletePendingTransport(delay);
                if (completion.deferredContinuationStarted)
                {
                  if (m_pendingTransport)
                  {
                    if (m_pendingTransport->deferredMessage)
                    {
                      CLog::Log(LOGERROR,
                                "AUDIOTRANSPORT invariant: deferred SAMPLE capacity exceeded");
                      msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples,
                                 sizeof(CSampleBuffer*));
                    }
                    else
                    {
                      m_pendingTransport->deferredMessage = msg;
                      m_state = S_TOP_CONFIGURED_PLAY;
                      m_extTimeout = 0ms;
                      return;
                    }
                  }
                  else
                  {
                    m_state = S_TOP_CONFIGURED_PLAY;
                    m_extTimeout = 0ms;
                    m_bStateMachineSelfTrigger = true;
                  }
                }
                else if (completion.SinkUsableForNextSample() &&
                         !completion.OwnsNextState())
                {
                  m_state = S_TOP_CONFIGURED_PLAY;
                  m_extTimeout = 0ms;
                  m_bStateMachineSelfTrigger = true;
                }
                else
                {
                  msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples,
                             sizeof(CSampleBuffer*));
                }
              }
              return;
            }
          }
          msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
          if (m_extError)
          {
            m_sink->Deinitialize();
            m_sink.reset();
            RetirePhysicalOutputRealization();
            m_state = S_TOP_CONFIGURED_SUSPEND;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = std::chrono::milliseconds(delay / 2);
            m_extSilenceTimer.Set(m_extSilenceTimeout);
          }
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_SUSPEND:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CSinkControlProtocol::STREAMING:
          m_extStreaming = *(bool*)msg->data;
          SetSilenceTimer();
          m_extTimeout = 0ms;
          return;
        case CSinkControlProtocol::VOLUME:
          m_volume = *(float*)msg->data;
          return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::SAMPLE:
          m_extError = false;
          OpenSink();
          if (!m_extError)
          {
            OutputSamples(&m_sampleOfSilence);

            // A6.5_PRE_ROLL_OWNERSHIP
            //
            // The SAMPLE which caused a suspended sink to reopen is not owned
            // by the synthetic pre-roll. If that pre-roll still owns physical
            // transport, retain the exact caller message behind it and replay
            // it only after the synthetic owner reaches a terminal state.
            //
            // If the synthetic pre-roll completed synchronously, retire that
            // terminal owner before self-triggering this same SAMPLE. Leaving
            // a terminal synthetic m_pendingTransport installed would cause
            // OutputSamples() to reuse it and reply to the real SAMPLE without
            // ever physically submitting the real payload.
            if (m_pendingTransport && !m_pendingTransport->IsTerminal())
            {
              if (m_pendingTransport->deferredMessage &&
                  m_pendingTransport->deferredMessage != msg)
              {
                CLog::Log(LOGERROR,
                          "AUDIOTRANSPORT invariant: deferred SAMPLE capacity exceeded");
                CSampleBuffer* samples = *((CSampleBuffer**)msg->data);
                msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples,
                           sizeof(CSampleBuffer*));
                return;
              }
              m_pendingTransport->deferredMessage = msg;
              m_state = S_TOP_CONFIGURED_PLAY;
              m_extTimeout = 0ms;
              return;
            }

            if (m_pendingTransport)
              m_pendingTransport.reset();

            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
            m_bStateMachineSelfTrigger = true;
          }
          else
          {
            m_state = S_TOP_UNCONFIGURED;
          }
          return;
        case CSinkDataProtocol::DRAIN:
          msg->Reply(CSinkDataProtocol::ACC);
          return;
        default:
          break;
        }
      }
      else if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          m_extTimeout = 10s;
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_IDLE:
      if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::SAMPLE:
          OutputSamples(&m_sampleOfSilence);

          // A6.5_PRE_ROLL_OWNERSHIP
          //
          // A pending synthetic pre-roll owns only itself. Preserve the exact
          // SAMPLE which arrived behind it and replay that SAMPLE after
          // CompletePendingTransport() retires the synthetic owner. Do not
          // self-trigger a real SAMPLE through an outstanding pre-roll: that
          // would either retry without fresh capacity or let a just-completed
          // synthetic owner consume the real SAMPLE's reply path.
          if (m_pendingTransport && !m_pendingTransport->IsTerminal())
          {
            if (m_pendingTransport->deferredMessage &&
                m_pendingTransport->deferredMessage != msg)
            {
              CLog::Log(LOGERROR,
                        "AUDIOTRANSPORT invariant: deferred SAMPLE capacity exceeded");
              CSampleBuffer* samples = *((CSampleBuffer**)msg->data);
              msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples,
                         sizeof(CSampleBuffer*));
              return;
            }
            m_pendingTransport->deferredMessage = msg;
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
            return;
          }

          // A synchronously accepted idle pre-roll owns no caller message.
          // Retire it before replaying this same SAMPLE through the configured
          // state, where its real payload is submitted for itself.
          if (m_pendingTransport)
            m_pendingTransport.reset();

          m_state = S_TOP_CONFIGURED_PLAY;
          m_extTimeout = 0ms;
          m_bStateMachineSelfTrigger = true;
          return;
        default:
          break;
        }
      }
      else if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          m_sink->Deinitialize();
          m_sink.reset();
          RetirePhysicalOutputRealization();
          m_state = S_TOP_CONFIGURED_SUSPEND;
          m_extTimeout = 10s;
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_PLAY:
      if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          if (!m_extSilenceTimer.IsTimePast())
          {
            m_state = S_TOP_CONFIGURED_SILENCE;
            m_extTimeout = 0ms;
          }
          else
          {
            m_sink->Drain();
            m_state = S_TOP_CONFIGURED_IDLE;
            if (m_extAppFocused)
              m_extTimeout = 10s;
            else
              m_extTimeout = 0ms;
          }
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_SILENCE:
      if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
        {
          const unsigned int delay =
              OutputSamples(&m_sampleOfSilence);

          // A6.5_TERMINAL_PENDING_INVARIANT
          //
          // A synchronously completed synthetic carrier must not remain
          // installed in m_pendingTransport: Process() intentionally gates
          // the data port while any retained owner exists.
          if (m_pendingTransport &&
              m_pendingTransport->IsTerminal())
          {
            // This timeout owns no SAMPLE caller continuation; consume the
            // semantic result for its sink-side effects only.
            static_cast<void>(CompletePendingTransport(delay, msg));
            return;
          }

          if (m_extError)
          {
            if (m_sink)
            {
              m_sink->Deinitialize();
              m_sink.reset();
              RetirePhysicalOutputRealization();
            }

            m_state = S_TOP_CONFIGURED_SUSPEND;
            m_extTimeout = 0ms;
            return;
          }

          // A nonterminal synthetic operation remains the sole physical owner
          // and will be completed by the generic capacity-wake path.
          if (m_pendingTransport)
          {
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
            return;
          }

          m_state = S_TOP_CONFIGURED_PLAY;
          m_extTimeout = 0ms;
          return;
        }

        default:
          break;
        }
      }
      break;

    default: // we are in no state, should not happen
      CLog::Log(LOGERROR, "CActiveAESink::{} - no valid state: {}", __FUNCTION__, m_state);
      return;
    }
  } // for
}

void CActiveAESink::OnStartup()
{
  SetTask(ThreadTask::AUDIO);
}

void CActiveAESink::Process()
{
  Message *msg = nullptr;
  Protocol *port = nullptr;
  bool gotMsg;
  XbmcThreads::EndTime<> timer;

  m_state = S_TOP_UNCONFIGURED;
  m_extTimeout = 1000ms;
  m_bStateMachineSelfTrigger = false;
  m_extAppFocused = true;
  m_extReserved = false;

  while (!m_bStop)
  {
    gotMsg = false;
    timer.Set(m_extTimeout);

    if (m_bStateMachineSelfTrigger)
    {
      m_bStateMachineSelfTrigger = false;
      // self trigger state machine
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = nullptr;
      }
      continue;
    }
    // check control port
    else if (m_controlPort.ReceiveOutMessage(&msg))
    {
      gotMsg = true;
      port = &m_controlPort;
    }
    // check data port
    else if (!m_pendingTransport && m_dataPort.ReceiveOutMessage(&msg))
    {
      gotMsg = true;
      port = &m_dataPort;
    }

    if (gotMsg)
    {
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger &&
          !IsMessageRetained(msg))
      {
        msg->Release();
        msg = nullptr;
      }
      continue;
    }

    // A retained suffix is dormant until a control or fresh PipeWire capacity
    // event arrives. Topology convergence is likewise event-driven, but must
    // not retry the old sink domain or create synthetic timeout transport.
    const bool eventOnlyWait =
        m_topologyWaitingTransactionId.has_value() ||
        (m_pendingTransport && m_pendingTransport->IsRetryable());
    if (eventOnlyWait ? m_outMsgEvent.Wait() : m_outMsgEvent.Wait(m_extTimeout))
    {
      // A6.5_RT02B2B2_PHYSICAL_RECEIPT_RECONCILIATION
      //
      // PipeWire can physically queue an already-PREPARED carrier after the
      // caller's CSampleBuffer has been returned. Capacity/event wake therefore
      // remains a receipt-observation point even with no retained suffix.
      ReconcilePreparedPhysicalCursor();

      // A control message may have arrived between the port checks above and
      // the event wait. It must revoke/discard before a capacity wake can make
      // another physical attempt for the retained suffix.
      if (m_controlPort.ReceiveOutMessage(&msg))
      {
        StateMachine(msg->signal, &m_controlPort, msg);
        if (!m_bStateMachineSelfTrigger &&
            !IsMessageRetained(msg))
        {
          msg->Release();
          msg = nullptr;
        }
      }
      else if (m_pendingTransport && m_pendingTransport->IsRetryable())
      {
        // A port or PipeWire capacity edge woke us. With a retained suffix,
        // service one bounded attempt now rather than merely polling ports and
        // returning to wait. The pending path revalidates generation itself.
        msg = m_controlPort.GetMessage();
        msg->signal = CSinkControlProtocol::TIMEOUT;
        port = nullptr;
        StateMachine(msg->signal, port, msg);
        msg->Release();
        msg = nullptr;
      }
      else
      {
        m_extTimeout = timer.GetTimeLeft();
      }
      continue;
    }
    // time out
    else
    {
      msg = m_controlPort.GetMessage();
      msg->signal = CSinkControlProtocol::TIMEOUT;
      port = 0;
      // signal timeout to state machine
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = nullptr;
      }
    }
  }
}

void CActiveAESink::OnExit()
{
  ReturnPendingTransport();
  RevertTask();
}

void CActiveAESink::EnumerateSinkList(bool force, std::string driver)
{
  std::unique_lock lock(m_sinkInfoLock);
  if (!m_sinkInfoList.empty() && !force)
    return;

  if (!CAESinkFactory::HasSinks())
    return;

  std::vector<AE::AESinkInfo> tmpList(m_sinkInfoList);

  unsigned int c_retry = 4;
  m_sinkInfoList.clear();

  if (!driver.empty())
  {
    for (auto const& info : tmpList)
    {
      if (info.m_sinkName != driver)
        m_sinkInfoList.push_back(info);
    }
  }

  CAESinkFactory::EnumerateEx(m_sinkInfoList, false, driver);
  while (m_sinkInfoList.empty() && c_retry > 0)
  {
    CLog::Log(LOGINFO, "No Devices found - retry: {}", c_retry);
    CThread::Sleep(1500ms);
    c_retry--;
    // retry the enumeration
    CAESinkFactory::EnumerateEx(m_sinkInfoList, true, driver);
  }
  CLog::Log(LOGINFO, "Found {} Lists of Devices", m_sinkInfoList.size());
  PrintSinks(driver);
}

void CActiveAESink::PrintSinks(std::string& driver)
{
  for (auto itt = m_sinkInfoList.begin(); itt != m_sinkInfoList.end(); ++itt)
  {
    if (!driver.empty() && itt->m_sinkName != driver)
      continue;

    CLog::Log(LOGINFO, "Enumerated {} devices:", itt->m_sinkName);
    int count = 0;
    for (auto itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
    {
      CLog::Log(LOGINFO, "    Device {}", ++count);
      CAEDeviceInfo& info = *itt2;
      std::stringstream ss((std::string)info);
      std::string line;
      while(std::getline(ss, line, '\n'))
        CLog::Log(LOGINFO, "        {}", line);
    }
  }
}

std::string CActiveAESink::ValidateOuputDevice(const std::string& device, bool passthrough) const
{
  std::unique_lock lock(m_sinkInfoLock);
  if (m_sinkInfoList.empty())
    return {};

  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);

  // find exact match of deviceName in same driver
  if (!dev.driver.empty() && !dev.name.empty())
  {
    for (const auto& sink : m_sinkInfoList)
    {
      if (sink.m_sinkName != dev.driver)
        continue;

      for (const auto& d : sink.m_deviceInfoList)
      {
        if (!passthrough && d.m_onlyPassthrough)
          continue;

        if (d.m_deviceName == dev.name)
          return d.ToDeviceString(sink.m_sinkName);
      }
    }
  }

  // Passthrough is authorized only by the explicitly selected raw endpoint.
  // Canonicalize an unqualified Default when it exists, but never replace an
  // incapable or missing endpoint with a different enumerated device.
  if (passthrough)
  {
    if (dev.driver.empty() && dev.name == "Default")
    {
      for (const auto& sink : m_sinkInfoList)
      {
        for (const auto& d : sink.m_deviceInfoList)
        {
          if (d.m_deviceName == dev.name)
            return d.ToDeviceString(sink.m_sinkName);
        }
      }
    }
    return {};
  }

  // find same friendly name on other device in same driver
  if (!dev.driver.empty() && !dev.friendlyName.empty())
  {
    for (const auto& sink : m_sinkInfoList)
    {
      if (sink.m_sinkName != dev.driver)
        continue;

      for (const auto& d : sink.m_deviceInfoList)
      {
        if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
          continue;

        if (!passthrough && d.m_onlyPassthrough)
          continue;

        if (d.GetFriendlyName() == dev.friendlyName)
          return d.ToDeviceString(sink.m_sinkName);
      }
    }
  }

  std::string firstDevice;

  // find default device of same driver or first device of same driver
  if (!dev.driver.empty())
  {
    for (const auto& sink : m_sinkInfoList)
    {
      if (sink.m_sinkName != dev.driver)
        continue;

      for (const auto& d : sink.m_deviceInfoList)
      {
        if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
          continue;

        if (!passthrough && d.m_onlyPassthrough)
          continue;

        if (firstDevice.empty())
          firstDevice = d.ToDeviceString(sink.m_sinkName);

        if (d.m_deviceName.find("default") != std::string::npos)
          return d.ToDeviceString(sink.m_sinkName);
      }

      if (!firstDevice.empty())
        break;
    }
  }

  // return first device of same driver
  if (!firstDevice.empty())
    return firstDevice;

  firstDevice.clear();

  // find the default of any driver or first of any driver
  for (const auto& sink : m_sinkInfoList)
  {
    for (const auto& d : sink.m_deviceInfoList)
    {
      if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
        continue;

      if (!passthrough && d.m_onlyPassthrough)
        continue;

      if (firstDevice.empty())
        firstDevice = d.ToDeviceString(sink.m_sinkName);

      if (d.m_deviceName.find("default") != std::string::npos)
        return d.ToDeviceString(sink.m_sinkName);
    }
  }

  // return first device of any driver or empty
  return firstDevice;
}

void CActiveAESink::EnumerateOutputDevices(AEDeviceList &devices, bool passthrough)
{
  EnumerateSinkList(false, "");
  std::unique_lock lock(m_sinkInfoLock);

  for (auto itt = m_sinkInfoList.begin(); itt != m_sinkInfoList.end(); ++itt)
  {
    AESinkInfo sinkInfo = *itt;
    for (AEDeviceInfoList::iterator itt2 = sinkInfo.m_deviceInfoList.begin(); itt2 != sinkInfo.m_deviceInfoList.end(); ++itt2)
    {
      const CAEDeviceInfo& devInfo = *itt2;
      if (passthrough && devInfo.m_deviceType == AE_DEVTYPE_PCM)
        continue;

      // filters devices that should not be shown in the list
      // of AUDIO DEVICES or AUDIO PASSTHROUGH DEVICES
      // according to the capabilities informed by each sink
      if (devInfo.m_onlyPassthrough && !passthrough)
        continue;

      if (devInfo.m_onlyPCM && passthrough)
        continue;

      const std::string device = devInfo.ToDeviceString(sinkInfo.m_sinkName);

      std::stringstream ss;

      /* add the sink name if we have more then one sink type */
      if (m_sinkInfoList.size() > 1)
        ss << sinkInfo.m_sinkName << ": ";

      ss << devInfo.m_displayName;
      if (!devInfo.m_displayNameExtra.empty())
        ss << ", " << devInfo.m_displayNameExtra;

      devices.emplace_back(ss.str(), device);
    }
  }
}

void CActiveAESink::GetDeviceFriendlyName(const std::string& device)
{
  std::unique_lock lock(m_sinkInfoLock);
  m_deviceFriendlyName = "Device not found";
  /* Match the device and find its friendly name */
  for (auto itt = m_sinkInfoList.begin(); itt != m_sinkInfoList.end(); ++itt)
  {
    AESinkInfo sinkInfo = *itt;
    for (AEDeviceInfoList::iterator itt2 = sinkInfo.m_deviceInfoList.begin(); itt2 != sinkInfo.m_deviceInfoList.end(); ++itt2)
    {
      CAEDeviceInfo& devInfo = *itt2;
      if (devInfo.m_deviceName == device)
      {
        m_deviceFriendlyName = devInfo.m_displayName;
        break;
      }
    }
  }
}

void CActiveAESink::OpenSink()
{
  // A new open attempt invalidates the previous physical output domain. A
  // realization is published again only after the new sink has initialized.
  RetirePhysicalOutputRealization();

  // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
  m_sinkOpenTransientTopology = false;
  // A sink recreation is a new physical-receipt domain.
  m_preparedSpanLedger.Clear();

  // A6.6_03A3B2B_SINK_HANDOFF
  //
  // A recreated sink is a new physical presentation domain.
  // Post-physical MEDIA projection history may never bridge it.
  if (m_stats)
    m_stats->ClearAudioPresentationPhysicalHistory();

  bool passthrough = (m_requestedFormat.m_dataFormat == AE_FMT_RAW);

  AESinkDevice dev = CAESinkFactory::ParseDevice(m_device);

  if (dev.driver.empty() && m_sink)
    dev.driver = m_sink->GetName();

  m_needIecPack = passthrough && NeedIECPacking();
  if (m_needIecPack)
  {
    m_requestedFormat.m_sampleRate = CAEBitstreamPacker::GetOutputRate(m_requestedFormat.m_streamInfo);
    m_requestedFormat.m_channelLayout = CAEBitstreamPacker::GetOutputChannelMap(m_requestedFormat.m_streamInfo);
  }
  ResetPhysicalCarrierRealizationState();

  CLog::LogF(LOGINFO, "initialize sink");

  CloseSink();

  // get the display name of the device
  GetDeviceFriendlyName(dev.name);

  // if we already have a driver, prepend it to the device string
  std::string device = dev.driver.empty() ? dev.name : dev.driver + ":" + dev.name;

  // WARNING: this changes format and does not use passthrough
  m_sinkFormat = m_requestedFormat;
  std::string openedDeviceName;

  if (m_extReserved)
  {
    CLog::LogF(LOGDEBUG, "device {} is reserved, discarding output", device);

    auto nullSink =
        std::make_unique<CAESinkNULL>(
            m_reservedCacheTotal,
            m_reservedLatency);

    if (nullSink->Initialize(m_sinkFormat, device))
      m_sink = std::move(nullSink);
  }
  else
  {
    CLog::Log(
        LOGDEBUG,
        "CActiveAESink::OpenSink - trying to open device {}",
        device);

    auto createResult =
        CAESinkFactory::CreateWithResult(
            device,
            m_sinkFormat);

    m_sinkOpenTransientTopology =
        createResult.status ==
        AESinkCreateStatus::TRANSIENT_TOPOLOGY;

    openedDeviceName = createResult.openedDevice;
    m_sink = std::move(createResult.sink);

    std::optional<AESinkDevice> fallback;

    if (!passthrough &&
        !m_sink &&
        !m_sinkOpenTransientTopology)
    {
      std::unique_lock lock(m_sinkInfoLock);

      if (!m_sinkInfoList.empty() &&
          !m_sinkInfoList.front().m_deviceInfoList.empty())
      {
        fallback =
            AESinkDevice{
                m_sinkInfoList.front().m_sinkName,
                m_sinkInfoList.front().m_deviceInfoList.front().m_deviceName,
                {}};
      }
    }

    if (fallback.has_value())
    {
      dev = *fallback;

      GetDeviceFriendlyName(dev.name);

      device =
          dev.driver.empty()
              ? dev.name
              : dev.driver + ":" + dev.name;

      m_sinkFormat = m_requestedFormat;

      CLog::Log(
          LOGDEBUG,
          "CActiveAESink::OpenSink - trying to open fallback device {}",
          device);

      createResult =
          CAESinkFactory::CreateWithResult(
              device,
              m_sinkFormat);

      m_sinkOpenTransientTopology =
          createResult.status ==
          AESinkCreateStatus::TRANSIENT_TOPOLOGY;

      openedDeviceName = createResult.openedDevice;
      m_sink = std::move(createResult.sink);
    }
  }

  if (!m_sink)
  {
    if (m_sinkOpenTransientTopology)
    {
      CLog::Log(
          LOGWARNING,
          "A7SINK transient-topology physical activation deferred "
          "device={} format={}",
          device,
          passthrough ? "RAW" : "PCM");
    }
    else
    {
      CLog::Log(
          LOGERROR,
          "CActiveAESink::OpenSink - no sink was returned");
    }

    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(m_sinkOpenTransientTopology),
        static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_SINK_OPEN),
        {static_cast<uint64_t>(m_requestedFormat.m_dataFormat),
         static_cast<uint64_t>(m_requestedFormat.m_sampleRate),
         static_cast<uint64_t>(m_requestedFormat.m_channelLayout.Count()),
         static_cast<uint64_t>(m_requestedFormat.m_streamInfo.m_type),
         static_cast<uint64_t>(passthrough),
         static_cast<uint64_t>(m_sinkOpenTransientTopology),
         static_cast<uint64_t>(m_extReserved), 0, 0, 0, 0, 0});
    m_extError = true;
    return;
  }

  // Bounded-capacity sinks signal this actor when their Process callback
  // advertises capacity. The signal is only a retry hint; generation is still
  // revalidated immediately before every physical write.
  m_sink->SetTransportWakeup(&m_outMsgEvent);
  m_device = !openedDeviceName.empty() ? openedDeviceName : device;
  const AESinkDevice openedDevice = CAESinkFactory::ParseDevice(m_device);
  GetDeviceFriendlyName(openedDevice.name);

  m_sink->SetVolume(m_volume);

#ifdef WORDS_BIGENDIAN
  if (m_sinkFormat.m_dataFormat == AE_FMT_S16BE)
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
  else if (m_sinkFormat.m_dataFormat == AE_FMT_S32BE)
    m_sinkFormat.m_dataFormat = AE_FMT_S32NE;
#else
  if (m_sinkFormat.m_dataFormat == AE_FMT_S16LE)
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
  else if (m_sinkFormat.m_dataFormat == AE_FMT_S32LE)
    m_sinkFormat.m_dataFormat = AE_FMT_S32NE;
#endif

  if (!m_extReserved)
  {
    m_reservedCacheTotal = std::chrono::duration<double>(m_sink->GetCacheTotal());
    m_reservedLatency = std::chrono::duration<double>(m_sink->GetLatency());
  }

  CLog::LogF(LOGDEBUG, "{} Initialized:", m_sink->GetName());
  CLog::Log(LOGDEBUG, "  Output Device : {}", m_deviceFriendlyName);
  CLog::Log(LOGDEBUG, "  Sample Rate   : {}", m_sinkFormat.m_sampleRate);
  CLog::Log(LOGDEBUG, "  Sample Format : {}", CAEUtil::DataFormatToStr(m_sinkFormat.m_dataFormat));
  CLog::Log(LOGDEBUG, "  Channel Count : {}", m_sinkFormat.m_channelLayout.Count());
  CLog::Log(LOGDEBUG, "  Channel Layout: {}", ((std::string)m_sinkFormat.m_channelLayout));
  CLog::Log(LOGDEBUG, "  Frames        : {}", m_sinkFormat.m_frames);
  CLog::Log(LOGDEBUG, "  Frame Size    : {}", m_sinkFormat.m_frameSize);

  // init sample of silence
  SampleConfig config;
  config.fmt = CAEUtil::GetAVSampleFormat(m_sinkFormat.m_dataFormat);
  config.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_sinkFormat.m_dataFormat);
  config.dither_bits = CAEUtil::DataFormatToDitherBits(m_sinkFormat.m_dataFormat);
  config.channel_layout = CAEUtil::GetAVChannelLayout(m_sinkFormat.m_channelLayout);
  config.channels = m_sinkFormat.m_channelLayout.Count();
  config.sample_rate = m_sinkFormat.m_sampleRate;

  // init sample of silence/noise
  m_sampleOfSilence.pkt = std::make_unique<CSoundPacket>(config, m_sinkFormat.m_frames);
  m_sampleOfSilence.pkt->nb_samples = m_sampleOfSilence.pkt->max_nb_samples;
  if (!passthrough)
    GenerateNoise();
  else
  {
    m_sampleOfSilence.pkt->nb_samples = 0;
    m_sampleOfSilence.pkt->pause_burst_ms = m_sinkFormat.m_streamInfo.GetDuration();
  }

  PublishPhysicalOutputRealization();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::AUDIO_CLOCK,
      KODI::UTILS::FlightEvent::ADMIT, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_SINK_OPEN),
      {static_cast<uint64_t>(m_requestedFormat.m_dataFormat),
       static_cast<uint64_t>(m_sinkFormat.m_dataFormat),
       static_cast<uint64_t>(m_sinkFormat.m_sampleRate),
       static_cast<uint64_t>(m_sinkFormat.m_channelLayout.Count()),
       static_cast<uint64_t>(m_sinkFormat.m_frameSize),
       static_cast<uint64_t>(m_sinkFormat.m_frames),
       static_cast<uint64_t>(passthrough), static_cast<uint64_t>(m_needIecPack),
       m_physicalOutputRealization ? m_physicalOutputRealization->incarnation : 0,
       static_cast<uint64_t>(m_extReserved), 0, 0});
}

void CActiveAESink::PublishPhysicalOutputRealization()
{
  if (!m_sink || m_extReserved)
  {
    RetirePhysicalOutputRealization();
    return;
  }

  std::uint64_t incarnation = m_nextPhysicalOutputIncarnation++;
  if (incarnation == 0)
  {
    incarnation = m_nextPhysicalOutputIncarnation++;
  }

  m_physicalOutputRealization =
      std::make_shared<PhysicalOutputRealization>(
          PhysicalOutputRealization{
              incarnation,
              m_sink->GetName(),
              m_device,
              m_sinkFormat});
}

void CActiveAESink::RetirePhysicalOutputRealization()
{
  m_physicalOutputRealization.reset();
}

void CActiveAESink::CloseSink(const bool drain)
{
  RetirePhysicalOutputRealization();

  if (!m_sink)
    return;

  if (drain)
    m_sink->Drain();

  m_sink->Deinitialize();
  m_sink.reset();
}

void CActiveAESink::ReturnBuffers()
{
  ReturnPendingTransport();

  Message *msg = nullptr;
  CSampleBuffer *samples;
  while (m_dataPort.ReceiveOutMessage(&msg))
  {
    if (msg->signal == CSinkDataProtocol::SAMPLE)
    {
      samples = *((CSampleBuffer**)msg->data);
      msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
    }
    msg->Release();
  }
}

void CActiveAESink::ReturnPendingTransport()
{
  // Media-generation revocation and backend-topology arbitration are
  // orthogonal authorities. A FLUSH/seek synchronously revokes old media at
  // the engine boundary, then this sink boundary returns any pending or
  // topology-deferred SAMPLE and retires its physical timing/presentation
  // authority. It deliberately does not cancel engine-owned route
  // arbitration: a recovered successor may carry only work stamped with the
  // currently authoritative media generation.
  Message* topologyDeferredMessage = m_topologyDeferredMessage;
  m_topologyDeferredMessage = nullptr;
  m_topologyWaitingTransactionId.reset();
  m_topologyOldDomainRetired = false;

  if (!m_pendingTransport)
  {
    if (topologyDeferredMessage)
    {
      CSampleBuffer* samples = *((CSampleBuffer**)topologyDeferredMessage->data);
      topologyDeferredMessage->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples,
                                     sizeof(CSampleBuffer*));
      topologyDeferredMessage->Release();
    }
    return;
  }

  // This is the sole owner-to-owner return path for a SAMPLE that has crossed
  // into retained physical transport. No buffer may re-enter its pool while a
  // suffix is pending, and cancellation returns it exactly once.
  if (!m_pendingTransport->IsTerminal())
    m_pendingTransport->Terminate(PendingAudioTransportState::REVOKED);

  Message* message = m_pendingTransport->message;
  Message* deferredMessage = m_pendingTransport->deferredMessage;
  CSampleBuffer* samples = m_pendingTransport->samples;
  m_pendingTransport.reset();

  if (message)
  {
    message->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
    message->Release();
  }

  if (deferredMessage && deferredMessage != message)
  {
    CSampleBuffer* deferredSamples = *((CSampleBuffer**)deferredMessage->data);
    deferredMessage->Reply(CSinkDataProtocol::RETURNSAMPLE, &deferredSamples,
                           sizeof(CSampleBuffer*));
    deferredMessage->Release();
  }

  if (topologyDeferredMessage && topologyDeferredMessage != message &&
      topologyDeferredMessage != deferredMessage)
  {
    CSampleBuffer* deferredSamples = *((CSampleBuffer**)topologyDeferredMessage->data);
    topologyDeferredMessage->Reply(CSinkDataProtocol::RETURNSAMPLE, &deferredSamples,
                                   sizeof(CSampleBuffer*));
    topologyDeferredMessage->Release();
  }
}

void CActiveAESink::RetireOldSinkDomain()
{
  m_preparedSpanLedger.Clear();
  RetirePhysicalOutputRealization();
  if (m_stats)
    m_stats->RetirePhysicalSinkDomain();
}

void CActiveAESink::ReturnTopologyDeferredSample()
{
  Message* message = m_topologyDeferredMessage;
  m_topologyDeferredMessage = nullptr;
  if (!message)
    return;

  CSampleBuffer* samples = *((CSampleBuffer**)message->data);
  message->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
  message->Release();
}

void CActiveAESink::ProcessTopologyDeferredSample()
{
  Message* message = m_topologyDeferredMessage;
  m_topologyDeferredMessage = nullptr;
  if (!message)
    return;

  StateMachine(message->signal, &m_dataPort, message);
  if (!IsMessageRetained(message))
    message->Release();
}

bool CActiveAESink::IsMessageRetained(Message* message) const
{
  return (m_pendingTransport &&
          (m_pendingTransport->message == message ||
           m_pendingTransport->deferredMessage == message)) ||
         m_topologyDeferredMessage == message;
}

bool CActiveAESink::RecoverSinkFromGone(std::string& successorDevice)
{
  // A replacement stream is a new physical-receipt domain. Retire only the
  // old sink-domain facts which actually exist before activating it.
  if (!m_topologyOldDomainRetired)
    RetireOldSinkDomain();

  AESinkDevice device = CAESinkFactory::ParseDevice(m_device);
  successorDevice = device.name;
  const bool recovered = m_sink && m_sink->RecoverFromSinkGone(successorDevice);
  m_topologyOldDomainRetired = false;
  if (!recovered)
  {
    if (m_sink)
    {
      m_sink->Deinitialize();
      m_sink.reset();
      RetirePhysicalOutputRealization();
    }

    RetirePhysicalOutputRealization();

    m_state = S_TOP_CONFIGURED_SUSPEND;
    m_extTimeout = 0ms;
    return false;
  }

  ResetPhysicalCarrierRealizationState();
  m_device = device.driver.empty() ? successorDevice
                                   : device.driver + ":" + successorDevice;
  GetDeviceFriendlyName(successorDevice);
  PublishPhysicalOutputRealization();
  m_sink->SetTransportWakeup(&m_outMsgEvent);
  m_sink->SetVolume(m_volume);
  m_extError = false;
  m_state = S_TOP_CONFIGURED_PLAY;
  m_extTimeout = 0ms;
  m_extSilenceTimer.Set(m_extSilenceTimeout);
  return true;
}

void CActiveAESink::SendTopologyResult(std::uint64_t transactionId,
                                        SinkTopologyDisposition disposition,
                                        const std::string& deviceName)
{
  SinkTopologyResult result;
  result.transactionId = transactionId;
  result.disposition = disposition;
  result.deviceName = deviceName;
  m_dataPort.SendInMessage(CSinkDataProtocol::TOPOLOGYRESULT,
                           new CPayloadWrap<SinkTopologyResult>(result));
}

PendingTransportCompletionResult CActiveAESink::CompletePendingTransport(
    unsigned int delayMs,
    Message* dispatchOwnedMessage,
    std::string* recoveredDevice,
    PendingTransportCompletionMode mode)
{
  if (!m_pendingTransport || !m_pendingTransport->IsTerminal())
    return {};

  PendingTransportCompletionResult result;

  // A6.5_ASYNC_COMPLETION_CONTINUATION
  //
  // A terminal retained operation must be retired before another data message
  // can be admitted. Capture all ownership and outcome facts first, then
  // remove the terminal gate.
  const PendingAudioTransportState terminalState =
      m_pendingTransport->topologyRecoveryRequested
          ? PendingAudioTransportState::SINK_GONE
          : m_pendingTransport->state;

  const unsigned int submissionClass =
      static_cast<unsigned int>(m_pendingTransport->submissionClass);

  const std::uint64_t streamId =
      m_pendingTransport->streamId;

  const std::uint64_t generation =
      m_pendingTransport->generation;

  const std::uint64_t sequence =
      m_pendingTransport->sequence;

  const bool topologyRecoveryRequested =
      m_pendingTransport->topologyRecoveryRequested;

  const bool pendingStateWasPending =
      m_pendingTransport->state == PendingAudioTransportState::PENDING;

  const unsigned int remainingPhysicalFrames =
      m_pendingTransport->acceptedPhysicalFrames <=
              m_pendingTransport->totalPhysicalFrames
          ? m_pendingTransport->RemainingPhysicalFrames()
          : 0;

  Message* message =
      m_pendingTransport->message;

  Message* deferredMessage =
      m_pendingTransport->deferredMessage;

  CSampleBuffer* samples =
      m_pendingTransport->samples;

  if (topologyRecoveryRequested && pendingStateWasPending && samples && samples->pool &&
      m_stats)
  {
    const int accountingUnits =
        m_requestedFormat.m_dataFormat == AE_FMT_RAW
            ? 1
            : static_cast<int>(remainingPhysicalFrames);

    if (accountingUnits > 0)
    {
      m_stats->RetireSinkSamples(accountingUnits);
      CLog::Log(LOGDEBUG,
                "AUDIOTOPOLOGY accounting-retire stream={} generation={} "
                "sequence={} format={} units={}",
                streamId, generation, sequence,
                m_requestedFormat.m_dataFormat == AE_FMT_RAW ? "RAW" : "PCM",
                accountingUnits);
    }
  }

  m_pendingTransport.reset();

  const bool hadMessage =
      message != nullptr;

  const bool hasDeferred =
      deferredMessage &&
      deferredMessage != message;

  LogAudioForensic(
      "AUDIOTRANSPORT completion "
      "stream={} generation={} sequence={} class={} "
      "terminal={} delayMs={} message={} deferred={}",
      streamId,
      generation,
      sequence,
      submissionClass,
      static_cast<unsigned int>(terminalState),
      delayMs,
      hadMessage,
      hasDeferred);

  if (message)
  {
    message->Reply(
        CSinkDataProtocol::RETURNSAMPLE,
        &samples,
        sizeof(CSampleBuffer*));

    if (message != dispatchOwnedMessage)
      message->Release();

    result.primaryMessageCompleted = true;
  }

  auto returnDeferredSample = [&]()
  {
    if (!hasDeferred)
      return;

    CSampleBuffer* deferredSamples = *((CSampleBuffer**)deferredMessage->data);
    deferredMessage->Reply(CSinkDataProtocol::RETURNSAMPLE, &deferredSamples,
                           sizeof(CSampleBuffer*));
    if (deferredMessage != dispatchOwnedMessage)
      deferredMessage->Release();
  };

  if (terminalState == PendingAudioTransportState::SINK_GONE)
  {
    if (mode == PendingTransportCompletionMode::TOPOLOGY_TRANSITION)
    {
      if (hasDeferred)
        m_topologyDeferredMessage = deferredMessage;
      RetireOldSinkDomain();
      result.disposition = PendingTransportCompletionDisposition::TOPOLOGY_WAITING;
      return result;
    }

    // The failed SAMPLE has already been returned above. The shared recovery
    // transaction retires the old physical domain before replacing the child.
    std::string successorDevice;
    const bool recovered = RecoverSinkFromGone(successorDevice);
    if (recovered)
    {
      if (recoveredDevice)
        *recoveredDevice = successorDevice;

      if (hasDeferred)
      {
        result.deferredContinuationStarted = true;
        StateMachine(deferredMessage->signal, &m_dataPort, deferredMessage);
        if (!m_pendingTransport ||
            (m_pendingTransport->message != deferredMessage &&
             m_pendingTransport->deferredMessage != deferredMessage))
        {
          deferredMessage->Release();
        }
      }
      result.disposition = PendingTransportCompletionDisposition::TOPOLOGY_RECOVERED;
      return result;
    }

    returnDeferredSample();
    result.disposition = PendingTransportCompletionDisposition::TOPOLOGY_FAILED;
    return result;
  }

  if (terminalState == PendingAudioTransportState::ERROR || m_extError)
  {
    // Failure owns continuation policy. A deferred SAMPLE must be returned,
    // never replayed into a sink which is being torn down.
    returnDeferredSample();
    if (m_sink)
    {
      m_sink->Deinitialize();
      m_sink.reset();
      RetirePhysicalOutputRealization();
    }

    m_state = S_TOP_CONFIGURED_SUSPEND;
    m_extTimeout = 0ms;
    result.disposition = PendingTransportCompletionDisposition::SINK_FAILED;
    return result;
  }

  if (terminalState == PendingAudioTransportState::REVOKED)
  {
    // Obsolete presentation has no playback continuation. The owning control
    // transition is responsible for the next state.
    returnDeferredSample();
    m_extTimeout = 0ms;
    result.disposition = PendingTransportCompletionDisposition::REVOKED;
    return result;
  }

  if (hasDeferred)
  {
    // Only normal successful terminal completion reaches this continuation.
    result.deferredContinuationStarted = true;
    // A synthetic pre-roll completed. The exact original SAMPLE which arrived
    // behind it now enters the ordinary production state machine. That SAMPLE
    // establishes its own retained owner or performs its own synchronous
    // continuation. Nothing below may overwrite the resulting state/timeout.
    StateMachine(
        deferredMessage->signal,
        &m_dataPort,
        deferredMessage);

    if (!m_pendingTransport ||
        (m_pendingTransport->message != deferredMessage &&
         m_pendingTransport->deferredMessage != deferredMessage))
    {
      deferredMessage->Release();
    }

    result.disposition = PendingTransportCompletionDisposition::RETIRED;
    return result;
  }

  if (hadMessage)
  {
    // This is the asynchronous equivalent of the ordinary configured SAMPLE
    // completion path. The old blocking AddPackets implementation reached
    // these exact operations synchronously; bounded transport must preserve
    // the same state-machine semantics after physical completion.
    m_state = S_TOP_CONFIGURED_PLAY;
    m_extTimeout = std::chrono::milliseconds(delayMs / 2);
    m_extSilenceTimer.Set(m_extSilenceTimeout);
    result.disposition = PendingTransportCompletionDisposition::RETIRED;
    return result;
  }

  // Sink-internal synthetic work (for example a SILENCE keepalive) owns no
  // caller SAMPLE. Retiring it reopens the actor without manufacturing MEDIA
  // ownership. SILENCE itself historically returned to PLAY with timeout 0.
  m_state = S_TOP_CONFIGURED_PLAY;
  m_extTimeout = 0ms;
  result.disposition = PendingTransportCompletionDisposition::RETIRED;
  return result;
}

void CActiveAESink::ReconcilePreparedPhysicalCursor()
{
  if (!m_sink ||
      m_preparedSpanLedger.Empty())
  {
    return;
  }

  // A6.5_RT02B2B3_PHYSICAL_FRONTIER
  //
  // One backend observation owns BOTH:
  //
  //   the exact physically submitted carrier head
  //   the physical-only delay behind that head
  //
  // General GetDelay() deliberately includes PREPARED SPSC inventory and
  // therefore must never be paired with this cursor.
  const AESinkPhysicalTiming timing =
      m_sink->GetPhysicalTiming();

  if (!timing.cursor.IsValid())
    return;

  const auto receipts =
      m_preparedSpanLedger.ReconcilePhysicalCursor(
          timing.cursor.epoch,
          timing.cursor.submittedThroughFrame);

  if (receipts.empty())
    return;

  for (const PhysicalAudioReceipt& receipt : receipts)
  {
    // A cursor observation can cross several logical spans.
    //
    // All are real physical facts, but only the receipt whose absolute end is
    // exactly the observed cursor head may own this delay snapshot.
    const bool delayAligned =
        receipt.OwnsTimingAt(
            timing.cursor.submittedThroughFrame);

    std::uint64_t currentGeneration =
        receipt.generation;

    bool currentAuthority =
        !receipt.IsStreamOwned();

    if (receipt.IsStreamOwned())
    {
      if (!receipt.authority)
      {
        currentGeneration = 0;
        currentAuthority = false;
      }
      else
      {
        currentGeneration =
            receipt.authority->generation.load(
                std::memory_order_acquire);

        currentAuthority =
            receipt.MatchesGeneration(
                currentGeneration);
      }
    }

    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        KODI::UTILS::FlightEvent::COMPLETE,
        static_cast<uint16_t>(currentAuthority),
        static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_PHYSICAL_RECEIPT),
        {receipt.streamId, receipt.generation, receipt.sequence,
         static_cast<uint64_t>(receipt.submissionClass), receipt.epoch,
         receipt.beginFrame, receipt.endFrame, timing.cursor.submittedThroughFrame,
         currentGeneration, static_cast<uint64_t>(currentAuthority),
         static_cast<uint64_t>(receipt.IsMedia()),
         static_cast<uint64_t>(receipt.FrameCount())});

    if (!m_stats)
      continue;

    // Synthetic/sync transport is a physical FIFO contaminant whether or not
    // its logical generation has since been revoked. It can never manufacture
    // MEDIA presentation authority.
    if (!receipt.IsMedia())
    {
      m_stats->ObserveAudioPresentationNonMedia();

      LogAudioForensic(
          "A6PHYS receipt-nonmedia "
          "stream={} generation={} sequence={} class={} "
          "epoch={} begin={} end={} "
          "carrierBegin={} carrierEnd={} cursorEnd={}",
          receipt.streamId,
          receipt.generation,
          receipt.sequence,
          static_cast<unsigned int>(
              receipt.submissionClass),
          receipt.epoch,
          receipt.beginFrame,
          receipt.endFrame,
          receipt.carrierBeginFrame,
          receipt.carrierEndFrame,
          timing.cursor.submittedThroughFrame);

      continue;
    }

    // Physical queueing may race logical revocation.
    //
    // That queueing remains a historical physical fact, but old generation
    // MEDIA can never reacquire presentation authority.
    if (!currentAuthority)
    {
      CLog::Log(
          LOGDEBUG,
          "A6PHYS receipt-stale "
          "stream={} generation={} currentGeneration={} "
          "sequence={} epoch={} begin={} end={} "
          "carrierBegin={} carrierEnd={}",
          receipt.streamId,
          receipt.generation,
          currentGeneration,
          receipt.sequence,
          receipt.epoch,
          receipt.beginFrame,
          receipt.endFrame,
          receipt.carrierBeginFrame,
          receipt.carrierEndFrame);

      continue;
    }

    const double physicalReceiptDurationMs =
        receipt.PhysicalReceiptDurationMs();

    // A6.6_03A2_PRESENTATION_PROJECTION
    //
    // Earlier MEDIA receipts in this cursor batch contribute exact PHYSICAL
    // FIFO progress but deliberately receive NO timing authority.
    //
    // This quantity is compared with physical backend delay in CEngineStats.
    // It must remain in physical time even when PCM MEDIA duration differs.
    AEDelayStatus receiptDelay;
    receiptDelay.Invalidate();

    if (delayAligned)
      receiptDelay = timing.delay;

    m_stats->ObserveAudioPresentationPhysicalProgress(
        physicalReceiptDurationMs,
        receiptDelay);

    // A6.6_03A3B2B_SINK_HANDOFF
    //
    // Physical receipt is historical fact independently of whether THIS
    // receipt owns the aligned delay snapshot.
    m_stats->ObserveAudioPresentationPhysicalReceipt(
        receipt);

    // B2B3 frontier authority is restricted to:
    //
    //   current-generation MEDIA
    //   exact IEC physical-rate candidate prepared while source/carrier coexisted
    //   receipt ending at the physical cursor head
    //   valid physical-only delay from that same backend observation
    if (!delayAligned ||
        !receipt.presentation.presentationCandidate ||
        !timing.delay.IsValid())
    {
      continue;
    }

    CEngineStats::AudioPresentationFrontier frontier;

    frontier.valid = true;

    frontier.streamId =
        receipt.streamId;

    frontier.generation =
        receipt.generation;

    frontier.sequence =
        receipt.sequence;

    frontier.sourceSpan =
        receipt.presentation.sourceSpan;

    frontier.outputRealization =
        receipt.outputRealization;

    frontier.iecPacked =
        receipt.presentation.iecPacked;

    // This is the logical realised-carrier prefix crossed physically.
    //
    // Never substitute:
    //   - PREPARED count
    //   - encoded byte count
    //   - receipt-local frame count
    frontier.acceptedCarrierFrames =
        receipt.AcceptedCarrierFrames();

    frontier.totalCarrierFrames =
        receipt.totalCarrierFrames;

    frontier.carrierRate =
        receipt.carrierRate;

    frontier.sourceDurationMs =
        receipt.presentation.durationMs;

    frontier.acceptedEndPtsMs =
        receipt.AcceptedEndPtsMs();

    frontier.physicalDelay =
        timing.delay;

    // A6.6_03A3B2B_SINK_HANDOFF
    frontier.projection =
        receipt.presentation.projection;

    const bool published =
        m_stats->PublishAudioPresentationFrontier(
            frontier);

    if (IsAudioForensicTraceEnabled())
    {
      const double physicalDelayMs =
          timing.delay.GetDelay() *
          1000.0;

      // A6.6_03A3C_REALISED_PCM_PRESENTATION
      //
      // PHYSICAL_RATE_LINEAR could derive this diagnostic directly from the
      // carrier delay. MEDIA_INTERVAL_LINEAR cannot: it needs the retained
      // post-physical projection history. Ask the authoritative frontier
      // consumer rather than introducing a logging-only PCM clock.
      CEngineStats::AudioPresentationFrontier presentationFrontier;

      const bool presentationHeadValid =
          published &&
          m_stats->GetAudioPresentationFrontier(
              presentationFrontier) &&
          presentationFrontier.streamId ==
              frontier.streamId &&
          presentationFrontier.generation ==
              frontier.generation &&
          presentationFrontier.sequence ==
              frontier.sequence;

      LogAudioForensic(
          "A6PHYS frontier "
          "stream={} generation={} sequence={} "
          "published={} epoch={} cursorEnd={} "
          "acceptedCarrier={} totalCarrier={} rate={} "
          "sourcePtsMs={:.6f} sourceDurationMs={:.6f} "
          "acceptedEndPtsMs={:.6f} "
          "physicalDelayMs={:.6f} "
          "presentationHeadValid={} presentationHeadPtsMs={:.6f} "
          "sourceSpanValid={} sourceFirstOrdinal={} sourceLastOrdinal={} "
          "sourceAuthority={}",
          frontier.streamId,
          frontier.generation,
          frontier.sequence,
          published,
          receipt.epoch,
          timing.cursor.submittedThroughFrame,
          frontier.acceptedCarrierFrames,
          frontier.totalCarrierFrames,
          frontier.carrierRate,
          receipt.presentation.startPtsMs,
          frontier.sourceDurationMs,
          frontier.acceptedEndPtsMs,
          physicalDelayMs,
          presentationHeadValid,
          presentationHeadValid
              ? presentationFrontier.presentationHeadPtsMs
              : 0.0,
          receipt.presentation.sourceSpan.IsValid(),
          receipt.presentation.sourceSpan.firstOrdinal,
          receipt.presentation.sourceSpan.lastOrdinal,
          static_cast<bool>(receipt.authority));
    }
  }
}

unsigned int CActiveAESink::OutputSamples(CSampleBuffer* samples)
{
  RetainedPendingTransport* pending = nullptr;
  uint8_t* packBuffer = nullptr;
  uint8_t** buffer = nullptr;
  unsigned int frames = 0;
  unsigned int totalFrames = 0;
  unsigned int maxFrames;
  unsigned int written = 0;
  AEDelayStatus status;

  if (m_pendingTransport)
  {
    pending = &*m_pendingTransport;
    samples = pending->samples;
    frames = pending->RemainingPhysicalFrames();
    totalFrames = pending->totalPhysicalFrames;
    if (pending->iecPacked)
    {
      packBuffer = pending->packedData.data();
      buffer = &packBuffer;
    }
    else
    {
      buffer = samples->pkt->data;
    }
  }
  else
  {
    if (!samples || !samples->pkt)
      return 0;

    buffer = samples->pkt->data;
    frames = samples->pkt->nb_samples;
    totalFrames = frames;

    if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
    {
    bool skipSwap = false;
    if (m_needIecPack)
    {
      if (frames > 0)
      {
        m_packer->Reset();
        m_packer->Pack(m_sinkFormat.m_streamInfo, buffer[0], frames);
      }
      else if (samples->pkt->pause_burst_ms > 0)
      {
        // construct a pause burst if we have already output valid audio
        bool burst = m_extStreaming && (m_packer->GetBuffer()[0] != 0);
        if (!m_packer->PackPause(m_sinkFormat.m_streamInfo, samples->pkt->pause_burst_ms, burst))
          skipSwap = true;
      }
      else
        m_packer->Reset();

      unsigned int size = m_packer->GetSize();
      packBuffer = m_packer->GetBuffer();
      buffer = &packBuffer;
      totalFrames = size / m_sinkFormat.m_frameSize;
      frames = totalFrames;

      switch(m_swapState)
      {
        case SKIP_SWAP:
          break;
        case NEED_BYTESWAP:
          if (!skipSwap)
            Endian_Swap16_buf((uint16_t *)buffer[0], (uint16_t *)buffer[0], size / 2);
          break;
        case CHECK_SWAP:
          SwapInit(samples);
          if (m_swapState == NEED_BYTESWAP)
            Endian_Swap16_buf((uint16_t *)buffer[0], (uint16_t *)buffer[0], size / 2);
          break;
        default:
          break;
      }
    }
    else // Android IEC packer (RAW)
    {
      if (samples->pkt->pause_burst_ms > 0)
      {
        m_sink->AddPause(samples->pkt->pause_burst_ms);
        m_sink->GetDelay(status);
        m_stats->UpdateSinkDelay(status, samples->pool ? 1 : 0);
        return status.delay * 1000;
      }
    }
    }

    // Once IEC is realised it becomes immutable pending physical transport.
    // Retrying must never repack, swap, or infer a replacement submission.
    m_pendingTransport.emplace();
    pending = &*m_pendingTransport;
    pending->samples = samples;
    pending->streamId = samples->audioSubmissionStreamId;
    pending->generation = samples->audioSubmissionGeneration;
    pending->sequence = samples->audioSubmissionSequence;
    pending->submissionClass = samples->audioSubmissionClass;
    pending->totalPhysicalFrames = totalFrames;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        KODI::UTILS::FlightEvent::ADMIT, 0, 23,
        {pending->streamId, pending->generation, pending->sequence,
         pending->submissionClass, pending->totalPhysicalFrames, 0, frames,
         static_cast<uint64_t>(m_requestedFormat.m_dataFormat),
         static_cast<uint64_t>(m_sinkFormat.m_sampleRate),
         static_cast<uint64_t>(m_sinkFormat.m_frameSize),
         samples->audioSourceOrdinal,
         std::bit_cast<uint64_t>(static_cast<double>(samples->timestamp))});

    if (m_requestedFormat.m_dataFormat == AE_FMT_RAW && m_needIecPack)
    {
      const unsigned int size = totalFrames * m_sinkFormat.m_frameSize;
      pending->packedData.assign(buffer[0], buffer[0] + size);
      pending->iecPacked = true;
      packBuffer = pending->packedData.data();
      buffer = &packBuffer;
    }
  }

  if (pending->totalPhysicalFrames == 0)
  {
    LogAudioForensic(
              "AUDIOTRANSPORT zero-carrier stream={} generation={} sequence={} "
              "class={} sourceSamples={} pauseBurstMs={}",
              pending->streamId,
              pending->generation,
              pending->sequence,
              static_cast<unsigned int>(pending->submissionClass),
              samples->pkt->nb_samples,
              samples->pkt->pause_burst_ms);

    // MODE_RAW accounts one sink-inventory unit per pooled encoded carrier.
    // A zero-physical-carrier operation has no backend timing or physical
    // receipt to retire that unit, so balance it here before the pending
    // operation becomes terminal. The pending record is then consumed by
    // the normal completion path and cannot retire this unit again.
    if (pending->state == PendingAudioTransportState::PENDING &&
        m_requestedFormat.m_dataFormat == AE_FMT_RAW && samples && samples->pool &&
        m_stats)
    {
      m_stats->RetireSinkSamples(1);
    }

    pending->Terminate(PendingAudioTransportState::ACCEPTED);
    // The caller arms the next silence timeout from the returned delay. A zero-carrier
    // operation writes nothing, so the backend still holds exactly what it held before; report
    // that, not zero. Returning zero made the sink time out at once and fill the gap that a
    // passthrough SYNC_ADJUST drop had just made with a pause burst of the same length: the
    // correction was cancelled, the sync error returned, and every attempt was an audible gap.
    // This is a pacing value only; presentation timing authority is not updated here.
    if (!m_sink)
      return 0;
    m_sink->GetDelay(status);
    return status.delay * 1000;
  }

  int framesOrPackets;

  // A6_BACKEND_REVOCATION_AUTHORITY
  //
  // NONE is sink-internal silence/keepalive and has no stream authority.
  // MEDIA/SYNC_MUTE/SYNC_ADJUST are exact stream-owned transport work.
  const bool streamOwnedSubmission =
      samples &&
      samples->audioSubmissionClass >= 1 &&
      samples->audioSubmissionClass <= 3;

  while (frames > 0)
  {
    maxFrames = std::min(frames, m_sinkFormat.m_frames);

    // Revalidate directly at the physical side-effect boundary.
    //
    // Never acquire a lease/mutex around TryAddPackets(): revocation must not
    // wait for the backend. A revoked operation simply loses permission to
    // issue another physical write.
    if (streamOwnedSubmission)
    {
      const auto authority = samples->audioSubmissionAuthority;

      if (!authority)
      {
        m_sink->GetDelay(status);

        // A6_DELAY_STATUS_VALIDITY
        // Rejected transport has no presentation timing authority.
        status.Invalidate();

        if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
          m_stats->UpdateSinkDelay(status, samples->pool ? 1 : 0);

        CLog::Log(
            LOGDEBUG,
            "AUDIOFRONTIER backend-rejected stream={} generation={} "
            "sequence={} class={} reason=missing-authority",
            samples->audioSubmissionStreamId,
            samples->audioSubmissionGeneration,
            samples->audioSubmissionSequence,
            static_cast<unsigned int>(samples->audioSubmissionClass));

        pending->Terminate(PendingAudioTransportState::REVOKED);
        return status.delay * 1000;
      }

      const std::uint64_t currentGeneration =
          authority->generation.load(std::memory_order_acquire);

      if (currentGeneration != samples->audioSubmissionGeneration)
      {
        m_sink->GetDelay(status);

        // A6_DELAY_STATUS_VALIDITY
        // Rejected transport has no presentation timing authority.
        status.Invalidate();

        if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
          m_stats->UpdateSinkDelay(status, samples->pool ? 1 : 0);

        CLog::Log(
            LOGDEBUG,
            "AUDIOFRONTIER backend-rejected stream={} generation={} "
            "sequence={} class={} reason=revoked-before-write "
            "currentGeneration={}",
            samples->audioSubmissionStreamId,
            samples->audioSubmissionGeneration,
            samples->audioSubmissionSequence,
            static_cast<unsigned int>(samples->audioSubmissionClass),
            currentGeneration);

        pending->Terminate(PendingAudioTransportState::REVOKED);
        return status.delay * 1000;
      }
    }

    // Transitional B2A field semantics:
    //
    // acceptedPhysicalFrames currently means caller prefix already consumed by
    // the bounded sink contract. For PipeWire PREPARED that is preparation
    // progress, not physical receipt. Capture the logical carrier offset before
    // this attempt advances it.
    const unsigned int carrierOffsetBeforeAttempt =
        pending->acceptedPhysicalFrames;

    const AESinkTransportResult transportResult =
        m_sink->TryAddPackets(
            buffer,
            maxFrames,
            pending->acceptedPhysicalFrames);

    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        transportResult.acceptedFrames != 0 ? KODI::UTILS::FlightEvent::SUBMIT
                                            : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(transportResult.status), 22,
        {pending->streamId, pending->generation, pending->sequence,
         pending->submissionClass, pending->totalPhysicalFrames,
         pending->acceptedPhysicalFrames, maxFrames, transportResult.acceptedFrames,
         static_cast<uint64_t>(transportResult.preparedRange.epoch),
         static_cast<uint64_t>(transportResult.preparedRange.beginFrame),
         static_cast<uint64_t>(transportResult.preparedRange.endFrame),
         static_cast<uint64_t>(m_requestedFormat.m_dataFormat)});

    written =
        transportResult.acceptedFrames;

    const bool preparedOnly =
        transportResult.status ==
        AESinkTransportStatus::PREPARED;

    if (preparedOnly &&
        !transportResult.preparedRange.IsValid(written))
    {
      m_extError = true;

      pending->Terminate(
          PendingAudioTransportState::ERROR);

      CLog::Log(
          LOGERROR,
          "CActiveAESink::OutputSamples - invalid prepared transport range "
          "stream={} generation={} sequence={} class={} "
          "accepted={} epoch={} begin={} end={}",
          pending->streamId,
          pending->generation,
          pending->sequence,
          static_cast<unsigned int>(
              pending->submissionClass),
          written,
          transportResult.preparedRange.epoch,
          transportResult.preparedRange.beginFrame,
          transportResult.preparedRange.endFrame);

      return 0;
    }

    if (preparedOnly)
    {
      PreparedAudioSpan preparedSpan;

      preparedSpan.epoch =
          transportResult.preparedRange.epoch;

      preparedSpan.beginFrame =
          transportResult.preparedRange.beginFrame;

      preparedSpan.endFrame =
          transportResult.preparedRange.endFrame;

      preparedSpan.streamId =
          pending->streamId;

      preparedSpan.generation =
          pending->generation;

      preparedSpan.sequence =
          pending->sequence;

      preparedSpan.submissionClass =
          pending->submissionClass;

      preparedSpan.outputRealization =
          m_physicalOutputRealization;

      if (samples)
      {
        preparedSpan.authority =
            samples->audioSubmissionAuthority;

        preparedSpan.presentation.hasPts =
            samples->audioPresentationHasPts;

        preparedSpan.presentation.startPtsMs =
            samples->audioPresentationStartPtsMs;

        preparedSpan.presentation.durationMs =
            samples->audioPresentationDurationMs;

        preparedSpan.presentation.sourceOffset =
            samples->audioPresentationSourceOffset;

        preparedSpan.presentation.sourceFrames =
            samples->audioPresentationSourceFrames;

        preparedSpan.presentation.ownedFrames =
            samples->audioPresentationOwnedFrames;

        preparedSpan.presentation.sourceComplete =
            samples->audioPresentationSourceComplete;

        if (const auto sourceSpan =
                GetExactSourceOrdinalSpan(*samples))
        {
          preparedSpan.presentation.sourceSpan =
              *sourceSpan;
        }
      }

      preparedSpan.presentation.iecPacked =
          pending->iecPacked;

      preparedSpan.carrierOffsetFrames =
          carrierOffsetBeforeAttempt;

      preparedSpan.totalCarrierFrames =
          totalFrames;

      preparedSpan.carrierRate =
          m_sinkFormat.m_sampleRate;

      // Snapshot immutable IEC qualification facts now, while the original
      // logical sample and realised carrier geometry still coexist.
      //
      // Timing validity is deliberately excluded: physical delay belongs to
      // the later PHYSICAL RECEIPT observation.
      const bool isMedia =
          pending->submissionClass == 1;

      const bool isTrueHD =
          m_sinkFormat.m_streamInfo.m_type ==
              CAEStreamInfo::STREAM_TYPE_TRUEHD;

      // A6.6_03A3C_REALISED_PCM_PRESENTATION
      //
      // MODE_PCM mints this exact carrier identity only after all processing
      // and sink-format realisation.  The source counts are intentionally
      // absent there: transformed PCM is represented by the separately
      // proven exact PCM presentation interval, not by decoder-frame
      // geometry.  Revalidate both that interval and the fresh carrier
      // identity at the PREPARED boundary.
      const bool exactRealisedPcm =
          isMedia &&
          !isTrueHD &&
          !m_needIecPack &&
          samples &&
          samples->HasExactPcmPresentationInterval() &&
          pending->streamId ==
              samples->audioSubmissionStreamId &&
          pending->generation ==
              samples->audioSubmissionGeneration &&
          pending->sequence ==
              samples->audioSubmissionSequence &&
          pending->submissionClass ==
              samples->audioSubmissionClass &&
          samples->audioSubmissionAuthority &&
          samples->audioSubmissionAuthority ==
              samples->pcmPresentationAuthority &&
          samples->audioSubmissionStreamId ==
              samples->pcmPresentationStreamId &&
          samples->audioSubmissionGeneration ==
              samples->pcmPresentationGeneration &&
          samples->audioSubmissionSequence != 0 &&
          samples->audioSourceOrdinal == 0 &&
          samples->audioPresentationHasPts &&
          samples->audioPresentationStartPtsMs ==
              samples->pcmPresentationStartPtsMs &&
          samples->audioPresentationDurationMs > 0.0 &&
          samples->audioPresentationDurationMs ==
              samples->pcmPresentationEndPtsMs -
                  samples->pcmPresentationStartPtsMs &&
          samples->audioSubmissionAuthority->generation.load(
              std::memory_order_acquire) ==
              samples->audioSubmissionGeneration;

      const bool exactIecPhysicalRate = QualifiesExactIecPhysicalRate(
          isMedia,
          m_needIecPack && pending->iecPacked,
          samples && samples->audioPresentationHasPts,
          samples && samples->audioPresentationSourceComplete,
          samples ? samples->audioPresentationSourceOffset : 0,
          samples ? samples->audioPresentationSourceFrames : 0,
          samples ? samples->audioPresentationOwnedFrames : 0,
          samples ? samples->audioPresentationDurationMs : 0.0,
          totalFrames,
          preparedSpan.carrierRate);

      // The realised IEC carrier keeps the exact established mapping:
      // one carrier millisecond represents one MEDIA millisecond.  This is
      // immutable PREPARED provenance, not presentation authority; authority
      // remains deferred until the generation-qualified physical receipt.
      if (exactIecPhysicalRate)
      {
        preparedSpan.presentation.projection =
            AudioPresentationProjection::
                PHYSICAL_RATE_LINEAR;
      }
      else if (exactRealisedPcm)
      {
        preparedSpan.presentation.projection =
            AudioPresentationProjection::
                MEDIA_INTERVAL_LINEAR;
      }

      preparedSpan.presentation.presentationCandidate =
          exactIecPhysicalRate ||
          exactRealisedPcm;

      if (!m_preparedSpanLedger.Append(
              preparedSpan))
      {
        m_extError = true;

        CLog::Log(
            LOGERROR,
            "CActiveAESink::OutputSamples - "
            "failed to register PREPARED ownership "
            "stream={} generation={} sequence={} class={} "
            "epoch={} begin={} end={} "
            "carrierOffset={} carrierTotal={} carrierRate={}",
            preparedSpan.streamId,
            preparedSpan.generation,
            preparedSpan.sequence,
            static_cast<unsigned int>(
                preparedSpan.submissionClass),
            preparedSpan.epoch,
            preparedSpan.beginFrame,
            preparedSpan.endFrame,
            preparedSpan.carrierOffsetFrames,
            preparedSpan.totalCarrierFrames,
            preparedSpan.carrierRate);

        // The bytes have already entered sink-owned PREPARED state. If the
        // ownership ledger cannot represent them exactly, revoke the physical
        // queue rather than allowing unowned carrier output to continue.
        m_sink->Discard();
        m_preparedSpanLedger.Clear();

        // A6.6_03A3B2B_SINK_HANDOFF
        if (m_stats)
          m_stats->ClearAudioPresentationPhysicalHistory();

        pending->Terminate(
            PendingAudioTransportState::ERROR);

        return 0;
      }

      // RT may already have queued part or all of the just-PREPARED interval
      // before TryAddPackets returned to this actor.
      ReconcilePreparedPhysicalCursor();
    }

    if (transportResult.status == AESinkTransportStatus::WOULD_BLOCK)
    {
      // Capacity is a retained-pending state, never a blocked actor stack.
      m_sink->GetDelay(status);
      return status.delay * 1000;
    }
    if (transportResult.status == AESinkTransportStatus::SINK_GONE ||
        transportResult.status == AESinkTransportStatus::ERROR || written > maxFrames ||
        written == 0)
    {
      if (transportResult.status != AESinkTransportStatus::SINK_GONE)
        m_extError = true;
      CLog::Log(LOGERROR,
                "CActiveAESink::OutputSamples - bounded sink transport failed status={} accepted={}",
                static_cast<int>(transportResult.status), written);
      if (transportResult.status == AESinkTransportStatus::SINK_GONE)
      {
        ReconcilePreparedPhysicalCursor();
        CLog::Log(LOGWARNING,
                  "AUDIOSINKRECOVERY detected stream={} generation={} sequence={} "
                  "device={} preparedProgress={}",
                  pending->streamId, pending->generation, pending->sequence, m_device,
                  pending->acceptedPhysicalFrames);
      }
      status.SetDelay(0);
      framesOrPackets = frames;
      if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
        framesOrPackets = 1;
      m_stats->UpdateSinkDelay(status, samples->pool ? framesOrPackets : 0);
      pending->Terminate(transportResult.status == AESinkTransportStatus::SINK_GONE
                             ? PendingAudioTransportState::SINK_GONE
                             : PendingAudioTransportState::ERROR);
      return 0;
    }
    frames -= written;
    if (!pending->AdvanceAcceptedPrefix(written))
    {
      m_extError = true;
      pending->Terminate(PendingAudioTransportState::ERROR);
      CLog::Log(LOGERROR,
                "CActiveAESink::OutputSamples - invalid pending transport prefix advancement");
      return 0;
    }

    m_sink->GetDelay(status);

    // A6.5_RT02B2A_PREPARED_SEMANTICS
    //
    // PREPARED means the exact carrier prefix is now sink-owned and can be
    // released by the caller once its full payload has been copied. It is
    // deliberately NOT presentation evidence.
    //
    // RT-02B2B will retain this range together with stream/generation/
    // sequence/class metadata and reconcile it against GetPhysicalCursor().
    if (preparedOnly)
    {
      LogAudioForensic(
          "AUDIOFRONTIER prepared "
          "stream={} generation={} sequence={} class={} "
          "written={} preparedTotal={} remaining={} "
          "epoch={} begin={} end={} "
          "sinkDelayMs={:.6f}",
          pending->streamId,
          pending->generation,
          pending->sequence,
          static_cast<unsigned int>(
              pending->submissionClass),
          written,
          totalFrames - frames,
          frames,
          transportResult.preparedRange.epoch,
          transportResult.preparedRange.beginFrame,
          transportResult.preparedRange.endFrame,
          status.GetDelay() * 1000.0);
    }

    // A6_AUDIO_SUBMISSION_CLASS
    // A6_BACKEND_REVOCATION_AUTHORITY
    //
    // Synchronous-sink compatibility presentation evidence.
    //
    // A6.5_RT02B2B3_PHYSICAL_FRONTIER
    //
    // PREPARED transport is explicitly excluded by !preparedOnly below and
    // receives presentation authority only from physical receipt reconciliation.
    // ACCEPTED/PARTIAL sinks without a separate preparation phase retain their
    // historical synchronous completion path here.
    if (m_requestedFormat.m_dataFormat == AE_FMT_RAW &&
        samples &&
        !preparedOnly)
    {
      const unsigned int acceptedTotal = totalFrames - frames;

      bool stillAuthoritative = true;
      std::uint64_t currentGeneration =
          samples->audioSubmissionGeneration;

      if (streamOwnedSubmission)
      {
        const auto authority = samples->audioSubmissionAuthority;

        if (!authority)
        {
          stillAuthoritative = false;
          currentGeneration = 0;
        }
        else
        {
          currentGeneration =
              authority->generation.load(std::memory_order_acquire);

          stillAuthoritative =
              currentGeneration ==
              samples->audioSubmissionGeneration;
        }
      }

      if (streamOwnedSubmission && !stillAuthoritative)
      {
        // Revocation raced the backend call itself.
        //
        // Physical completion is recorded, but this operation has NO
        // presentation authority and A6.4C must never consume it.
        CLog::Log(
            LOGDEBUG,
            "AUDIOFRONTIER backend-completed-revoked "
            "stream={} generation={} sequence={} class={} "
            "currentGeneration={} sourceSamples={} packedFrames={} "
            "written={} acceptedTotal={} remaining={} "
            "sinkDelayMs={:.6f} iecPacked={} timingValid={}",
            samples->audioSubmissionStreamId,
            samples->audioSubmissionGeneration,
            samples->audioSubmissionSequence,
            static_cast<unsigned int>(samples->audioSubmissionClass),
            currentGeneration,
            samples->pkt->nb_samples,
            totalFrames,
            written,
            acceptedTotal,
            frames,
            status.GetDelay() * 1000.0,
            m_needIecPack,
            status.IsValid());

        // A6_DELAY_STATUS_VALIDITY
        //
        // Completion happened physically but the generation was revoked.
        // Preserve buffer accounting only.
        status.Invalidate();
        pending->Terminate(PendingAudioTransportState::REVOKED);
      }
      else
      {
        // A6_C1_BACKEND_PRESENTATION_FRONTIER
        //
        // This is the first point where all required facts can coexist:
        //
        //   logical MEDIA source anchor
        //   generation-qualified submission owner
        //   post-IEC carrier geometry
        //   positive backend acceptance
        //   valid physical sink timing
        //
        // Synthetic output never publishes MEDIA presentation authority.
        if (m_stats)
        {
          const bool isMedia =
              samples->audioSubmissionClass == 1;

          if (!isMedia)
          {
            m_stats->ObserveAudioPresentationNonMedia();

            LogAudioForensic(
                "A6FRONTIER contaminate stream={} generation={} "
                "sequence={} class={} written={} packedFrames={}",
                samples->audioSubmissionStreamId,
                samples->audioSubmissionGeneration,
                samples->audioSubmissionSequence,
                static_cast<unsigned int>(
                    samples->audioSubmissionClass),
                written,
                totalFrames);
          }
          else if (m_needIecPack &&
                   m_sinkFormat.m_sampleRate > 0)
          {
            const unsigned int carrierRate =
                m_sinkFormat.m_sampleRate;

            const double acceptedMediaDurationMs =
                static_cast<double>(written) *
                1000.0 /
                static_cast<double>(carrierRate);

            m_stats->ObserveAudioPresentationPhysicalProgress(
                acceptedMediaDurationMs,
                status);

            const double sourceDurationMs =
                samples->audioPresentationDurationMs;

            const double carrierDurationMs =
                static_cast<double>(totalFrames) * 1000.0 /
                static_cast<double>(carrierRate);
            const double durationToleranceMs =
                std::max(sourceDurationMs * 0.01, 0.25);
            const bool durationMatchesCarrier =
                sourceDurationMs > 0.0 &&
                carrierDurationMs + durationToleranceMs >= sourceDurationMs &&
                sourceDurationMs + durationToleranceMs >= carrierDurationMs;

            const bool candidateQualified =
                QualifiesExactIecPhysicalRate(
                    isMedia,
                    m_needIecPack && pending->iecPacked,
                    samples->audioPresentationHasPts,
                    samples->audioPresentationSourceComplete,
                    samples->audioPresentationSourceOffset,
                    samples->audioPresentationSourceFrames,
                    samples->audioPresentationOwnedFrames,
                    sourceDurationMs,
                    totalFrames,
                    carrierRate,
                    acceptedTotal) &&
                status.IsValid();

            if (candidateQualified)
            {
              CEngineStats::AudioPresentationFrontier frontier;

              frontier.valid = true;

              frontier.streamId =
                  samples->audioSubmissionStreamId;

              frontier.generation =
                  samples->audioSubmissionGeneration;

              frontier.sequence =
                  samples->audioSubmissionSequence;

              if (const auto sourceSpan =
                      GetExactSourceOrdinalSpan(*samples))
              {
                frontier.sourceSpan = *sourceSpan;
              }

              frontier.outputRealization =
                  m_physicalOutputRealization;

              frontier.iecPacked =
                  pending->iecPacked;

              frontier.acceptedCarrierFrames =
                  acceptedTotal;

              frontier.totalCarrierFrames =
                  totalFrames;

              frontier.carrierRate =
                  carrierRate;

              frontier.sourceDurationMs =
                  sourceDurationMs;

              // Authoritative physical progression:
              //
              // Never derive presentation time from encoded RAW byte count.
              // acceptedTotal is the physically accepted IEC carrier prefix.
              frontier.acceptedEndPtsMs =
                  samples->audioPresentationStartPtsMs +
                  static_cast<double>(acceptedTotal) *
                      1000.0 /
                      static_cast<double>(carrierRate);

              frontier.physicalDelay =
                  status;

              // A6.6_03A3B2B_SINK_HANDOFF
              //
              // Exact IEC physical-rate relationship:
              //
              //     MEDIA ms == PHYSICAL carrier ms
              frontier.projection =
                  AudioPresentationProjection::
                      PHYSICAL_RATE_LINEAR;

              const bool published =
                  m_stats->PublishAudioPresentationFrontier(
                      frontier);

              const double physicalDelayMs =
                  status.GetDelay() * 1000.0;

              const double playingPtsMs =
                  frontier.acceptedEndPtsMs -
                  physicalDelayMs;

              LogAudioForensic(
                  "A6FRONTIER publish stream={} generation={} "
                  "sequence={} published={} "
                  "acceptedCarrier={} totalCarrier={} rate={} "
                  "sourcePtsMs={:.6f} sourceDurationMs={:.6f} "
                  "acceptedEndPtsMs={:.6f} physicalDelayMs={:.6f} "
                  "playingPtsMs={:.6f}",
                  frontier.streamId,
                  frontier.generation,
                  frontier.sequence,
                  published,
                  frontier.acceptedCarrierFrames,
                  frontier.totalCarrierFrames,
                  frontier.carrierRate,
                  samples->audioPresentationStartPtsMs,
                  frontier.sourceDurationMs,
                  frontier.acceptedEndPtsMs,
                  physicalDelayMs,
                  playingPtsMs);
            }
            else
            {
              LogAudioForensic(
                  "A6FRONTIER candidate-unavailable "
                  "stream={} generation={} sequence={} "
                  "hasPts={} sourceComplete={} sourceOffset={} "
                  "sourceFrames={} ownedFrames={} "
                  "sourceDurationMs={:.6f} "
                  "carrierDurationMs={:.6f} "
                  "durationMatch={} timingValid={} "
                  "acceptedCarrier={} totalCarrier={} rate={}",
                  samples->audioSubmissionStreamId,
                  samples->audioSubmissionGeneration,
                  samples->audioSubmissionSequence,
                  samples->audioPresentationHasPts,
                  samples->audioPresentationSourceComplete,
                  samples->audioPresentationSourceOffset,
                  samples->audioPresentationSourceFrames,
                  samples->audioPresentationOwnedFrames,
                  sourceDurationMs,
                  carrierDurationMs,
                  durationMatchesCarrier,
                  status.IsValid(),
                  acceptedTotal,
                  totalFrames,
                  carrierRate);
            }
          }
        }

        LogAudioForensic(
            "AUDIOFRONTIER backend-accepted stream={} generation={} "
            "sequence={} class={} sourceSamples={} packedFrames={} "
            "written={} acceptedTotal={} remaining={} "
            "sinkDelayMs={:.6f} iecPacked={} timingValid={}",
            samples->audioSubmissionStreamId,
            samples->audioSubmissionGeneration,
            samples->audioSubmissionSequence,
            static_cast<unsigned int>(samples->audioSubmissionClass),
            samples->pkt->nb_samples,
            totalFrames,
            written,
            acceptedTotal,
            frames,
            status.GetDelay() * 1000.0,
            m_needIecPack,
            status.IsValid());
      }
    }

    if (m_requestedFormat.m_dataFormat != AE_FMT_RAW)
      m_stats->UpdateSinkDelay(status, samples->pool ? written : 0);

    // One actor turn performs one bounded sink-admission attempt.
    //
    // For synchronous sinks that admission is physical ACCEPTED/PARTIAL.
    // For RT PipeWire it is PREPARED only. A remaining exact suffix stays
    // owned by m_pendingTransport and is retried from the event loop, so
    // control messages can run before it is touched again.
    if (!pending->IsTerminal())
      return status.delay * 1000;
  }

  if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
    m_stats->UpdateSinkDelay(status, samples->pool ? 1 : 0);

  return status.delay * 1000;
}

void CActiveAESink::SwapInit(CSampleBuffer* samples)
{
  if ((m_requestedFormat.m_dataFormat == AE_FMT_RAW) && CAEUtil::S16NeedsByteSwap(AE_FMT_S16NE, m_sinkFormat.m_dataFormat))
  {
    m_swapState = NEED_BYTESWAP;
  }
  else
    m_swapState = SKIP_SWAP;
}

#define PI 3.1415926536f

void CActiveAESink::GenerateNoise()
{
  int nb_floats = m_sampleOfSilence.pkt->max_nb_samples;
  nb_floats *= m_sampleOfSilence.pkt->config.channels;
  size_t size = nb_floats*sizeof(float);

  float *noise = static_cast<float*>(KODI::MEMORY::AlignedMalloc(size, 32));
  if (!noise)
    throw std::bad_alloc();

  if (!m_streamNoise)
    memset(noise, 0, size);
  else
  {
    float R1, R2;
    for(int i = 0; i < nb_floats; i++)
    {
      do
      {
        R1 = (float) rand() / (float) RAND_MAX;
        R2 = (float) rand() / (float) RAND_MAX;
      }
      while(R1 == 0.0f);

      noise[i] = sqrt( -2.0f * log( R1 )) * cos( 2.0f * PI * R2 ) * 0.00001f;
    }
  }

  SampleConfig config = m_sampleOfSilence.pkt->config;
  std::unique_ptr<IAEResample> resampler =
      CAEResampleFactory::Create(AERESAMPLEFACTORY_QUICK_RESAMPLE);

  SampleConfig dstConfig, srcConfig;
  dstConfig.channel_layout = config.channel_layout;
  dstConfig.channels = config.channels;
  dstConfig.sample_rate = config.sample_rate;
  dstConfig.fmt = config.fmt;
  dstConfig.bits_per_sample = config.bits_per_sample;
  dstConfig.dither_bits = config.dither_bits;

  srcConfig.channel_layout = config.channel_layout;
  srcConfig.channels = config.channels;
  srcConfig.sample_rate = config.sample_rate;
  srcConfig.fmt = AV_SAMPLE_FMT_FLT;
  srcConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_sinkFormat.m_dataFormat);
  srcConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_sinkFormat.m_dataFormat);

  resampler->Init(dstConfig, srcConfig, false, false, M_SQRT1_2, nullptr, AE_QUALITY_UNKNOWN, false,
                  0.0);

  resampler->Resample(m_sampleOfSilence.pkt->data, m_sampleOfSilence.pkt->max_nb_samples,
                     (uint8_t**)&noise, m_sampleOfSilence.pkt->max_nb_samples, 1.0);

  KODI::MEMORY::AlignedFree(noise);
}

void CActiveAESink::SetSilenceTimer()
{
  if (m_extStreaming)
    m_extSilenceTimeout = XbmcThreads::EndTime<decltype(m_extSilenceTimeout)>::Max();
  else if (m_extAppFocused) // handles no playback/GUI and playback in pause and seek
  {
    // only true with AudioTrack RAW + passthrough + DTSHD formats
    const bool noSilenceOnPause =
        !m_needIecPack && m_requestedFormat.m_dataFormat == AE_FMT_RAW &&
        (m_sinkFormat.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA ||
         m_sinkFormat.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD);

    m_extSilenceTimeout = (noSilenceOnPause) ? 0ms : m_silenceTimeOut;
  }
  else
  {
    m_extSilenceTimeout = 0ms;
  }

  m_extSilenceTimer.Set(m_extSilenceTimeout);
}
