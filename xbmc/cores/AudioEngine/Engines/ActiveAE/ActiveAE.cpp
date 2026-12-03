/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAE.h"
#include "AudioTransport.h"

#include "ActiveAEDeviceChange.h"
#include "ActiveAESettings.h"
#include "ActiveAESound.h"
#include "ActiveAEStream.h"
#include "AudioDiagnostics.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Encoders/AEEncoderFFmpeg.h"
#include "cores/AudioEngine/Interfaces/IAudioCallback.h"
#include "cores/AudioEngine/Interfaces/AudioOutputDescriptor.h"
#include "cores/AudioEngine/Utils/AEStreamData.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/DataCacheCore.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/FlightRecorder.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

using namespace AE;
using namespace ActiveAE;

using namespace std::chrono_literals;

namespace
{
constexpr float STREAM_BUFFER_CAPACITY = 0.4f; // allocation headroom, not a fill target
constexpr float SINK_BUFFER_CAPACITY = 0.2f; // allocation headroom, not a fill target
constexpr float MIN_WATER_LEVEL = 0.02f; // min buffer time to prevent underrun
constexpr float MIN_WATER_LEVEL_RESAMPLE = 0.1f; // min buffer time in resample mode
constexpr double MAX_BUFFER_TIME = 0.1; // max time of a buffer in seconds;
constexpr std::uint64_t A66_FRONTIER_PROJECTION_DIAG_CALL_LIMIT = 80;
std::atomic<std::uint64_t> g_a66FrontierProjectionDiagCallOrdinal{0};

// A6.6_R1C_SYNC_BOUNDARY_DIAG
// Diagnostic-only call association. These counters have no production semantic role.
std::atomic<std::uint64_t> g_a66SyncDiagCallOrdinal{0};
constexpr std::uint64_t AUDIO_SYNC_CORRECTION_DIAG_LIMIT = 512;
std::atomic<std::uint64_t> g_audioSyncCorrectionDiagCount{0};
thread_local std::uint64_t g_a66SyncDiagLastCallOrdinal = 0;
thread_local bool g_a66SyncDiagLastCallEnabled = false;

const char* A66SyncStateName(CAESyncInfo::AESyncState state)
{
  switch (state)
  {
    case CAESyncInfo::AESyncState::SYNC_OFF:
      return "SYNC_OFF";
    case CAESyncInfo::AESyncState::SYNC_START:
      return "SYNC_START";
    case CAESyncInfo::AESyncState::SYNC_MUTE:
      return "SYNC_MUTE";
    case CAESyncInfo::AESyncState::SYNC_ADJUST:
      return "SYNC_ADJUST";
    case CAESyncInfo::AESyncState::SYNC_INSYNC:
      return "SYNC_INSYNC";
  }

  return "SYNC_UNKNOWN";
}

const char* AudioPresentationProjectionName(AudioPresentationProjection projection)
{
  switch (projection)
  {
    case AudioPresentationProjection::PHYSICAL_RATE_LINEAR:
      return "PHYSICAL_RATE_LINEAR";
    case AudioPresentationProjection::MEDIA_INTERVAL_LINEAR:
      return "MEDIA_INTERVAL_LINEAR";
    case AudioPresentationProjection::NONE:
    default:
      return "NONE";
  }
}

const char* AudioTimelineAppendFailureName(
    PostPhysicalPresentationTimeline::AppendFailure failure)
{
  using AppendFailure = PostPhysicalPresentationTimeline::AppendFailure;

  switch (failure)
  {
    case AppendFailure::NONE:
      return "NONE";
    case AppendFailure::INVALID_RECEIPT:
      return "INVALID_RECEIPT";
    case AppendFailure::NOT_MEDIA:
      return "NOT_MEDIA";
    case AppendFailure::MISSING_PTS:
      return "MISSING_PTS";
    case AppendFailure::NOT_PRESENTATION_CANDIDATE:
      return "NOT_PRESENTATION_CANDIDATE";
    case AppendFailure::NO_PROJECTION:
      return "NO_PROJECTION";
    case AppendFailure::NON_POSITIVE_PHYSICAL_DURATION:
      return "NON_POSITIVE_PHYSICAL_DURATION";
    case AppendFailure::NON_POSITIVE_MEDIA_DURATION:
      return "NON_POSITIVE_MEDIA_DURATION";
    case AppendFailure::INVALID_SPAN:
      return "INVALID_SPAN";
    case AppendFailure::EPOCH_MISMATCH:
      return "EPOCH_MISMATCH";
    case AppendFailure::STREAM_MISMATCH:
      return "STREAM_MISMATCH";
    case AppendFailure::GENERATION_MISMATCH:
      return "GENERATION_MISMATCH";
    case AppendFailure::AUTHORITY_MISMATCH:
      return "AUTHORITY_MISMATCH";
    case AppendFailure::PHYSICAL_DISCONTINUITY:
      return "PHYSICAL_DISCONTINUITY";
    case AppendFailure::SEQUENCE_ORDER:
      return "SEQUENCE_ORDER";
    case AppendFailure::MEDIA_DISCONTINUITY:
      return "MEDIA_DISCONTINUITY";
  }

  return "UNKNOWN";
}

//! \brief Retry interval for a sink that will not open, doubling to a ceiling.
//! A device that returns announces itself, so only a fault that clears by itself needs the
//! interval to stay short.
std::chrono::milliseconds ErrorRetryDelay(unsigned int consecutiveFailures)
{
  constexpr std::chrono::milliseconds FIRST{500};
  constexpr std::chrono::milliseconds CEILING{30000};

  const unsigned int doublings = std::min(consecutiveFailures ? consecutiveFailures - 1 : 0u, 8u);
  const std::chrono::milliseconds delay{FIRST.count() * (1LL << doublings)};
  return std::min(delay, CEILING);
}

bool IsDefaultDevice(const AESinkDevice& device)
{
  return StringUtils::EqualsNoCase(device.name, "default");
}

KODI::AUDIO::AudioOutputDataFormat MapAudioOutputDataFormat(AEDataFormat format)
{
  using KODI::AUDIO::AudioOutputDataFormat;

  switch (format)
  {
    case AE_FMT_U8:
      return AudioOutputDataFormat::U8;
    case AE_FMT_S16BE:
      return AudioOutputDataFormat::S16BE;
    case AE_FMT_S16LE:
      return AudioOutputDataFormat::S16LE;
    case AE_FMT_S16NE:
      return AudioOutputDataFormat::S16NE;
    case AE_FMT_S32BE:
      return AudioOutputDataFormat::S32BE;
    case AE_FMT_S32LE:
      return AudioOutputDataFormat::S32LE;
    case AE_FMT_S32NE:
      return AudioOutputDataFormat::S32NE;
    case AE_FMT_S24BE4:
      return AudioOutputDataFormat::S24BE4;
    case AE_FMT_S24LE4:
      return AudioOutputDataFormat::S24LE4;
    case AE_FMT_S24NE4:
      return AudioOutputDataFormat::S24NE4;
    case AE_FMT_S24NE4MSB:
      return AudioOutputDataFormat::S24NE4MSB;
    case AE_FMT_S24BE3:
      return AudioOutputDataFormat::S24BE3;
    case AE_FMT_S24LE3:
      return AudioOutputDataFormat::S24LE3;
    case AE_FMT_S24NE3:
      return AudioOutputDataFormat::S24NE3;
    case AE_FMT_DOUBLE:
      return AudioOutputDataFormat::DOUBLE;
    case AE_FMT_FLOAT:
      return AudioOutputDataFormat::FLOAT;
    case AE_FMT_RAW:
      return AudioOutputDataFormat::RAW;
    case AE_FMT_U8P:
      return AudioOutputDataFormat::U8P;
    case AE_FMT_S16NEP:
      return AudioOutputDataFormat::S16NEP;
    case AE_FMT_S32NEP:
      return AudioOutputDataFormat::S32NEP;
    case AE_FMT_S24NE4P:
      return AudioOutputDataFormat::S24NE4P;
    case AE_FMT_S24NE4MSBP:
      return AudioOutputDataFormat::S24NE4MSBP;
    case AE_FMT_S24NE3P:
      return AudioOutputDataFormat::S24NE3P;
    case AE_FMT_DOUBLEP:
      return AudioOutputDataFormat::DOUBLEP;
    case AE_FMT_FLOATP:
      return AudioOutputDataFormat::FLOATP;
    case AE_FMT_INVALID:
    case AE_FMT_MAX:
    default:
      return AudioOutputDataFormat::UNKNOWN;
  }
}

std::optional<KODI::AUDIO::AudioOutputStreamType> MapAudioOutputStreamType(
    CAEStreamInfo::DataType type)
{
  using KODI::AUDIO::AudioOutputStreamType;

  switch (type)
  {
    case CAEStreamInfo::STREAM_TYPE_AC3:
      return AudioOutputStreamType::AC3;
    case CAEStreamInfo::STREAM_TYPE_DTS_512:
      return AudioOutputStreamType::DTS_512;
    case CAEStreamInfo::STREAM_TYPE_DTS_1024:
      return AudioOutputStreamType::DTS_1024;
    case CAEStreamInfo::STREAM_TYPE_DTS_2048:
      return AudioOutputStreamType::DTS_2048;
    case CAEStreamInfo::STREAM_TYPE_DTSHD:
      return AudioOutputStreamType::DTSHD;
    case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
      return AudioOutputStreamType::DTSHD_CORE;
    case CAEStreamInfo::STREAM_TYPE_EAC3:
      return AudioOutputStreamType::EAC3;
    case CAEStreamInfo::STREAM_TYPE_MLP:
      return AudioOutputStreamType::MLP;
    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      return AudioOutputStreamType::TRUEHD;
    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
      return AudioOutputStreamType::DTSHD_MA;
    case CAEStreamInfo::STREAM_TYPE_NULL:
    default:
      return std::nullopt;
  }
}

KODI::AUDIO::AudioOutputDescriptor MakeAudioOutputDescriptor(
    const PhysicalOutputRealization& realization, bool iecPacked)
{
  using KODI::AUDIO::AudioOutputDataFormat;
  using KODI::AUDIO::AudioOutputRoute;

  KODI::AUDIO::AudioOutputDescriptor descriptor;
  descriptor.backend = realization.backend;
  descriptor.device = realization.openedDevice;
  descriptor.sinkDataFormat = MapAudioOutputDataFormat(realization.format.m_dataFormat);
  descriptor.sinkSampleRate = realization.format.m_sampleRate;
  descriptor.sinkChannelCount = realization.format.m_channelLayout.Count();

  if (iecPacked)
    descriptor.route = AudioOutputRoute::IEC_PACKED;
  else if (descriptor.sinkDataFormat == AudioOutputDataFormat::RAW)
    descriptor.route = AudioOutputRoute::RAW;
  else if (descriptor.sinkDataFormat != AudioOutputDataFormat::UNKNOWN)
    descriptor.route = AudioOutputRoute::PCM;

  if (descriptor.route == AudioOutputRoute::PCM)
  {
    std::uint64_t channelLayout{0};
    bool valid = realization.format.m_channelLayout.Count() > 0;
    for (unsigned int i = 0; i < realization.format.m_channelLayout.Count(); ++i)
    {
      const std::uint64_t mask =
          CAEUtil::GetAVChannelMask(realization.format.m_channelLayout[i]);
      if (mask == 0 || (channelLayout & mask) != 0)
      {
        valid = false;
        break;
      }
      channelLayout |= mask;
    }

    if (valid)
      descriptor.sinkChannelLayout = channelLayout;
  }

  if (descriptor.route == AudioOutputRoute::RAW ||
      descriptor.route == AudioOutputRoute::IEC_PACKED)
  {
    descriptor.encodedStreamType =
        MapAudioOutputStreamType(realization.format.m_streamInfo.m_type);
    if (realization.format.m_streamInfo.m_sampleRate > 0)
      descriptor.encodedSampleRate = realization.format.m_streamInfo.m_sampleRate;
    if (realization.format.m_streamInfo.m_channels > 0)
      descriptor.encodedChannelCount = realization.format.m_streamInfo.m_channels;
  }

  return descriptor;
}

bool IsSameDevice(const std::string& driver, const std::string& name, const AESinkDevice& device)
{
  return driver == device.driver && name == device.name;
}

bool IsPreferredDeviceAvailable(const AESinkDevice& configured, const AESinkDevice& validated)
{
  if (configured.driver != validated.driver)
    return false;

  if (configured.name == validated.name)
    return true;

  return !configured.friendlyName.empty() && !validated.friendlyName.empty() &&
         configured.friendlyName == validated.friendlyName;
}
} // unnamed namespace

bool ActiveAE::IsPassthroughStreamEnabled(const AudioSettings& settings,
                                          CAEStreamInfo::DataType streamType)
{
  switch (streamType)
  {
    case CAEStreamInfo::STREAM_TYPE_AC3:
      return settings.ac3passthrough;
    case CAEStreamInfo::STREAM_TYPE_DTS_512:
    case CAEStreamInfo::STREAM_TYPE_DTS_1024:
    case CAEStreamInfo::STREAM_TYPE_DTS_2048:
    case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
      return settings.dtspassthrough;
    case CAEStreamInfo::STREAM_TYPE_EAC3:
      return settings.eac3passthrough;
    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      return settings.truehdpassthrough;
    case CAEStreamInfo::STREAM_TYPE_DTSHD:
    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
      return settings.dtshdpassthrough;
    default:
      return false;
  }
}

std::optional<CAEStreamInfo::DataType> ActiveAE::ResolveTranscodePassthroughType(
    const AERawCapability& eac3Capability, const AERawCapability& ac3Capability)
{
  if (eac3Capability.state == AERawCapabilityState::NON_CURRENT ||
      ac3Capability.state == AERawCapabilityState::NON_CURRENT ||
      eac3Capability.generation != ac3Capability.generation)
  {
    return std::nullopt;
  }

  if (eac3Capability.state == AERawCapabilityState::CURRENT_SUPPORTED)
    return CAEStreamInfo::STREAM_TYPE_EAC3;

  if (ac3Capability.state == AERawCapabilityState::CURRENT_SUPPORTED)
    return CAEStreamInfo::STREAM_TYPE_AC3;

  return std::nullopt;
}

ActiveAE::SinkOutputContract ActiveAE::MakeSinkOutputContract(const AEAudioFormat& format,
                                                              const std::string& device)
{
  const AESinkDevice parsed = CAESinkFactory::ParseDevice(device);

  auto streamType = CAEStreamInfo::STREAM_TYPE_NULL;
  if (format.m_dataFormat == AE_FMT_RAW)
  {
    streamType = format.m_streamInfo.m_type;
    switch (streamType)
    {
      case CAEStreamInfo::STREAM_TYPE_DTS_512:
      case CAEStreamInfo::STREAM_TYPE_DTS_1024:
      case CAEStreamInfo::STREAM_TYPE_DTS_2048:
        streamType = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
        break;
      default:
        break;
    }
  }

  return {parsed.driver, parsed.name, format.m_dataFormat, streamType};
}

TopologyChangeScope ActiveAE::MergeTopologyChangeScope(TopologyChangeScope current,
                                                       TopologyChangeScope incoming)
{
  return static_cast<int>(current) >= static_cast<int>(incoming) ? current : incoming;
}

bool ActiveAE::ShouldStartTopologyArbitrationForDeviceCount(bool topologyArbitrationActive,
                                                            bool currentDeviceExists)
{
  return topologyArbitrationActive || !currentDeviceExists;
}

std::uint64_t ActiveAE::AllocateTopologyArbitrationId(std::uint64_t& nextId)
{
  return nextId++;
}

bool ActiveAE::IsTopologyResultForArbitration(const TopologyArbitration& arbitration,
                                              const SinkTopologyResult& result)
{
  return arbitration.transactionId != 0 &&
         result.transactionId == arbitration.transactionId;
}

bool ActiveAE::NoteTopologyArbitrationEvent(TopologyArbitration& arbitration,
                                            TopologyChangeScope scope)
{
  arbitration.scope = MergeTopologyChangeScope(arbitration.scope, scope);
  if (arbitration.probeInFlight)
  {
    arbitration.reprobeRequested = true;
    return false;
  }

  arbitration.probeInFlight = true;
  return true;
}

bool ActiveAE::ConsumeTopologyTransition(TopologyArbitration& arbitration)
{
  if (arbitration.reprobeRequested)
  {
    arbitration.reprobeRequested = false;
    arbitration.probeInFlight = true;
    return true;
  }

  arbitration.probeInFlight = false;
  return false;
}

void ActiveAE::NormalizeStreamOutputContract(AEAudioFormat& format)
{
  if (format.m_dataFormat != AE_FMT_RAW)
    format.m_streamInfo = {};
}

float ActiveAE::CalculateStreamWorkingTarget(bool streamResampling,
                                             bool transcode,
                                             const AEAudioFormat& encoderFormat)
{
  float target = streamResampling ? MIN_WATER_LEVEL_RESAMPLE : MIN_WATER_LEVEL;

  if (transcode && encoderFormat.m_frames > 0 && encoderFormat.m_sampleRate > 0)
  {
    const float encoderQuantum =
        static_cast<float>(encoderFormat.m_frames) /
        static_cast<float>(encoderFormat.m_sampleRate);
    target = std::max(target, encoderQuantum);
  }

  return target;
}

ActiveAE::ProvisionalStreamResolution ActiveAE::ResolveProvisionalStream(
    bool activationSucceeded, bool rollbackSucceeded)
{
  if (activationSucceeded)
    return ProvisionalStreamResolution::COMMITTED;
  return rollbackSucceeded ? ProvisionalStreamResolution::ROLLED_BACK
                           : ProvisionalStreamResolution::ROLLBACK_FAILED;
}

bool ActiveAE::ControlMessageReferencesStream(const Message& message, const CActiveAEStream* stream)
{
  switch (message.signal)
  {
    case CActiveAEControlProtocol::PAUSESTREAM:
    case CActiveAEControlProtocol::RESUMESTREAM:
    case CActiveAEControlProtocol::FLUSHSTREAM:
      return message.payloadSize == sizeof(CActiveAEStream*) &&
             *reinterpret_cast<CActiveAEStream* const*>(message.data) == stream;
    case CActiveAEControlProtocol::STREAMRGAIN:
    case CActiveAEControlProtocol::STREAMVOLUME:
    case CActiveAEControlProtocol::STREAMAMP:
    case CActiveAEControlProtocol::STREAMRESAMPLERATIO:
    case CActiveAEControlProtocol::STREAMRESAMPLEMODE:
      return message.payloadSize == sizeof(MsgStreamParameter) &&
             reinterpret_cast<const MsgStreamParameter*>(message.data)->stream == stream;
    case CActiveAEControlProtocol::STREAMFADE:
      return message.payloadSize == sizeof(MsgStreamFade) &&
             reinterpret_cast<const MsgStreamFade*>(message.data)->stream == stream;
    case CActiveAEControlProtocol::STREAMFFMPEGINFO:
      return message.payloadSize == sizeof(MsgStreamFFmpegInfo) &&
             reinterpret_cast<const MsgStreamFFmpegInfo*>(message.data)->stream == stream;
    default:
      return false;
  }
}

bool ActiveAE::DataMessageReferencesStream(const Message& message, const CActiveAEStream* stream)
{
  switch (message.signal)
  {
    case CActiveAEDataProtocol::FREESTREAM:
      return message.payloadSize == sizeof(MsgStreamFree) &&
             reinterpret_cast<const MsgStreamFree*>(message.data)->stream == stream;
    case CActiveAEDataProtocol::STREAMSAMPLE:
      return message.payloadSize == sizeof(MsgStreamSample) &&
             reinterpret_cast<const MsgStreamSample*>(message.data)->stream == stream;
    case CActiveAEDataProtocol::DRAINSTREAM:
      return message.payloadSize == sizeof(CActiveAEStream*) &&
             *reinterpret_cast<CActiveAEStream* const*>(message.data) == stream;
    default:
      return false;
  }
}

void CEngineStats::Reset(unsigned int sampleRate, bool pcm)
{
  std::unique_lock lock(m_lock);

  // A6_DELAY_STATUS_VALIDITY
  // Reset establishes no physical timing fact.
  m_sinkDelay.Invalidate();

  // A6_C1_FRONTIER_RESET
  m_audioPresentationFrontier = {};
  if (m_audioPresentationTimeline)
    m_audioPresentationTimeline->Clear();
  m_audioPresentationContaminated = false;
  m_audioPresentationPhysicalAfterContaminationMs = 0.0;
  m_audioPresentationAwaitingDiscard = false;

  m_sinkSampleRate = sampleRate;
  m_bufferedSamples = 0;
  m_suspended = false;
  m_sinkAvailable = true;
  m_pcmOutput = pcm;
}

void CEngineStats::InvalidateSink()
{
  std::unique_lock lock(m_lock);

  // A6_DELAY_STATUS_VALIDITY
  m_sinkDelay.Invalidate();

  // A6_C1_FRONTIER_SINK_INVALIDATE
  m_audioPresentationFrontier = {};
  if (m_audioPresentationTimeline)
    m_audioPresentationTimeline->Clear();
  m_audioPresentationContaminated = false;
  m_audioPresentationPhysicalAfterContaminationMs = 0.0;
  m_audioPresentationAwaitingDiscard = false;

  m_sinkSampleRate = 0;
  m_bufferedSamples = 0;
  m_sinkCacheTotal = 0;
  m_sinkLatency = 0;
  m_sinkAvailable = false;
  m_pcmOutput = true;
  m_sinkNeedIecPack = false;
  m_sinkFormat = {};
  m_sinkFormat.m_dataFormat = AE_FMT_INVALID;
}

// A6_DELAY_STATUS_VALIDITY
void CEngineStats::InvalidateSinkDelay()
{
  std::unique_lock lock(m_lock);
  m_sinkDelay.Invalidate();

  // A6_C1_FRONTIER_DISCONTINUITY_INVALIDATE
  //
  // The old generation loses timing authority synchronously.
  //
  // A new backend write is not allowed to establish presentation
  // authority until the receiver-owned sink DISCARD has completed.
  ClearAudioPresentationPhysicalHistoryLocked();
  m_audioPresentationAwaitingDiscard = true;
}

void CEngineStats::RetirePhysicalSinkDomain()
{
  std::unique_lock lock(m_lock);
  m_sinkDelay.Invalidate();
  ClearAudioPresentationPhysicalHistoryLocked();
}

// A6_C1_FRONTIER_DISCARD_CONFIRM
void CEngineStats::ConfirmAudioPresentationDiscard(bool discarded)
{
  std::unique_lock lock(m_lock);

  // DISCARD destroys any previously published physical tail.
  m_audioPresentationFrontier = {};
  if (m_audioPresentationTimeline)
    m_audioPresentationTimeline->Clear();

  if (!discarded)
    return;

  m_audioPresentationAwaitingDiscard = false;
  m_audioPresentationContaminated = false;
  m_audioPresentationPhysicalAfterContaminationMs = 0.0;
}

// A6.6_03A3B1_STATS_TIMELINE
void CEngineStats::ClearAudioPresentationPhysicalHistory()
{
  std::unique_lock lock(m_lock);

  ClearAudioPresentationPhysicalHistoryLocked();
}

void CEngineStats::ClearAudioPresentationPhysicalHistoryLocked()
{
  m_audioPresentationFrontier = {};

  if (m_audioPresentationTimeline)
    m_audioPresentationTimeline->Clear();

  m_audioPresentationContaminated = false;
  m_audioPresentationPhysicalAfterContaminationMs = 0.0;

  // Preserve the logical discard barrier.
  //
  // Only receiver-owned ConfirmAudioPresentationDiscard() may reopen
  // presentation authority after discontinuity revocation.
}


// A6.6_03A3B1_STATS_TIMELINE
bool CEngineStats::ObserveAudioPresentationPhysicalReceipt(
    const PhysicalAudioReceipt& receipt)
{
  std::unique_lock lock(m_lock);

  if (m_audioPresentationAwaitingDiscard)
  {
    m_audioPresentationFrontier = {};

    if (m_audioPresentationTimeline)
      m_audioPresentationTimeline->Clear();

    return false;
  }

  // Only an exact MEDIA presentation candidate may extend authoritative
  // post-physical projection history.
  if (!receipt.IsValid() ||
      receipt.submissionClass != 1 ||
      !receipt.presentation.hasPts ||
      !receipt.presentation.presentationCandidate ||
      receipt.presentation.projection ==
          AudioPresentationProjection::NONE)
  {
    m_audioPresentationFrontier = {};

    if (m_audioPresentationTimeline)
      m_audioPresentationTimeline->Clear();

    return false;
  }

  if (receipt.presentation.projection ==
      AudioPresentationProjection::NONE)
  {
    m_audioPresentationFrontier = {};

    if (m_audioPresentationTimeline)
      m_audioPresentationTimeline->Clear();

    return false;
  }

  // PHYSICAL_RATE_LINEAR keeps its existing receipt/generation authority
  // semantics. Retain the physical timeline only as passive source-lineage
  // evidence; continuity failure must not reject the physical receipt.
  if (receipt.presentation.projection ==
      AudioPresentationProjection::PHYSICAL_RATE_LINEAR)
  {
    if (!m_audioPresentationTimeline)
    {
      m_audioPresentationTimeline =
          std::make_shared<
              PostPhysicalPresentationTimeline>();
    }

    const bool forensicTraceEnabled = IsAudioForensicTraceEnabled();
    const auto appendFailure =
        forensicTraceEnabled
            ? m_audioPresentationTimeline->DiagnoseAppend(receipt)
            : PostPhysicalPresentationTimeline::AppendFailure::NONE;
    const bool timelineWasEmpty = m_audioPresentationTimeline->Empty();
    const auto* previousTail = m_audioPresentationTimeline->Tail();
    const std::uint64_t previousTailEndFrame =
        previousTail ? previousTail->endFrame : 0;
    const double previousTailMediaEndPtsMs =
        previousTail ? previousTail->mediaEndPtsMs : 0.0;
    const bool previousTailSourceSpanValid =
        previousTail && previousTail->sourceSpan.IsValid();
    const std::uint64_t previousTailFirstOrdinal =
        previousTail ? previousTail->sourceSpan.firstOrdinal : 0;
    const std::uint64_t previousTailLastOrdinal =
        previousTail ? previousTail->sourceSpan.lastOrdinal : 0;
    const bool appended = m_audioPresentationTimeline->Append(receipt);

    if (!appended)
    {
      if (forensicTraceEnabled)
      {
        const AudioTimelineAppendForensicState state{
            appendFailure,
            timelineWasEmpty,
            receipt.streamId,
            receipt.generation};

        if (!m_audioTimelineAppendForensicState ||
            *m_audioTimelineAppendForensicState != state)
        {
          m_audioTimelineAppendForensicState = state;

          const auto& sourceSpan = receipt.presentation.sourceSpan;
          const bool authorityPresent = static_cast<bool>(receipt.authority);
          const std::uint64_t authorityGeneration =
              authorityPresent
                  ? receipt.authority->generation.load(
                        std::memory_order_acquire)
                  : 0;

          LogAudioForensic(
              "A6TIMELINE append-fail reason={} "
              "receiptStream={} receiptGeneration={} receiptSequence={} "
              "beginFrame={} endFrame={} physicalDurationMs={:.6f} "
              "startPtsMs={:.6f} durationMs={:.6f} projection={} "
              "sourceSpanValid={} sourceFirstOrdinal={} sourceLastOrdinal={} "
              "authority={} authorityGeneration={} outputRealization={} "
              "iecPacked={} timelineEmpty={} timelineSize={} "
              "timelineStream={} timelineGeneration={} timelineTailSequence={} "
              "timelinePhysicalCoverageMs={:.6f} "
              "timelineTailEndFrame={} timelineTailMediaEndPtsMs={:.6f} "
              "timelineTailSourceSpanValid={} timelineTailFirstOrdinal={} "
              "timelineTailLastOrdinal={}",
              AudioTimelineAppendFailureName(appendFailure),
              receipt.streamId,
              receipt.generation,
              receipt.sequence,
              receipt.beginFrame,
              receipt.endFrame,
              receipt.PhysicalReceiptDurationMs(),
              receipt.presentation.startPtsMs,
              receipt.presentation.durationMs,
              AudioPresentationProjectionName(receipt.presentation.projection),
              sourceSpan.IsValid(),
              sourceSpan.firstOrdinal,
              sourceSpan.lastOrdinal,
              authorityPresent,
              authorityGeneration,
              static_cast<bool>(receipt.outputRealization),
              receipt.presentation.iecPacked,
              timelineWasEmpty,
              m_audioPresentationTimeline->Size(),
              m_audioPresentationTimeline->StreamId(),
              m_audioPresentationTimeline->Generation(),
              m_audioPresentationTimeline->TailSequence(),
              m_audioPresentationTimeline->PhysicalCoverageMs(),
              previousTailEndFrame,
              previousTailMediaEndPtsMs,
              previousTailSourceSpanValid,
              previousTailFirstOrdinal,
              previousTailLastOrdinal);
        }
      }

      m_audioPresentationTimeline->Clear();
    }
    else
    {
      m_audioTimelineAppendForensicState.reset();
    }

    return true;
  }

  if (!receipt.authority)
  {
    m_audioPresentationFrontier = {};

    if (m_audioPresentationTimeline)
      m_audioPresentationTimeline->Clear();

    return false;
  }

  const std::uint64_t currentGeneration =
      receipt.authority->generation.load(
          std::memory_order_acquire);

  if (!receipt.MatchesGeneration(
          currentGeneration))
  {
    m_audioPresentationFrontier = {};

    if (m_audioPresentationTimeline)
      m_audioPresentationTimeline->Clear();

    return false;
  }

  if (!m_audioPresentationTimeline)
  {
    m_audioPresentationTimeline =
        std::make_shared<
            PostPhysicalPresentationTimeline>();
  }

  if (!m_audioPresentationTimeline->Append(
          receipt))
  {
    m_audioPresentationFrontier = {};
    return false;
  }

  return true;
}


// A6_C1_FRONTIER_CONTAMINATION
void CEngineStats::ObserveAudioPresentationNonMedia()
{
  std::unique_lock lock(m_lock);

  if (m_audioPresentationAwaitingDiscard)
    return;

  // A synthetic/silence carrier occupies physical presentation time but
  // has no MEDIA PTS.  Do not construct a MEDIA frontier through it.
  m_audioPresentationFrontier = {};
  if (m_audioPresentationTimeline)
    m_audioPresentationTimeline->Clear();
  m_audioPresentationContaminated = true;
  m_audioPresentationPhysicalAfterContaminationMs = 0.0;
}

// A6.6_03A2_PRESENTATION_PROJECTION
//
// Physical FIFO progress after non-MEDIA contamination.
//
// The accumulated value and physicalDelay are intentionally in the SAME
// physical-time domain. MEDIA PTS scaling belongs exclusively to receipt
// projection helpers and never enters this contamination-retirement test.
void CEngineStats::ObserveAudioPresentationPhysicalProgress(
    double acceptedPhysicalDurationMs,
    const AEDelayStatus& physicalDelay)
{
  std::unique_lock lock(m_lock);

  if (m_audioPresentationAwaitingDiscard ||
      !m_audioPresentationContaminated ||
      acceptedPhysicalDurationMs <= 0.0)
  {
    return;
  }

  m_audioPresentationPhysicalAfterContaminationMs +=
      acceptedPhysicalDurationMs;

  if (!physicalDelay.IsValid())
    return;

  const double physicalDelayMs =
      physicalDelay.GetDelay() * 1000.0;

  if (physicalDelayMs < 0.0)
    return;

  // If physically receipted MEDIA carrier time after the most recent
  // contaminant now spans at least the entire physical FIFO depth, FIFO
  // order proves that the contaminating non-media output is behind the
  // presentation head.
  //
  // 0.25 ms is arithmetic/measurement tolerance, not buffering policy.
  if (m_audioPresentationPhysicalAfterContaminationMs + 0.25 >=
      physicalDelayMs)
  {
    m_audioPresentationContaminated = false;
    m_audioPresentationPhysicalAfterContaminationMs = 0.0;
  }
}

// A6_C1_FRONTIER_PUBLISH
// A6.6_03A3B3_FRONTIER_CUTOVER
bool CEngineStats::PublishAudioPresentationFrontier(
    const AudioPresentationFrontier& frontier)
{
  std::unique_lock lock(m_lock);

  if (m_audioPresentationAwaitingDiscard ||
      m_audioPresentationContaminated ||
      !frontier.valid ||
      !frontier.physicalDelay.IsValid() ||
      frontier.carrierRate == 0 ||
      frontier.totalCarrierFrames == 0 ||
      frontier.acceptedCarrierFrames == 0 ||
      frontier.acceptedCarrierFrames >
          frontier.totalCarrierFrames ||
      frontier.projection ==
          AudioPresentationProjection::NONE)
  {
    return false;
  }

  const double physicalDelayMs =
      frontier.physicalDelay.GetDelay() *
      1000.0;

  if (physicalDelayMs <= 0.0)
    return false;

  switch (frontier.projection)
  {
    case AudioPresentationProjection::
        PHYSICAL_RATE_LINEAR:
    {
      // Existing qualified TrueHD relationship:
      //
      //     MEDIA ms == PHYSICAL carrier ms
      //
      // No retained variable-ratio history is required.
      break;
    }

    case AudioPresentationProjection::
        MEDIA_INTERVAL_LINEAR:
    {
      // Exact transformed PCM requires downstream physical history whose
      // current tail is the same realised carrier as this frontier.
      if (!m_audioPresentationTimeline ||
          m_audioPresentationTimeline->Empty() ||
          m_audioPresentationTimeline->StreamId() !=
              frontier.streamId ||
          m_audioPresentationTimeline->Generation() !=
              frontier.generation ||
          m_audioPresentationTimeline->TailSequence() !=
              frontier.sequence)
      {
        return false;
      }

      const auto authority =
          m_audioPresentationTimeline->Authority();

      if (!authority ||
          authority->generation.load(
              std::memory_order_acquire) !=
              frontier.generation)
      {
        return false;
      }

      // Publication is permitted only if exact retained physical history
      // already covers the complete CURRENT backend depth.
      PresentationHeadProjection ignoredProjection;

      if (!m_audioPresentationTimeline
               ->ProjectPresentationHead(
                   physicalDelayMs,
                   ignoredProjection))
      {
        return false;
      }

      // Retire history at the semantic frontier publication boundary. A
      // diagnostic frontier read must not be responsible for keeping this
      // physical timeline bounded.
      if (!m_audioPresentationTimeline
               ->PrunePlayedPrefix(
                   physicalDelayMs))
      {
        return false;
      }

      break;
    }

    case AudioPresentationProjection::NONE:
    default:
      return false;
  }

  AudioPresentationFrontier qualifiedFrontier =
      frontier;
  qualifiedFrontier.sourceSpan = {};
  qualifiedFrontier.sourceAuthority.reset();

  if (m_audioPresentationTimeline &&
      !m_audioPresentationTimeline->Empty() &&
      m_audioPresentationTimeline->StreamId() == frontier.streamId &&
      m_audioPresentationTimeline->Generation() == frontier.generation &&
      m_audioPresentationTimeline->TailSequence() == frontier.sequence)
  {
    qualifiedFrontier.outputRealization.reset();
    qualifiedFrontier.iecPacked = false;

    const auto authority =
        m_audioPresentationTimeline->Authority();

    const bool currentAuthority =
        authority &&
        authority->generation.load(
            std::memory_order_acquire) ==
            frontier.generation;

    PresentationHeadProjection projection;
    if (!currentAuthority ||
        !m_audioPresentationTimeline->ProjectPresentationHead(
            physicalDelayMs, projection))
    {
      if (frontier.projection ==
          AudioPresentationProjection::MEDIA_INTERVAL_LINEAR)
      {
        return false;
      }
    }
    else
    {
      qualifiedFrontier.sourceSpan = projection.sourceSpan;
      qualifiedFrontier.sourceAuthority = projection.sourceAuthority;
      qualifiedFrontier.outputRealization = projection.outputRealization;
      qualifiedFrontier.iecPacked = projection.iecPacked;
    }
  }

  m_audioPresentationFrontier =
      qualifiedFrontier;

  // Never freeze the presentation head at publication.
  //
  // AEDelayStatus continues to decay with wall time; Get() must therefore
  // project the CURRENT physical delay every time authority is consumed.
  m_audioPresentationFrontier.presentationHeadPtsMs =
      0.0;

  return true;
}

// A6_C1_FRONTIER_READ
// A6.6_03A3B3_FRONTIER_CUTOVER
bool CEngineStats::GetAudioPresentationFrontier(
    AudioPresentationFrontier& frontier)
{
  std::unique_lock lock(m_lock);
  return GetAudioPresentationFrontierLocked(frontier);
}

bool CEngineStats::GetAudioPresentationFrontierLocked(
    AudioPresentationFrontier& frontier)
{

  if (m_audioPresentationAwaitingDiscard ||
      m_audioPresentationContaminated ||
      !m_audioPresentationFrontier.valid ||
      !m_audioPresentationFrontier.physicalDelay.IsValid())
  {
    return false;
  }

  const double physicalDelayMs =
      m_audioPresentationFrontier
          .physicalDelay.GetDelay() *
      1000.0;

  // The physical tail must still be ahead of the presentation head.
  if (physicalDelayMs <= 0.0)
    return false;

  frontier =
      m_audioPresentationFrontier;

  switch (frontier.projection)
  {
    case AudioPresentationProjection::
        PHYSICAL_RATE_LINEAR:
    {
      // Preserve exact existing TrueHD mathematics.
      frontier.presentationHeadPtsMs =
          frontier.acceptedEndPtsMs -
          physicalDelayMs;

      frontier.sourceSpan = {};
      frontier.sourceAuthority.reset();

      const bool timelineExists = static_cast<bool>(m_audioPresentationTimeline);
      const bool timelineEmpty =
          !timelineExists || m_audioPresentationTimeline->Empty();
      const std::uint64_t timelineStreamId =
          timelineExists ? m_audioPresentationTimeline->StreamId() : 0;
      const std::uint64_t timelineGeneration =
          timelineExists ? m_audioPresentationTimeline->Generation() : 0;
      const std::uint64_t timelineTailSequence =
          timelineExists ? m_audioPresentationTimeline->TailSequence() : 0;
      const bool streamMatch =
          !timelineEmpty && timelineStreamId == frontier.streamId;
      const bool generationMatch =
          !timelineEmpty && timelineGeneration == frontier.generation;
      const bool sequenceMatch =
          !timelineEmpty && timelineTailSequence == frontier.sequence;
      const bool timelineGate = streamMatch && generationMatch && sequenceMatch;
      const auto timelineAuthority =
          !timelineEmpty ? m_audioPresentationTimeline->Authority()
                          : std::shared_ptr<AudioSubmissionAuthority>{};
      const bool authorityPresent = static_cast<bool>(timelineAuthority);
      bool projectionAttempted = false;
      bool projectionSucceeded = false;
      AudioSourceOrdinalSpan projectedSourceSpan;
      bool projectedSourceAuthority = false;

      if (timelineGate)
      {
        frontier.outputRealization.reset();
        frontier.iecPacked = false;

        const auto& authority = timelineAuthority;

        if (authority)
        {
          PresentationHeadProjection projection;
          projectionAttempted = true;
          if (m_audioPresentationTimeline->ProjectPresentationHead(
                  physicalDelayMs, projection))
          {
            projectionSucceeded = true;
            frontier.sourceSpan = projection.sourceSpan;
            frontier.sourceAuthority = projection.sourceAuthority;
            frontier.outputRealization = projection.outputRealization;
            frontier.iecPacked = projection.iecPacked;
            projectedSourceSpan = projection.sourceSpan;
            projectedSourceAuthority = static_cast<bool>(projection.sourceAuthority);
          }
        }

      }

      if (IsAudioForensicTraceEnabled() &&
          g_a66FrontierProjectionDiagCallOrdinal.fetch_add(
              1, std::memory_order_relaxed) <
              A66_FRONTIER_PROJECTION_DIAG_CALL_LIMIT)
      {
        LogAudioForensic(
            "AUDIOFRONTIER physical-projection "
            "storedSequence={} timelineExists={} timelineEmpty={} "
            "timelineStreamId={} timelineGeneration={} "
            "timelineTailSequence={} streamMatch={} generationMatch={} "
            "sequenceMatch={} authorityPresent={} projectionAttempted={} "
            "projectionSucceeded={} projectedSourceSpanValid={} "
            "projectedFirstOrdinal={} projectedLastOrdinal={} "
            "projectedSourceAuthority={}",
            frontier.sequence,
            timelineExists,
            timelineEmpty,
            timelineStreamId,
            timelineGeneration,
            timelineTailSequence,
            streamMatch,
            generationMatch,
            sequenceMatch,
            authorityPresent,
            projectionAttempted,
            projectionSucceeded,
            projectedSourceSpan.IsValid(),
            projectedSourceSpan.firstOrdinal,
            projectedSourceSpan.lastOrdinal,
            projectedSourceAuthority);
      }

      return true;
    }

    case AudioPresentationProjection::
        MEDIA_INTERVAL_LINEAR:
    {
      if (!m_audioPresentationTimeline ||
          m_audioPresentationTimeline->Empty() ||
          m_audioPresentationTimeline->StreamId() !=
              frontier.streamId ||
          m_audioPresentationTimeline->Generation() !=
              frontier.generation ||
          m_audioPresentationTimeline->TailSequence() !=
              frontier.sequence)
      {
        return false;
      }

      const auto authority =
          m_audioPresentationTimeline->Authority();

      if (!authority)
        return false;

      const std::uint64_t currentGeneration =
          authority->generation.load(
              std::memory_order_acquire);

      if (currentGeneration !=
          frontier.generation)
      {
        // Logical revoke wins over previously retained physical history.
        m_audioPresentationFrontier = {};
        m_audioPresentationTimeline->Clear();
        return false;
      }

      PresentationHeadProjection projection;

      // Walk backward through each retained physical carrier using that
      // carrier's own MEDIA/physical mapping.
      //
      // Never extrapolate a multi-carrier delay with the newest ratio.
      if (!m_audioPresentationTimeline
               ->ProjectPresentationHead(
                   physicalDelayMs,
                   projection))
      {
        return false;
      }

      frontier.presentationHeadPtsMs =
          projection.presentationHeadPtsMs;
      frontier.sourceSpan =
          projection.sourceSpan;
      frontier.sourceAuthority =
          projection.sourceAuthority;
      frontier.outputRealization =
          projection.outputRealization;
      frontier.iecPacked =
          projection.iecPacked;

      return true;
    }

    case AudioPresentationProjection::NONE:
    default:
      return false;
  }
}

bool CEngineStats::GetAudioPresentationInfo(
    KODI::AUDIO::AudioPresentationInfo& info)
{
  std::unique_lock lock(m_lock);

  info = {};

  AudioPresentationFrontier frontier;
  const bool frontierValid = GetAudioPresentationFrontierLocked(frontier);

  auto logForensicTransition = [&](PresentedAudioSourceResolutionStatus resolution,
                                   bool sourcePresent, bool outputPresent)
  {
    if (!IsAudioForensicTraceEnabled())
      return;

    const bool timelinePresent = static_cast<bool>(m_audioPresentationTimeline);
    const bool timelineEmpty =
        !timelinePresent || m_audioPresentationTimeline->Empty();
    const std::uint64_t timelineStreamId =
        timelinePresent ? m_audioPresentationTimeline->StreamId() : 0;
    const std::uint64_t timelineGeneration =
        timelinePresent ? m_audioPresentationTimeline->Generation() : 0;

    AudioPresentationForensicState state;
    state.frontierValid = frontierValid && frontier.valid;
    state.streamId = frontier.streamId;
    state.generation = frontier.generation;
    state.projection = frontier.projection;
    state.sourceSpanValid = frontier.sourceSpan.IsValid();
    state.sourceAuthorityPresent = static_cast<bool>(frontier.sourceAuthority);
    state.authorityGeneration = state.sourceAuthorityPresent
                                    ? frontier.sourceAuthority->generation.load(
                                          std::memory_order_acquire)
                                    : 0;
    state.resolution = resolution;
    state.sourcePresent = sourcePresent;
    state.outputRealizationPresent = static_cast<bool>(frontier.outputRealization);
    state.outputPresent = outputPresent;
    state.iecPacked = frontier.iecPacked;
    state.timelinePresent = timelinePresent;
    state.timelineEmpty = timelineEmpty;
    state.timelineStreamId = timelineStreamId;
    state.timelineGeneration = timelineGeneration;

    if (m_audioPresentationForensicState &&
        *m_audioPresentationForensicState == state)
      return;

    m_audioPresentationForensicState = state;

    const char* resolutionName = "UNAVAILABLE";
    switch (resolution)
    {
      case PresentedAudioSourceResolutionStatus::RESOLVED:
        resolutionName = "RESOLVED";
        break;
      case PresentedAudioSourceResolutionStatus::REVOKED:
        resolutionName = "REVOKED";
        break;
      case PresentedAudioSourceResolutionStatus::UNAVAILABLE:
      default:
        break;
    }

    const bool streamMatch = !timelineEmpty &&
                             timelineStreamId == frontier.streamId;
    const bool generationMatch = !timelineEmpty &&
                                 timelineGeneration == frontier.generation;
    const bool sequenceMatch =
        !timelineEmpty &&
        m_audioPresentationTimeline->TailSequence() == frontier.sequence;

    LogAudioForensic(
        "A6SOURCE state={} frontierValid={} stream={} generation={} "
        "sequence={} projection={} headPtsMs={:.6f} "
        "spanValid={} spanStream={} spanGeneration={} firstOrdinal={} "
        "lastOrdinal={} authority={} authorityGeneration={} "
        "resolution={} sourcePresent={} outputRealization={} "
        "outputPresent={} iecPacked={} timelinePresent={} timelineEmpty={} "
        "timelineStream={} timelineGeneration={} timelineTail={} "
        "streamMatch={} generationMatch={} sequenceMatch={}",
        resolutionName,
        state.frontierValid,
        frontier.streamId,
        frontier.generation,
        frontier.sequence,
        AudioPresentationProjectionName(frontier.projection),
        frontier.presentationHeadPtsMs,
        state.sourceSpanValid,
        frontier.sourceSpan.streamId,
        frontier.sourceSpan.submissionGeneration,
        frontier.sourceSpan.firstOrdinal,
        frontier.sourceSpan.lastOrdinal,
        state.sourceAuthorityPresent,
        state.authorityGeneration,
        resolutionName,
        sourcePresent,
        static_cast<bool>(frontier.outputRealization),
        outputPresent,
        frontier.iecPacked,
        timelinePresent,
        timelineEmpty,
        timelineStreamId,
        timelineGeneration,
        timelineEmpty ? 0 : m_audioPresentationTimeline->TailSequence(),
        streamMatch,
        generationMatch,
        sequenceMatch);
  };

  if (!frontierValid)
  {
    logForensicTransition(
        PresentedAudioSourceResolutionStatus::UNAVAILABLE, false, false);
    return false;
  }

  const auto resolution =
      ResolvePresentedAudioSourceLocked(frontier);
  if (resolution.status ==
      PresentedAudioSourceResolutionStatus::REVOKED)
  {
    logForensicTransition(resolution.status, false, false);
    return false;
  }

  info.presentationHeadPtsMs =
      frontier.presentationHeadPtsMs;

  if (resolution.status ==
      PresentedAudioSourceResolutionStatus::RESOLVED)
    info.source = resolution.source->descriptor;

  if (frontier.outputRealization)
  {
    info.output = MakeAudioOutputDescriptor(
        *frontier.outputRealization, frontier.iecPacked);
  }

  logForensicTransition(resolution.status, info.source.has_value(),
                        info.output.has_value());

  return true;
}

std::optional<QualifiedAudioSource>
CEngineStats::ResolvePresentedAudioSource(
    const AudioPresentationFrontier& frontier) const
{
  std::unique_lock lock(m_lock);
  const auto resolution =
      ResolvePresentedAudioSourceLocked(frontier);
  if (resolution.status ==
      PresentedAudioSourceResolutionStatus::RESOLVED)
    return resolution.source;
  return std::nullopt;
}

CEngineStats::PresentedAudioSourceResolution
CEngineStats::ResolvePresentedAudioSourceLocked(
    const AudioPresentationFrontier& frontier) const
{
  if (!frontier.valid ||
      !frontier.sourceAuthority)
  {
    return {};
  }

  if (frontier.sourceAuthority->generation.load(
          std::memory_order_acquire) != frontier.generation)
  {
    return {PresentedAudioSourceResolutionStatus::REVOKED, std::nullopt};
  }

  if (!frontier.sourceSpan.IsValid() ||
      frontier.sourceSpan.streamId != frontier.streamId ||
      frontier.sourceSpan.submissionGeneration != frontier.generation)
  {
    return {};
  }

  auto source = frontier.sourceAuthority->ResolveSource(
      frontier.sourceSpan);
  if (!source || !source->IsValid())
    return {};

  return {PresentedAudioSourceResolutionStatus::RESOLVED, source};
}

void CEngineStats::UpdateSinkDelay(const AEDelayStatus& status, int samples)
{
  std::unique_lock lock(m_lock);

  // Physical timing publication and sample accounting are separate facts.
  // An unavailable measurement may retire samples but may not manufacture
  // new presentation timing.
  if (status.IsValid())
    m_sinkDelay = status;

  if (samples > m_bufferedSamples)
  {
    CLog::Log(LOGERROR, "CEngineStats::UpdateSinkDelay - inconsistency in buffer time");
  }
  else
    m_bufferedSamples -= samples;
}

void CEngineStats::RetireSinkSamples(int samples)
{
  std::unique_lock lock(m_lock);

  if (samples < 0 || samples > m_bufferedSamples)
  {
    CLog::Log(LOGERROR,
              "CEngineStats::RetireSinkSamples - inconsistency in buffer time");
    return;
  }

  m_bufferedSamples -= samples;
}

void CEngineStats::AddSamples(int samples, const std::list<CActiveAEStream*>& streams)
{
  std::unique_lock lock(m_lock);
  m_bufferedSamples += samples;

  for (auto stream : streams)
  {
    UpdateStream(stream);
  }
}

void CEngineStats::GetDelay(AEDelayStatus& status)
{
  std::unique_lock lock(m_lock);
  status = m_sinkDelay;
  if (!m_sinkAvailable)
    return;
  if (m_pcmOutput)
    status.delay += static_cast<double>(m_bufferedSamples) / m_sinkSampleRate;
  else
    status.delay +=
        static_cast<double>(m_bufferedSamples) * m_sinkFormat.m_streamInfo.GetDuration() / 1000;
}

void CEngineStats::AddStream(unsigned int streamid)
{
  StreamStats stream;
  stream.m_streamId = streamid;
  stream.m_bufferedTime = 0;
  stream.m_resampleRatio = 1.0;
  stream.m_syncError = 0;
  stream.m_syncState = CAESyncInfo::AESyncState::SYNC_OFF;
  m_streamStats.push_back(stream);
}

void CEngineStats::RemoveStream(unsigned int streamid)
{
  for (auto it = m_streamStats.begin(); it != m_streamStats.end(); ++it)
  {
    if (it->m_streamId == streamid)
    {
      m_streamStats.erase(it);
      return;
    }
  }
}

void CEngineStats::UpdateStream(CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      float delay = 0;
      str.m_syncState = stream->m_syncState;
      str.m_syncError = stream->m_syncError.GetLastError(str.m_errorTime);
      if (stream->m_processingBuffers)
      {
        str.m_resampleRatio = stream->m_processingBuffers->GetRR();
        delay += stream->m_processingBuffers->GetDelay();
      }
      else
      {
        str.m_resampleRatio = 1.0;
      }

      std::unique_lock lock(stream->m_statsLock);
      std::deque<CSampleBuffer*>::iterator itBuf;
      for(itBuf=stream->m_processingSamples.begin(); itBuf!=stream->m_processingSamples.end(); ++itBuf)
      {
        if (!m_sinkAvailable)
          break;
        if (m_pcmOutput)
          delay += (float)(*itBuf)->pkt->nb_samples / (*itBuf)->pkt->config.sample_rate;
        else
          delay += static_cast<float>(m_sinkFormat.m_streamInfo.GetDuration() / 1000.0);
      }
      str.m_bufferedTime = static_cast<double>(delay);
      stream->m_bufferedTime = 0;
      break;
    }
  }
}

// this is used to sync a/v so we need to add sink latency here
void CEngineStats::GetDelay(AEDelayStatus& status, CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  status = m_sinkDelay;
  status.delay += static_cast<double>(m_sinkLatency);
  if (!m_sinkAvailable)
    return;
  if (m_pcmOutput)
    status.delay += static_cast<double>(m_bufferedSamples) / m_sinkSampleRate;
  else
    status.delay +=
        static_cast<double>(m_bufferedSamples) * m_sinkFormat.m_streamInfo.GetDuration() / 1000;

  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      std::unique_lock lock(stream->m_statsLock);
      float buffertime = static_cast<float>(str.m_bufferedTime) + stream->m_bufferedTime;
      status.delay += static_cast<double>(buffertime) * str.m_resampleRatio;

      // A6_DELAY_COMPONENTS
      // Diagnostic only: expose the independently owned delay terms
      // while preserving the exact existing GetDelay() arithmetic.
      if (!m_pcmOutput)
      {
        const double sinkDelay = m_sinkDelay.GetDelay();
        const double staticLatency = static_cast<double>(m_sinkLatency);
        const double packetDurationMs = m_sinkFormat.m_streamInfo.GetDuration();
        const double waterDelay =
            static_cast<double>(m_bufferedSamples) *
            packetDurationMs /
            1000.0;
        const double streamDelay =
            static_cast<double>(buffertime) *
            str.m_resampleRatio;

        LogAudioForensic(
            "A6DELAY raw sink={:.6f} static={:.6f} "
            "water={:.6f} stream={:.6f} total={:.6f} "
            "rawPackets={} packetMs={:.3f}",
            sinkDelay,
            staticLatency,
            waterDelay,
            streamDelay,
            status.GetDelay(),
            m_bufferedSamples,
            packetDurationMs);
      }

      return;
    }
  }
}

// this is used to sync a/v so we need to add sink latency here
void CEngineStats::GetSyncInfo(CAESyncInfo& info, CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  AEDelayStatus status;
  status = m_sinkDelay;
  if (!m_sinkAvailable)
  {
    info.delay = status.GetDelay();
    return;
  }
  if (m_pcmOutput)
    status.delay += static_cast<double>(m_bufferedSamples) / m_sinkSampleRate;
  else
    status.delay +=
        static_cast<double>(m_bufferedSamples) * m_sinkFormat.m_streamInfo.GetDuration() / 1000;

  status.delay += static_cast<double>(m_sinkLatency);

  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      std::unique_lock lock(stream->m_statsLock);
      float buffertime = static_cast<float>(str.m_bufferedTime) + stream->m_bufferedTime;
      status.delay += static_cast<double>(buffertime) * str.m_resampleRatio;
      info.delay = status.GetDelay();
      info.error = str.m_syncError;
      info.errortime = str.m_errorTime;
      info.state = str.m_syncState;
      info.rr = str.m_resampleRatio;
      return;
    }
  }
}

float CEngineStats::GetCacheTime(CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  float delay = 0;

  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      std::unique_lock lock(stream->m_statsLock);
      float buffertime = static_cast<float>(str.m_bufferedTime) + stream->m_bufferedTime;
      delay += buffertime * static_cast<float>(str.m_resampleRatio);
      break;
    }
  }
  return delay;
}

float CEngineStats::GetCacheTotal()
{
  return STREAM_BUFFER_CAPACITY;
}

float CEngineStats::GetMaxDelay() const
{
  return STREAM_BUFFER_CAPACITY + SINK_BUFFER_CAPACITY + m_sinkCacheTotal;
}

float CEngineStats::GetWaterLevel()
{
  std::unique_lock lock(m_lock);
  if (!m_sinkAvailable)
    return 0.0f;
  if (m_pcmOutput)
    return static_cast<float>(m_bufferedSamples) / m_sinkSampleRate;
  else
    return static_cast<float>(static_cast<double>(m_bufferedSamples) *
                              m_sinkFormat.m_streamInfo.GetDuration() / 1000.0);
}

void CEngineStats::SetSuspended(bool state)
{
  std::unique_lock lock(m_lock);
  m_suspended = state;
}

bool CEngineStats::IsSuspended()
{
  std::unique_lock lock(m_lock);
  return m_suspended;
}

void CEngineStats::SetCurrentSinkFormat(const AEAudioFormat& SinkFormat)
{
  std::unique_lock lock(m_lock);
  m_sinkFormat = SinkFormat;
}

AEAudioFormat CEngineStats::GetCurrentSinkFormat()
{
  std::unique_lock lock(m_lock);
  return m_sinkFormat;
}

CActiveAE::CActiveAE() :
  CThread("ActiveAE"),
  m_controlPort("OutputControlPort", &m_inMsgEvent, &m_outMsgEvent),
  m_dataPort("OutputDataPort", &m_inMsgEvent, &m_outMsgEvent),
  m_sink(&m_outMsgEvent)
{
  m_volume = 1.0;
  m_volumeScaled = 1.0;
  m_aeVolume = 1.0;
  m_muted = false;
  m_aeMuted = false;
  m_mode = MODE_PCM;
  m_encoder = NULL;
  m_vizInitialized = false;
  m_sinkHasVolume = false;
  m_aeGUISoundForce = false;
  m_stats.Reset(48000, true);
  m_streamIdGen = 1;

  m_settingsHandler = std::make_unique<CActiveAESettings>(*this);
}

CActiveAE::~CActiveAE()
{
  m_settingsHandler.reset();

  Dispose();
}

void CActiveAE::Dispose()
{
  {
    std::unique_lock lock(m_soundClientLock);
    m_soundAdmissionOpen = false;
  }

  if (m_isWinSysReg)
  {
    CWinSystemBase *winsystem = CServiceBroker::GetWinSystem();
    if (winsystem)
      winsystem->Unregister(this);
    m_isWinSysReg = false;
  }

  m_bStop = true;
  m_outMsgEvent.Set();
  StopThread();

  // No sound consumer remains. Queued actor payloads
  // and published engine references can now retire.
  m_controlPort.Purge();
  m_dataPort.Purge();
  m_sounds_playing.clear();
  m_sounds.clear();
  m_aeGUISoundForce = false;

  // Client handles that still exist retain their own
  // references until their deleters release them.
  m_sink.Dispose();
}

//-----------------------------------------------------------------------------
// Behavior
//-----------------------------------------------------------------------------

enum AE_STATES
{
  AE_TOP = 0,                      // 0
  AE_TOP_WAIT_PRECOND,             // 1
  AE_TOP_ERROR,                    // 2
  AE_TOP_UNCONFIGURED,             // 3
  AE_TOP_RECONFIGURING,            // 4
  AE_TOP_CONFIGURED,               // 5
  AE_TOP_CONFIGURED_SUSPEND,       // 6
  AE_TOP_CONFIGURED_IDLE,          // 6
  AE_TOP_CONFIGURED_PLAY,          // 7
};

int AE_parentStates[] = {
    -1,
    0, //TOP_ERROR
    0, //AE_TOP_WAIT_PRECOND
    0, //TOP_UNCONFIGURED
    0, //TOP_CONFIGURED
    0, //TOP_RECONFIGURING
    5, //TOP_CONFIGURED_SUSPEND
    5, //TOP_CONFIGURED_IDLE
    5, //TOP_CONFIGURED_PLAY
};

void CActiveAE::StateMachine(int signal, Protocol *port, Message *msg)
{
  for (int state = m_state; ; state = AE_parentStates[state])
  {
    switch (state)
    {
    case AE_TOP: // TOP
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::GETSTATE:
          msg->Reply(CActiveAEControlProtocol::ACC, &m_state, sizeof(m_state));
          return;
        case CActiveAEControlProtocol::VOLUME:
          m_volume = *(float*)msg->data;
          m_volumeScaled = CAEUtil::GainToScale(CAEUtil::PercentToGain(m_volume));
          if (m_sinkHasVolume)
            m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::VOLUME, &m_volume, sizeof(float));
          return;
        case CActiveAEControlProtocol::MUTE:
          m_muted = *(bool*)msg->data;
          return;
        case CActiveAEControlProtocol::KEEPCONFIG:
          m_extKeepConfig = std::chrono::milliseconds(*reinterpret_cast<unsigned int*>(msg->data));
          return;
        case CActiveAEControlProtocol::DISPLAYRESET:
          return;
        case CActiveAEControlProtocol::APPFOCUSED:
          m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::APPFOCUSED, msg->data, sizeof(bool));
          return;
        case CActiveAEControlProtocol::YIELDDEVICE:
        {
          Message* sinkReply = nullptr;
          bool success = false;
          if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::RESERVE, &sinkReply, 1s,
                                                      msg->data, sizeof(bool)))
          {
            success = sinkReply->signal == CSinkControlProtocol::ACC;
            sinkReply->Release();
          }
          if (!success)
            CLog::LogF(LOGERROR, "sink failed to handle the yield request");
          msg->Reply(success ? CActiveAEControlProtocol::ACC : CActiveAEControlProtocol::ERR);
          return;
        }
        case CActiveAEControlProtocol::STREAMRESAMPLEMODE:
          MsgStreamParameter *par;
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          if (par->stream)
          {
            par->stream->m_resampleMode = par->parameter.int_par;
            par->stream->m_resampleIntegral = 0.0;
          }
          ConfigureDemandDrivenBuffering();
          return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CActiveAEDataProtocol::NEWSOUND:
        {
          auto* payload =
              static_cast<CPayloadWrap<std::shared_ptr<CActiveAESound>>*>(
                  msg->payloadObj.get());

          if (payload && *payload->GetPlayload())
          {
            m_sounds.push_back(*payload->GetPlayload());
            ResampleSounds();
          }
          return;
        }
        case CActiveAEDataProtocol::FREESTREAM:
          MsgStreamFree *msgStreamFree;
          msgStreamFree = *(MsgStreamFree**)msg->data;
          DiscardStream(msgStreamFree->stream);
          msg->Reply(CActiveAEDataProtocol::ACC);
          return;
        case CActiveAEDataProtocol::FREESOUND:
        {
          auto* payload =
              static_cast<CPayloadWrap<std::shared_ptr<CActiveAESound>>*>(
                  msg->payloadObj.get());

          if (payload && *payload->GetPlayload())
            DiscardSound(payload->GetPlayload()->get());

          return;
        }
        case CActiveAEDataProtocol::DRAINSTREAM:
          CActiveAEStream *stream;
          stream = *(CActiveAEStream**)msg->data;
          if (stream->m_lifecycleRequest.IsValid() &&
              stream->m_lifecycleRequest.IsRevoked())
          {
            // RESET/Stop/seek superseded this queued DRAIN before physical
            // drain state was accepted by the engine.
            msg->Reply(CActiveAEDataProtocol::ERR);
            return;
          }

          stream->m_drain = true;
          stream->m_processingBuffers->SetDrain(true);
          msg->Reply(CActiveAEDataProtocol::ACC);
          stream->m_streamPort->SendInMessage(CActiveAEDataProtocol::STREAMDRAINED);
          return;
        default:
          break;
        }
      }
      else if (port == &m_sink.m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::TOPOLOGYRESULT:
        {
          auto* payload = static_cast<CPayloadWrap<SinkTopologyResult>*>(msg->payloadObj.get());
          if (payload && payload->GetPlayload())
            HandleTopologyResult(*payload->GetPlayload());
          return;
        }
        case CSinkDataProtocol::RETURNSAMPLE:
          CSampleBuffer **buffer;
          buffer = (CSampleBuffer**)msg->data;
          if (buffer)
          {
            (*buffer)->Return();
          }
          return;
        default:
          break;
        }
      }
      {
        std::string portName = port == NULL ? "timer" : port->portName;
        CLog::Log(LOGWARNING, "CActiveAE::{} - signal: {} from port: {} not handled for state: {}",
                  __FUNCTION__, signal, portName, m_state);
      }
      return;

    case AE_TOP_WAIT_PRECOND:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
          case CActiveAEControlProtocol::INIT:
            LoadSettings();
            if (!m_settings.device.empty() && CAESinkFactory::HasSinks())
            {
              m_state = AE_TOP_UNCONFIGURED;
              m_bStateMachineSelfTrigger = true;
            }
            else
            {
              // Application can't handle error case and work without an AE
              msg->Reply(CActiveAEControlProtocol::ACC);
            }
            return;

          case CActiveAEControlProtocol::DEVICECHANGE:
          case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
          case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
            LoadSettings();
            if (!m_settings.device.empty() && CAESinkFactory::HasSinks())
            {
              m_controlPort.SendOutMessage(CActiveAEControlProtocol::INIT);
            }
            return;

          default:
            break;
        }
      }
      break;

    case AE_TOP_ERROR:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
          case CActiveAEControlProtocol::DEVICECHANGE:
          case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
          case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
            if (m_extTimeout != 0ms)
            {
              m_sink.EnumerateSinkList(true, "");
              m_extErrorRetries = 0;
              m_extTimeout = 0ms;
            }
            return;
          case CActiveAEControlProtocol::RECONFIGURE:
            m_extErrorRetries = 0;
            m_extTimeout = 0ms;
            return;
          default:
            break;
        }
      }
      else if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          m_extError = false;
          (void)TakePendingReconfigure(m_reconfigurePending);
          LoadSettings();
          Configure();
          if (!m_extError)
          {
            m_extErrorRetries = 0;
            m_state = AE_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = ErrorRetryDelay(++m_extErrorRetries);
          }
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_UNCONFIGURED:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::INIT:
          m_extError = false;
          m_sink.EnumerateSinkList(false, "");
          LoadSettings();
          ValidateOutputDevices(true);
          Configure();
          if (!m_isWinSysReg)
          {
            CWinSystemBase *winsystem = CServiceBroker::GetWinSystem();
            if (winsystem)
            {
              winsystem->Register(this);
              m_isWinSysReg = true;
            }
          }
          msg->Reply(CActiveAEControlProtocol::ACC);
          if (!m_extError)
          {
            m_state = AE_TOP_CONFIGURED_IDLE;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
          }
          return;

        default:
          break;
        }
      }
      break;

    case AE_TOP_RECONFIGURING:
      if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          // drain
          if (RunStages())
          {
            m_extTimeout = 0ms;
            return;
          }
          if (!m_sinkBuffers->m_inputSamples.empty() || !m_sinkBuffers->m_outputSamples.empty())
          {
            m_extTimeout = 100ms;
            return;
          }
          if (NeedReconfigureSink())
            DrainSink();

          if (!m_extError)
            Configure();
          if (!m_extError)
          {
            m_state = AE_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
            if (TakePendingReconfigure(m_reconfigurePending))
            {
              m_controlPort.SendOutMessage(CActiveAEControlProtocol::RECONFIGURE);
            }
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
          }
          m_extDeferData = false;
          return;
        default:
          break;
        }
      }
      else if (port == &m_controlPort)
      {
        if (signal == CActiveAEControlProtocol::RECONFIGURE)
        {
          m_reconfigurePending = true;
          return;
        }
      }
      break;

    case AE_TOP_CONFIGURED:
      if (port == &m_controlPort)
      {
        bool streaming;
        switch (signal)
        {
        case CActiveAEControlProtocol::RECONFIGURE:
        {
          if (m_streams.empty())
          {
            streaming = false;
            m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));
          }
          LoadSettings();
          m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETNOISETYPE, &m_settings.streamNoise, sizeof(bool));
          m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETSILENCETIMEOUT,
                                              &m_settings.silenceTimeoutMinutes, sizeof(int));
          ChangeResamplers();
          if (!NeedReconfigureBuffers() && !NeedReconfigureSink())
            return;
          m_state = AE_TOP_RECONFIGURING;
          m_extTimeout = 0ms;
          // don't accept any data until we are reconfigured
          m_extDeferData = true;
          return;
        }
        case CActiveAEControlProtocol::SUSPEND:
          UnconfigureSink();
          m_stats.SetSuspended(true);
          m_state = AE_TOP_CONFIGURED_SUSPEND;
          m_extDeferData = true;
          m_extSuspended = true;
          return;
        case CActiveAEControlProtocol::DISPLAYLOST:
          if (m_sink.GetDeviceType(m_mode == MODE_PCM ? m_settings.device : m_settings.passthroughdevice) == AE_DEVTYPE_HDMI)
          {
            UnconfigureSink();
            m_stats.SetSuspended(true);
            m_state = AE_TOP_CONFIGURED_SUSPEND;
            m_extDeferData = true;
          }
          msg->Reply(CActiveAEControlProtocol::ACC);
          return;
        case CActiveAEControlProtocol::DEVICECHANGE:
        {
          time_t now;
          time(&now);
          CLog::Log(LOGDEBUG,"CActiveAE - device change event");
          while (!m_extLastDeviceChange.empty() && (now - m_extLastDeviceChange.front() > 0))
          {
            m_extLastDeviceChange.pop();
          }
          if (m_extLastDeviceChange.size() > 2)
          {
            CLog::Log(LOGWARNING, "CActiveAE - received {} device change events within one second",
                      m_extLastDeviceChange.size());
            return;
          }
          m_extLastDeviceChange.push(now);
          m_controlPort.PurgeOut(CActiveAEControlProtocol::DEVICECHANGE);
          m_extErrorRetries = 0;
          StartTopologyArbitration(TopologyChangeScope::FULL_DEVICE_CHANGE);
          return;
        }
        case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
        {
          const char* param = reinterpret_cast<const char*>(msg->data);
          HandleDeviceCountChange(param, false);
          return;
        }
        case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
          HandleDeviceCountChange("", true);
          return;
        case CActiveAEControlProtocol::PAUSESTREAM:
          CActiveAEStream *stream;
          stream = *(CActiveAEStream**)msg->data;
          if (!stream->m_paused && m_streams.size() == 1)
          {
            FlushEngine();
            streaming = false;
            m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));
          }
          stream->m_paused = true;
          return;
        case CActiveAEControlProtocol::RESUMESTREAM:
          stream = *(CActiveAEStream**)msg->data;
          if (stream->m_paused)
            stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
          stream->m_paused = false;
          streaming = true;
          m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));
          m_extTimeout = 0ms;
          return;
        case CActiveAEControlProtocol::FLUSHSTREAM:
          stream = *(CActiveAEStream**)msg->data;
          SFlushStream(stream);
          msg->Reply(CActiveAEControlProtocol::ACC);
          m_extTimeout = 0ms;
          return;
        case CActiveAEControlProtocol::STREAMAMP:
          MsgStreamParameter *par;
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          par->stream->m_limiter.SetAmplification(par->parameter.float_par);
          par->stream->m_amplify = par->parameter.float_par;
          return;
        case CActiveAEControlProtocol::STREAMVOLUME:
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          par->stream->m_volume = par->parameter.float_par;
          return;
        case CActiveAEControlProtocol::STREAMRGAIN:
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          par->stream->m_rgain = par->parameter.float_par;
          return;
        case CActiveAEControlProtocol::STREAMRESAMPLERATIO:
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          if (par->stream->m_processingBuffers)
          {
            par->stream->m_processingBuffers->SetRR(par->parameter.double_par, m_settings.atempoThreshold);
          }
          return;
        case CActiveAEControlProtocol::STREAMFFMPEGINFO:
          MsgStreamFFmpegInfo *info;
          info = reinterpret_cast<MsgStreamFFmpegInfo*>(msg->data);
          info->stream->m_profile = info->profile;
          info->stream->m_matrixEncoding = info->matrix_encoding;
          info->stream->m_audioServiceType = info->audio_service_type;
          return;
        case CActiveAEControlProtocol::STREAMFADE:
          MsgStreamFade *fade;
          fade = reinterpret_cast<MsgStreamFade*>(msg->data);
          fade->stream->m_fadingBase = fade->from;
          fade->stream->m_fadingTarget = fade->target;
          fade->stream->m_fadingTime = fade->millis;
          fade->stream->m_fadingSamples = -1;
          return;
        case CActiveAEControlProtocol::STOPSOUND:
        {
          auto* payload =
              static_cast<CPayloadWrap<std::shared_ptr<CActiveAESound>>*>(
                  msg->payloadObj.get());

          if (payload && *payload->GetPlayload())
            SStopSound(payload->GetPlayload()->get());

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
        case CActiveAEDataProtocol::PLAYSOUND:
        {
          auto* payload =
              static_cast<CPayloadWrap<std::shared_ptr<CActiveAESound>>*>(
                  msg->payloadObj.get());

          if (!payload || !*payload->GetPlayload())
            return;

          const auto& sound = *payload->GetPlayload();

          // Playback requires an established engine registration.
          if (std::find(m_sounds.begin(), m_sounds.end(), sound) ==
              m_sounds.end())
            return;

          if (m_settings.guisoundmode == AE_SOUND_OFF ||
              (m_settings.guisoundmode == AE_SOUND_IDLE && !m_streams.empty()))
            return;

          m_sounds_playing.push_back({sound, 0});
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          return;
        }
        case CActiveAEDataProtocol::NEWSTREAM:
        {
          auto* payload =
              static_cast<
                  CPayloadWrap<MsgStreamNew>*>(
                      msg->payloadObj.get());

          MsgStreamNew* streamMsg =
              payload
                  ? payload->GetPlayload()
                  : nullptr;

          if (!streamMsg)
          {
            msg->Reply(
                CActiveAEDataProtocol::ERR);

            return;
          }

          const AEStreamLifecycleRequest
              lifecycleRequest =
                  streamMsg->lifecycleRequest;

          /*
           * Earliest physical stream-creation authorization boundary.
           */
          if (lifecycleRequest.IsValid() &&
              lifecycleRequest.IsRevoked())
          {
            msg->Reply(
                CActiveAEDataProtocol::ERR);

            return;
          }

          CActiveAEStream* stream =
              CreateStream(
                  streamMsg);

          if (!stream)
          {
            msg->Reply(
                CActiveAEDataProtocol::ERR);

            return;
          }

          const auto rollbackAndReply =
              [&]
              {
                /*
                 * Physical provisional ownership belongs to ActiveAE after
                 * CreateStream. Remove it before restoring the predecessor
                 * output configuration.
                 */
                const bool rollbackComplete =
                    RollbackProvisionalStream(
                        stream);

                msg->Reply(
                    CActiveAEDataProtocol::ERR);

                switch (
                    ResolveProvisionalStream(
                        false,
                        rollbackComplete))
                {
                  case ProvisionalStreamResolution::
                      ROLLED_BACK:

                    m_state =
                        AE_TOP_CONFIGURED_PLAY;

                    m_extTimeout =
                        0ms;

                    break;


                  case ProvisionalStreamResolution::
                      ROLLBACK_FAILED:

                    m_state =
                        AE_TOP_ERROR;

                    m_extTimeout =
                        500ms;

                    break;


                  case ProvisionalStreamResolution::
                      COMMITTED:

                    CLog::Log(
                        LOGERROR,
                        "CActiveAE::{} - invalid committed result "
                        "for rolled-back NEWSTREAM",
                        __FUNCTION__);

                    m_state =
                        AE_TOP_ERROR;

                    m_extTimeout =
                        500ms;

                    break;
                }
              };

          LoadSettings();

          Configure(
              nullptr,
              lifecycleRequest.IsValid()
                  ? &lifecycleRequest
                  : nullptr);

          /*
           * Qualified physical creation is atomic across nested CONFIGURE.
           */
          if (lifecycleRequest.IsValid() &&
              (lifecycleRequest.IsRevoked() ||
               m_extError))
          {
            rollbackAndReply();

            return;
          }

          /*
           * Preserve legacy RAW activation rollback semantics for callers
           * that do not participate in qualified lifecycle creation.
           */
          if (!lifecycleRequest.IsValid() &&
              streamMsg->format.m_dataFormat ==
                  AE_FMT_RAW &&
              m_extError)
          {
            rollbackAndReply();

            return;
          }

          /*
           * Explicit post-CONFIGURE / pre-publication authority boundary.
           */
          if (lifecycleRequest.IsValid() &&
              lifecycleRequest.IsRevoked())
          {
            rollbackAndReply();

            return;
          }

          msg->Reply(
              CActiveAEDataProtocol::ACC,
              &stream,
              sizeof(CActiveAEStream*));

          if (!m_extError)
          {
            m_state =
                AE_TOP_CONFIGURED_PLAY;

            m_extTimeout =
                0ms;
          }
          else
          {
            m_state =
                AE_TOP_ERROR;

            m_extTimeout =
                500ms;
          }

          return;
        }

        case CActiveAEDataProtocol::STREAMSAMPLE:
          MsgStreamSample *msgData;
          CSampleBuffer *samples;
          msgData = reinterpret_cast<MsgStreamSample*>(msg->data);
          samples = msgData->stream->m_processingSamples.front();
          msgData->stream->m_processingSamples.pop_front();
          if (samples != msgData->buffer)
            CLog::Log(LOGERROR, "CActiveAE - inconsistency in stream sample message");
          if (msgData->buffer->pkt->nb_samples == 0)
            msgData->buffer->Return();
          else
            msgData->stream->m_processingBuffers->m_inputSamples.push_back(msgData->buffer);
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          return;
        case CActiveAEDataProtocol::FREESTREAM:
          MsgStreamFree *msgStreamFree;
          msgStreamFree = reinterpret_cast<MsgStreamFree*>(msg->data);
          DiscardStream(msgStreamFree->stream);
          msg->Reply(CActiveAEDataProtocol::ACC);
          if (m_streams.empty())
          {
            if (m_extKeepConfig > 0ms)
              m_extDrainTimer.Set(m_extKeepConfig);
            else
            {
              AEDelayStatus status;
              m_stats.GetDelay(status);
              if (msgStreamFree->finish)
                m_extDrainTimer.Set(
                    std::chrono::milliseconds(static_cast<int>(status.GetDelay() * 1000)));
              else
                m_extDrainTimer.Set(
                    std::chrono::milliseconds(static_cast<int>(status.GetDelay() * 1000)) + 1s);
            }
            m_extDrain = true;
          }
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          return;
        case CActiveAEDataProtocol::DRAINSTREAM:
          CActiveAEStream *stream;
          stream = *(CActiveAEStream**)msg->data;
          if (stream->m_lifecycleRequest.IsValid() &&
              stream->m_lifecycleRequest.IsRevoked())
          {
            // RESET/Stop/seek superseded this queued DRAIN before physical
            // drain state was accepted by the engine.
            msg->Reply(CActiveAEDataProtocol::ERR);
            return;
          }

          stream->m_drain = true;
          stream->m_processingBuffers->SetDrain(true);
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          msg->Reply(CActiveAEDataProtocol::ACC);
          return;
        default:
          break;
        }
      }
      else if (port == &m_sink.m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::RETURNSAMPLE:
          CSampleBuffer **buffer;
          buffer = (CSampleBuffer**)msg->data;
          if (buffer)
          {
            (*buffer)->Return();
          }
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_CONFIGURED_SUSPEND:
      if (port == &m_controlPort)
      {
        bool displayReset = false;
        switch (signal)
        {
        case CActiveAEControlProtocol::DISPLAYRESET:
          if (m_extSuspended)
            return;
          CLog::Log(LOGDEBUG,"CActiveAE - display reset event");
          displayReset = true;
          [[fallthrough]];
        case CActiveAEControlProtocol::INIT:
          m_extError = false;
          m_extSuspended = false;
          if (!displayReset)
          {
            m_controlPort.PurgeOut(CActiveAEControlProtocol::DEVICECHANGE);
            m_controlPort.PurgeOut(CActiveAEControlProtocol::DEFAULTDEVICECHANGE);
            m_controlPort.PurgeOut(CActiveAEControlProtocol::DEVICECOUNTCHANGE);
            m_sink.EnumerateSinkList(true, "");
            LoadSettings();
            ValidateOutputDevices(false);
          }
          Configure();
          if (!displayReset)
            msg->Reply(CActiveAEControlProtocol::ACC);
          if (!m_extError)
          {
            m_state = AE_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
          }
          m_stats.SetSuspended(false);
          m_extDeferData = false;
          return;
        case CActiveAEControlProtocol::DEVICECHANGE:
        case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
        case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
          return;
        default:
          break;
        }
      }
      else if (port == &m_sink.m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::RETURNSAMPLE:
          CSampleBuffer **buffer;
          buffer = (CSampleBuffer**)msg->data;
          if (buffer)
          {
            (*buffer)->Return();
          }
          return;
        default:
          break;
        }
      }
      else if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          m_extTimeout = 1000ms;
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_CONFIGURED_IDLE:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::RESUMESTREAM:
          CActiveAEStream *stream;
          stream = *(CActiveAEStream**)msg->data;
          stream->m_paused = false;
          stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
          m_state = AE_TOP_CONFIGURED_PLAY;
          m_extTimeout = 0ms;
          return;
        case CActiveAEControlProtocol::FLUSHSTREAM:
          stream = *(CActiveAEStream**)msg->data;
          SFlushStream(stream);
          msg->Reply(CActiveAEControlProtocol::ACC);
          m_state = AE_TOP_CONFIGURED_PLAY;
          m_extTimeout = 0ms;
          return;
        default:
          break;
        }
      }
      else if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          ResampleSounds();
          ClearDiscardedBuffers();
          if (m_extDrain)
          {
            if (m_extDrainTimer.IsTimePast())
            {
              Configure();
              if (!m_extError)
              {
                m_state = AE_TOP_CONFIGURED_PLAY;
                m_extTimeout = 0ms;
              }
              else
              {
                m_state = AE_TOP_ERROR;
                m_extTimeout = 500ms;
              }
            }
            else
              m_extTimeout = m_extDrainTimer.GetTimeLeft();
          }
          else
            m_extTimeout = 5000ms;
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_CONFIGURED_PLAY:
      if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          if (m_extError)
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 100ms;
            return;
          }
          if (RunStages())
          {
            m_extTimeout = 0ms;
            return;
          }
          if (!m_extDrain && HasWork())
          {
            ClearDiscardedBuffers();
            m_extTimeout = 100ms;
            return;
          }
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_IDLE;
          return;
        default:
          break;
        }
      }
      break;

    default: // we are in no state, should not happen
      CLog::Log(LOGERROR, "CActiveAE::{} - no valid state: {}", __FUNCTION__, m_state);
      return;
    }
  } // for
}

void CActiveAE::Process()
{
  Message *msg = NULL;
  Protocol *port = NULL;
  bool gotMsg;
  XbmcThreads::EndTime<> timer;

  m_state = AE_TOP_WAIT_PRECOND;
  m_extTimeout = 1000ms;
  m_bStateMachineSelfTrigger = false;
  m_extDrain = false;
  m_extDeferData = false;
  m_extKeepConfig = 0ms;

  // start sink
  m_sink.Start();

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
        msg = NULL;
      }
      continue;
    }
    // check control port
    else if (m_controlPort.ReceiveOutMessage(&msg))
    {
      gotMsg = true;
      port = &m_controlPort;
    }
    // check sink data port
    else if (m_sink.m_dataPort.ReceiveInMessage(&msg))
    {
      gotMsg = true;
      port = &m_sink.m_dataPort;
    }
    else if (!m_extDeferData)
    {
      // check data port
      if (m_dataPort.ReceiveOutMessage(&msg))
      {
        gotMsg = true;
        port = &m_dataPort;
      }
      // stream data ports
      else
      {
        std::list<CActiveAEStream*>::iterator it;
        for(it=m_streams.begin(); it!=m_streams.end(); ++it)
        {
          if((*it)->m_streamPort->ReceiveOutMessage(&msg))
          {
            gotMsg = true;
            port = &m_dataPort;
            break;
          }
        }
      }
    }

    if (gotMsg)
    {
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = NULL;
      }
      continue;
    }

    // wait for message
    else if (m_outMsgEvent.Wait(m_extTimeout))
    {
      m_extTimeout = timer.GetTimeLeft();
      continue;
    }
    // time out
    else
    {
      msg = m_controlPort.GetMessage();
      msg->signal = CActiveAEControlProtocol::TIMEOUT;
      port = 0;
      // signal timeout to state machine
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = NULL;
      }
    }
  }
}

AEAudioFormat CActiveAE::GetInputFormat(AEAudioFormat *desiredFmt)
{
  AEAudioFormat inputFormat;

  if (m_streams.empty())
  {
    inputFormat.m_dataFormat    = AE_FMT_FLOAT;
    inputFormat.m_sampleRate    = 48000;
    inputFormat.m_channelLayout = AE_CH_LAYOUT_2_0;
    inputFormat.m_frames        = 0;
    inputFormat.m_frameSize     = 0;
  }
  // force input format after unpausing slave
  else if (desiredFmt != NULL)
  {
    inputFormat = *desiredFmt;
  }
  // keep format when having multiple streams
  else if (m_streams.size() > 1 && m_silenceBuffers == NULL)
  {
    inputFormat = m_inputFormat;
  }
  else
  {
    inputFormat = m_streams.front()->m_format;
    m_inputFormat = inputFormat;
  }

  return inputFormat;
}

void CActiveAE::Configure(
    AEAudioFormat* desiredFmt,
    const AEStreamLifecycleRequest* lifecycleRequest)
{
  bool initSink = false;

  AEAudioFormat sinkInputFormat, inputFormat;
  AEAudioFormat oldInternalFormat = m_internalFormat;
  const bool activeSinkPcm = m_mode == MODE_PCM;

  inputFormat = GetInputFormat(desiredFmt);

  m_sinkRequestFormat = inputFormat;
  ApplySettingsToFormat(m_sinkRequestFormat, m_settings, (int*)&m_mode);
  m_extKeepConfig = 0ms;

  std::string device = (m_sinkRequestFormat.m_dataFormat == AE_FMT_RAW) ? m_settings.passthroughdevice : m_settings.device;

  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const SinkOutputContract requestedContract = MakeSinkOutputContract(m_sinkRequestFormat, device);
  const bool requestedDefaultDevice = IsDefaultDevice(dev);

  if (!m_activeSinkContract || *m_activeSinkContract != requestedContract)
  {
    // ApplySettingsToFormat has already selected the requested mode. Retire
    // accounting using the output contract active before this replacement.
    FlushEngine(activeSinkPcm);
    // The old sink is retired by CONFIGURE before the replacement is opened.
    // Do not leave its contract published if replacement activation fails.
    m_activeSinkContract.reset();
    m_stats.InvalidateSink();
    m_openedDevice.clear();
    m_openedDriver.clear();
    m_currentDeviceFollowsDefault = false;
    if (!InitSink(lifecycleRequest))
      return;
    m_settings.driver = dev.driver;
    m_currDevice = dev.name;
    m_activeSinkContract = requestedContract;
    m_currentDeviceFollowsDefault =
        requestedDefaultDevice || !IsSameDevice(m_openedDriver, m_openedDevice, dev);
    initSink = true;
    m_stats.Reset(m_sinkFormat.m_sampleRate, m_mode == MODE_PCM);
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::VOLUME, &m_volume, sizeof(float));

    if (m_sinkRequestFormat.m_dataFormat != AE_FMT_RAW)
    {
      // limit buffer size in case of sink returns large buffer
      double buffertime = (double)m_sinkFormat.m_frames / m_sinkFormat.m_sampleRate;
      if (buffertime > MAX_BUFFER_TIME)
      {
        CLog::Log(LOGWARNING,
                  "ActiveAE::{} - sink returned large period time of {} ms, reducing to {} ms",
                  __FUNCTION__, (int)(buffertime * 1000), (int)(MAX_BUFFER_TIME * 1000));
        m_sinkFormat.m_frames = MAX_BUFFER_TIME * m_sinkFormat.m_sampleRate;
      }
    }
  }

  if (m_silenceBuffers)
  {
    m_discardBufferPools.push_back(std::move(m_silenceBuffers));
    m_silenceBuffers = NULL;
  }

  // buffers for driving gui sounds if no streams are active
  if (m_streams.empty())
  {
    inputFormat = m_sinkFormat;
    if (m_sinkFormat.m_channelLayout.Count() > m_sinkRequestFormat.m_channelLayout.Count())
    {
      inputFormat.m_channelLayout = m_sinkRequestFormat.m_channelLayout;
      inputFormat.m_channelLayout.ResolveChannels(m_sinkFormat.m_channelLayout);
    }
    inputFormat.m_dataFormat = AE_FMT_FLOAT;
    inputFormat.m_frameSize = inputFormat.m_channelLayout.Count() *
                              (CAEUtil::DataFormatToBits(inputFormat.m_dataFormat) >> 3);
    m_silenceBuffers = std::make_unique<CActiveAEBufferPool>(inputFormat);
    m_silenceBuffers->Create(SINK_BUFFER_CAPACITY*1000);
    sinkInputFormat = inputFormat;
    m_internalFormat = inputFormat;

    bool streaming = false;
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));

    delete m_encoder;
    m_encoder = NULL;

    if (m_encoderBuffers)
    {
      m_discardBufferPools.push_back(std::move(m_encoderBuffers));
    }
    if (m_vizBuffers)
    {
      m_discardBufferPools.push_back(std::move(m_vizBuffers));
    }
    if (m_vizBuffersInput)
    {
      m_discardBufferPools.push_back(std::move(m_vizBuffersInput));
    }
  }
  // resample buffers for streams
  else
  {
    bool streaming = true;
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));

    AEAudioFormat outputFormat;
    if (m_mode == MODE_RAW)
    {
      inputFormat.m_frames = m_sinkFormat.m_frames;
      outputFormat = inputFormat;
      sinkInputFormat = m_sinkFormat;
    }
    // transcode everything with more than 2 channels
    else if (m_mode == MODE_TRANSCODE)
    {
      outputFormat = inputFormat;
      outputFormat.m_dataFormat = AE_FMT_FLOATP;
      outputFormat.m_sampleRate = 48000;
      outputFormat.m_streamInfo.m_type = m_sinkRequestFormat.m_streamInfo.m_type;

      // setup encoder
      if (!m_encoder)
      {
        m_encoder = new CAEEncoderFFmpeg();
        m_encoder->Initialize(outputFormat, true);
        m_encoderFormat = outputFormat;
      }
      else
        outputFormat = m_encoderFormat;

      outputFormat.m_channelLayout = m_encoderFormat.m_channelLayout;
      outputFormat.m_frames = m_encoderFormat.m_frames;

      // encoder buffer
      if (m_encoder->GetCodecID() == AV_CODEC_ID_AC3 || m_encoder->GetCodecID() == AV_CODEC_ID_EAC3)
      {
        AEAudioFormat format;
        format.m_channelLayout += AE_CH_FC;
        format.m_dataFormat = AE_FMT_RAW;
        format.m_sampleRate = 48000;
        format.m_channelLayout = AE_CH_LAYOUT_2_0;
        format.m_streamInfo.m_type = (m_encoder->GetCodecID() == AV_CODEC_ID_EAC3)
                                         ? CAEStreamInfo::STREAM_TYPE_EAC3
                                         : CAEStreamInfo::STREAM_TYPE_AC3;
        format.m_streamInfo.m_channels = 2;
        format.m_streamInfo.m_sampleRate = 48000;
        format.m_streamInfo.m_frameSize = m_encoderFormat.m_frames;
        //! @todo implement
        if (m_encoderBuffers && initSink)
        {
          m_discardBufferPools.push_back(std::move(m_encoderBuffers));
        }
        if (!m_encoderBuffers)
        {
          m_encoderBuffers = std::make_unique<CActiveAEBufferPool>(format);
          m_encoderBuffers->Create(SINK_BUFFER_CAPACITY*1000);
        }
      }

      sinkInputFormat = m_sinkFormat;
    }
    else
    {
      outputFormat = m_sinkFormat;
      outputFormat.m_dataFormat = AE_IS_PLANAR(outputFormat.m_dataFormat) ? AE_FMT_FLOATP : AE_FMT_FLOAT;
      outputFormat.m_frameSize = outputFormat.m_channelLayout.Count() *
                                 (CAEUtil::DataFormatToBits(outputFormat.m_dataFormat) >> 3);

      // due to channel ordering of the driver, a sink may return more channels than
      // requested, i.e. 2.1 request returns FL,FR,BL,BR,FC,LFE for ALSA
      // in this case we need to downmix to requested format
      if (m_sinkFormat.m_channelLayout.Count() > m_sinkRequestFormat.m_channelLayout.Count())
      {
        outputFormat.m_channelLayout = m_sinkRequestFormat.m_channelLayout;
        outputFormat.m_channelLayout.ResolveChannels(m_sinkFormat.m_channelLayout);
      }

      // internally we use ffmpeg layouts, means that layout won't change in resample
      // stage. preserve correct layout for sink stage where remapping is done
      uint64_t avlayout = CAEUtil::GetAVChannelLayout(outputFormat.m_channelLayout);
      outputFormat.m_channelLayout = CAEUtil::GetAEChannelLayout(avlayout);

      //! @todo adjust to decoder
      sinkInputFormat = outputFormat;
    }
    m_internalFormat = outputFormat;

    std::list<CActiveAEStream*>::iterator it;
    for(it=m_streams.begin(); it!=m_streams.end(); ++it)
    {
      if (!(*it)->m_inputBuffers)
      {
        // align input buffers with period of sink or encoder
        (*it)->m_format.m_frames = m_internalFormat.m_frames * ((float)(*it)->m_format.m_sampleRate / m_internalFormat.m_sampleRate);

        // create buffer pool
        (*it)->m_inputBuffers = std::make_unique<CActiveAEBufferPool>((*it)->m_format);
        (*it)->m_inputBuffers->Create(STREAM_BUFFER_CAPACITY*1000);
        (*it)->m_streamSpace = (*it)->m_format.m_frameSize * (*it)->m_format.m_frames;

        // if input format does not follow ffmpeg channel mask, we may need to remap channels
        (*it)->InitRemapper();
      }
      if (initSink && (*it)->m_processingBuffers)
      {
        (*it)->m_processingBuffers->Flush();
        m_discardBufferPools.push_back((*it)->m_processingBuffers->GetResampleBuffers());
        m_discardBufferPools.push_back((*it)->m_processingBuffers->GetAtempoBuffers());
        (*it)->m_processingBuffers.reset();
      }
      if (!(*it)->m_processingBuffers)
      {
        (*it)->m_processingBuffers = std::make_unique<CActiveAEStreamBuffers>(
            (*it)->m_inputBuffers->m_format, outputFormat, m_settings.resampleQuality);
        (*it)->m_processingBuffers->ForceResampler((*it)->m_forceResampler);

        (*it)->m_processingBuffers->Create(STREAM_BUFFER_CAPACITY * 1000, false, m_settings.stereoupmix,
                                           m_settings.normalizelevels, m_settings.mixSubLevel);
      }
      if (m_mode == MODE_TRANSCODE || m_streams.size() > 1)
        (*it)->m_processingBuffers->FillBuffer();

      // amplification
      (*it)->m_limiter.SetSamplerate(outputFormat.m_sampleRate);
    }

    // update buffered time of streams
    m_stats.AddSamples(0, m_streams);

    // buffers for viz
    if (!(inputFormat.m_dataFormat == AE_FMT_RAW))
    {
      if (initSink && m_vizBuffers)
      {
        m_discardBufferPools.push_back(std::move(m_vizBuffers));
        m_discardBufferPools.push_back(std::move(m_vizBuffersInput));
      }
      if (!m_vizBuffers && !m_audioCallback.empty())
      {
        AEAudioFormat vizFormat = m_internalFormat;
        vizFormat.m_channelLayout = AE_CH_LAYOUT_2_0;
        vizFormat.m_dataFormat = AE_FMT_FLOAT;
        vizFormat.m_sampleRate = 44100;
        vizFormat.m_frames =
            m_internalFormat.m_frames *
            (static_cast<float>(vizFormat.m_sampleRate) / m_internalFormat.m_sampleRate);

        // input buffers
        m_vizBuffersInput = std::make_unique<CActiveAEBufferPool>(m_internalFormat);
        m_vizBuffersInput->Create(2000 + m_stats.GetMaxDelay() * 1000);

        // resample buffers
        m_vizBuffers = std::make_unique<CActiveAEBufferPoolResample>(m_internalFormat, vizFormat,
                                                                     m_settings.resampleQuality);
        //! @todo use cache of sync + water level
        m_vizBuffers->Create(2000 + m_stats.GetMaxDelay() * 1000, false, false);
        m_vizInitialized = false;
      }
    }

    // buffers need to sync
    m_silenceBuffers = std::make_unique<CActiveAEBufferPool>(outputFormat);
    m_silenceBuffers->Create(500);
  }

  // resample buffers for sink
  if (m_sinkBuffers &&
     (!CompareFormat(m_sinkBuffers->m_format,m_sinkFormat) ||
      !CompareFormat(m_sinkBuffers->m_inputFormat, sinkInputFormat) ||
      m_sinkBuffers->m_format.m_frames != m_sinkFormat.m_frames))
  {
    m_discardBufferPools.push_back(std::move(m_sinkBuffers));
  }
  if (!m_sinkBuffers)
  {
    m_sinkBuffers = std::make_unique<CActiveAEBufferPoolResample>(sinkInputFormat, m_sinkFormat,
                                                                  m_settings.resampleQuality);
    m_sinkBuffers->Create(SINK_BUFFER_CAPACITY*1000, true, false);
  }

  ConfigureDemandDrivenBuffering();

  // reset gui sounds
  if (!CompareFormat(oldInternalFormat, m_internalFormat))
  {
    CServiceBroker::GetDataCacheCore().ResetAudioCache();
    if (m_settings.guisoundmode == AE_SOUND_ALWAYS ||
       (m_settings.guisoundmode == AE_SOUND_IDLE && m_streams.empty()) ||
       m_aeGUISoundForce)
    {
      std::vector<std::shared_ptr<CActiveAESound>>::iterator it;
      for (it = m_sounds.begin(); it != m_sounds.end(); ++it)
      {
        (*it)->SetConverted(false);
      }
    }
    m_sounds_playing.clear();
  }

  ClearDiscardedBuffers();
  m_extDrain = false;
}

CActiveAEStream* CActiveAE::CreateStream(MsgStreamNew *streamMsg)
{
  // we only can handle a single pass through stream
  bool hasRawStream = false;
  bool hasStream = false;
  std::list<CActiveAEStream*>::iterator it;
  for(it = m_streams.begin(); it != m_streams.end(); ++it)
  {
    if ((*it)->IsDrained())
      continue;
    if ((*it)->m_format.m_dataFormat == AE_FMT_RAW)
      hasRawStream = true;
    hasStream = true;
  }
  if (hasRawStream || (hasStream && (streamMsg->format.m_dataFormat == AE_FMT_RAW)))
  {
    return NULL;
  }

  // create the stream
  CActiveAEStream *stream;
  stream = new CActiveAEStream(&streamMsg->format, m_streamIdGen++, this);
  stream->m_streamPort =
      std::make_unique<CActiveAEDataProtocol>("stream", &stream->m_inMsgEvent, &m_outMsgEvent);

  // create buffer pool
  stream->m_inputBuffers = NULL; // create in Configure when we know the sink format
  stream->m_fadingSamples = 0;
  stream->m_started = false;
  stream->m_resampleMode = 0;
  stream->m_syncState = CAESyncInfo::AESyncState::SYNC_OFF;

  if (streamMsg->options & AESTREAM_PAUSED)
  {
    // A6_ZERO_DELAY_PRESENTATION_POLICY
    // Presentation pause is not permission to intentionally prebuffer.
    stream->m_paused = true;
  }

  if (streamMsg->options & AESTREAM_FORCE_RESAMPLE)
    stream->m_forceResampler = true;

  stream->m_pClock = streamMsg->clock;

  stream->m_lifecycleRequest = streamMsg->lifecycleRequest;

  m_streams.push_back(stream);
  m_stats.AddStream(stream->m_id);

  return stream;
}

void CActiveAE::DiscardStream(CActiveAEStream *stream)
{
  std::list<CActiveAEStream*>::iterator it;
  for (it=m_streams.begin(); it!=m_streams.end(); )
  {
    if (stream == (*it))
    {
      // A stream is named by value in several asynchronous protocol payloads.
      // Detach and complete every such message before releasing any resource
      // owned by this lifetime, and before the object address can be reused.
      PurgeMessagesForStream(stream);
      while (!(*it)->m_processingSamples.empty())
      {
        (*it)->m_processingSamples.front()->Return();
        (*it)->m_processingSamples.pop_front();
      }
      if ((*it)->m_inputBuffers)
      {
        m_discardBufferPools.push_back(std::move((*it)->m_inputBuffers));
      }
      if ((*it)->m_processingBuffers)
      {
        (*it)->m_processingBuffers->Flush();
        auto resample = (*it)->m_processingBuffers->GetResampleBuffers();
        auto atempo = (*it)->m_processingBuffers->GetAtempoBuffers();
        m_discardBufferPools.push_back(std::move(resample));
        m_discardBufferPools.push_back(std::move(atempo));
      }
      CLog::Log(LOGDEBUG, "CActiveAE::DiscardStream - audio stream deleted");
      m_stats.RemoveStream((*it)->m_id);
      delete (*it);
      it = m_streams.erase(it);
    }
    else
      ++it;
  }

  ClearDiscardedBuffers();
}

void CActiveAE::PurgeMessagesForStream(CActiveAEStream* stream)
{
  m_controlPort.PurgeIf([stream](const Message& message)
                        { return ControlMessageReferencesStream(message, stream); },
                        CActiveAEControlProtocol::ERR);
  m_dataPort.PurgeIf([stream](const Message& message)
                     { return DataMessageReferencesStream(message, stream); },
                     CActiveAEDataProtocol::ERR);

  // This protocol belongs exclusively to the stream. Its incoming buffer and
  // drained notifications do not embed the pointer, but their lifetime still
  // ends with the same stream and its buffer pools.
  if (stream->m_streamPort)
  {
    stream->m_streamPort->PurgeIf([](const Message&) { return true; }, CActiveAEDataProtocol::ERR);
  }
}

bool CActiveAE::RollbackProvisionalStream(CActiveAEStream* stream)
{
  // NEWSTREAM publishes the provisional stream before sink configuration so
  // Configure() can derive its format. If raw activation fails, remove that
  // lifetime first and synchronously restore the configuration represented by
  // the remaining streams (or the ordinary idle PCM configuration). The raw
  // NEWSTREAM reply is not sent until this transaction has terminated.
  DiscardStream(stream);
  m_extError = false;
  Configure();

  if (m_extError)
  {
    CLog::Log(LOGERROR,
              "CActiveAE::{} - failed to restore audio output after provisional stream failure",
              __FUNCTION__);
    return false;
  }

  return true;
}

void CActiveAE::SFlushStream(CActiveAEStream *stream)
{
  // A6_AUDIO_SUBMISSION_HANDLE
  //
  // Revoke first. Any working buffer stamped with the old generation loses
  // transport authority before ordinary flush cleanup begins.
  // A6_BACKEND_REVOCATION_AUTHORITY
  //
  // This atomic advancement is visible immediately to an ActiveAESink
  // operation that may already have left the engine queue.
  const std::uint64_t oldSubmissionGeneration =
      stream->m_audioSubmissionAuthority->generation.fetch_add(
          1, std::memory_order_acq_rel);
  const std::uint64_t newSubmissionGeneration =
      oldSubmissionGeneration + 1;

  // A6.6_01C_REALISED_PCM_IDENTITY
  // Submission sequence is lifetime-monotonic and deliberately does not
  // rewind when generation advances.
  stream->m_lastLoggedSyncSubmissionGeneration = 0;
  stream->m_lastLoggedSyncSubmissionSequence = 0;

  CLog::Log(
      LOGDEBUG,
      "AUDIOFRONTIER revoke stream={} reason=flush "
      "oldGeneration={} newGeneration={}",
      stream->m_id,
      oldSubmissionGeneration,
      newSubmissionGeneration);

  // A6_DELAY_STATUS_VALIDITY
  //
  // Generation N+1 may never inherit physical timing authority from N.
  m_stats.InvalidateSinkDelay();

  // A6_C2_FRONTIER_CONTROL_REVOKE
  //
  // Generation revocation synchronously destroys synchronization
  // authority. Generation N+1 cannot inherit N control state.
  stream->m_audioFrontierControl.Reset();


  // A6_PHYSICAL_DISCARD
  //
  // Revoke remains the synchronous authority change. Physical purge is
  // receiver-owned asynchronous work and may never delay this lifecycle
  // operation.
  if (m_streams.size() == 1)
  {
    CLog::Log(
        LOGDEBUG,
        "AUDIOFRONTIER physical-discard-request stream={} "
        "oldGeneration={} newGeneration={}",
        stream->m_id,
        oldSubmissionGeneration,
        newSubmissionGeneration);

    m_sink.m_controlPort.SendOutMessage(
        CSinkControlProtocol::FLUSH,
        static_cast<const void*>(nullptr),
        0);
  }

  while (!stream->m_processingSamples.empty())
  {
    stream->m_processingSamples.front()->Return();
    stream->m_processingSamples.pop_front();
  }
  stream->m_processingBuffers->Flush();
  stream->m_streamPort->Purge();
  stream->m_bufferedTime = 0.0;
  stream->m_paused = false;
  stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
  stream->m_syncError.Flush();
  stream->ResetFreeBuffers();

  // Reset Logic State Variables to revive Servo
  stream->m_lastPts = 0.0;
  stream->m_lastPtsJump = 0.0;
  stream->m_errorInterval = std::chrono::milliseconds(1000);

  // Synchronously reset servo state to prevent stale cache interaction.
  // This MUST be done before m_stats.UpdateStream(stream) is called.
  stream->m_resampleIntegral = 0.0;
  if (stream->m_processingBuffers)
  {
    stream->m_processingBuffers->SetRR(1.0, m_settings.atempoThreshold);
  }

  // flush the engine if we only have a single stream
  if (m_streams.size() == 1)
  {
    FlushEngine();
  }

  m_stats.UpdateStream(stream);
}

void CActiveAE::FlushEngine()
{
  FlushEngine(m_mode == MODE_PCM);
}

void CActiveAE::FlushEngine(bool pcm)
{
  if (m_sinkBuffers)
    m_sinkBuffers->Flush();
  if (m_vizBuffers)
    m_vizBuffers->Flush();

  // send message to sink
  Message *reply;
  if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::FLUSH, &reply, 2s))
  {
    bool success = reply->signal == CSinkControlProtocol::ACC;
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error on flush", __FUNCTION__);
      m_extError = true;
    }
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to flush", __FUNCTION__);
    m_extError = true;
  }
  m_stats.Reset(m_sinkFormat.m_sampleRate, pcm);
}

void CActiveAE::ClearDiscardedBuffers()
{
  auto it = m_discardBufferPools.begin();
  while (it != m_discardBufferPools.end())
  {
    CActiveAEBufferPoolResample* rbuf = dynamic_cast<CActiveAEBufferPoolResample*>((*it).get());
    if (rbuf)
    {
      rbuf->Flush();
    }
    // if all buffers have returned, we can delete the buffer pool
    if ((*it)->m_allSamples.size() == (*it)->m_freeSamples.size())
    {
      it = m_discardBufferPools.erase(it);
    }
    else
      ++it;
  }
}

void CActiveAE::SStopSound(CActiveAESound* sound)
{
  for (auto it = m_sounds_playing.begin(); it != m_sounds_playing.end();)
  {
    if (it->sound.get() == sound)
    {
      if (sound->GetChannel() != AE_CH_NULL)
        m_aeGUISoundForce = false;

      it = m_sounds_playing.erase(it);
    }
    else
      ++it;
  }
}

void CActiveAE::DiscardSound(CActiveAESound* sound)
{
  SStopSound(sound);

  std::erase_if(m_sounds,
                [sound](const auto& registered)
                { return registered.get() == sound; });
}

void CActiveAE::ChangeResamplers()
{
  std::list<CActiveAEStream*>::iterator it;
  for(it=m_streams.begin(); it!=m_streams.end(); ++it)
  {
    (*it)->m_processingBuffers->ConfigureResampler(
        m_settings.normalizelevels, m_settings.stereoupmix, m_settings.resampleQuality,
        m_settings.mixSubLevel);
  }
}

// Configure buffer level ramp-up when low latency mode is enabled
// Resample OFF --> from ~20ms to ~200ms
// Resample ON --> from ~100ms to ~200ms
// Low latency OFF --> constant to ~200ms (no ramp-up)
// The increment is added to avoid ambiguous float comparisons (0.0199999 instead of 0.020001)
// A6_ZERO_DELAY_PRESENTATION_POLICY
// Configure only the operational reserve required to keep forward
// progress robust. Larger pools remain available as capacity, but
// capacity is not normal presentation latency.
void CActiveAE::ConfigureDemandDrivenBuffering()
{
  bool resample{false};

  for (const auto& stream : m_streams)
  {
    if (stream->m_forceResampler ||
        stream->m_streamResampleMode != 0 ||
        stream->m_resampleMode != 0)
    {
      resample = true;
      break;
    }
  }

  // A6_EXACT_WORKING_QUANTUM
  //
  // The working target is the actual required duration, not the
  // required duration plus an epsilon. Adding 0.1ms to a 20ms target
  // forces packetized 20ms audio to retain a second complete packet.
  m_initialTargetBufferLevel =
      resample ? MIN_WATER_LEVEL_RESAMPLE
               : MIN_WATER_LEVEL;

  m_targetBufferLevel =
      m_initialTargetBufferLevel;

  CLog::LogF(
      LOGDEBUG,
      "Demand-driven audio buffering: "
      "target={:.0f}ms resample={} "
      "streamCapacity={:.0f}ms sinkCapacity={:.0f}ms",
      m_targetBufferLevel * 1000.0f,
      resample,
      STREAM_BUFFER_CAPACITY * 1000.0f,
      SINK_BUFFER_CAPACITY * 1000.0f);
}

void CActiveAE::ApplySettingsToFormat(AEAudioFormat& format,
                                      const AudioSettings& settings,
                                      int* mode)
{
  int oldMode = m_mode;
  if (mode)
    *mode = MODE_PCM;

  // raw pass through
  if (format.m_dataFormat == AE_FMT_RAW)
  {
    if (mode)
      *mode = MODE_RAW;
  }
  // transcode
  else if (settings.channels <= AE_CH_LAYOUT_2_0 && // no multichannel pcm
           settings.passthrough &&
           settings.ac3passthrough &&
           settings.ac3transcode && !m_streams.empty() &&
           (format.m_channelLayout.Count() > 2 || settings.stereoupmix))
  {
    AEAudioFormat transcodeFormat = format;
    transcodeFormat.m_dataFormat = AE_FMT_RAW;
    transcodeFormat.m_sampleRate = 48000;
    transcodeFormat.m_channelLayout = AE_CH_LAYOUT_2_0;
    transcodeFormat.m_streamInfo.m_channels = 2;
    transcodeFormat.m_streamInfo.m_sampleRate = 48000;

    transcodeFormat.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
    const auto eac3Capability = GetRawCapability(transcodeFormat);

    transcodeFormat.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
    const auto ac3Capability = GetRawCapability(transcodeFormat);
    const auto transcodeType =
        ResolveTranscodePassthroughType(eac3Capability, ac3Capability);

    if (transcodeType)
    {
      transcodeFormat.m_streamInfo.m_type = *transcodeType;
      format = transcodeFormat;
      if (mode)
        *mode = MODE_TRANSCODE;
      return;
    }

    /*
     * A failed RAW contract is recorded against its exact output type. Do
     * not re-enter RAW through PCM transcoding unless a current capability
     * snapshot independently authorizes E-AC-3 or AC-3. Continue through the
     * ordinary decoded-PCM configuration below when neither contract is
     * currently admissible.
     */
  }

  if (format.m_dataFormat != AE_FMT_RAW)
  {
    format.m_dataFormat = AE_IS_PLANAR(format.m_dataFormat) ? AE_FMT_FLOATP : AE_FMT_FLOAT;
    // consider user channel layout for those cases
    // 1. input stream is multichannel
    // 2. stereo upmix is selected
    // 3. fixed mode
    if ((format.m_channelLayout.Count() > 2) ||
         settings.stereoupmix ||
         (settings.config == AE_CONFIG_FIXED))
    {
      CAEChannelInfo stdLayout;
      switch (settings.channels)
      {
        default:
        case  0: stdLayout = AE_CH_LAYOUT_2_0; break;
        case  1: stdLayout = AE_CH_LAYOUT_2_0; break;
        case  2: stdLayout = AE_CH_LAYOUT_2_1; break;
        case  3: stdLayout = AE_CH_LAYOUT_3_0; break;
        case  4: stdLayout = AE_CH_LAYOUT_3_1; break;
        case  5: stdLayout = AE_CH_LAYOUT_4_0; break;
        case  6: stdLayout = AE_CH_LAYOUT_4_1; break;
        case  7: stdLayout = AE_CH_LAYOUT_5_0; break;
        case  8: stdLayout = AE_CH_LAYOUT_5_1; break;
        case  9: stdLayout = AE_CH_LAYOUT_7_0; break;
        case 10: stdLayout = AE_CH_LAYOUT_7_1; break;
      }

      if (m_settings.config == AE_CONFIG_FIXED || (settings.stereoupmix && format.m_channelLayout.Count() <= 2))
        format.m_channelLayout = stdLayout;
      else if ((m_extKeepConfig > 0ms) && (settings.config == AE_CONFIG_AUTO) &&
               (oldMode != MODE_RAW))
        format.m_channelLayout = m_internalFormat.m_channelLayout;
      else
      {
        if (stdLayout == AE_CH_LAYOUT_5_0 || stdLayout == AE_CH_LAYOUT_5_1)
        {
          std::vector<CAEChannelInfo> alts;
          alts.push_back(stdLayout);
          stdLayout.ReplaceChannel(AE_CH_BL, AE_CH_SL);
          stdLayout.ReplaceChannel(AE_CH_BR, AE_CH_SR);
          alts.push_back(stdLayout);
          int bestMatch = format.m_channelLayout.BestMatch(alts);
          stdLayout = alts[bestMatch];
        }
        format.m_channelLayout.ResolveChannels(stdLayout);
      }
    }
    // don't change from multi to stereo in AUTO mode
    else if ((settings.config == AE_CONFIG_AUTO) &&
              m_stats.GetWaterLevel() > 0 && m_internalFormat.m_channelLayout.Count() > 2)
    {
      format.m_channelLayout = m_internalFormat.m_channelLayout;
    }

    if (m_sink.GetDeviceType(m_settings.device) == AE_DEVTYPE_IEC958)
    {
      if (format.m_sampleRate > m_settings.samplerate)
      {
        format.m_sampleRate = m_settings.samplerate;
        CLog::Log(LOGINFO, "CActiveAE::ApplySettings - limit samplerate for SPDIF to {}",
                  format.m_sampleRate);
      }
      format.m_channelLayout = AE_CH_LAYOUT_2_0;
    }

    if (m_settings.config == AE_CONFIG_FIXED)
    {
      format.m_sampleRate = m_settings.samplerate;
      format.m_dataFormat = AE_FMT_FLOAT;
      CLog::Log(LOGINFO, "CActiveAE::ApplySettings - Forcing samplerate to {}",
                format.m_sampleRate);
    }

    // sinks may not support mono
    if (format.m_channelLayout.Count() == 1)
    {
      format.m_channelLayout = AE_CH_LAYOUT_2_0;
    }
  }
}

bool CActiveAE::NeedReconfigureBuffers()
{
  AEAudioFormat newFormat = GetInputFormat();
  ApplySettingsToFormat(newFormat, m_settings);

  return newFormat.m_dataFormat != m_sinkRequestFormat.m_dataFormat ||
      newFormat.m_channelLayout != m_sinkRequestFormat.m_channelLayout ||
      newFormat.m_sampleRate != m_sinkRequestFormat.m_sampleRate;
}

bool CActiveAE::NeedReconfigureSink()
{
  AEAudioFormat newFormat = GetInputFormat();
  ApplySettingsToFormat(newFormat, m_settings);

  std::string device = (newFormat.m_dataFormat == AE_FMT_RAW) ? m_settings.passthroughdevice : m_settings.device;

  const SinkOutputContract requestedContract = MakeSinkOutputContract(newFormat, device);
  return !m_activeSinkContract || *m_activeSinkContract != requestedContract;
}

bool CActiveAE::InitSink(
    const AEStreamLifecycleRequest* lifecycleRequest)
{
  SinkConfig config;

  config.format =
      m_sinkRequestFormat;

  config.stats =
      &m_stats;

  config.device =
      (m_sinkRequestFormat.m_dataFormat == AE_FMT_RAW)
          ? m_settings.passthroughdevice
          : m_settings.device;

  config.requestId =
      ++m_sinkRequestId;

  if (lifecycleRequest)
  {
    config.lifecycleRequest =
        *lifecycleRequest;
  }

  // send actor settings once; CONFIGURE retries operate on the same
  // requested logical contract.
  m_sink.m_controlPort.SendOutMessage(
      CSinkControlProtocol::SETNOISETYPE,
      &m_settings.streamNoise,
      sizeof(bool));

  m_sink.m_controlPort.SendOutMessage(
      CSinkControlProtocol::SETSILENCETIMEOUT,
      &m_settings.silenceTimeoutMinutes,
      sizeof(int));

  // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
  //
  // PipeWire may report a terminal activation error while the exact admitted
  // HDMI endpoint incarnation remains advertised. That is not yet proof that
  // the RAW codec contract is unsupported.
  //
  // Keep this bounded: four physical attempts total, separated by 250 ms only
  // after an explicit TRANSIENT result. PipeWire's registry/core thread
  // remains free to converge during the delay.
  constexpr unsigned int TRANSIENT_MAX_ATTEMPTS = 4;
  constexpr auto TRANSIENT_RETRY_DELAY = 250ms;

  for (unsigned int attempt = 1;
       attempt <= TRANSIENT_MAX_ATTEMPTS;
       ++attempt)
  {
    Message* reply = nullptr;

    bool receivedReply = false;

    Actor::SyncWaitResult waitResult =
        Actor::SyncWaitResult::REPLIED;

    if (config.lifecycleRequest.IsValid())
    {
      waitResult =
          m_sink.m_controlPort
              .SendOutMessageSyncInterruptible(
                  CSinkControlProtocol::CONFIGURE,
                  &reply,
                  SINK_CONFIGURE_REPLY_TIMEOUT,
                  config.lifecycleRequest.Event(),
                  [&config]
                  {
                    return config
                        .lifecycleRequest
                        .IsRevoked();
                  },
                  new CPayloadWrap<
                      SinkConfig>(config));

      receivedReply =
          waitResult ==
          Actor::SyncWaitResult::REPLIED;
    }
    else
    {
      receivedReply =
          m_sink.m_controlPort
              .SendOutMessageSync(
                  CSinkControlProtocol::CONFIGURE,
                  &reply,
                  SINK_CONFIGURE_REPLY_TIMEOUT,
                  new CPayloadWrap<
                      SinkConfig>(config));
    }

    if (!receivedReply)
    {
      if (waitResult ==
          Actor::SyncWaitResult::INTERRUPTED)
      {
        CLog::Log(
            LOGDEBUG,
            "ActiveAE::{} - CONFIGURE lifecycle revoked request={}",
            __FUNCTION__,
            config.requestId);

        m_extError = true;
        return false;
      }

      /*
       * A timed-out qualified CONFIGURE cannot remain authoritative.
       */
      if (config.lifecycleRequest.IsValid() &&
          config.lifecycleRequest.cancellation)
      {
        config.lifecycleRequest
            .cancellation
            ->Revoke();
      }

      CLog::Log(
          LOGERROR,
          "ActiveAE::{} - failed to init request={}",
          __FUNCTION__,
          config.requestId);

      if (config.format.m_dataFormat ==
          AE_FMT_RAW)
      {
        RejectPassthroughContract(
            MakeSinkOutputContract(
                config.format,
                config.device));
      }

      m_stats.InvalidateSink();

      m_extError = true;

      return false;
    }

    const bool transient =
        reply &&
        reply->signal ==
            CSinkControlProtocol::TRANSIENT;

    if (transient)
    {
      reply->Release();
      reply = nullptr;

      const bool revoked =
          config.lifecycleRequest.IsValid() &&
          config.lifecycleRequest.IsRevoked();

      if (revoked)
      {
        CLog::Log(
            LOGDEBUG,
            "A7SINK transient-retry request={} "
            "attempt={}/{} result=revoked",
            config.requestId,
            attempt,
            TRANSIENT_MAX_ATTEMPTS);

        m_extError = true;
        return false;
      }

      if (attempt <
          TRANSIENT_MAX_ATTEMPTS)
      {
        CLog::Log(
            LOGWARNING,
            "A7SINK transient-retry request={} "
            "attempt={}/{} result=retry",
            config.requestId,
            attempt,
            TRANSIENT_MAX_ATTEMPTS);

        std::this_thread::sleep_for(
            TRANSIENT_RETRY_DELAY);

        config.requestId =
            ++m_sinkRequestId;

        continue;
      }

      CLog::Log(
          LOGERROR,
          "A7SINK transient-retry request={} "
          "attempt={}/{} result=exhausted",
          config.requestId,
          attempt,
          TRANSIENT_MAX_ATTEMPTS);

      /*
       * The topology meaning was preserved throughout the retry window.
       * Once that bounded window expires, reject this exact RAW contract for
       * the current capability generation so VideoPlayer can make forward
       * progress to another passthrough subtype or decoded PCM.
       *
       * Existing capability invalidation/device-change machinery remains the
       * authority which clears rejected contracts for a later attempt.
       */
      if (config.format.m_dataFormat ==
          AE_FMT_RAW)
      {
        RejectPassthroughContract(
            MakeSinkOutputContract(
                config.format,
                config.device));
      }

      m_stats.InvalidateSink();

      m_extError = true;

      return false;
    }

    const bool success =
        reply &&
        reply->signal ==
            CSinkControlProtocol::ACC;

    if (!success)
    {
      if (reply)
        reply->Release();

      /*
       * Lifecycle revocation is not a sink-capability rejection.
       */
      const bool revoked =
          config.lifecycleRequest.IsValid() &&
          config.lifecycleRequest.IsRevoked();

      if (!revoked)
      {
        CLog::Log(
            LOGERROR,
            "ActiveAE::{} - returned error",
            __FUNCTION__);

        if (config.format.m_dataFormat ==
            AE_FMT_RAW)
        {
          RejectPassthroughContract(
              MakeSinkOutputContract(
                  config.format,
                  config.device));
        }
      }

      m_extError = true;

      return false;
    }

    /*
     * A sink-thread ACC is not enough if lifecycle authority was superseded
     * before ActiveAE commits the physical result.
     */
    if (config.lifecycleRequest.IsValid() &&
        config.lifecycleRequest.IsRevoked())
    {
      reply->Release();

      m_extError = true;

      return false;
    }

    SinkReply* data =
        reinterpret_cast<
            SinkReply*>(
                reply->data);

    if (data)
    {
      m_sinkFormat =
          data->format;

      m_sinkHasVolume =
          data->hasVolume;

      m_stats.SetSinkCacheTotal(
          data->cacheTotal);

      m_stats.SetSinkLatency(
          data->latency);

      m_stats.SetCurrentSinkFormat(
          m_sinkFormat);

      m_stats.SetSinkNeedIec(
          m_sink.NeedIecPack());
      if (data->device)
      {
        const AESinkDevice openedDevice = CAESinkFactory::ParseDevice(*data->device);
        m_openedDriver = openedDevice.driver;
        m_openedDevice = openedDevice.name;
      }
    }

    reply->Release();

    m_inMsgEvent.Reset();

    if (attempt > 1)
    {
      CLog::Log(
          LOGINFO,
          "A7SINK transient-retry request={} "
          "attempt={}/{} result=committed",
          config.requestId,
          attempt,
          TRANSIENT_MAX_ATTEMPTS);
    }

    return true;
  }

  /*
   * Structurally unreachable, but retain fail-closed semantics.
   */
  m_extError = true;
  return false;
}

void CActiveAE::DrainSink()
{
  // send message to sink
  Message *reply;
  if (m_sink.m_dataPort.SendOutMessageSync(CSinkDataProtocol::DRAIN, &reply, 2s))
  {
    bool success = reply->signal == CSinkDataProtocol::ACC;
    if (!success)
    {
      reply->Release();
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error on drain", __FUNCTION__);
      m_extError = true;
      return;
    }
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to drain", __FUNCTION__);
    m_extError = true;
    return;
  }
}

void CActiveAE::UnconfigureSink()
{
  m_topologyArbitration.reset();
  m_sink.m_controlPort.PurgeOut(CSinkControlProtocol::TOPOLOGYCHANGE);

  // send message to sink
  Message *reply;
  if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::UNCONFIGURE, &reply, 2s))
  {
    bool success = reply->signal == CSinkControlProtocol::ACC;
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
      m_extError = true;
    }
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to unconfigure", __FUNCTION__);
    m_extError = true;
  }

  // make sure we open sink on next configure
  m_currDevice = "";
  m_activeSinkContract.reset();
  m_openedDevice = "";
  m_openedDriver = "";
  m_currentDeviceFollowsDefault = false;

  m_inMsgEvent.Reset();
}

void CActiveAE::FallbackTopologyChange(TopologyChangeScope scope)
{
  UnconfigureSink();

  if (scope == TopologyChangeScope::FULL_DEVICE_CHANGE)
    m_sink.EnumerateSinkList(true, "");

  LoadSettings();
  ValidateOutputDevices(false);

  m_extErrorRetries = 0;
  m_extError = false;

  Configure();

  if (!m_extError)
  {
    m_extErrorRetries = 0;
    m_state = AE_TOP_CONFIGURED_PLAY;
    m_extTimeout = 0ms;
  }
  else
  {
    m_state = AE_TOP_ERROR;
    m_extTimeout = ErrorRetryDelay(++m_extErrorRetries);
  }
}

void CActiveAE::StartTopologyArbitration(TopologyChangeScope scope)
{
  if (m_topologyArbitration)
  {
    const bool sendProbe = NoteTopologyArbitrationEvent(*m_topologyArbitration, scope);
    if (!sendProbe)
    {
      CLog::Log(LOGDEBUG,
                "AUDIOTOPOLOGY event transaction={} probeInFlight=true "
                "reprobeRequested=true",
                m_topologyArbitration->transactionId);
    }
    else
    {
      SendTopologyProbe(m_topologyArbitration->transactionId, "new-device-event");
    }
    return;
  }

  TopologyArbitration arbitration;
  arbitration.transactionId = AllocateTopologyArbitrationId(m_nextTopologyArbitrationId);
  arbitration.scope = scope;
  arbitration.probeInFlight = true;
  m_topologyArbitration = arbitration;
  CLog::Log(LOGDEBUG, "AUDIOTOPOLOGY initial transaction={} scope={}",
            arbitration.transactionId, static_cast<int>(scope));
  SendTopologyProbe(arbitration.transactionId, "initial-event");
}

void CActiveAE::SendTopologyProbe(std::uint64_t transactionId, const char* trigger)
{
  CLog::Log(LOGDEBUG, "AUDIOTOPOLOGY reprobe transaction={} trigger={}", transactionId,
            trigger);
  SinkTopologyRequest request;
  request.transactionId = transactionId;
  m_sink.m_controlPort.SendOutMessage(
      CSinkControlProtocol::TOPOLOGYCHANGE,
      new CPayloadWrap<SinkTopologyRequest>(request));
}

void CActiveAE::HandleTopologyResult(const SinkTopologyResult& result)
{
  if (!m_topologyArbitration)
  {
    CLog::Log(LOGDEBUG,
              "CActiveAE - ignoring stale topology result transactionId={} with no arbitration",
              result.transactionId);
    return;
  }

  if (!IsTopologyResultForArbitration(*m_topologyArbitration, result))
  {
    CLog::Log(LOGDEBUG,
              "CActiveAE - ignoring stale topology result transactionId={} expected={}",
              result.transactionId,
              m_topologyArbitration->transactionId);
    return;
  }

  if (!m_topologyArbitration->probeInFlight)
  {
    CLog::Log(LOGDEBUG,
              "AUDIOTOPOLOGY ignoring duplicate result transaction={} while probe is idle",
              result.transactionId);
    return;
  }

  if (result.disposition == SinkTopologyDisposition::TRANSITIONING)
  {
    CLog::Log(LOGDEBUG,
              "AUDIOTOPOLOGY result transaction={} TRANSITIONING probeInFlight={} "
              "reprobeRequested={}",
              result.transactionId, m_topologyArbitration->probeInFlight,
              m_topologyArbitration->reprobeRequested);
    if (m_topologyArbitration->reprobeRequested)
    {
      if (ConsumeTopologyTransition(*m_topologyArbitration))
        SendTopologyProbe(m_topologyArbitration->transactionId, "queued-event");
    }
    else
    {
      ConsumeTopologyTransition(*m_topologyArbitration);
    }
    return;
  }

  const TopologyChangeScope scope = m_topologyArbitration->scope;
  m_topologyArbitration.reset();

  if (result.disposition != SinkTopologyDisposition::RECOVERED ||
      result.deviceName.empty())
  {
    FallbackTopologyChange(scope);
    return;
  }

  // Keep the established sink and refresh only the in-memory device view.
  // The successor child name is transient and must not be saved as a user
  // setting.
  m_sink.EnumerateSinkList(true, "");

  const bool passthrough = m_sinkRequestFormat.m_dataFormat == AE_FMT_RAW;
  const std::string currentDevice =
      passthrough ? m_settings.passthroughdevice : m_settings.device;
  const AESinkDevice configuredDevice = CAESinkFactory::ParseDevice(currentDevice);
  const std::string successorDevice =
      configuredDevice.driver.empty()
          ? result.deviceName
          : configuredDevice.driver + ":" + result.deviceName;

  if (passthrough)
    m_settings.passthroughdevice = successorDevice;
  else
    m_settings.device = successorDevice;

  m_currDevice = result.deviceName;
  m_activeSinkContract = MakeSinkOutputContract(m_sinkRequestFormat, successorDevice);
  m_openedDriver = configuredDevice.driver;
  m_openedDevice = result.deviceName;
  m_currentDeviceFollowsDefault =
      IsDefaultDevice(configuredDevice) ||
      !IsSameDevice(m_openedDriver, m_openedDevice, configuredDevice);
  m_extErrorRetries = 0;
  m_extError = false;
  m_extTimeout = 0ms;
  m_state = AE_TOP_CONFIGURED_PLAY;

  uint64_t generation;
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    generation = m_passthroughCapabilityGeneration;
  }
  PublishPassthroughCapability(generation);
}


bool CActiveAE::RunStages()
{
  bool busy = false;

  // serve input streams
  std::list<CActiveAEStream*>::iterator it;
  for (it = m_streams.begin(); it != m_streams.end(); ++it)
  {
    if ((*it)->m_processingBuffers && !(*it)->m_paused)
      busy = (*it)->m_processingBuffers->ProcessBuffers();

    // provide buffers to stream
    float time = m_stats.GetCacheTime((*it));
    CSampleBuffer *buffer;
    if (!(*it)->m_drain)
    {
      float buftime =
          static_cast<float>(
              (*it)->m_inputBuffers->m_format.m_frames) /
          (*it)->m_inputBuffers->m_format.m_sampleRate;

      if ((*it)->m_inputBuffers->m_format.m_dataFormat == AE_FMT_RAW)
      {
        buftime =
            (*it)->m_inputBuffers->m_format.m_streamInfo.GetDuration() /
            1000;
      }

      // A6_ZERO_DELAY_PRESENTATION_POLICY
      //
      // STREAM_BUFFER_CAPACITY sizes the pool. It is not an occupancy
      // target.
      //
      // Keep only the minimum working inventory required by the
      // processing mode. Any larger reserve must be justified by actual
      // backend/processing requirements rather than filled by default.
      const bool streamResampling =
          (*it)->m_forceResampler ||
          (*it)->m_streamResampleMode != 0 ||
          (*it)->m_resampleMode != 0;

      // A6_EXACT_STREAM_WORKING_QUANTUM
      //
      // One complete working quantum satisfies the target. Do not
      // request another whole buffer because of a 0.1ms epsilon.
      const float streamTarget =
          CalculateStreamWorkingTarget(
              streamResampling,
              m_mode == MODE_TRANSCODE,
              m_encoderFormat);

      // Buffers already issued to CActiveAEStream are immediately usable
      // transport capacity. Count them so RunStages does not repeatedly
      // hand the whole pool upstream.
      {
        std::unique_lock lock((*it)->m_streamLock);

        if ((*it)->m_streamFreeBuffers > 0)
        {
          time +=
              static_cast<float>(
                  (*it)->m_streamFreeBuffers) *
              buftime;
        }
      }

      while (time < streamTarget &&
             !(*it)->m_inputBuffers->m_freeSamples.empty())
      {
        buffer = (*it)->m_inputBuffers->GetFreeBuffer();
        (*it)->m_processingSamples.push_back(buffer);
        (*it)->m_streamPort->SendInMessage(CActiveAEDataProtocol::STREAMBUFFER, &buffer, sizeof(CSampleBuffer*));
        (*it)->IncFreeBuffers();

        // STREAMBUFFER is now materially available to the stream.
        (*it)->NotifyDataReadiness();

        time += buftime;
      }
    }
    else
    {
      if ((*it)->m_processingBuffers->IsDrained() &&
          (*it)->m_processingSamples.empty())
      {
        (*it)->m_streamPort->SendInMessage(CActiveAEDataProtocol::STREAMDRAINED);
        (*it)->m_drain = false;
        (*it)->m_processingBuffers->SetDrain(false);
        (*it)->m_started = false;

        // set variables being polled via stream interface
        std::unique_lock lock((*it)->m_streamLock);
        if ((*it)->m_streamSlave)
        {
          CActiveAEStream *slave = (CActiveAEStream*)((*it)->m_streamSlave);
          slave->m_paused = false;

          //! @todo find better solution for this gapless bites audiophile
          if (m_settings.config == AE_CONFIG_MATCH)
            Configure(&slave->m_format);

          (*it)->m_streamSlave = NULL;
        }
        (*it)->m_streamDrained = true;
        (*it)->m_streamDraining = false;
        (*it)->m_streamFading = false;
      }
    }
  }

  // TrueHD is very jumpy, meaning the frames don't come in equidistantly. They are only smoothed
  // at the end when the IEC packing happens. Therefore adjust earlier.
  const bool isTrueHDPassthrough =
      (m_mode == MODE_RAW && m_sinkFormat.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD);

  // A6_ZERO_DELAY_PRESENTATION_POLICY
  // Do not grow presentation latency merely because playback has been
  // running for longer. The selected minimum remains the working target.

  // The buffer level "GetWaterLevel()" always tries to follow m_targetBufferLevel because when it
  // is lower, audio samples are added, and when it is higher, audio samples stop being added
  // and the level goes down.
  // A6_TRUEHD_DEMAND_DRIVEN_WATER
  //
  // TrueHD packet arrival may be uneven before IEC packing, but that
  // does not authorize unlimited downstream presentation inventory.
  // The same demand-driven water authority applies to RAW TrueHD.
  //
  // Keep the TrueHD-specific sync-error treatment below independently.
  if (m_stats.GetWaterLevel() < m_targetBufferLevel &&
      (m_mode != MODE_TRANSCODE || (m_encoderBuffers && !m_encoderBuffers->m_freeSamples.empty())))
  {
    // calculate sync error
    for (it = m_streams.begin(); it != m_streams.end(); ++it)
    {
      if ((*it)->m_paused || !(*it)->m_started || !(*it)->m_processingBuffers || !(*it)->m_pClock)
        continue;

      if ((*it)->m_processingBuffers->m_outputSamples.empty())
        continue;

      CSampleBuffer *buf = (*it)->m_processingBuffers->m_outputSamples.front();

      // A6_AUDIO_SUBMISSION_HANDLE
      //
      // Identify the exact ActiveAE working buffer supplying timing to the
      // legacy RAW TrueHD sync estimator.
      if (isTrueHDPassthrough &&
          (buf->audioSubmissionGeneration !=
               (*it)->m_lastLoggedSyncSubmissionGeneration ||
           buf->audioSubmissionSequence !=
               (*it)->m_lastLoggedSyncSubmissionSequence))
      {
        LogAudioForensic(
            "AUDIOFRONTIER sync-source stream={} generation={} "
            "sequence={} class={} pts={:.6f} offset={} state={}",
            buf->audioSubmissionStreamId,
            buf->audioSubmissionGeneration,
            buf->audioSubmissionSequence,
            static_cast<unsigned int>(buf->audioSubmissionClass),
            static_cast<double>(buf->timestamp),
            buf->pkt_start_offset,
            static_cast<int>((*it)->m_syncState));

        (*it)->m_lastLoggedSyncSubmissionGeneration =
            buf->audioSubmissionGeneration;
        (*it)->m_lastLoggedSyncSubmissionSequence =
            buf->audioSubmissionSequence;
      }

      if (buf->timestamp)
      {
        AEDelayStatus status;
        m_stats.GetDelay(status);
        double pts = buf->timestamp - (buf->pkt_start_offset * 1000 / buf->pkt->config.sample_rate);
        double delay = status.GetDelay() * 1000;
        double playingPts = pts - delay;
        double maxError = ((*it)->m_syncState == CAESyncInfo::SYNC_INSYNC) ? 1000 : 5000;
        // A6_C1_SHARED_CLOCK_OBSERVATION
        const double clockPts =
            (*it)->m_pClock->GetClock();

        double error =
            playingPts - clockPts;

        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::AUDIO_CLOCK,
            KODI::UTILS::FlightEvent::STATE,
            static_cast<uint16_t>((*it)->m_syncState), 0,
            {buf->audioSubmissionStreamId, buf->audioSubmissionGeneration,
             buf->audioSubmissionSequence, std::bit_cast<uint64_t>(pts),
             std::bit_cast<uint64_t>(delay), std::bit_cast<uint64_t>(clockPts),
             std::bit_cast<uint64_t>(error),
             std::bit_cast<uint64_t>(static_cast<double>(m_stats.GetWaterLevel())),
             static_cast<uint64_t>((*it)->m_processingBuffers->m_outputSamples.size()),
             static_cast<uint64_t>(m_sinkBuffers->m_inputSamples.size()),
             static_cast<uint64_t>(m_mode), static_cast<uint64_t>((*it)->m_syncState)});

        // A6_C2C_TRUEHD_WORKAROUND_RETIRED
        //
        // TrueHD synchronization authority:
        //
        // generation-qualified MEDIA
        //   -> post-IEC backend acceptance
        //   -> physical sink delay
        //   -> NO_FRONTIER / ACQUIRING / LOCKED
        //   -> drift-only correction
        //
        // The pre-architecture 2024 ×0.45 compensation is retired.
        if (isTrueHDPassthrough)
        {
          const double legacyRawTrueHDError =
              error;

          // A6_C2_FRONTIER_CONTROL
          CEngineStats::AudioPresentationFrontier frontier;

          bool frontierControlLocked = false;

          double frontierErrorMs = 0.0;
          double frontierControlErrorMs = 0.0;

          const std::uint64_t currentGeneration =
              (*it)->m_audioSubmissionAuthority->generation.load(
                  std::memory_order_acquire);


          if (m_stats.GetAudioPresentationFrontier(frontier) &&
              frontier.streamId == (*it)->m_id &&
              frontier.generation == currentGeneration)
          {
            // A6.6_03A3B3_FRONTIER_CUTOVER
            //
            // GetAudioPresentationFrontier() has already translated the
            // CURRENT physical backend depth into logical MEDIA time.
            const double frontierPlayingPtsMs =
                frontier.presentationHeadPtsMs;

            frontierErrorMs =
                frontierPlayingPtsMs -
                clockPts;


            const AudioFrontierControlDecision decision =
                (*it)->m_audioFrontierControl.Observe(
                    currentGeneration,
                    frontier.sequence,
                    frontierErrorMs);

            frontierControlLocked =
                decision.locked;

            frontierControlErrorMs =
                decision.controlErrorMs;


            switch (decision.transition)
            {
              case AudioFrontierControlTransition::NEW_FRONTIER:
              {
                CLog::Log(
                    LOGDEBUG,
                    "A6FRONTIER control-transition "
                    "stream={} generation={} sequence={} "
                    "from={} to=ACQUIRING "
                    "reason=new-frontier "
                    "frontierErrorMs={:.6f}",
                    (*it)->m_id,
                    currentGeneration,
                    frontier.sequence,
                    static_cast<int>(
                        decision.previousState),
                    frontierErrorMs);

                break;
              }

              case AudioFrontierControlTransition::ACQUIRE_RESTART:
              {
                CLog::Log(
                    LOGDEBUG,
                    "A6FRONTIER acquire-restart "
                    "stream={} generation={} sequence={} "
                    "stepMs={:.6f} "
                    "frontierErrorMs={:.6f}",
                    (*it)->m_id,
                    currentGeneration,
                    frontier.sequence,
                    decision.stepMs,
                    frontierErrorMs);

                break;
              }

              case AudioFrontierControlTransition::LOCKED:
              {
                CLog::Log(
                    LOGDEBUG,
                    "A6FRONTIER control-transition "
                    "stream={} generation={} sequence={} "
                    "from=ACQUIRING to=LOCKED "
                    "samples={} baselineMs={:.6f} "
                    "frontierErrorMs={:.6f} "
                    "controlErrorMs={:.6f}",
                    (*it)->m_id,
                    currentGeneration,
                    frontier.sequence,
                    decision.acquireCount,
                    decision.baselineMs,
                    frontierErrorMs,
                    decision.controlErrorMs);

                break;
              }

              case AudioFrontierControlTransition::DISCONTINUITY:
              {
                CLog::Log(
                    LOGDEBUG,
                    "A6FRONTIER control-transition "
                    "stream={} generation={} sequence={} "
                    "from=LOCKED to=ACQUIRING "
                    "reason=discontinuity "
                    "stepMs={:.6f} driftMs={:.6f} "
                    "frontierErrorMs={:.6f}",
                    (*it)->m_id,
                    currentGeneration,
                    frontier.sequence,
                    decision.stepMs,
                    decision.driftMs,
                    frontierErrorMs);

                break;
              }

              case AudioFrontierControlTransition::NONE:
              default:
                break;
            }


            LogAudioForensic(
                "A6FRONTIER control "
                "stream={} generation={} sequence={} "
                "state={} acquireCount={} "
                "frontierErrorMs={:.6f} "
                "baselineMs={:.6f} "
                "stepMs={:.6f} "
                "controlErrorMs={:.6f} "
                "legacyRawErrorMs={:.6f}",
                (*it)->m_id,
                currentGeneration,
                frontier.sequence,
                static_cast<int>(
                    decision.state),
                decision.acquireCount,
                frontierErrorMs,
                decision.baselineMs,
                decision.stepMs,
                decision.controlErrorMs,
                legacyRawTrueHDError);
          }
          else
          {
            const AudioFrontierControlState previousState =
                (*it)->m_audioFrontierControl.GetState();

            if (previousState !=
                AudioFrontierControlState::NO_FRONTIER)
            {
              CLog::Log(
                  LOGDEBUG,
                  "A6FRONTIER control-transition "
                  "stream={} generation={} "
                  "from={} to=NO_FRONTIER "
                  "reason=frontier-unavailable",
                  (*it)->m_id,
                  currentGeneration,
                  static_cast<int>(
                      previousState));
            }

            (*it)->m_audioFrontierControl.Reset();

            frontierControlErrorMs = 0.0;
          }


          LogAudioForensic(
              "A6SYNC truehd rawErrorMs={:.6f} "
              "delayMs={:.6f} syncState={} maxErrorMs={:.6f}",
              legacyRawTrueHDError,
              delay,
              static_cast<int>((*it)->m_syncState),
              maxError);


          // A6_C2_FRONTIER_CONTROL_AUTHORITY
          if (!frontierControlLocked)
          {
            (*it)->m_syncState =
                CAESyncInfo::SYNC_INSYNC;

            error = 0.0;
          }
          else
          {
            error =
                frontierControlErrorMs;
          }
        }

        if (error > maxError)
        {
          CLog::Log(LOGWARNING, "ActiveAE - large audio sync error: {:f}", error);
          error = maxError;
        }
        else if (error < -maxError)
        {
          CLog::Log(LOGWARNING, "ActiveAE - large audio sync error: {:f}", error);
          error = -maxError;
        }
        (*it)->m_syncError.Add(error);
      }
    }

    // mix streams and sounds sounds
    if (m_mode != MODE_RAW)
    {
      CSampleBuffer *out = NULL;
      if (!m_sounds_playing.empty() && m_streams.empty())
      {
        if (m_silenceBuffers && !m_silenceBuffers->m_freeSamples.empty())
        {
          out = m_silenceBuffers->GetFreeBuffer();
          for (int i=0; i<out->pkt->planes; i++)
          {
            memset(out->pkt->data[i], 0, out->pkt->linesize);
          }
          out->pkt->nb_samples = out->pkt->max_nb_samples;
        }
      }

      // mix streams
      std::list<CActiveAEStream*>::iterator it;

      // if we deal with more than a single stream, all streams
      // must provide samples for mixing
      bool allStreamsReady = true;
      for (it = m_streams.begin(); it != m_streams.end(); ++it)
      {
        if ((*it)->m_paused || !(*it)->m_started || !(*it)->m_processingBuffers)
          continue;

        if ((*it)->m_processingBuffers->m_outputSamples.empty())
          allStreamsReady = false;
      }

      bool needClamp = false;
      for (it = m_streams.begin(); it != m_streams.end() && allStreamsReady; ++it)
      {
        if ((*it)->m_paused || !(*it)->m_processingBuffers)
          continue;

        if (!(*it)->m_processingBuffers->m_outputSamples.empty())
        {
          CSampleBuffer *tmp = SyncStream(*it);

          // A6.6_R1C_SYNC_BOUNDARY_DIAG
          if (g_a66SyncDiagLastCallEnabled)
          {
            const bool frontPresent = !(*it)->m_processingBuffers->m_outputSamples.empty();
            const CSampleBuffer* diagBuf =
                tmp ? tmp : (frontPresent ? (*it)->m_processingBuffers->m_outputSamples.front() : nullptr);
            CLog::Log(
                LOGDEBUG,
                "A66SYNC caller-post call={} syncState={} tmpPresent={} frontPresent={} exact={} "
                "pcmState={} class={} generation={} sequence={} sourceOrdinal={} "
                "pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} samples={}",
                g_a66SyncDiagLastCallOrdinal, A66SyncStateName((*it)->m_syncState), tmp != nullptr,
                frontPresent, diagBuf ? diagBuf->HasExactPcmPresentationInterval() : false,
                diagBuf ? static_cast<unsigned int>(diagBuf->pcmPresentationIntervalState) : 0U,
                diagBuf ? static_cast<unsigned int>(diagBuf->audioSubmissionClass) : 0U,
                diagBuf ? diagBuf->audioSubmissionGeneration : 0,
                diagBuf ? diagBuf->audioSubmissionSequence : 0,
                diagBuf ? diagBuf->audioSourceOrdinal : 0,
                diagBuf ? diagBuf->pcmPresentationFirstSourceOrdinal : 0,
                diagBuf ? diagBuf->pcmPresentationLastSourceOrdinal : 0,
                diagBuf ? diagBuf->pkt->nb_samples : 0);
          }

          m_stats.UpdateStream(*it);
          if (tmp)
          {
            if (!out)
              out = tmp;
            continue;
          }

          (*it)->m_started = true;

          if (!out)
          {
            out = (*it)->m_processingBuffers->m_outputSamples.front();
            (*it)->m_processingBuffers->m_outputSamples.pop_front();

            int nb_floats = out->pkt->nb_samples * out->pkt->config.channels / out->pkt->planes;
            int nb_loops = 1;
            float fadingStep = 0.0f;

            // fading
            if ((*it)->m_fadingSamples == -1)
            {
              (*it)->m_fadingSamples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              if ((*it)->m_fadingSamples > 0)
                (*it)->m_volume = (*it)->m_fadingBase;
              else
              {
                (*it)->m_volume = (*it)->m_fadingTarget;
                std::unique_lock lock((*it)->m_streamLock);
                (*it)->m_streamFading = false;
              }
            }
            if ((*it)->m_fadingSamples > 0)
            {
              nb_floats = out->pkt->config.channels / out->pkt->planes;
              nb_loops = out->pkt->nb_samples;
              float delta = (*it)->m_fadingTarget - (*it)->m_fadingBase;
              int samples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              fadingStep = delta / samples;
            }

            // for stream amplification,
            // turned off downmix normalization,
            // or if sink format is float (in order to prevent from clipping)
            // we need to run on a per sample basis
            if ((*it)->m_amplify != 1.0f || !(*it)->m_processingBuffers->DoesNormalize() ||
                (m_sinkFormat.m_dataFormat == AE_FMT_FLOAT))
            {
              nb_floats = out->pkt->config.channels / out->pkt->planes;
              nb_loops = out->pkt->nb_samples;
            }

            for(int i=0; i<nb_loops; i++)
            {
              if ((*it)->m_fadingSamples > 0)
              {
                (*it)->m_volume += fadingStep;
                (*it)->m_fadingSamples--;

                if ((*it)->m_fadingSamples == 0)
                {
                  // set variables being polled via stream interface
                  std::unique_lock lock((*it)->m_streamLock);
                  (*it)->m_streamFading = false;
                }
              }

              // volume for stream
              float volume = (*it)->m_volume * (*it)->m_rgain;
              if(nb_loops > 1)
                volume *= (*it)->m_limiter.Run((float**)out->pkt->data, out->pkt->config.channels, i*nb_floats, out->pkt->planes > 1);

              for(int j=0; j<out->pkt->planes; j++)
              {
#if defined(HAVE_SSE) && defined(__SSE__)
                CAEUtil::SSEMulArray((float*)out->pkt->data[j]+i*nb_floats, volume, nb_floats);
#else
                float* fbuffer = (float*) out->pkt->data[j]+i*nb_floats;
                for (int k = 0; k < nb_floats; ++k)
                {
                  fbuffer[k] *= volume;
                }
#endif
              }
            }
          }
          else
          {
            CSampleBuffer *mix = NULL;
            mix = (*it)->m_processingBuffers->m_outputSamples.front();
            (*it)->m_processingBuffers->m_outputSamples.pop_front();

            // A6.6_01A_PCM_MULTI_STREAM_COMPOSITE
            //
            // `out` is now about to contain samples owned by more than one
            // logical MEDIA operation. It must not impersonate the first
            // stream merely because that stream supplied the destination
            // storage.
            out->ClearAudioSubmissionProvenance();

            int nb_floats = mix->pkt->nb_samples * mix->pkt->config.channels / mix->pkt->planes;
            int nb_loops = 1;
            float fadingStep = 0.0f;

            // fading
            if ((*it)->m_fadingSamples == -1)
            {
              (*it)->m_fadingSamples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              (*it)->m_volume = (*it)->m_fadingBase;
            }
            if ((*it)->m_fadingSamples > 0)
            {
              nb_floats = mix->pkt->config.channels / mix->pkt->planes;
              nb_loops = mix->pkt->nb_samples;
              float delta = (*it)->m_fadingTarget - (*it)->m_fadingBase;
              int samples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              fadingStep = delta / samples;
            }

            // for streams amplification of turned off downmix normalization
            // we need to run on a per sample basis
            if ((*it)->m_amplify != 1.0f || !(*it)->m_processingBuffers->DoesNormalize())
            {
              nb_floats = out->pkt->config.channels / out->pkt->planes;
              nb_loops = out->pkt->nb_samples;
            }

            for(int i=0; i<nb_loops; i++)
            {
              if ((*it)->m_fadingSamples > 0)
              {
                (*it)->m_volume += fadingStep;
                (*it)->m_fadingSamples--;

                if ((*it)->m_fadingSamples == 0)
                {
                  // set variables being polled via stream interface
                  std::unique_lock lock((*it)->m_streamLock);
                  (*it)->m_streamFading = false;
                }
              }

              // volume for stream
              float volume = (*it)->m_volume * (*it)->m_rgain;
              if(nb_loops > 1)
                volume *= (*it)->m_limiter.Run((float**)mix->pkt->data, mix->pkt->config.channels, i*nb_floats, mix->pkt->planes > 1);

              for(int j=0; j<out->pkt->planes && j<mix->pkt->planes; j++)
              {
                float *dst = (float*)out->pkt->data[j]+i*nb_floats;
                float *src = (float*)mix->pkt->data[j]+i*nb_floats;
#if defined(HAVE_SSE) && defined(__SSE__)
                CAEUtil::SSEMulAddArray(dst, src, volume, nb_floats);
                for (int k = 0; k < nb_floats; ++k)
                {
                  if (fabs(dst[k]) > 1.0f)
                  {
                    needClamp = true;
                    break;
                  }
                }
#else
                for (int k = 0; k < nb_floats; ++k)
                {
                  dst[k] += src[k] * volume;
                  if (fabs(dst[k]) > 1.0f)
                    needClamp = true;
                }
#endif
              }
            }
            mix->Return();
          }
          busy = true;
        }
      }// for

      // finally clamp samples
      if (out && needClamp)
      {
        int nb_floats = out->pkt->nb_samples * out->pkt->config.channels / out->pkt->planes;
        for (int i=0; i<out->pkt->planes; i++)
        {
          CAEUtil::ClampArray((float*)out->pkt->data[i], nb_floats);
        }
      }

      // process output buffer, gui sounds, encode, viz
      if (out)
      {
        // viz
        {
          std::unique_lock lock(m_vizLock);
          if (!m_audioCallback.empty() && !m_streams.empty())
          {
            if (!m_vizInitialized || !m_vizBuffers)
            {
              Configure();
              for (auto& it : m_audioCallback)
                it->OnInitialize(2, m_vizBuffers->m_format.m_sampleRate, 32);
              m_vizInitialized = true;
            }

            if (!m_vizBuffersInput->m_freeSamples.empty())
            {
              // copy the samples into the viz input buffer
              CSampleBuffer *viz = m_vizBuffersInput->GetFreeBuffer();
              int samples = out->pkt->nb_samples;
              int bytes = samples * out->pkt->config.channels / out->pkt->planes * out->pkt->bytes_per_sample;
              for(int i= 0; i < out->pkt->planes; i++)
              {
                memcpy(viz->pkt->data[i], out->pkt->data[i], bytes);
              }
              viz->pkt->nb_samples = samples;
              m_vizBuffers->m_inputSamples.push_back(viz);
            }
            else
              CLog::Log(LOGWARNING, "ActiveAE::{} - viz ran out of free buffers", __FUNCTION__);
            AEDelayStatus status;
            m_stats.GetDelay(status);
            int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
            int64_t timestamp = now + status.GetDelay() * 1000;
            busy |= m_vizBuffers->ResampleBuffers(timestamp);
            while(!m_vizBuffers->m_outputSamples.empty())
            {
              CSampleBuffer *buf = m_vizBuffers->m_outputSamples.front();
              if ((now - buf->timestamp) < 0)
                break;
              else
              {
                unsigned int samples = static_cast<unsigned int>(buf->pkt->nb_samples) *
                                       buf->pkt->config.channels / buf->pkt->planes;
                for (auto& it : m_audioCallback)
                  it->OnAudioData((float*)(buf->pkt->data[0]), samples);
                buf->Return();
                m_vizBuffers->m_outputSamples.pop_front();
              }
            }
          }
          else if (m_vizBuffers)
            m_vizBuffers->Flush();
        }

        // mix gui sounds
        //
        // A6.6_01A_PCM_GUI_COMPOSITE
        //
        // GUI audio shares the same physical PCM carrier. If a GUI sound is
        // active, the realised carrier no longer has singular MEDIA
        // provenance even though the original stream supplied `out`.
        if (!m_sounds_playing.empty())
          out->ClearAudioSubmissionProvenance();

        MixSounds(*(out->pkt));
        if (!m_sinkHasVolume || m_muted)
          Deamplify(*(out->pkt));

        if (m_mode == MODE_TRANSCODE && m_encoder)
        {
          CSampleBuffer *buf = nullptr;
          if (out->pkt->nb_samples)
          {
            buf = m_encoderBuffers->GetFreeBuffer();
            buf->pkt->nb_samples = m_encoder->Encode(out->pkt->data[0], out->pkt->planes*out->pkt->linesize,
                                                     buf->pkt->data[0], buf->pkt->planes*buf->pkt->linesize);

            // set pts of last sample
            buf->pkt_start_offset = buf->pkt->nb_samples;
            buf->timestamp = out->timestamp;
          }

          out->Return();
          out = buf;
        }
        busy = true;
      }

      // update stats
      if(out)
      {
        int samples = (m_mode == MODE_TRANSCODE) ? 1 : out->pkt->nb_samples;
        m_stats.AddSamples(samples, m_streams);
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::AUDIO_CLOCK,
            KODI::UTILS::FlightEvent::ADMIT, static_cast<uint16_t>(m_mode), 19,
            {out->audioSubmissionStreamId, out->audioSubmissionGeneration,
             out->audioSubmissionSequence,
             static_cast<uint64_t>(out->audioSubmissionClass), out->audioSourceOrdinal,
             std::bit_cast<uint64_t>(static_cast<double>(out->timestamp)),
             out->pkt ? static_cast<uint64_t>(out->pkt->nb_samples) : 0,
             out->pkt ? static_cast<uint64_t>(out->pkt->config.sample_rate) : 0,
             out->audioPresentationHasPts,
             std::bit_cast<uint64_t>(out->audioPresentationStartPtsMs),
             std::bit_cast<uint64_t>(out->audioPresentationDurationMs), 0});
        m_sinkBuffers->m_inputSamples.push_back(out);
      }
    }
    // pass through
    else
    {
      std::list<CActiveAEStream*>::iterator it;
      CSampleBuffer *buffer;
      for (it = m_streams.begin(); it != m_streams.end(); ++it)
      {
        if (!(*it)->m_processingBuffers->m_outputSamples.empty() && !(*it)->m_paused)
        {
          (*it)->m_started = true;
          buffer = SyncStream(*it);
          m_stats.UpdateStream(*it);
          if (!buffer)
          {
            buffer = (*it)->m_processingBuffers->m_outputSamples.front();
            (*it)->m_processingBuffers->m_outputSamples.pop_front();
          }
          m_stats.AddSamples(1, m_streams);
          m_sinkBuffers->m_inputSamples.push_back(buffer);
        }
      }
    }
  }

  // serve sink buffers
  busy |= m_sinkBuffers->ResampleBuffers();
  while(!m_sinkBuffers->m_outputSamples.empty())
  {
    CSampleBuffer *out = NULL;
    out = m_sinkBuffers->m_outputSamples.front();
    m_sinkBuffers->m_outputSamples.pop_front();

    // A6_AUDIO_SUBMISSION_HANDLE
    //
    // This is the final handoff from the ActiveAE engine to ActiveAESink.
    // It is NOT yet proof of physical backend acceptance.

    // A6.6_01C_REALISED_PCM_IDENTITY
    //
    // Every final MODE_PCM carrier gets a NEW transport-operation decision
    // here, after all processing/mixing/sink-format realisation.
    //
    // Exact interval:
    //     fresh MEDIA identity.
    //
    // Composite / sync-mutated / stale / tainted:
    //     unowned carrier.
    //
    // No physical-presentation authority is granted in 01C.
    if (m_mode == MODE_PCM && out)
    {
      // Temporary A6.6 runtime qualification. Keep through the first
      // source-lineage post-fix playback.
      LogAudioForensic(
          "A66PCM premint exact={} state={} class={} stream={} generation={} "
          "sequence={} sourceOrdinal={} samples={} rate={} pcmStream={} "
          "pcmGeneration={} pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} "
          "pcmStart={:.6f} pcmEnd={:.6f}",
          out->HasExactPcmPresentationInterval(),
          static_cast<unsigned int>(out->pcmPresentationIntervalState),
          static_cast<unsigned int>(out->audioSubmissionClass),
          out->audioSubmissionStreamId,
          out->audioSubmissionGeneration,
          out->audioSubmissionSequence,
          out->audioSourceOrdinal,
          out->pkt ? out->pkt->nb_samples : 0,
          out->pkt ? out->pkt->config.sample_rate : 0,
          out->pcmPresentationStreamId,
          out->pcmPresentationGeneration,
          out->pcmPresentationFirstSourceOrdinal,
          out->pcmPresentationLastSourceOrdinal,
          out->pcmPresentationStartPtsMs,
          out->pcmPresentationEndPtsMs);

      const bool pcmMinted =
          out->MintRealisedPcmMediaSubmission();

      LogAudioForensic(
          "A66PCM postmint minted={} exact={} class={} stream={} generation={} "
          "sequence={} sourceOrdinal={} pcmFirstSourceOrdinal={} "
          "pcmLastSourceOrdinal={} presentationStart={:.6f} "
          "presentationDuration={:.6f}",
          pcmMinted,
          out->HasExactPcmPresentationInterval(),
          static_cast<unsigned int>(out->audioSubmissionClass),
          out->audioSubmissionStreamId,
          out->audioSubmissionGeneration,
          out->audioSubmissionSequence,
          out->audioSourceOrdinal,
          out->pcmPresentationFirstSourceOrdinal,
          out->pcmPresentationLastSourceOrdinal,
          out->audioPresentationStartPtsMs,
          out->audioPresentationDurationMs);
    }

    if (m_mode == MODE_RAW && out)
    {
      LogAudioForensic(
          "AUDIOFRONTIER sink-handoff stream={} generation={} "
          "sequence={} class={} pts={:.6f} offset={} "
          "samples={} pauseBurstMs={} sourceOrdinal={} "
          "sourceAuthority={}",
          out->audioSubmissionStreamId,
          out->audioSubmissionGeneration,
          out->audioSubmissionSequence,
          static_cast<unsigned int>(out->audioSubmissionClass),
          static_cast<double>(out->timestamp),
          out->pkt_start_offset,
          out->pkt->nb_samples,
          out->pkt->pause_burst_ms,
          out->audioSourceOrdinal,
          static_cast<bool>(out->audioSubmissionAuthority));
    }

    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        KODI::UTILS::FlightEvent::SUBMIT, static_cast<uint16_t>(m_mode), 20,
        {out ? out->audioSubmissionStreamId : 0,
         out ? out->audioSubmissionGeneration : 0,
         out ? out->audioSubmissionSequence : 0,
         out ? static_cast<uint64_t>(out->audioSubmissionClass) : 0,
         out ? out->audioSourceOrdinal : 0,
         out && out->pkt ? static_cast<uint64_t>(out->pkt->nb_samples) : 0,
         out && out->pkt ? static_cast<uint64_t>(out->pkt->config.sample_rate) : 0,
         out && out->audioSubmissionAuthority ? 1u : 0u,
         out ? std::bit_cast<uint64_t>(static_cast<double>(out->timestamp)) : 0,
         static_cast<uint64_t>(m_sinkBuffers->m_outputSamples.size()),
         static_cast<uint64_t>(m_sinkBuffers->m_inputSamples.size()), 0});
    m_sink.m_dataPort.SendOutMessage(CSinkDataProtocol::SAMPLE,
        &out, sizeof(CSampleBuffer*));
    busy = true;
  }

  return busy;
}

bool CActiveAE::HasWork()
{
  if (!m_sounds_playing.empty())
    return true;
  if (!m_sinkBuffers->m_inputSamples.empty())
    return true;
  if (!m_sinkBuffers->m_outputSamples.empty())
    return true;

  std::list<CActiveAEStream*>::iterator it;
  for (it = m_streams.begin(); it != m_streams.end(); ++it)
  {
    if (!(*it)->m_processingBuffers->HasWork())
      return true;
    if (!(*it)->m_processingSamples.empty())
      return true;
  }

  return false;
}

CSampleBuffer* CActiveAE::SyncStream(CActiveAEStream *stream)
{
  // A6.6_R1C_SYNC_BOUNDARY_DIAG
  const auto syncStateAtCallEntry = stream->m_syncState;
  const bool forensicTraceEnabled =
      IsAudioForensicTraceEnabled();
  const std::uint64_t syncDiagCall =
      forensicTraceEnabled
          ? g_a66SyncDiagCallOrdinal.fetch_add(1, std::memory_order_relaxed) + 1
          : 0;
  const bool syncDiagEnabled =
      forensicTraceEnabled;
  g_a66SyncDiagLastCallOrdinal = syncDiagCall;
  g_a66SyncDiagLastCallEnabled = syncDiagEnabled;

  CSampleBuffer *ret = NULL;

  if (!stream->m_pClock)
    return ret;

  if (stream->m_syncState == CAESyncInfo::AESyncState::SYNC_START)
  {
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_MUTE;
    stream->m_syncError.Flush(100ms);
    stream->m_processingBuffers->SetRR(1.0, m_settings.atempoThreshold);
    stream->m_resampleIntegral = 0;
    CLog::Log(LOGDEBUG,"ActiveAE - start sync of audio stream");
  }

  double error;
  double threshold = 100;
  if (stream->m_resampleMode)
  {
    threshold *= 2;
    if (stream->m_pClock)
    {
      double clockspeed = stream->m_pClock->GetClockSpeed();
      if (clockspeed >= 1.05 || clockspeed <= 0.95)
        threshold *= 5;
    }
  }

  std::chrono::milliseconds timeout = (stream->m_syncState != CAESyncInfo::AESyncState::SYNC_INSYNC)
                                          ? 100ms
                                          : stream->GetErrorInterval();
  bool newerror = stream->m_syncError.Get(error, timeout);
  const double syncErrorObserved = error;
  bool syncCorrectionRecorded{};
  const auto recordSyncCorrection = [&]()
  {
    const bool correctionState =
        syncStateAtCallEntry == CAESyncInfo::AESyncState::SYNC_MUTE ||
        syncStateAtCallEntry == CAESyncInfo::AESyncState::SYNC_ADJUST ||
        stream->m_syncState == CAESyncInfo::AESyncState::SYNC_MUTE ||
        stream->m_syncState == CAESyncInfo::AESyncState::SYNC_ADJUST;
    if (!KODI::UTILS::FlightRecorderIsEnabled() || syncCorrectionRecorded ||
        (stream->m_syncState == syncStateAtCallEntry && (!newerror || !correctionState)))
      return;
    const auto ordinal =
        g_audioSyncCorrectionDiagCount.fetch_add(1, std::memory_order_relaxed);
    if (ordinal >= AUDIO_SYNC_CORRECTION_DIAG_LIMIT)
      return;

    const auto* const source = stream->m_processingBuffers->m_outputSamples.empty()
                                   ? nullptr
                                   : stream->m_processingBuffers->m_outputSamples.front();
    const uint64_t timelineGeneration =
        stream->m_pClock ? stream->m_pClock->GetClockTimelineGeneration() : 0;
    const uint16_t operation =
        stream->m_syncState == CAESyncInfo::AESyncState::SYNC_MUTE
            ? 0
            : m_mode == MODE_RAW && syncErrorObserved < 0.0
                  ? 1
                  : m_mode == MODE_RAW && syncErrorObserved > 0.0 ? 2 : 3;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK, KODI::UTILS::FlightEvent::STATE,
        operation,
        static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_SYNC_CORRECTION),
        {stream->m_id, source ? source->audioSubmissionGeneration : 0,
         source ? source->audioSubmissionSequence : 0,
         timelineGeneration,
         static_cast<uint64_t>(syncStateAtCallEntry), static_cast<uint64_t>(stream->m_syncState),
         std::bit_cast<uint64_t>(syncErrorObserved), std::bit_cast<uint64_t>(error),
         std::bit_cast<uint64_t>(error - syncErrorObserved),
         std::bit_cast<uint64_t>(stream->m_lastSyncError),
         source ? source->audioSourceOrdinal : 0,
         source ? static_cast<uint64_t>(source->audioSubmissionClass) : 0});
    syncCorrectionRecorded = true;
  };

  // A6.6_R1C_SYNC_BOUNDARY_DIAG
  if (syncDiagEnabled)
  {
    const CSampleBuffer* diagBuf = stream->m_processingBuffers->m_outputSamples.front();
    CLog::Log(
        LOGDEBUG,
        "A66SYNC entry call={} stateAtCallEntry={} syncState={} error={:.6f} newerror={} "
        "exact={} pcmState={} class={} generation={} sequence={} sourceOrdinal={} "
        "pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} samples={}",
        syncDiagCall, A66SyncStateName(syncStateAtCallEntry), A66SyncStateName(stream->m_syncState),
        error, newerror, diagBuf->HasExactPcmPresentationInterval(),
        static_cast<unsigned int>(diagBuf->pcmPresentationIntervalState),
        static_cast<unsigned int>(diagBuf->audioSubmissionClass), diagBuf->audioSubmissionGeneration,
        diagBuf->audioSubmissionSequence, diagBuf->audioSourceOrdinal,
        diagBuf->pcmPresentationFirstSourceOrdinal, diagBuf->pcmPresentationLastSourceOrdinal,
        diagBuf->pkt->nb_samples);
  }

  if (newerror && fabs(error) > threshold && stream->m_syncState == CAESyncInfo::AESyncState::SYNC_INSYNC)
  {
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
    stream->m_processingBuffers->SetRR(1.0, m_settings.atempoThreshold);
    stream->m_resampleIntegral = 0;
    stream->m_lastSyncError = error;
    CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error {:f} above threshold of {:f}", error,
              threshold);
  }
  else if (newerror && stream->m_syncState == CAESyncInfo::AESyncState::SYNC_MUTE)
  {
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
    stream->m_lastSyncError = error;
    CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error of {:f}, start adjusting", error);
  }

  if (stream->m_syncState == CAESyncInfo::AESyncState::SYNC_MUTE)
  {
    CSampleBuffer *buf = stream->m_processingBuffers->m_outputSamples.front();
    if (m_mode == MODE_RAW)
    {
      // A6_AUDIO_SUBMISSION_CLASS
      //
      // The old servo consumes an already-owned media operation and
      // converts it into a mute/pause operation. Keep exact transport
      // ownership, but it is no longer MEDIA presentation.
      buf->audioSubmissionClass = 2; // SYNC_MUTE

      buf->pkt->nb_samples = 0;
      buf->pkt->pause_burst_ms =
          stream->m_processingBuffers->m_inputFormat.m_streamInfo.GetDuration();
    }
    else
    {
      // A6.6_01A_PCM_PROVENANCE_HYGIENE
      //
      // PCM SYNC_MUTE physically replaces MEDIA samples with silence.
      // The resulting carrier is no longer an exact MEDIA presentation
      // operation and may not retain the source owner's authority.
      buf->ClearAudioSubmissionProvenance();

      for(int i=0; i<buf->pkt->planes; i++)
      {
        memset(buf->pkt->data[i], 0, buf->pkt->linesize);
      }

      // A6.6_R1C_SYNC_BOUNDARY_DIAG
      if (syncDiagEnabled)
      {
        CLog::Log(
            LOGDEBUG,
            "A66SYNC mute-post call={} stateAtCallEntry={} syncState={} error={:.6f} "
            "newerror={} exact={} pcmState={} class={} generation={} sequence={} sourceOrdinal={} "
            "pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} samples={}",
            syncDiagCall, A66SyncStateName(syncStateAtCallEntry),
            A66SyncStateName(stream->m_syncState), error, newerror,
            buf->HasExactPcmPresentationInterval(),
            static_cast<unsigned int>(buf->pcmPresentationIntervalState),
            static_cast<unsigned int>(buf->audioSubmissionClass), buf->audioSubmissionGeneration,
            buf->audioSubmissionSequence, buf->audioSourceOrdinal,
            buf->pcmPresentationFirstSourceOrdinal, buf->pcmPresentationLastSourceOrdinal,
            buf->pkt->nb_samples);
      }
    }
  }
  else if (stream->m_syncState == CAESyncInfo::AESyncState::SYNC_ADJUST)
  {
    if (error > 0)
    {
      ret = m_silenceBuffers->GetFreeBuffer();
      if (ret)
      {
        ret->pkt->nb_samples = 0;
        ret->pkt->pause_burst_ms = 0;
        int framesToDelay = error / 1000 * ret->pkt->config.sample_rate;
        if (framesToDelay > ret->pkt->max_nb_samples)
          framesToDelay = ret->pkt->max_nb_samples;
        if (m_mode == MODE_TRANSCODE)
        {
          if (framesToDelay > (int) (m_encoderFormat.m_frames / 2))
            framesToDelay = m_encoderFormat.m_frames;
          else
            framesToDelay = 0;
        }
        ret->pkt->nb_samples = framesToDelay;
        if (m_mode == MODE_RAW)
        {
          // A6_AUDIO_SUBMISSION_CLASS
          //
          // Synthetic servo mutations are still real physical transport
          // operations. Give them exact identity, but never classify them
          // as MEDIA.
          // A6_BACKEND_REVOCATION_AUTHORITY
          ret->audioSubmissionAuthority =
              stream->m_audioSubmissionAuthority;
          ret->audioSubmissionStreamId = stream->m_id;
          ret->audioSubmissionGeneration =
              stream->m_audioSubmissionAuthority->generation.load(
                  std::memory_order_acquire);
          ret->audioSubmissionSequence =
              stream->m_audioSubmissionAuthority->AllocateSequence();
          ret->audioSubmissionClass = 3; // SYNC_ADJUST

          ret->pkt->nb_samples = 0;
          ret->pkt->pause_burst_ms = error;
          if (error > stream->m_format.m_streamInfo.GetDuration())
            ret->pkt->pause_burst_ms =
                stream->m_format.m_streamInfo.GetDuration();

          stream->m_syncError.Correction(-ret->pkt->pause_burst_ms);
          error -= ret->pkt->pause_burst_ms;
        }
        else
        {
          stream->m_syncError.Correction(-framesToDelay*1000/ret->pkt->config.sample_rate);
          error -= framesToDelay*1000/ret->pkt->config.sample_rate;
          for(int i=0; i<ret->pkt->planes; i++)
          {
            memset(ret->pkt->data[i], 0, ret->pkt->linesize);
          }
        }

        if ((ret->pkt->nb_samples == 0) && (ret->pkt->pause_burst_ms == 0))
        {
          ret->Return();
          ret = nullptr;
        }
      }
    }
    else
    {
      CSampleBuffer *buf = stream->m_processingBuffers->m_outputSamples.front();
      int framesToSkip = -error / 1000 * buf->pkt->config.sample_rate;
      if (framesToSkip > buf->pkt->nb_samples)
        framesToSkip = buf->pkt->nb_samples;

      // A6.6_01A_PCM_NEGATIVE_SYNC_PROVENANCE
      //
      // Removing a PCM prefix changes the realised presentation interval.
      // Do not leave the original source-start provenance attached until
      // exact linear offset projection is implemented.
      if (m_mode != MODE_RAW && framesToSkip > 0)
        buf->ClearAudioSubmissionProvenance();
      if (m_mode == MODE_TRANSCODE)
      {
        if (framesToSkip > (int) (m_encoderFormat.m_frames / 2))
          framesToSkip = buf->pkt->nb_samples;
        else
          framesToSkip = 0;
      }
      if (m_mode == MODE_RAW)
      {
        if (-error > stream->m_format.m_streamInfo.GetDuration() / 2)
        {
          stream->m_syncError.Correction(stream->m_format.m_streamInfo.GetDuration());
          error += stream->m_format.m_streamInfo.GetDuration();
          // The source MEDIA packet was deliberately consumed by the
          // negative-sync correction and is now a synchronization operation,
          // not an untouched MEDIA carrier.
          buf->audioSubmissionClass = 3; // SYNC_ADJUST
          buf->pkt->nb_samples = 0;
        }
      }
      else
      {
        int bytesToSkip = framesToSkip * buf->pkt->bytes_per_sample *
                                  buf->pkt->config.channels / buf->pkt->planes;
        for (int i=0; i<buf->pkt->planes; i++)
        {
          memmove(buf->pkt->data[i], buf->pkt->data[i]+bytesToSkip, buf->pkt->linesize - bytesToSkip);
        }
        buf->pkt->nb_samples -= framesToSkip;
        stream->m_syncError.Correction((double)framesToSkip * 1000 / buf->pkt->config.sample_rate);
        error += (double)framesToSkip * 1000 / buf->pkt->config.sample_rate;
      }
    }

    if (fabs(error) < 30)
    {
      if (stream->m_lastSyncError > threshold * 2)
      {
        stream->m_syncState = CAESyncInfo::AESyncState::SYNC_MUTE;
        stream->m_syncError.Flush(100ms);
        CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error {:f}, last average error: {:f}",
                  error, stream->m_lastSyncError);
        stream->m_lastSyncError = error;
      }
      else
      {
        stream->m_syncState = CAESyncInfo::AESyncState::SYNC_INSYNC;
        stream->m_syncError.Flush(1000ms);
        stream->m_resampleIntegral = 0;
        stream->m_processingBuffers->SetRR(1.0, m_settings.atempoThreshold);
        CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error {:f} below threshold of {:f}",
                  error, 30.0);
      }
    }

    // A6.6_R1C_SYNC_BOUNDARY_DIAG
    if (syncDiagEnabled)
    {
      const bool frontPresent = !stream->m_processingBuffers->m_outputSamples.empty();
      const CSampleBuffer* diagBuf =
          frontPresent ? stream->m_processingBuffers->m_outputSamples.front() : nullptr;
      CLog::Log(
          LOGDEBUG,
          "A66SYNC adjust-post call={} syncState={} error={:.6f} retPresent={} frontPresent={} "
          "exact={} pcmState={} class={} generation={} sequence={} sourceOrdinal={} "
          "pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} samples={}",
          syncDiagCall, A66SyncStateName(stream->m_syncState), error, ret != nullptr, frontPresent,
          diagBuf ? diagBuf->HasExactPcmPresentationInterval() : false,
          diagBuf ? static_cast<unsigned int>(diagBuf->pcmPresentationIntervalState) : 0U,
          diagBuf ? static_cast<unsigned int>(diagBuf->audioSubmissionClass) : 0U,
          diagBuf ? diagBuf->audioSubmissionGeneration : 0,
          diagBuf ? diagBuf->audioSubmissionSequence : 0, diagBuf ? diagBuf->audioSourceOrdinal : 0,
          diagBuf ? diagBuf->pcmPresentationFirstSourceOrdinal : 0,
          diagBuf ? diagBuf->pcmPresentationLastSourceOrdinal : 0,
          diagBuf ? diagBuf->pkt->nb_samples : 0);
    }

    recordSyncCorrection();

    return ret;
  }

  recordSyncCorrection();
  if (!newerror || stream->m_syncState != CAESyncInfo::AESyncState::SYNC_INSYNC)
    return ret;

  if (stream->m_resampleMode)
  {
    if (stream->m_processingBuffers)
    {
      stream->m_processingBuffers->SetRR(stream->CalcResampleRatio(error), m_settings.atempoThreshold);
    }
  }
  else if (stream->m_processingBuffers)
  {
    stream->m_processingBuffers->SetRR(1.0, m_settings.atempoThreshold);
  }

  stream->m_syncError.SetErrorInterval(stream->GetErrorInterval());

  return ret;
}

void CActiveAE::MixSounds(CSoundPacket &dstSample)
{
  if (m_sounds_playing.empty())
    return;

  float volume;
  float *out;
  float *sample_buffer;
  int max_samples = dstSample.nb_samples;

  std::list<SoundState>::iterator it;
  for (it = m_sounds_playing.begin(); it != m_sounds_playing.end(); )
  {
    if (!it->sound->IsConverted())
      ResampleSound(it->sound.get());
    int available_samples = it->sound->GetSound(false)->nb_samples - it->samples_played;
    int mix_samples = std::min(max_samples, available_samples);
    int start = it->samples_played *
                av_get_bytes_per_sample(it->sound->GetSound(false)->config.fmt) *
                it->sound->GetSound(false)->config.channels /
                it->sound->GetSound(false)->planes;

    for(int j=0; j<dstSample.planes; j++)
    {
      volume = it->sound->GetVolume();
      out = (float*)dstSample.data[j];
      sample_buffer = (float*)(it->sound->GetSound(false)->data[j]+start);
      int nb_floats = mix_samples * dstSample.config.channels / dstSample.planes;
#if defined(HAVE_SSE) && defined(__SSE__)
      CAEUtil::SSEMulAddArray(out, sample_buffer, volume, nb_floats);
#else
      for (int k = 0; k < nb_floats; ++k)
        *out++ += *sample_buffer++ * volume;
#endif
    }

    it->samples_played += mix_samples;

    // no more frames, so remove it from the list
    if (it->samples_played >= it->sound->GetSound(false)->nb_samples)
    {
      it = m_sounds_playing.erase(it);
      continue;
    }
    ++it;
  }
}

void CActiveAE::Deamplify(CSoundPacket &dstSample)
{
  if (m_volumeScaled < 1.0f || m_muted)
  {
    int nb_floats = dstSample.nb_samples * dstSample.config.channels / dstSample.planes;
    float volume = m_muted ? 0.0f : m_volumeScaled;

    for(int j=0; j<dstSample.planes; j++)
    {
      float* buffer = reinterpret_cast<float*>(dstSample.data[j]);
#if defined(HAVE_SSE) && defined(__SSE__)
      CAEUtil::SSEMulArray(buffer, volume, nb_floats);
#else
      float *fbuffer = buffer;
      for (int i = 0; i < nb_floats; i++)
        *fbuffer++ *= volume;
#endif
    }
  }
}

//-----------------------------------------------------------------------------
// Configuration
//-----------------------------------------------------------------------------

void CActiveAE::LoadSettings()
{
  uint64_t requestedGeneration;
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    requestedGeneration = m_passthroughCapabilityGeneration;
  }
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  m_settings.device = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
  m_settings.passthroughdevice = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE);

  m_settings.config = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG);
  m_settings.channels = (m_sink.GetDeviceType(m_settings.device) == AE_DEVTYPE_IEC958) ? AE_CH_LAYOUT_2_0 : settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  m_settings.samplerate = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_SAMPLERATE);

  m_settings.stereoupmix = IsSettingVisible(CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX) ? settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX) : false;
  m_settings.normalizelevels = !settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_MAINTAINORIGINALVOLUME);
  m_settings.guisoundmode = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_GUISOUNDMODE);

  m_settings.passthrough = m_settings.config == AE_CONFIG_FIXED ? false : settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH);
  if (!m_sink.HasPassthroughDevice())
    m_settings.passthrough = false;
  m_settings.ac3passthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH);
  m_settings.ac3transcode = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3TRANSCODE);
  m_settings.eac3passthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH);
  m_settings.truehdpassthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH);
  m_settings.dtspassthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH);
  m_settings.dtshdpassthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH);
  m_settings.usesdtscorefallback =
      settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK);

  m_settings.resampleQuality = static_cast<AEQuality>(settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_PROCESSQUALITY));
  m_settings.atempoThreshold = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_ATEMPOTHRESHOLD) / 100.0;
  m_settings.streamNoise = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_STREAMNOISE);
  m_settings.silenceTimeoutMinutes = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_STREAMSILENCE);
  m_settings.mixSubLevel = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_MIXSUBLEVEL) / 100.0;
  m_settings.lowLatencyMode = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_LOWLATENCY);
  PublishPassthroughCapability(requestedGeneration);
}

uint64_t CActiveAE::InvalidatePassthroughCapability()
{
  std::unique_lock lock(m_passthroughCapabilityLock);
  m_passthroughCapabilityCurrent = false;
  return ++m_passthroughCapabilityGeneration;
}

void CActiveAE::PublishPassthroughCapability(uint64_t requestedGeneration)
{
  std::unique_lock lock(m_passthroughCapabilityLock);
  if (requestedGeneration != m_passthroughCapabilityGeneration)
  {
    CLog::Log(LOGDEBUG, "A7AUDIO publish generation={} latest={} current=false",
              requestedGeneration, m_passthroughCapabilityGeneration);
    return;
  }
  m_passthroughCapabilitySettings = m_settings;
  m_passthroughCapabilityCurrent = true;
  m_passthroughCapabilityPublishedGeneration = requestedGeneration;
  CLog::Log(LOGDEBUG, "A7AUDIO publish generation={} latest={} current=true",
            requestedGeneration, m_passthroughCapabilityGeneration);
}

bool ActiveAE::IsRejectedPassthroughContract(
    const std::vector<SinkOutputContract>& rejectedContracts,
    const SinkOutputContract& contract)
{
  return std::find(rejectedContracts.cbegin(), rejectedContracts.cend(), contract) !=
         rejectedContracts.cend();
}

bool ActiveAE::RememberRejectedPassthroughContract(
    std::vector<SinkOutputContract>& rejectedContracts,
    const SinkOutputContract& contract)
{
  if (IsRejectedPassthroughContract(rejectedContracts, contract))
    return false;

  rejectedContracts.emplace_back(contract);
  return true;
}

void ActiveAE::ClearRejectedPassthroughContracts(
    std::vector<SinkOutputContract>& rejectedContracts)
{
  rejectedContracts.clear();
}

void CActiveAE::RejectPassthroughContract(const SinkOutputContract& contract)
{
  std::unique_lock lock(m_passthroughCapabilityLock);

  if (!RememberRejectedPassthroughContract(m_rejectedPassthroughContracts, contract))
    return;

  ++m_passthroughCapabilityGeneration;
  m_passthroughCapabilityPublishedGeneration = m_passthroughCapabilityGeneration;
}

void CActiveAE::ValidateOutputDevices(bool saveChanges)
{
  std::string device = m_sink.ValidateOuputDevice(m_settings.device, false);

  if (!device.empty() && device != m_settings.device)
  {
    CLog::LogF(LOGWARNING, "audio output device setting has been updated from '{}' to '{}'",
               m_settings.device, device);

    const AESinkDevice oldDevice = CAESinkFactory::ParseDevice(m_settings.device);
    const AESinkDevice newDevice = CAESinkFactory::ParseDevice(device);

    m_settings.device = device;

    if (saveChanges && newDevice.IsSameDeviceAs(oldDevice))
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      if (settings)
      {
        settings->SetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE, m_settings.device);
        settings->Save();
        CLog::LogF(LOGDEBUG, "the change of the audio output device setting has been saved");
      }
    }
  }

  device = m_sink.ValidateOuputDevice(m_settings.passthroughdevice, true);

  if (!device.empty() && device != m_settings.passthroughdevice)
  {
    CLog::LogF(LOGWARNING, "passthrough output device setting has been updated from '{}' to '{}'",
               m_settings.passthroughdevice, device);

    const AESinkDevice oldDevice = CAESinkFactory::ParseDevice(m_settings.passthroughdevice);
    const AESinkDevice newDevice = CAESinkFactory::ParseDevice(device);

    m_settings.passthroughdevice = device;

    if (saveChanges && newDevice.IsSameDeviceAs(oldDevice))
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      if (settings)
      {
        settings->SetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE,
                            m_settings.passthroughdevice);
        settings->Save();
        CLog::LogF(LOGDEBUG, "the change of the passthrough output device setting has been saved");
      }
    }
  }
  uint64_t generation;
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    generation = m_passthroughCapabilityGeneration;
  }
  PublishPassthroughCapability(generation);
}

void CActiveAE::HandleDeviceCountChange(const std::string& driver, bool defaultDeviceChanged)
{
  if (defaultDeviceChanged)
    CLog::LogF(LOGDEBUG, "default device change event");
  else
    CLog::LogF(LOGDEBUG, "device count change event from driver: {}", driver);

  const std::string currentDriver = m_openedDriver;
  const std::string currentDevice = m_openedDevice;

  m_sink.EnumerateSinkList(true, driver);

  const bool passthrough = m_mode == MODE_RAW;
  const std::string configuredDevice =
      passthrough ? m_settings.passthroughdevice : m_settings.device;
  const AESinkDevice configured = CAESinkFactory::ParseDevice(configuredDevice);
  const std::string validatedDevice = m_sink.ValidateOuputDevice(configuredDevice, passthrough);
  const AESinkDevice validated = CAESinkFactory::ParseDevice(validatedDevice);

  const INTERNAL::DeviceChangeDecision decision{
      m_sink.DeviceExist(currentDriver, currentDevice),
      defaultDeviceChanged,
      m_currentDeviceFollowsDefault,
      IsDefaultDevice(configured),
      !validatedDevice.empty() && IsPreferredDeviceAvailable(configured, validated),
      IsSameDevice(currentDriver, currentDevice, validated)};

  const bool currentDeviceExists = m_sink.DeviceExist(currentDriver, currentDevice);
  if (ShouldStartTopologyArbitrationForDeviceCount(
          m_topologyArbitration.has_value(), currentDeviceExists))
  {
    StartTopologyArbitration(TopologyChangeScope::DEVICE_COUNT);
    return;
  }

  if (!INTERNAL::ShouldReconfigure(decision))
  {
    m_extErrorRetries = 0;
    LoadSettings();
    ValidateOutputDevices(false);
    return;
  }

  FallbackTopologyChange(TopologyChangeScope::DEVICE_COUNT);
}

void CActiveAE::Start()
{
  Create();
  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::INIT, &reply, 10s))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
    }
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to init", __FUNCTION__);
  }

  m_inMsgEvent.Reset();
}

void CActiveAE::EnumerateOutputDevices(AEDeviceList &devices, bool passthrough)
{
  m_sink.EnumerateOutputDevices(devices, passthrough);
}

void CActiveAE::OnSettingsChange()
{
  BeginPassthroughSettingsChange();
}

uint64_t CActiveAE::BeginPassthroughSettingsChange()
{
  // The application settings transaction precedes asynchronous RECONFIGURE
  // processing. Close raw eligibility immediately so no caller can combine
  // new global settings with the previous loaded device/capability snapshot.
  uint64_t generation;
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    m_passthroughCapabilityCurrent = false;
    ClearRejectedPassthroughContracts(m_rejectedPassthroughContracts);
    generation = ++m_passthroughCapabilityGeneration;
  }
  CLog::Log(LOGDEBUG, "A7AUDIO request generation={}", generation);
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::RECONFIGURE);
  return generation;
}

bool CActiveAE::SupportsRaw(AEAudioFormat &format)
{
  return GetRawCapability(format).state == AERawCapabilityState::CURRENT_SUPPORTED;
}

AERawCapability CActiveAE::GetRawCapability(AEAudioFormat& format)
{
  AudioSettings settings;
  uint64_t capabilityGeneration;
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    if (!m_passthroughCapabilityCurrent)
      return {AERawCapabilityState::NON_CURRENT, m_passthroughCapabilityGeneration};
    settings = m_passthroughCapabilitySettings;
    capabilityGeneration = m_passthroughCapabilityPublishedGeneration;
  }

  if (!settings.passthrough || settings.config == AE_CONFIG_FIXED ||
      !IsPassthroughStreamEnabled(settings, format.m_streamInfo.m_type) ||
      !m_sink.SupportsFormat(settings.passthroughdevice, format))
  {
    return {AERawCapabilityState::CURRENT_UNSUPPORTED, capabilityGeneration};
  }

  const SinkOutputContract contract = MakeSinkOutputContract(format, settings.passthroughdevice);
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    const bool staleSnapshot =
        !m_passthroughCapabilityCurrent ||
        m_passthroughCapabilityGeneration != capabilityGeneration;
    const bool rejected =
        IsRejectedPassthroughContract(m_rejectedPassthroughContracts, contract);

    if (staleSnapshot)
      return {AERawCapabilityState::NON_CURRENT, m_passthroughCapabilityGeneration};
    if (rejected)
      return {AERawCapabilityState::CURRENT_UNSUPPORTED, capabilityGeneration};
  }

  return {AERawCapabilityState::CURRENT_SUPPORTED, capabilityGeneration};
}

bool CActiveAE::UsesDtsCoreFallback()
{
  return m_settings.usesdtscorefallback;
}

bool CActiveAE::SupportsSilenceTimeout()
{
  return true;
}

bool CActiveAE::HasStereoAudioChannelCount()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string device = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
  int numChannels = (m_sink.GetDeviceType(device) == AE_DEVTYPE_IEC958) ? AE_CH_LAYOUT_2_0 : settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  bool passthrough = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) == AE_CONFIG_FIXED ? false : settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH);
  return numChannels == AE_CH_LAYOUT_2_0 && !passthrough;
}

bool CActiveAE::HasHDAudioChannelCount()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string device = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
  int numChannels = (m_sink.GetDeviceType(device) == AE_DEVTYPE_IEC958) ? AE_CH_LAYOUT_2_0 : settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  return numChannels > AE_CH_LAYOUT_5_1;
}

bool CActiveAE::SupportsQualityLevel(enum AEQuality level)
{
  if (level == AE_QUALITY_LOW || level == AE_QUALITY_MID || level == AE_QUALITY_HIGH)
    return true;

  return false;
}

bool CActiveAE::IsSettingVisible(const std::string &settingId)
{
  if (settingId == CSettings::SETTING_AUDIOOUTPUT_SAMPLERATE)
  {
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.GetDeviceType(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)) == AE_DEVTYPE_IEC958)
      return true;
    if (settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) == AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_CHANNELS)
  {
    if (m_sink.GetDeviceType(CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)) != AE_DEVTYPE_IEC958)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH)
  {
    if (m_sink.HasPassthroughDevice() && CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTS_512;
    format.m_sampleRate = 48000;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
    format.m_streamInfo.m_sampleRate = 192000;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX)
  {
    if (m_sink.HasPassthroughDevice() ||
        CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS) > AE_CH_LAYOUT_2_0)
    return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_AC3TRANSCODE)
  {
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.HasPassthroughDevice() &&
        settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED &&
        (settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS) <= AE_CH_LAYOUT_2_0 || m_sink.GetDeviceType(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)) == AE_DEVTYPE_IEC958))
      return true;
  }
  return false;
}

void CActiveAE::Shutdown()
{
  Dispose();
}

bool CActiveAE::Suspend()
{
  return m_controlPort.SendOutMessage(CActiveAEControlProtocol::SUSPEND);
}

bool CActiveAE::Resume()
{
  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::INIT, &reply, 5s))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
      return false;
    }
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to init", __FUNCTION__);
    return false;
  }

  m_inMsgEvent.Reset();
  return true;
}

bool CActiveAE::IsSuspended()
{
  return m_stats.IsSuspended();
}

bool CActiveAE::YieldDevice()
{
  return SendYieldDevice(true);
}

bool CActiveAE::ReclaimDevice()
{
  return SendYieldDevice(false);
}

bool CActiveAE::SendYieldDevice(bool yield)
{
  Message* reply = nullptr;
  if (!m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::YIELDDEVICE, &reply, 2s, &yield,
                                        sizeof(bool)))
  {
    CLog::LogF(LOGERROR, "timed out");
    return false;
  }

  const bool success = reply->signal == CActiveAEControlProtocol::ACC;
  reply->Release();
  return success;
}

float CActiveAE::GetVolume()
{
  return m_aeVolume;
}

void CActiveAE::SetVolume(const float volume)
{
  m_aeVolume = std::max( 0.0f, std::min(1.0f, volume));
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::VOLUME, &m_aeVolume, sizeof(float));
}

void CActiveAE::SetMute(const bool enabled)
{
  m_aeMuted = enabled;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::MUTE, &m_aeMuted, sizeof(bool));
}

bool CActiveAE::IsMuted()
{
  return m_aeMuted;
}

void CActiveAE::KeepConfiguration(unsigned int millis)
{
  unsigned int timeMs = millis;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::KEEPCONFIG, &timeMs, sizeof(unsigned int));
}

void CActiveAE::DeviceChange()
{
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    m_passthroughCapabilityCurrent = false;
    ClearRejectedPassthroughContracts(m_rejectedPassthroughContracts);
    ++m_passthroughCapabilityGeneration;
  }
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEVICECHANGE);
}

void CActiveAE::DefaultDeviceChange()
{
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    m_passthroughCapabilityCurrent = false;
    ClearRejectedPassthroughContracts(m_rejectedPassthroughContracts);
    ++m_passthroughCapabilityGeneration;
  }
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEFAULTDEVICECHANGE);
}

void CActiveAE::DeviceCountChange(const std::string& driver)
{
  {
    std::unique_lock lock(m_passthroughCapabilityLock);
    m_passthroughCapabilityCurrent = false;
    ClearRejectedPassthroughContracts(m_rejectedPassthroughContracts);
    ++m_passthroughCapabilityGeneration;
  }
  const char* name = driver.c_str();
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEVICECOUNTCHANGE, name,
                               driver.length() + 1);
}

bool CActiveAE::GetCurrentSinkFormat(AEAudioFormat &SinkFormat)
{
  SinkFormat = m_stats.GetCurrentSinkFormat();
  return true;
}

bool CActiveAE::GetAudioPresentationInfo(
    KODI::AUDIO::AudioPresentationInfo& info)
{
  return m_stats.GetAudioPresentationInfo(info);
}

void CActiveAE::OnLostDisplay()
{
  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::DISPLAYLOST, &reply, 5s))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
    }
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - timed out", __FUNCTION__);
  }
}

void CActiveAE::OnResetDisplay()
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DISPLAYRESET);
}

void CActiveAE::OnAppFocusChange(bool focus)
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::APPFOCUSED, &focus, sizeof(focus));
}

//-----------------------------------------------------------------------------
// Utils
//-----------------------------------------------------------------------------

uint8_t **CActiveAE::AllocSoundSample(SampleConfig &config, int &samples, int &bytes_per_sample, int &planes, int &linesize)
{
  uint8_t **buffer;
  planes = av_sample_fmt_is_planar(config.fmt) ? config.channels : 1;
  buffer = new uint8_t*[planes];

  // align buffer to 16 in order to be compatible with sse in CAEConvert
  av_samples_alloc(buffer, &linesize, config.channels,
                                 samples, config.fmt, 16);
  bytes_per_sample = av_get_bytes_per_sample(config.fmt);
  return buffer;
}

void CActiveAE::FreeSoundSample(uint8_t **data)
{
  av_freep(data);
  delete [] data;
}

bool CActiveAE::CompareFormat(const AEAudioFormat& lhs, const AEAudioFormat& rhs)
{
  if (lhs.m_channelLayout != rhs.m_channelLayout ||
      lhs.m_dataFormat != rhs.m_dataFormat ||
      lhs.m_sampleRate != rhs.m_sampleRate)
    return false;
  else if (lhs.m_dataFormat == AE_FMT_RAW && rhs.m_dataFormat == AE_FMT_RAW &&
           lhs.m_streamInfo.m_type != rhs.m_streamInfo.m_type)
    return false;
  else
    return true;
}

//-----------------------------------------------------------------------------
// GUI Sounds
//-----------------------------------------------------------------------------

/**
 * load sound from an audio file and store original format
 * register the sound in ActiveAE
 * later when the engine is idle it will convert the sound to sink format
 */

IAE::SoundPtr CActiveAE::MakeSound(const std::string& file)
{
  AVFormatContext *fmt_ctx = nullptr;
  AVCodecContext *dec_ctx = nullptr;
  AVIOContext *io_ctx;
  const AVInputFormat* io_fmt = nullptr;
  const AVCodec* dec = nullptr;
  SampleConfig config{};

  // No custom deleter until sound is registered
  auto sound = std::make_unique<CActiveAESound>(file, this);
  if (!sound->Prepare())
  {
    return nullptr;
  }
  int fileSize = sound->GetFileSize();

  int bufferSize = 4096;
  int blockSize = sound->GetChunkSize();
  if (blockSize > 1)
    bufferSize = blockSize;

  fmt_ctx = avformat_alloc_context();
  unsigned char* buffer = (unsigned char*)av_malloc(bufferSize);
  io_ctx = avio_alloc_context(buffer, bufferSize, 0, sound.get(), CActiveAESound::Read, NULL,
                              CActiveAESound::Seek);

  io_ctx->max_packet_size = bufferSize;

  if (!sound->IsSeekPossible())
  {
    io_ctx->seekable = 0;
    io_ctx->max_packet_size = 0;
  }

  fmt_ctx->pb = io_ctx;

  av_probe_input_buffer(io_ctx, &io_fmt, file.c_str(), nullptr, 0, 0);
  if (!io_fmt)
  {
    avformat_close_input(&fmt_ctx);
    if (io_ctx)
    {
      av_freep(&io_ctx->buffer);
      av_freep(&io_ctx);
    }
    return nullptr;
  }

  // find decoder
  if (avformat_open_input(&fmt_ctx, file.c_str(), nullptr, nullptr) == 0)
  {
    fmt_ctx->flags |= AVFMT_FLAG_NOPARSE;
    if (avformat_find_stream_info(fmt_ctx, nullptr) >= 0)
    {
      AVCodecID codecId = fmt_ctx->streams[0]->codecpar->codec_id;
      dec = avcodec_find_decoder(codecId);
      config.sample_rate = fmt_ctx->streams[0]->codecpar->sample_rate;
      config.channels = fmt_ctx->streams[0]->codecpar->ch_layout.nb_channels;
      config.channel_layout = fmt_ctx->streams[0]->codecpar->ch_layout.u.mask;
    }
  }
  if (dec == nullptr)
  {
    avformat_close_input(&fmt_ctx);
    if (io_ctx)
    {
      av_freep(&io_ctx->buffer);
      av_freep(&io_ctx);
    }
    return nullptr;
  }

  dec_ctx = avcodec_alloc_context3(dec);
  dec_ctx->sample_rate = config.sample_rate;
  AVChannelLayout layout = {};
  if (!config.channel_layout)
    av_channel_layout_default(&layout, config.channels);
  else
    av_channel_layout_from_mask(&layout, config.channel_layout);
  config.channel_layout = layout.u.mask;
  av_channel_layout_copy(&dec_ctx->ch_layout, &layout);
  av_channel_layout_uninit(&layout);

  AVPacket* avpkt = av_packet_alloc();
  if (!avpkt)
    CLog::Log(LOGERROR, "CActiveAE::{} - av_packet_alloc failed: {}", __FUNCTION__,
              strerror(errno));

  AVFrame* decoded_frame = av_frame_alloc();
  if (!decoded_frame)
    CLog::Log(LOGERROR, "CActiveAE::{} - av_frame_alloc failed: {}", __FUNCTION__, strerror(errno));

  bool error = false;

  if (avpkt && decoded_frame && avcodec_open2(dec_ctx, dec, nullptr) >= 0)
  {
    bool init = false;

    // decode until eof
    int ret;
    while (av_read_frame(fmt_ctx, avpkt) >= 0 && !error)
    {
      ret = avcodec_send_packet(dec_ctx, avpkt);
      if (ret < 0)
      {
        error = true;
        break;
      }

      while ((ret = avcodec_receive_frame(dec_ctx, decoded_frame)) == 0)
      {
        if (!init)
        {
          int samples = fileSize / av_get_bytes_per_sample(dec_ctx->sample_fmt) / config.channels;
          config.fmt = dec_ctx->sample_fmt;
          config.bits_per_sample = dec_ctx->bits_per_coded_sample;
          sound->InitSound(true, config, samples);
          init = true;
        }
        sound->StoreSound(true, decoded_frame->extended_data,
                          decoded_frame->nb_samples, decoded_frame->linesize[0]);
      }
      av_packet_unref(avpkt);

      if (ret < 0 && ret != AVERROR(EAGAIN))
      {
        error = true;
        break;
      }
    }
    ret = avcodec_send_packet(dec_ctx, nullptr);
    while ((ret = avcodec_receive_frame(dec_ctx, decoded_frame)) != AVERROR_EOF)
    {
      if (ret == 0)
      {
        sound->StoreSound(true, decoded_frame->extended_data,
                          decoded_frame->nb_samples, decoded_frame->linesize[0]);
      }
      else
      {
        error = true;
        break;
      }
    }
  }

  av_packet_free(&avpkt);
  av_frame_free(&decoded_frame);
  av_channel_layout_uninit(&dec_ctx->ch_layout);
  avcodec_free_context(&dec_ctx);
  avformat_close_input(&fmt_ctx);
  if (io_ctx)
  {
    av_freep(&io_ctx->buffer);
    av_freep(&io_ctx);
  }

  if (error)
  {
    return nullptr;
  }

  sound->Finish();

  return PublishSound(std::shared_ptr<CActiveAESound>(std::move(sound)));
}

IAE::SoundPtr CActiveAE::PublishSound(std::shared_ptr<CActiveAESound> sound)
{
  if (!sound)
    return nullptr;

  std::unique_lock lock(m_soundClientLock);

  if (!m_soundAdmissionOpen)
    return nullptr;

  auto* identity = sound.get();
  const auto [it, inserted] = m_soundClients.emplace(identity, sound);

  if (!inserted)
    return nullptr;

  try
  {
    m_dataPort.SendOutMessage(
        CActiveAEDataProtocol::NEWSOUND,
        new CPayloadWrap<std::shared_ptr<CActiveAESound>>(sound));
  }
  catch (...)
  {
    m_soundClients.erase(it);
    throw;
  }

  return {identity, IAESoundDeleter(*this)};
}

void CActiveAE::FreeSound(IAESound* sound)
{
  std::shared_ptr<CActiveAESound> retiring;

  {
    std::unique_lock lock(m_soundClientLock);
    const auto it = m_soundClients.find(sound);

    if (it == m_soundClients.end())
      return;

    retiring = it->second;

    if (m_soundAdmissionOpen)
    {
      m_dataPort.SendOutMessage(
          CActiveAEDataProtocol::FREESOUND,
          new CPayloadWrap<std::shared_ptr<CActiveAESound>>(retiring));
    }

    m_soundClients.erase(it);
  }

  // Drop the client reference outside the admission lock.
  // Queued messages and active engine state independently
  // retain anything still needed by the consumer.
}

void CActiveAE::PlaySound(CActiveAESound* sound)
{
  std::unique_lock lock(m_soundClientLock);

  if (!m_soundAdmissionOpen)
    return;

  const auto it = m_soundClients.find(sound);
  if (it == m_soundClients.end())
    return;

  m_dataPort.SendOutMessage(
      CActiveAEDataProtocol::PLAYSOUND,
      new CPayloadWrap<std::shared_ptr<CActiveAESound>>(it->second));
}

void CActiveAE::StopSound(CActiveAESound* sound)
{
  std::unique_lock lock(m_soundClientLock);

  if (!m_soundAdmissionOpen)
    return;

  const auto it = m_soundClients.find(sound);
  if (it == m_soundClients.end())
    return;

  m_controlPort.SendOutMessage(
      CActiveAEControlProtocol::STOPSOUND,
      new CPayloadWrap<std::shared_ptr<CActiveAESound>>(it->second));
}

/**
 * resample sounds to destination format for mixing
 * destination format is either format of stream or
 * default sink format when no stream is playing
 */
void CActiveAE::ResampleSounds()
{
  if ((m_settings.guisoundmode == AE_SOUND_OFF ||
      (m_settings.guisoundmode == AE_SOUND_IDLE && !m_streams.empty())) &&
      !m_aeGUISoundForce)
    return;

  std::vector<std::shared_ptr<CActiveAESound>>::iterator it;
  for (it = m_sounds.begin(); it != m_sounds.end(); ++it)
  {
    if (!(*it)->IsConverted())
    {
      ResampleSound(it->get());
      // only do one sound, then yield to main loop
      break;
    }
  }
}

bool CActiveAE::ResampleSound(CActiveAESound *sound)
{
  SampleConfig orig_config, dst_config;
  uint8_t **dst_buffer;
  int dst_samples;

  if (m_mode == MODE_RAW || m_internalFormat.m_dataFormat == AE_FMT_INVALID)
    return false;

  if (!sound->GetSound(true))
    return false;

  orig_config = sound->GetSound(true)->config;

  dst_config.channel_layout = CAEUtil::GetAVChannelLayout(m_internalFormat.m_channelLayout);
  dst_config.channels = m_internalFormat.m_channelLayout.Count();
  dst_config.sample_rate = m_internalFormat.m_sampleRate;
  dst_config.fmt = CAEUtil::GetAVSampleFormat(m_internalFormat.m_dataFormat);
  dst_config.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_internalFormat.m_dataFormat);
  dst_config.dither_bits = CAEUtil::DataFormatToDitherBits(m_internalFormat.m_dataFormat);

  AEChannel testChannel = sound->GetChannel();
  CAEChannelInfo outChannels;
  if (sound->GetSound(true)->config.channels == 1 && testChannel != AE_CH_NULL)
  {
    for (unsigned int out=0; out < m_internalFormat.m_channelLayout.Count(); out++)
    {
      if (m_internalFormat.m_channelLayout[out] == AE_CH_FC && testChannel != AE_CH_FC) /// To become center clear on position test ??????
        outChannels += AE_CH_FL;
      else if (m_internalFormat.m_channelLayout[out] == testChannel)
        outChannels += AE_CH_FC;
      else
        outChannels += m_internalFormat.m_channelLayout[out];
    }
  }

  std::unique_ptr<IAEResample> resampler =
      CAEResampleFactory::Create(AERESAMPLEFACTORY_QUICK_RESAMPLE);

  resampler->Init(dst_config, orig_config, false, true, M_SQRT1_2,
                  outChannels.Count() > 0 ? &outChannels : nullptr, m_settings.resampleQuality,
                  false, 0.0f);

  dst_samples = resampler->CalcDstSampleCount(sound->GetSound(true)->nb_samples,
                                              m_internalFormat.m_sampleRate,
                                              orig_config.sample_rate);

  dst_buffer = sound->InitSound(false, dst_config, dst_samples);
  if (!dst_buffer)
    return false;

  int samples = resampler->Resample(dst_buffer, dst_samples,
                                    sound->GetSound(true)->data,
                                    sound->GetSound(true)->nb_samples,
                                    1.0);

  sound->GetSound(false)->nb_samples = samples;

  sound->SetConverted(true);
  return true;
}

//-----------------------------------------------------------------------------
// Streams
//-----------------------------------------------------------------------------

IAE::StreamPtr CActiveAE::MakeStream(
    AEAudioFormat& audioFormat,
    unsigned int options,
    IAEClockCallback* clock)
{
  return MakeStreamInternal(
      audioFormat,
      options,
      clock,
      AEStreamLifecycleRequest{});
}

IAE::StreamPtr CActiveAE::MakeStreamWithLifecycle(
    AEAudioFormat& audioFormat,
    unsigned int options,
    IAEClockCallback* clock,
    const AEStreamLifecycleRequest& lifecycleRequest)
{
  return MakeStreamInternal(
      audioFormat,
      options,
      clock,
      lifecycleRequest);
}

IAE::StreamPtr CActiveAE::MakeStreamInternal(
    AEAudioFormat& audioFormat,
    unsigned int options,
    IAEClockCallback* clock,
    const AEStreamLifecycleRequest& lifecycleRequest)
{
  if (audioFormat.m_dataFormat <= AE_FMT_INVALID ||
      audioFormat.m_dataFormat >= AE_FMT_MAX)
  {
    return nullptr;
  }

  if (IsSuspended())
    return nullptr;

  //! @todo pass number of samples in audio packet

  AEAudioFormat format = audioFormat;

  NormalizeStreamOutputContract(
      format);

  format.m_frames =
      format.m_sampleRate / 10;

  if (format.m_dataFormat != AE_FMT_RAW)
  {
    format.m_frameSize =
        format.m_channelLayout.Count() *
        (CAEUtil::DataFormatToBits(
             format.m_dataFormat) >> 3);
  }
  else
  {
    format.m_frameSize = 1;
  }

  MsgStreamNew msg;

  msg.format = format;
  msg.options = options;
  msg.clock = clock;

  msg.lifecycleRequest =
      lifecycleRequest;

  Message* reply = nullptr;

  static_assert(
      STREAM_CREATE_REPLY_TIMEOUT >
      SINK_CONFIGURE_REPLY_TIMEOUT);

  bool receivedReply = false;

  Actor::SyncWaitResult waitResult =
      Actor::SyncWaitResult::REPLIED;

  if (lifecycleRequest.IsValid())
  {
    waitResult =
        m_dataPort
            .SendOutMessageSyncInterruptible(
                CActiveAEDataProtocol::NEWSTREAM,
                &reply,
                STREAM_CREATE_REPLY_TIMEOUT,
                lifecycleRequest.Event(),
                [&lifecycleRequest]
                {
                  return lifecycleRequest
                      .IsRevoked();
                },
                new CPayloadWrap<
                    MsgStreamNew>(msg));

    receivedReply =
        waitResult ==
        Actor::SyncWaitResult::REPLIED;
  }
  else
  {
    receivedReply =
        m_dataPort.SendOutMessageSync(
            CActiveAEDataProtocol::NEWSTREAM,
            &reply,
            STREAM_CREATE_REPLY_TIMEOUT,
            new CPayloadWrap<
                MsgStreamNew>(msg));
  }

  if (!receivedReply)
  {
    if (waitResult ==
        Actor::SyncWaitResult::INTERRUPTED)
    {
      CLog::Log(
          LOGDEBUG,
          "ActiveAE::{} - NEWSTREAM lifecycle revoked",
          __FUNCTION__);

      return nullptr;
    }

    /*
     * A synchronous creator that has abandoned a qualified request may not
     * leave that request authoritative for eventual receiver completion.
     */
    if (lifecycleRequest.IsValid() &&
        lifecycleRequest.cancellation)
    {
      lifecycleRequest
          .cancellation
          ->Revoke();
    }

    CLog::Log(
        LOGERROR,
        "ActiveAE::{} - could not create stream",
        __FUNCTION__);

    return nullptr;
  }

  const bool success =
      reply &&
      reply->signal ==
          CActiveAEControlProtocol::ACC;

  if (!success)
  {
    if (reply)
      reply->Release();

    CLog::Log(
        LOGERROR,
        "ActiveAE::{} - could not create stream",
        __FUNCTION__);

    return nullptr;
  }

  IAE::StreamPtr stream(
      *reinterpret_cast<
          CActiveAEStream**>(
              reply->data),
      IAEStreamDeleter(*this));

  reply->Release();

  /*
   * Reply publication wins ActorProtocol's local race. The lifecycle
   * generation still remains authoritative before this physical stream
   * can escape the creation API.
   */
  if (lifecycleRequest.IsValid() &&
      lifecycleRequest.IsRevoked())
  {
    return nullptr;
  }

  return stream;
}

bool CActiveAE::FreeStream(IAEStream *stream, bool finish)
{
  auto* activeStream = static_cast<CActiveAEStream*>(stream);

  MsgStreamFree msg;
  msg.stream = activeStream;
  msg.finish = finish;

  auto lifecycleRequest =
      activeStream->m_lifecycleRequest;

  if (lifecycleRequest.IsValid())
  {
    Message* reply = nullptr;

    const auto waitResult =
        m_dataPort.SendOutMessageSyncInterruptible(
            CActiveAEDataProtocol::FREESTREAM,
            &reply,
            1s,
            lifecycleRequest.Event(),
            [&lifecycleRequest]
            {
              return lifecycleRequest.IsRevoked();
            },
            &msg,
            sizeof(MsgStreamFree));

    if (waitResult == Actor::SyncWaitResult::REPLIED)
    {
      const bool success =
          reply && reply->signal == CActiveAEControlProtocol::ACC;

      if (reply)
        reply->Release();

      if (success)
        return true;

      CLog::Log(LOGERROR, "CActiveAE::FreeStream - failed");
      return false;
    }

    if (waitResult == Actor::SyncWaitResult::INTERRUPTED)
    {
      /*
       * Sender is detached only. ActorProtocol retains receiver-side
       * ownership and ActiveAE must still process FREESTREAM and delete the
       * physical stream exactly once.
       */
      CLog::Log(
          LOGDEBUG,
          "CActiveAE::FreeStream - caller detached from revoked "
          "stream lifecycle");
      return true;
    }

    CLog::Log(
        LOGERROR,
        "CActiveAE::FreeStream - timed out waiting for physical "
        "stream deletion");
    return false;
  }

  // Compatibility path for streams without lifecycle qualification.
  Message* reply = nullptr;

  if (m_dataPort.SendOutMessageSync(
          CActiveAEDataProtocol::FREESTREAM,
          &reply,
          1s,
          &msg,
          sizeof(MsgStreamFree)))
  {
    const bool success =
        reply->signal == CActiveAEControlProtocol::ACC;

    reply->Release();

    if (success)
      return true;
  }

  CLog::Log(LOGERROR, "CActiveAE::FreeStream - failed");
  return false;
}

void CActiveAE::FlushStream(CActiveAEStream *stream)
{
  if (stream)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        KODI::UTILS::FlightEvent::REVOKE, 0, 21,
        {stream->m_id, static_cast<uint64_t>(m_mode),
         static_cast<uint64_t>(m_state), static_cast<uint64_t>(m_streams.size()),
         static_cast<uint64_t>(m_sinkBuffers ? m_sinkBuffers->m_inputSamples.size() : 0),
         static_cast<uint64_t>(m_sinkBuffers ? m_sinkBuffers->m_outputSamples.size() : 0),
         0, 0, 0, 0, 0, 0});
  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::FLUSHSTREAM, &reply, 1s, &stream,
                                       sizeof(CActiveAEStream*)))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "CActiveAE::FlushStream - failed");
    }
  }
}

void CActiveAE::PauseStream(CActiveAEStream *stream, bool pause)
{
  //! @todo pause sink, needs api change
  if (pause)
    m_controlPort.SendOutMessage(CActiveAEControlProtocol::PAUSESTREAM,
                                   &stream, sizeof(CActiveAEStream*));
  else
    m_controlPort.SendOutMessage(CActiveAEControlProtocol::RESUMESTREAM,
                                   &stream, sizeof(CActiveAEStream*));
}

void CActiveAE::SetStreamAmplification(CActiveAEStream *stream, float amplify)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.float_par = amplify;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMAMP,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamReplaygain(CActiveAEStream *stream, float rgain)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.float_par = rgain;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMRGAIN,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamVolume(CActiveAEStream *stream, float volume)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.float_par = volume;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMVOLUME,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamResampleRatio(CActiveAEStream *stream, double ratio)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.double_par = ratio;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMRESAMPLERATIO,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamResampleMode(CActiveAEStream *stream, int mode)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.int_par = mode;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMRESAMPLEMODE,
                               &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamFFmpegInfo(CActiveAEStream *stream, int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type)
{
  MsgStreamFFmpegInfo msg;
  msg.stream = stream;
  msg.profile = profile;
  msg.matrix_encoding = matrix_encoding;
  msg.audio_service_type = audio_service_type;

  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMFFMPEGINFO, &msg, sizeof(MsgStreamFFmpegInfo));
}

void CActiveAE::SetStreamFade(CActiveAEStream *stream, float from, float target, unsigned int millis)
{
  MsgStreamFade msg;
  msg.stream = stream;
  msg.from = from;
  msg.target = target;
  msg.millis = millis;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMFADE,
                                     &msg, sizeof(MsgStreamFade));
}

void CActiveAE::RegisterAudioCallback(IAudioCallback* pCallback)
{
  std::unique_lock lock(m_vizLock);
  m_audioCallback.push_back(pCallback);
  m_vizInitialized = false;
}

void CActiveAE::UnregisterAudioCallback(IAudioCallback* pCallback)
{
  std::unique_lock lock(m_vizLock);
  auto it = std::ranges::find(m_audioCallback, pCallback);
  if (it != m_audioCallback.end())
    m_audioCallback.erase(it);
}
