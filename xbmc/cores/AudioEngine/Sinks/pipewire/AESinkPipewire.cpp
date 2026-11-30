/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AESinkPipewire.h"

#include "CompileInfo.h"
#include "cores/AudioEngine/AESinkFactory.h"
#include "cores/AudioEngine/Sinks/pipewire/Pipewire.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireCore.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireNode.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireRegistry.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireStream.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireThreadLoop.h"
#include "utils/Map.h"
#include "utils/FlightRecorder.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <charconv>

#include <pipewire/keys.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw.h>
#include <spa/pod/builder.h>
#include <spa/utils/keys.h>
#include <spa/utils/result.h>
#include <cmath>
#include <limits>
#include <mutex>

using namespace std::chrono_literals;

namespace
{

// clang-format off
constexpr std::array<uint32_t, 14> defaultSampleRates = {
  5512,
  8000,
  11025,
  16000,
  22050,
  32000,
  44100,
  48000,
  64000,
  88200,
  96000,
  176400,
  192000,
  384000};
// clang-format on

constexpr auto formatMap = make_map<spa_audio_format, AEDataFormat>(
    {{SPA_AUDIO_FORMAT_ENCODED, AEDataFormat::AE_FMT_RAW},
     {SPA_AUDIO_FORMAT_U8, AEDataFormat::AE_FMT_U8},
     {SPA_AUDIO_FORMAT_S16, AEDataFormat::AE_FMT_S16NE},
     {SPA_AUDIO_FORMAT_S24_32, AEDataFormat::AE_FMT_S24NE4},
     {SPA_AUDIO_FORMAT_S32, AEDataFormat::AE_FMT_S32NE},
     {SPA_AUDIO_FORMAT_S24, AEDataFormat::AE_FMT_S24NE3},
     {SPA_AUDIO_FORMAT_F32, AEDataFormat::AE_FMT_FLOAT}});

constexpr uint8_t PWFormatToSampleSize(spa_audio_format format)
{
  switch (format)
  {
    case SPA_AUDIO_FORMAT_S8:
    case SPA_AUDIO_FORMAT_U8:
      return 1;
    case SPA_AUDIO_FORMAT_ENCODED:
    case SPA_AUDIO_FORMAT_S16:
      return 2;
    case SPA_AUDIO_FORMAT_S24:
      return 3;
    case SPA_AUDIO_FORMAT_S24_32:
    case SPA_AUDIO_FORMAT_S32:
    case SPA_AUDIO_FORMAT_F32:
      return 4;
    default:
      return 0;
  }
}

constexpr std::string_view PWFormatToString(spa_audio_format format)
{
  switch (format)
  {
    case SPA_AUDIO_FORMAT_ENCODED:
      return "encoded";
    case SPA_AUDIO_FORMAT_U8:
      return "u8";
    case SPA_AUDIO_FORMAT_S8:
      return "s8";
    case SPA_AUDIO_FORMAT_S16:
      return "s16";
    case SPA_AUDIO_FORMAT_S24:
      return "s24";
    case SPA_AUDIO_FORMAT_S24_32:
      return "s24_32";
    case SPA_AUDIO_FORMAT_S32:
      return "s32";
    case SPA_AUDIO_FORMAT_F32:
      return "f32";
    default:
      return "(invalid)";
  }
}

spa_audio_format AEFormatToPWFormat(AEDataFormat& format)
{
  const auto it = std::find_if(formatMap.cbegin(), formatMap.cend(),
                               [&format](auto p) { return p.second == format; });
  if (it != formatMap.cend())
    return it->first;

  // default if format not found in map
  return SPA_AUDIO_FORMAT_F32;
}

constexpr AEDataFormat PWFormatToAEFormat(spa_audio_format& format)
{
  return formatMap.at(format);
}

// clang-format off
constexpr auto channelMap = make_map<spa_audio_channel, AEChannel>({
    {SPA_AUDIO_CHANNEL_FL, AEChannel::AE_CH_FL},
    {SPA_AUDIO_CHANNEL_FR, AEChannel::AE_CH_FR},
    {SPA_AUDIO_CHANNEL_FC, AEChannel::AE_CH_FC},
    {SPA_AUDIO_CHANNEL_LFE, AEChannel::AE_CH_LFE},
    {SPA_AUDIO_CHANNEL_SL, AEChannel::AE_CH_SL},
    {SPA_AUDIO_CHANNEL_SR, AEChannel::AE_CH_SR},
    {SPA_AUDIO_CHANNEL_FLC, AEChannel::AE_CH_FLOC},
    {SPA_AUDIO_CHANNEL_FRC, AEChannel::AE_CH_FROC},
    {SPA_AUDIO_CHANNEL_RC, AEChannel::AE_CH_BC},
    {SPA_AUDIO_CHANNEL_RL, AEChannel::AE_CH_BL},
    {SPA_AUDIO_CHANNEL_RR, AEChannel::AE_CH_BR},
    {SPA_AUDIO_CHANNEL_TC, AEChannel::AE_CH_TC},
    {SPA_AUDIO_CHANNEL_TFL, AEChannel::AE_CH_TFL},
    {SPA_AUDIO_CHANNEL_TFC, AEChannel::AE_CH_TFC},
    {SPA_AUDIO_CHANNEL_TFR, AEChannel::AE_CH_TFR},
    {SPA_AUDIO_CHANNEL_TRL, AEChannel::AE_CH_TBL},
    {SPA_AUDIO_CHANNEL_TRC, AEChannel::AE_CH_TBC},
    {SPA_AUDIO_CHANNEL_TRR, AEChannel::AE_CH_TBR},
    {SPA_AUDIO_CHANNEL_BC, AEChannel::AE_CH_BC},
    {SPA_AUDIO_CHANNEL_BLC, AEChannel::AE_CH_BLOC},
    {SPA_AUDIO_CHANNEL_BRC, AEChannel::AE_CH_BROC}});
// clang-format on

std::vector<spa_audio_channel> AEChannelMapToPWChannelMap(CAEChannelInfo& channelInfo)
{
  std::vector<spa_audio_channel> channels;
  for (uint32_t count = 0; count < channelInfo.Count(); count++)
  {
    const auto it =
        std::find_if(channelMap.cbegin(), channelMap.cend(),
                     [&channelInfo, &count](auto p) { return p.second == channelInfo[count]; });

    if (it != channelMap.cend())
      channels.emplace_back(it->first);
  }

  return channels;
}

CAEChannelInfo PWChannelMapToAEChannelMap(std::vector<spa_audio_channel>& channelInfo)
{
  CAEChannelInfo channels;
  for (const auto& channel : channelInfo)
    channels += channelMap.at(channel);

  return channels;
}

constexpr auto iec958CodecMap = make_map<CAEStreamInfo::DataType, spa_audio_iec958_codec>({
    {CAEStreamInfo::STREAM_TYPE_DTS_512, SPA_AUDIO_IEC958_CODEC_DTS},
    {CAEStreamInfo::STREAM_TYPE_DTS_1024, SPA_AUDIO_IEC958_CODEC_DTS},
    {CAEStreamInfo::STREAM_TYPE_DTS_2048, SPA_AUDIO_IEC958_CODEC_DTS},
    {CAEStreamInfo::STREAM_TYPE_DTSHD_CORE, SPA_AUDIO_IEC958_CODEC_DTS},

    {CAEStreamInfo::STREAM_TYPE_AC3, SPA_AUDIO_IEC958_CODEC_AC3},

    {CAEStreamInfo::STREAM_TYPE_EAC3, SPA_AUDIO_IEC958_CODEC_EAC3},

    {CAEStreamInfo::STREAM_TYPE_TRUEHD, SPA_AUDIO_IEC958_CODEC_TRUEHD},

    {CAEStreamInfo::STREAM_TYPE_DTSHD, SPA_AUDIO_IEC958_CODEC_DTSHD},
    {CAEStreamInfo::STREAM_TYPE_DTSHD_MA, SPA_AUDIO_IEC958_CODEC_DTSHD},
});

constexpr spa_audio_iec958_codec AEStreamInfoDataTypeToPWIEC958Codec(
    const CAEStreamInfo::DataType& type)
{
  const auto it = iec958CodecMap.find(type);
  if (it != iec958CodecMap.cend())
    return it->second;

  return SPA_AUDIO_IEC958_CODEC_UNKNOWN;
}

// constexpr in c++20
std::vector<CAEStreamInfo::DataType> PWIEC958CodecToAEStreamInfoDataTypeList(
    const spa_audio_iec958_codec& codec)
{
  // clang-format off
  auto codecMap = std::map<spa_audio_iec958_codec, std::vector<CAEStreamInfo::DataType>>({
    {SPA_AUDIO_IEC958_CODEC_DTS, {CAEStreamInfo::STREAM_TYPE_DTS_512,
                                  CAEStreamInfo::STREAM_TYPE_DTS_1024,
                                  CAEStreamInfo::STREAM_TYPE_DTS_2048,
                                  CAEStreamInfo::STREAM_TYPE_DTSHD_CORE}},
    {SPA_AUDIO_IEC958_CODEC_AC3, {CAEStreamInfo::STREAM_TYPE_AC3}},
    {SPA_AUDIO_IEC958_CODEC_EAC3, {CAEStreamInfo::STREAM_TYPE_EAC3}},
    {SPA_AUDIO_IEC958_CODEC_TRUEHD, {CAEStreamInfo::STREAM_TYPE_TRUEHD}},
    {SPA_AUDIO_IEC958_CODEC_DTSHD, {CAEStreamInfo::STREAM_TYPE_DTSHD,
                                    CAEStreamInfo::STREAM_TYPE_DTSHD_MA}},
  });
  // clang-format on

  const auto it = codecMap.find(codec);
  if (it != codecMap.cend())
    return it->second;

  return {};
}

// A6_DELAY_STATUS_VALIDITY
std::chrono::duration<double, std::ratio<1>> PWTimeToAEDelay(
    const pw_time& time,
    const uint32_t& samplerate,
    const uint64_t nowNsec)
{
  // pw_time.now and pw_stream_get_nsec() share PipeWire's clock domain.
  const double diffNsec =
      static_cast<double>(
          nowNsec - static_cast<uint64_t>(time.now));

  // Use floating point for the intermediate calculation so
  // rate.denom * diff cannot overflow int64_t before division.
  const double elapsed =
      (static_cast<double>(time.rate.denom) * diffNsec) /
      (static_cast<double>(time.rate.num) *
       static_cast<double>(SPA_NSEC_PER_SEC));

  const double fraction =
      static_cast<double>(time.rate.num) /
      static_cast<double>(time.rate.denom);

  // PipeWire permits negative graph delay; playback may clamp it to zero.
  const double remainingGraphTicks =
      std::max(
          0.0,
          static_cast<double>(time.delay) - elapsed);

  const double bufferedSeconds =
      static_cast<double>(time.buffered) /
      static_cast<double>(samplerate);

  const double queuedSeconds =
      static_cast<double>(time.queued) /
      static_cast<double>(samplerate);

  const double graphSeconds =
      remainingGraphTicks * fraction;

  return std::chrono::duration<double, std::ratio<1>>(
      bufferedSeconds +
      queuedSeconds +
      graphSeconds);
}

// A6_PIPEWIRE_DEMAND_BUFFER
// Keep physical backend capacity small and demand-driven. Two periods
// remain for normal PipeWire scheduling, but total nominal inventory
// is reduced from 100ms to 50ms.
constexpr std::chrono::duration<double, std::ratio<1>>
    DEFAULT_BUFFER_DURATION = 0.050s;
constexpr unsigned int DEFAULT_NUM_PERIODS = 2;

std::string GetParentAudioDeviceName(const KODI::PIPEWIRE::CPipewireRegistry& registry,
                                     const std::string& parentId)
{
  if (parentId.empty())
    return {};

  uint32_t id{0};
  const auto parseResult = std::from_chars(
      parentId.data(), parentId.data() + parentId.size(), id);
  if (parseResult.ec != std::errc{} || parseResult.ptr != parentId.data() + parentId.size())
    return {};

  return registry.GetAudioDeviceName(id);
}

} // namespace

using namespace AE::SINK;
using namespace KODI;

PipewireEndpointResolutionResult AE::SINK::ResolvePipewireEndpoint(
    const PipewireEndpointIdentity& identity,
    const std::vector<PipewireEndpointCandidate>& candidates)
{
  const bool hasAuthoritativeParentRoute = !identity.parentDeviceName.empty() &&
                                            !identity.alsaPath.empty();

  std::vector<std::size_t> matches;

  for (std::size_t index = 0; index < candidates.size(); ++index)
  {
    const auto& candidate = candidates[index];
    if (candidate.mediaClass != "Audio/Sink")
      continue;

    if (hasAuthoritativeParentRoute)
    {
      if (!candidate.identity.parentDeviceName.empty() &&
          !candidate.identity.alsaPath.empty() &&
          identity.parentDeviceName == candidate.identity.parentDeviceName &&
          identity.alsaPath == candidate.identity.alsaPath)
        matches.emplace_back(index);

      continue;
    }

    // A legacy match must not override contradictory parent-device or
    // ALSA-route evidence exposed by a candidate.
    if ((!identity.parentDeviceName.empty() &&
         !candidate.identity.parentDeviceName.empty() &&
         identity.parentDeviceName != candidate.identity.parentDeviceName) ||
        (!identity.alsaPath.empty() && !candidate.identity.alsaPath.empty() &&
         identity.alsaPath != candidate.identity.alsaPath))
      continue;

    if (!identity.objectPath.empty() && !candidate.identity.objectPath.empty() &&
        identity.objectPath == candidate.identity.objectPath)
      matches.emplace_back(index);
  }

  if (!matches.empty())
  {
    if (matches.size() != 1)
      return {PipewireEndpointResolution::AMBIGUOUS, 0};

    return {PipewireEndpointResolution::UNIQUE_MATCH, matches.front()};
  }

  if (matches.empty())
    return {PipewireEndpointResolution::NO_MATCH, 0};

  if (matches.size() != 1)
    return {PipewireEndpointResolution::AMBIGUOUS, 0};

  return {PipewireEndpointResolution::UNIQUE_MATCH, matches.front()};
}

bool AE::SINK::ShouldRebindPipewireEndpoint(
    bool terminalError,
    bool oldTargetPresent,
    bool replacementAttempted,
    PipewireEndpointResolution resolution)
{
  return terminalError && !oldTargetPresent && !replacementAttempted &&
         resolution == PipewireEndpointResolution::UNIQUE_MATCH;
}

AESinkTopologyStatus AE::SINK::ClassifyPipewireTopology(
    bool oldTargetPresent,
    bool parentDevicePresent,
    PipewireEndpointResolution resolution,
    bool passthrough,
    bool codecMetadataPublished,
    bool rawCodecSupported)
{
  if (oldTargetPresent)
  {
    CLog::Log(LOGDEBUG, "AUDIOTOPOLOGY probe result=CURRENT");
    return AESinkTopologyStatus::CURRENT;
  }

  if (!parentDevicePresent || resolution == PipewireEndpointResolution::AMBIGUOUS)
    return AESinkTopologyStatus::LOST;

  if (resolution == PipewireEndpointResolution::NO_MATCH)
    return AESinkTopologyStatus::TRANSITIONING;

  if (passthrough && !codecMetadataPublished)
    return AESinkTopologyStatus::TRANSITIONING;

  if (passthrough && !rawCodecSupported)
    return AESinkTopologyStatus::LOST;

  return AESinkTopologyStatus::REPLACED;
}

bool AE::SINK::IsSamePipewireIncarnation(
    const KODI::PIPEWIRE::PipewireTarget& original,
    const PipewireEndpointCandidate& candidate)
{
  if (original.registryNodeId == PW_ID_ANY ||
      original.registryNodeId != candidate.registryNodeId)
    return false;

  if (original.objectSerial.empty() || candidate.objectSerial.empty())
    return true;

  return original.objectSerial == candidate.objectSerial;
}

std::mutex pipewireMutex;
std::shared_ptr<PIPEWIRE::CPipewire> pipewire;

std::shared_ptr<PIPEWIRE::CPipewire> AcquireCurrentPipewire()
{
  std::shared_ptr<PIPEWIRE::CPipewire> current;
  {
    std::lock_guard lock(pipewireMutex);
    current = pipewire;
    if (CAESinkPipewire::IsPipewireConnectionHealthy(
            static_cast<bool>(current), current && current->IsConnectionLost()))
      return current;
  }

  const uint64_t oldGeneration = current ? current->GetConnectionGeneration() : 0;
  auto candidate = PIPEWIRE::CPipewire::Create();
  if (candidate)
  {
    std::lock_guard lock(pipewireMutex);
    if (CAESinkPipewire::IsPipewireConnectionHealthy(
            static_cast<bool>(pipewire), pipewire && pipewire->IsConnectionLost()))
      return pipewire;

    const uint64_t newGeneration = candidate->GetConnectionGeneration();
    pipewire = candidate;
    CLog::Log(LOGWARNING,
              "PIPEWIRECONNECTION activated oldGeneration={} newGeneration={}",
              oldGeneration, newGeneration);
    return candidate;
  }

  std::lock_guard lock(pipewireMutex);
  if (CAESinkPipewire::IsPipewireConnectionHealthy(
          static_cast<bool>(pipewire), pipewire && pipewire->IsConnectionLost()))
    return pipewire;

  CLog::Log(LOGWARNING,
            "PIPEWIRECONNECTION unavailable oldGeneration={}", oldGeneration);
  return {};
}

bool CAESinkPipewire::Register()
{
  if (!AcquireCurrentPipewire())
    return false;

  AE::AESinkRegEntry entry;
  entry.sinkName = "PIPEWIRE";
  entry.createFunc = CAESinkPipewire::Create;
  // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
  entry.createWithResultFunc = CAESinkPipewire::CreateWithResult;
  entry.enumerateFunc = CAESinkPipewire::EnumerateDevicesEx;
  entry.cleanupFunc = CAESinkPipewire::Destroy;
  AE::CAESinkFactory::RegisterSink(entry);

  return true;
}

std::unique_ptr<IAESink> CAESinkPipewire::Create(std::string& device,
                                                     AEAudioFormat& desiredFormat)
{
  auto result =
      CreateWithResult(
          device,
          desiredFormat);

  return std::move(result.sink);
}

// A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
AE::AESinkCreateResult CAESinkPipewire::CreateWithResult(
    std::string& device,
    AEAudioFormat& desiredFormat)
{
  auto sink =
      std::make_unique<CAESinkPipewire>();

  if (sink->Initialize(
          desiredFormat,
          device))
  {
    return {
        std::move(sink),
        AE::AESinkCreateStatus::SUCCESS,
        device};
  }

  if (sink->m_initializationTransientTopology)
  {
    return {
        nullptr,
        AE::AESinkCreateStatus::TRANSIENT_TOPOLOGY,
        {}};
  }

  return {};
}

void CAESinkPipewire::EnumerateDevicesEx(AEDeviceInfoList& list, bool force)
{
  auto connection = AcquireCurrentPipewire();
  if (!connection)
    return;

  auto& loop = connection->GetThreadLoop();

  PIPEWIRE::CLoopLockGuard lock(loop);

  CAEDeviceInfo defaultDevice;
  defaultDevice.m_deviceType = AE_DEVTYPE_PCM;
  defaultDevice.m_deviceName = "Default";
  defaultDevice.m_displayName = "Default";
  defaultDevice.m_displayNameExtra = "Default Output Device (PIPEWIRE)";
  defaultDevice.m_wantsIECPassthrough = true;

  std::for_each(formatMap.cbegin(), formatMap.cend(),
                [&defaultDevice](const auto& pair)
                { defaultDevice.m_dataFormats.emplace_back(pair.second); });

  std::for_each(defaultSampleRates.cbegin(), defaultSampleRates.cend(),
                [&defaultDevice](const auto& rate)
                { defaultDevice.m_sampleRates.emplace_back(rate); });

  defaultDevice.m_channels = CAEChannelInfo(AE_CH_LAYOUT_2_0);

  list.emplace_back(defaultDevice);

  auto& registry = connection->GetRegistry();

  for (const auto& [id, node] : registry.GetNodes())
  {
    // Immediately after a node has been added to the registry it doesn't have information yet.
    // Once PipeWire populated the info the audio engine is informed about the update and the
    // enumeration is performed again.
    if (!node->HasInfo())
      continue;

    CAEDeviceInfo device;
    device.m_deviceType = AE_DEVTYPE_PCM;
    device.m_deviceName = node->Get(PW_KEY_NODE_NAME);
    device.m_displayName = node->Get(PW_KEY_NODE_DESCRIPTION);
    device.m_displayNameExtra = StringUtils::Format("{} (PIPEWIRE)", device.m_displayName);

    device.m_wantsIECPassthrough = true;

    std::for_each(formatMap.cbegin(), formatMap.cend(),
                  [&device](const auto& pair) { device.m_dataFormats.emplace_back(pair.second); });

    std::for_each(defaultSampleRates.cbegin(), defaultSampleRates.cend(),
                  [&device](const auto& rate) { device.m_sampleRates.emplace_back(rate); });

    auto& channels = node->GetChannels();
    if (channels.empty())
      continue;

    for (const auto& channel : channels)
    {
      const auto ch = channelMap.find(channel);
      if (ch != channelMap.cend())
        device.m_channels += ch->second;
    }

    for (const auto& iec958Codec : node->GetIEC958Codecs())
    {
      auto streamTypes = PWIEC958CodecToAEStreamInfoDataTypeList(iec958Codec);
      device.m_streamTypes.insert(device.m_streamTypes.end(), streamTypes.begin(),
                                  streamTypes.end());
    }

    const bool hasHBRFormat = std::any_of(
        device.m_streamTypes.cbegin(), device.m_streamTypes.cend(), [](const auto streamType)
        { return RequiredRawCarrierChannels(streamType) > 2; });

    if (!device.m_streamTypes.empty())
    {
      device.m_dataFormats.emplace_back(AE_FMT_RAW);
      if (!hasHBRFormat && device.m_channels.Count() == 2)
      {
        device.m_deviceType = AE_DEVTYPE_IEC958;
      }
      else
      {
        device.m_deviceType = AE_DEVTYPE_HDMI;
      }
    }

    list.emplace_back(device);
  }
}

void CAESinkPipewire::Destroy()
{
  std::lock_guard lock(pipewireMutex);
  pipewire.reset();
}

CAESinkPipewire::~CAESinkPipewire()
{
  if (m_stream)
    Deinitialize();
}

unsigned int CAESinkPipewire::RequiredRawCarrierChannels(CAEStreamInfo::DataType streamType)
{
  switch (streamType)
  {
    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      return 8;
    default:
      return 2;
  }
}

unsigned int CAESinkPipewire::PassthroughCarrierChannelCount(const AEAudioFormat& format)
{
  return format.m_dataFormat == AE_FMT_RAW ? format.m_channelLayout.Count() : 0;
}

bool CAESinkPipewire::HasValidPassthroughCarrierGeometry(const AEAudioFormat& format)
{
  return format.m_dataFormat == AE_FMT_RAW && PassthroughCarrierChannelCount(format) != 0;
}

PipewireRawFormatAdmission CAESinkPipewire::EvaluateRawFormatAdmission(
    const AEAudioFormat& format,
    const AEDataTypeList& streamTypes)
{
  if (format.m_dataFormat != AE_FMT_RAW)
    return PipewireRawFormatAdmission::SUPPORTED;

  if (std::find(streamTypes.begin(), streamTypes.end(), format.m_streamInfo.m_type) ==
      streamTypes.end())
  {
    return PipewireRawFormatAdmission::STREAM_TYPE_UNADVERTISED;
  }

  return PipewireRawFormatAdmission::SUPPORTED;
}

bool CAESinkPipewire::SupportsRawFormat(const AEAudioFormat& format,
                                        const AEDataTypeList& streamTypes)
{
  return EvaluateRawFormatAdmission(format, streamTypes) ==
         PipewireRawFormatAdmission::SUPPORTED;
}

bool CAESinkPipewire::HasRecoveryContext(bool recoveryContextValid, bool streamPresent)
{
  return recoveryContextValid && streamPresent;
}

bool CAESinkPipewire::IsPipewireConnectionHealthy(bool hasCurrent, bool currentLost)
{
  return hasCurrent && !currentLost;
}

bool CAESinkPipewire::ShouldAcquirePipewireConnection(bool hasCurrent, bool currentLost)
{
  return !IsPipewireConnectionHealthy(hasCurrent, currentLost);
}

bool CAESinkPipewire::CanRecoverPipewireSameGeneration(bool hasConnection,
                                                        bool connectionLost,
                                                        bool recoveryContextValid,
                                                        bool streamPresent)
{
  return IsPipewireConnectionHealthy(hasConnection, connectionLost) &&
         HasRecoveryContext(recoveryContextValid, streamPresent);
}

// A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
bool CAESinkPipewire::IsTransientInitialActivationFailure(
    bool passthrough,
    bool terminalError,
    bool oldTargetPresent)
{
  return passthrough &&
         terminalError &&
         oldTargetPresent;
}

CAESinkPipewire::ActivationResult CAESinkPipewire::ActivateTarget(
    const PIPEWIRE::PipewireTarget& selection,
    const PipewireEndpointIdentity& endpointIdentity,
    const std::string& deviceName,
    const AEAudioFormat& format,
    bool passthrough)
{
  if (m_pipewire->IsConnectionLost())
    return ActivationResult::TERMINAL_ERROR;

  auto& core = m_pipewire->GetCore();
  auto& loop = m_pipewire->GetThreadLoop();

  const unsigned int frames = format.m_frames;
  const unsigned int bufferChannels = format.m_channelLayout.Count();
  auto dataFormat = format.m_dataFormat;
  const spa_audio_format pwFormat =
      passthrough ? SPA_AUDIO_FORMAT_ENCODED : AEFormatToPWFormat(dataFormat);
  const unsigned int transportFrameSize = format.m_frameSize;
  if (frames == 0 || bufferChannels == 0 || transportFrameSize == 0)
    return ActivationResult::FAILED;

  std::string fraction = StringUtils::Format("{}/{}", frames, format.m_sampleRate);
  std::string srate = StringUtils::Format("1/{}", format.m_sampleRate);
  std::array<spa_dict_item, 6> items = {
      SPA_DICT_ITEM_INIT(PW_KEY_MEDIA_TYPE, "Audio"),
      SPA_DICT_ITEM_INIT(PW_KEY_MEDIA_CATEGORY, "Playback"),
      SPA_DICT_ITEM_INIT(PW_KEY_APP_NAME, CCompileInfo::GetAppName()),
      SPA_DICT_ITEM_INIT(PW_KEY_NODE_NAME, CCompileInfo::GetAppName()),
      SPA_DICT_ITEM_INIT(PW_KEY_NODE_LATENCY, fraction.c_str()),
      SPA_DICT_ITEM_INIT(PW_KEY_NODE_RATE, srate.c_str())};

  std::vector<spa_audio_channel> pwChannels;
  auto channelLayout = format.m_channelLayout;
  if (!passthrough)
    pwChannels = AEChannelMapToPWChannelMap(channelLayout);

  std::array<uint8_t, 1024> buffer;
  auto builder = SPA_POD_BUILDER_INIT(buffer.data(), buffer.size());
  std::vector<const spa_pod*> params;
  const uint32_t buf_minsize = frames * transportFrameSize;
  params.emplace_back(static_cast<const spa_pod*>(spa_pod_builder_add_object(
      &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
      SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
      SPA_PARAM_BUFFERS_size, SPA_POD_CHOICE_RANGE_Int(buf_minsize, buf_minsize, INT32_MAX),
      SPA_PARAM_BUFFERS_stride, SPA_POD_Int(transportFrameSize))));

  const pw_stream_flags flags = PIPEWIRE::GetPipewireStreamFlags(passthrough);
  if (!passthrough)
  {
    spa_audio_info_raw info{};
    info.format = pwFormat;
    info.flags = SPA_AUDIO_FLAG_NONE;
    info.rate = format.m_sampleRate;
    info.channels = static_cast<uint32_t>(pwChannels.size());
    for (size_t index = 0; index < pwChannels.size(); ++index)
      info.position[index] = pwChannels[index];
    params.emplace_back(spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info));
  }
  else
  {
    spa_audio_info_iec958 info{};
    info.codec = AEStreamInfoDataTypeToPWIEC958Codec(format.m_streamInfo.m_type);
    info.flags = SPA_AUDIO_FLAG_NONE;
    info.rate = format.m_sampleRate;
    params.emplace_back(spa_format_audio_iec958_build(&builder, SPA_PARAM_EnumFormat, &info));
  }

  const PIPEWIRE::PipewireStreamPolicy streamPolicy{passthrough, selection.targetObject};
  m_stream = std::make_unique<PIPEWIRE::CPipewireStream>(core, streamPolicy);
  auto properties = SPA_DICT_INIT(items.data(), items.size());
  m_stream->UpdateProperties(&properties);
  m_stream->ConfigureRealtimeTransport(transportFrameSize, DEFAULT_NUM_PERIODS * frames);
  m_stream->SetTransportWakeup(m_transportWakeup);

  const uint32_t connectTargetId = PIPEWIRE::GetPipewireConnectTargetId();
  CLog::Log(LOGDEBUG,
            "PIPEWIRETARGET endpoint parent.device.name='{}' api.alsa.path='{}' "
            "object.path='{}' currentNode='{}'",
            endpointIdentity.parentDeviceName, endpointIdentity.alsaPath,
            endpointIdentity.objectPath, selection.nodeName);
  CLog::Log(LOGDEBUG,
            "PIPEWIRETARGET configure raw={} streamType={} device='{}' "
            "registryNodeId={} object.id='{}' object.serial='{}' device.id='{}' "
            "target.object='{}' source={} connectTargetId={} flags={}",
            passthrough, static_cast<int>(format.m_streamInfo.m_type), deviceName,
            selection.registryNodeId, selection.objectId, selection.objectSerial,
            selection.deviceId, selection.targetObject,
            PIPEWIRE::PipewireTargetObjectSourceName(selection.source), connectTargetId,
            static_cast<unsigned int>(flags));

  if (!m_stream->Connect(connectTargetId, PW_DIRECTION_OUTPUT, params, flags))
  {
    m_stream.reset();
    return ActivationResult::FAILED;
  }

  pw_stream_state state;
  const auto connectionDeadline = std::chrono::steady_clock::now() + 5s;
  while (true)
  {
    state = m_stream->GetState();
    if (state == PW_STREAM_STATE_PAUSED)
      break;
    if (m_stream->HasTerminalError() || state == PW_STREAM_STATE_ERROR ||
        state == PW_STREAM_STATE_UNCONNECTED)
    {
      const bool terminal = m_stream->HasTerminalError();
      m_stream.reset();
      return terminal ? ActivationResult::TERMINAL_ERROR : ActivationResult::FAILED;
    }
    const auto remaining = connectionDeadline - std::chrono::steady_clock::now();
    if (remaining <= 0s)
    {
      m_stream.reset();
      return ActivationResult::FAILED;
    }
    const auto pollInterval =
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(50ms);
    const int ret = loop.Wait(std::min(remaining, pollInterval));
    if (ret < 0 && ret != -ETIMEDOUT)
    {
      m_stream.reset();
      return ActivationResult::FAILED;
    }
  }

  if (!m_stream->SetActive(true))
  {
    m_stream.reset();
    return ActivationResult::FAILED;
  }

  const auto activationDeadline = std::chrono::steady_clock::now() + 5s;
  while (!m_stream->IsWritable())
  {
    state = m_stream->GetState();
    if (m_stream->HasTerminalError() || state == PW_STREAM_STATE_ERROR ||
        state == PW_STREAM_STATE_UNCONNECTED)
    {
      const bool terminal = m_stream->HasTerminalError();
      m_stream->SetActive(false);
      m_stream.reset();
      return terminal ? ActivationResult::TERMINAL_ERROR : ActivationResult::FAILED;
    }
    const auto remaining = activationDeadline - std::chrono::steady_clock::now();
    if (remaining <= 0s)
    {
      m_stream->SetActive(false);
      m_stream.reset();
      return ActivationResult::FAILED;
    }
    const auto pollInterval =
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(50ms);
    const int ret = loop.Wait(std::min(remaining, pollInterval));
    if (ret < 0 && ret != -ETIMEDOUT)
    {
      m_stream->SetActive(false);
      m_stream.reset();
      return ActivationResult::FAILED;
    }
  }

  return ActivationResult::SUCCESS;
}

bool CAESinkPipewire::Initialize(AEAudioFormat& format, std::string& device)
{
  // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
  m_initializationTransientTopology = false;
  m_recoveryContextValid = false;
  m_endpointIdentity = {};
  m_targetSelection = {};

  m_pipewire = AcquireCurrentPipewire();
  if (!m_pipewire)
  {
    m_initializationTransientTopology = true;
    return false;
  }

  auto& loop = m_pipewire->GetThreadLoop();

  PIPEWIRE::CLoopLockGuard lock(loop);

  auto& registry = m_pipewire->GetRegistry();
  auto& nodes = registry.GetNodes();

  AEDataTypeList streamTypes;
  PIPEWIRE::PipewireTarget targetSelection;
  PipewireEndpointIdentity endpointIdentity;
  if (device == "Default")
  {
    targetSelection.targetObject.clear();
  }
  else
  {
    auto targetIt = std::find_if(nodes.begin(), nodes.end(),
                                 [&device](const auto& p)
                                 {
                                   const auto& [nodeId, node] = p;
                                   return device == node->Get(PW_KEY_NODE_NAME);
                                 });
    if (targetIt == nodes.end())
    {
      CLog::Log(LOGERROR,
                "CAESinkPipewire::{} - raw={} device='{}' target resolution failed "
                "reason=node-name-not-present",
                __FUNCTION__, format.m_dataFormat == AE_FMT_RAW, device);
      return false;
    }

    const auto& node = targetIt->second;
    if (!node->HasInfo())
    {
      CLog::Log(LOGERROR,
                "CAESinkPipewire::{} - device='{}' target resolution failed "
                "reason=node-info-not-present",
                __FUNCTION__, device);
      return false;
    }

    if (node->Get(PW_KEY_MEDIA_CLASS) != "Audio/Sink")
    {
      CLog::Log(LOGERROR,
                "CAESinkPipewire::{} - device='{}' target resolution failed "
                "reason=not-audio-sink",
                __FUNCTION__, device);
      return false;
    }

    endpointIdentity = {
        GetParentAudioDeviceName(registry, node->Get(PW_KEY_DEVICE_ID)),
        node->Get(SPA_KEY_API_ALSA_PATH),
        node->Get(PW_KEY_OBJECT_PATH)};
    targetSelection = PIPEWIRE::MakePipewireTarget(
        targetIt->first, node->Get(PW_KEY_NODE_NAME), node->Get(PW_KEY_OBJECT_ID),
        node->Get(PW_KEY_OBJECT_SERIAL), node->Get(PW_KEY_DEVICE_ID));
    for (const auto& codec : node->GetIEC958Codecs())
    {
      auto types = PWIEC958CodecToAEStreamInfoDataTypeList(codec);
      streamTypes.insert(streamTypes.end(), types.begin(), types.end());
    }

    if (targetSelection.targetObject.empty())
    {
      CLog::Log(LOGERROR,
                "CAESinkPipewire::{} - raw={} device='{}' registryNodeId={} "
                "target resolution failed reason=no-node-name-or-object-serial",
                __FUNCTION__, format.m_dataFormat == AE_FMT_RAW, device,
                targetSelection.registryNodeId);
      return false;
    }
  }

  bool passthrough = (format.m_dataFormat == AE_FMT_RAW);
  const AEAudioFormat requestedFormat = format;
  m_lastRtStatsLogCallbacks = 0;
  m_lastRecordedUnderruns = 0;

  // PipeWire's synthetic Default entry has no endpoint-qualified encoded
  // capabilities. An explicit node must advertise this exact stream type.
  const auto rawAdmission = EvaluateRawFormatAdmission(format, streamTypes);
  if (rawAdmission != PipewireRawFormatAdmission::SUPPORTED)
  {
    CLog::Log(LOGWARNING,
              "CAESinkPipewire::{} - reject raw stream type {} on '{}' "
              "reason=stream-type-unadvertised",
              __FUNCTION__, static_cast<int>(format.m_streamInfo.m_type), device);
    return false;
  }

  if (passthrough)
  {
    format.m_channelLayout = AE_CH_LAYOUT_2_0;

    if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA ||
        format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
      format.m_channelLayout = AE_CH_LAYOUT_7_1;
  }

  uint32_t frames =
      std::nearbyint((DEFAULT_BUFFER_DURATION / DEFAULT_NUM_PERIODS).count() * format.m_sampleRate);

  m_latency = DEFAULT_NUM_PERIODS * frames * 1.0s / format.m_sampleRate;

  auto pwFormat = AEFormatToPWFormat(format.m_dataFormat);
  format.m_dataFormat = PWFormatToAEFormat(pwFormat);

  // AE_CH_RAW intentionally has no speaker-position mapping. IEC61937
  // transports use its lane count as buffer geometry, not a SPA position
  // array. Converting it through AEChannelMapToPWChannelMap() would erase
  // every lane and build a zero-stride PipeWire buffer contract.
  std::vector<spa_audio_channel> pwChannels;
  const unsigned int streamChannels = passthrough ? PassthroughCarrierChannelCount(format) : 0;
  if (!passthrough)
  {
    pwChannels = AEChannelMapToPWChannelMap(format.m_channelLayout);
    format.m_channelLayout = PWChannelMapToAEChannelMap(pwChannels);
  }
  const unsigned int bufferChannels = passthrough ? streamChannels : pwChannels.size();
  if ((passthrough && !HasValidPassthroughCarrierGeometry(format)) || bufferChannels == 0)
  {
    CLog::Log(LOGERROR, "CAESinkPipewire::{} - reject zero-lane {} format", __FUNCTION__,
              passthrough ? "IEC61937" : "PCM");
    m_stream.reset();
    return false;
  }

  const unsigned int transportFrameSize =
      bufferChannels *
      PWFormatToSampleSize(pwFormat);

  if (passthrough)
    format.m_dataFormat = AE_FMT_S16NE;

  format.m_frameSize = transportFrameSize;
  format.m_frames = frames;

  bool replacementAttempted = false;
  auto activation = ActivateTarget(targetSelection, endpointIdentity, device, format, passthrough);

  if (activation == ActivationResult::TERMINAL_ERROR && !replacementAttempted &&
      ((!endpointIdentity.parentDeviceName.empty() && !endpointIdentity.alsaPath.empty()) ||
       !endpointIdentity.objectPath.empty()) &&
      !targetSelection.targetObject.empty())
  {
    bool oldTargetPresent = false;
    std::vector<PipewireEndpointCandidate> candidates;
    candidates.reserve(nodes.size());

    for (const auto& [nodeId, node] : nodes)
    {
      if (!node->HasInfo())
        continue;

      PipewireEndpointCandidate candidate;
      candidate.identity = {
          GetParentAudioDeviceName(registry, node->Get(PW_KEY_DEVICE_ID)),
          node->Get(SPA_KEY_API_ALSA_PATH),
          node->Get(PW_KEY_OBJECT_PATH)};
      candidate.mediaClass = node->Get(PW_KEY_MEDIA_CLASS);
      candidate.nodeName = node->Get(PW_KEY_NODE_NAME);
      candidate.objectId = node->Get(PW_KEY_OBJECT_ID);
      candidate.objectSerial = node->Get(PW_KEY_OBJECT_SERIAL);
      candidate.registryNodeId = nodeId;
      candidate.iec958CodecsPublished = node->HasIEC958Codecs();
      oldTargetPresent |= IsSamePipewireIncarnation(targetSelection, candidate);
      candidates.emplace_back(std::move(candidate));
    }

    const auto resolution = ResolvePipewireEndpoint(endpointIdentity, candidates);

    // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
    // Presence in the registry proves incarnation identity, not operational
    // connectability. Preserve this exact terminal/current condition so the
    // caller may perform a bounded retry instead of treating it as codec
    // rejection immediately.
    m_initializationTransientTopology =
        IsTransientInitialActivationFailure(
            passthrough,
            activation == ActivationResult::TERMINAL_ERROR,
            oldTargetPresent);

    if (!ShouldRebindPipewireEndpoint(true, oldTargetPresent, replacementAttempted,
                                      resolution.result))
    {
      if (oldTargetPresent)
      {
        CLog::Log(LOGERROR,
                  "PIPEWIRETARGET replacement-failed oldNode='{}' "
                  "reason=target-still-present",
                  targetSelection.nodeName);
      }
      else
      {
        CLog::Log(LOGERROR,
                  "PIPEWIRETARGET replacement-failed oldNode='{}' reason={}",
                  targetSelection.nodeName,
                  resolution.result == PipewireEndpointResolution::AMBIGUOUS
                      ? "ambiguous-successor"
                      : "no-successor");
      }
    }
    else
    {
      const auto& successor = candidates[resolution.index];
      auto successorIt = nodes.find(successor.registryNodeId);
      if (successorIt == nodes.end())
        return false;

      const auto& successorNode = successorIt->second;
      if (passthrough)
      {
        streamTypes.clear();
        for (const auto& codec : successorNode->GetIEC958Codecs())
        {
          auto types = PWIEC958CodecToAEStreamInfoDataTypeList(codec);
          streamTypes.insert(streamTypes.end(), types.begin(), types.end());
        }

          if (!SupportsRawFormat(requestedFormat, streamTypes))
          {
            CLog::Log(LOGERROR,
                      "PIPEWIRETARGET replacement-admission raw=true streamType={} "
                      "result=unsupported",
                      static_cast<int>(format.m_streamInfo.m_type));
            CLog::Log(LOGERROR,
                      "PIPEWIRETARGET replacement-failed oldNode='{}' "
                      "reason=codec-unsupported",
                      targetSelection.nodeName);
            return false;
          }

        CLog::Log(LOGDEBUG,
                  "PIPEWIRETARGET replacement-admission raw=true streamType={} "
                  "result=supported",
                  static_cast<int>(format.m_streamInfo.m_type));
      }

      CLog::Log(LOGWARNING,
                "PIPEWIRETARGET replacement oldNode='{}' successorNode='{}' "
                "reason=target-replaced",
                targetSelection.nodeName, successor.nodeName);
      endpointIdentity = successor.identity;
      targetSelection = PIPEWIRE::MakePipewireTarget(
          successor.registryNodeId, successorNode->Get(PW_KEY_NODE_NAME),
          successorNode->Get(PW_KEY_OBJECT_ID), successorNode->Get(PW_KEY_OBJECT_SERIAL),
          successorNode->Get(PW_KEY_DEVICE_ID));
      replacementAttempted = true;
      activation =
          ActivateTarget(targetSelection, endpointIdentity, device, format, passthrough);
    }
  }

  if (activation != ActivationResult::SUCCESS)
    return false;

  CLog::Log(LOGDEBUG, "CAESinkPipewire::{} - initialized and writable", __FUNCTION__);

  m_format = format;
  m_passthrough = passthrough;
  m_requestedRawFormat = requestedFormat;
  if (device != "Default" && !targetSelection.targetObject.empty() &&
      ((!endpointIdentity.parentDeviceName.empty() && !endpointIdentity.alsaPath.empty()) ||
       !endpointIdentity.objectPath.empty()))
  {
    m_endpointIdentity = endpointIdentity;
    m_targetSelection = targetSelection;
    m_recoveryContextValid = true;
  }

  return true;
}

bool CAESinkPipewire::RecoverFromSinkGone(std::string& deviceName)
{
  if (!CanRecoverPipewireSameGeneration(
          static_cast<bool>(m_pipewire),
          m_pipewire && m_pipewire->IsConnectionLost(),
          m_recoveryContextValid,
          static_cast<bool>(m_stream)))
  {
    if (m_pipewire && m_pipewire->IsConnectionLost())
    {
      CLog::Log(LOGWARNING,
                "PIPEWIRECONNECTION same-generation-recovery-rejected generation={} "
                "reason=core-lost",
                m_pipewire->GetConnectionGeneration());
      return false;
    }

    CLog::Log(LOGERROR, "AUDIOSINKRECOVERY result=failed reason=unsupported");
    return false;
  }

  auto& loop = m_pipewire->GetThreadLoop();
  PIPEWIRE::CLoopLockGuard lock(loop);
  auto& registry = m_pipewire->GetRegistry();
  auto& nodes = registry.GetNodes();

  CLog::Log(LOGWARNING,
            "AUDIOSINKRECOVERY attempt oldDevice='{}' parent.device.name='{}' "
            "api.alsa.path='{}' oldRegistryNodeId={} oldSerial='{}'",
            deviceName, m_endpointIdentity.parentDeviceName, m_endpointIdentity.alsaPath,
            m_targetSelection.registryNodeId, m_targetSelection.objectSerial);

  bool oldTargetPresent = false;
  std::vector<PipewireEndpointCandidate> candidates;
  candidates.reserve(nodes.size());
  for (const auto& [nodeId, node] : nodes)
  {
    if (!node->HasInfo())
      continue;

    PipewireEndpointCandidate candidate;
    candidate.identity = {
        GetParentAudioDeviceName(registry, node->Get(PW_KEY_DEVICE_ID)),
        node->Get(SPA_KEY_API_ALSA_PATH),
        node->Get(PW_KEY_OBJECT_PATH)};
    candidate.mediaClass = node->Get(PW_KEY_MEDIA_CLASS);
    candidate.nodeName = node->Get(PW_KEY_NODE_NAME);
    candidate.objectId = node->Get(PW_KEY_OBJECT_ID);
    candidate.objectSerial = node->Get(PW_KEY_OBJECT_SERIAL);
    candidate.registryNodeId = nodeId;
    candidate.iec958CodecsPublished = node->HasIEC958Codecs();
    oldTargetPresent |= IsSamePipewireIncarnation(m_targetSelection, candidate);
    candidates.emplace_back(std::move(candidate));
  }

  if (oldTargetPresent)
  {
    CLog::Log(LOGERROR, "AUDIOSINKRECOVERY result=failed reason=old-still-present");
    return false;
  }

  const auto resolution = ResolvePipewireEndpoint(m_endpointIdentity, candidates);
  if (resolution.result == PipewireEndpointResolution::AMBIGUOUS)
  {
    CLog::Log(LOGERROR, "AUDIOSINKRECOVERY result=failed reason=ambiguous-successor");
    return false;
  }
  if (resolution.result != PipewireEndpointResolution::UNIQUE_MATCH)
  {
    CLog::Log(LOGERROR, "AUDIOSINKRECOVERY result=failed reason=no-successor");
    return false;
  }

  const auto& successor = candidates[resolution.index];
  const auto successorIt = nodes.find(successor.registryNodeId);
  if (successorIt == nodes.end())
  {
    CLog::Log(LOGERROR, "AUDIOSINKRECOVERY result=failed reason=no-successor");
    return false;
  }

  const auto successorTarget = PIPEWIRE::MakePipewireTarget(
      successor.registryNodeId, successor.nodeName, successor.objectId,
      successor.objectSerial, successorIt->second->Get(PW_KEY_DEVICE_ID));

  if (m_passthrough)
  {
    AEDataTypeList streamTypes;
    for (const auto& codec : successorIt->second->GetIEC958Codecs())
    {
      auto types = PWIEC958CodecToAEStreamInfoDataTypeList(codec);
      streamTypes.insert(streamTypes.end(), types.begin(), types.end());
    }

    const bool supported = SupportsRawFormat(m_requestedRawFormat, streamTypes);
    CLog::Log(supported ? LOGDEBUG : LOGERROR,
              "AUDIOSINKRECOVERY admission raw=true streamType={} result={}",
              static_cast<int>(m_requestedRawFormat.m_streamInfo.m_type),
              supported ? "supported" : "unsupported");
    if (!supported)
    {
      CLog::Log(LOGERROR, "AUDIOSINKRECOVERY result=failed reason=codec-unsupported");
      return false;
    }
  }

  const auto oldDevice = deviceName;
  const auto activation = ActivateTarget(successorTarget, successor.identity, successor.nodeName,
                                         m_format, m_passthrough);
  if (activation != ActivationResult::SUCCESS)
  {
    CLog::Log(LOGERROR, "AUDIOSINKRECOVERY result=failed reason=activation-failed");
    return false;
  }

  m_targetSelection = successorTarget;
  m_endpointIdentity = successor.identity;
  deviceName = successor.nodeName;

  CLog::Log(LOGWARNING,
            "AUDIOSINKRECOVERY successor oldDevice='{}' newDevice='{}' "
            "newRegistryNodeId={} newSerial='{}'",
            oldDevice, deviceName, successor.registryNodeId,
            successor.objectSerial);
  CLog::Log(LOGWARNING, "AUDIOSINKRECOVERY result=success oldDevice='{}' newDevice='{}'",
            oldDevice, deviceName);
  return true;
}

AESinkTopologyStatus CAESinkPipewire::ProbeTopology()
{
  if (!m_recoveryContextValid || !m_stream)
    return AESinkTopologyStatus::NOT_APPLICABLE;

  if (m_pipewire->IsConnectionLost())
  {
    CLog::Log(LOGWARNING,
              "AUDIOTOPOLOGY probe result=LOST reason=core-lost generation={}",
              m_pipewire->GetConnectionGeneration());
    return AESinkTopologyStatus::LOST;
  }

  auto& loop = m_pipewire->GetThreadLoop();
  PIPEWIRE::CLoopLockGuard lock(loop);
  auto& registry = m_pipewire->GetRegistry();
  auto& nodes = registry.GetNodes();

  bool oldTargetPresent = false;
  std::vector<PipewireEndpointCandidate> candidates;
  candidates.reserve(nodes.size());
  for (const auto& [nodeId, node] : nodes)
  {
    if (!node->HasInfo())
      continue;

    PipewireEndpointCandidate candidate;
    candidate.identity = {
        GetParentAudioDeviceName(registry, node->Get(PW_KEY_DEVICE_ID)),
        node->Get(SPA_KEY_API_ALSA_PATH),
        node->Get(PW_KEY_OBJECT_PATH)};
    candidate.mediaClass = node->Get(PW_KEY_MEDIA_CLASS);
    candidate.nodeName = node->Get(PW_KEY_NODE_NAME);
    candidate.objectId = node->Get(PW_KEY_OBJECT_ID);
    candidate.objectSerial = node->Get(PW_KEY_OBJECT_SERIAL);
    candidate.registryNodeId = nodeId;
    candidate.iec958CodecsPublished = node->HasIEC958Codecs();
    oldTargetPresent |= IsSamePipewireIncarnation(m_targetSelection, candidate);
    candidates.emplace_back(std::move(candidate));
  }

  if (oldTargetPresent)
  {
    CLog::Log(LOGDEBUG, "AUDIOTOPOLOGY probe result=CURRENT");
    return AESinkTopologyStatus::CURRENT;
  }

  const bool parentDevicePresent =
      registry.HasAudioDeviceName(m_endpointIdentity.parentDeviceName);
  const auto resolution = ResolvePipewireEndpoint(m_endpointIdentity, candidates);
  if (resolution.result == PipewireEndpointResolution::AMBIGUOUS)
  {
    CLog::Log(LOGERROR, "AUDIOTOPOLOGY probe result=LOST reason=ambiguous-successor");
    return AESinkTopologyStatus::LOST;
  }

  if (!parentDevicePresent)
  {
    CLog::Log(LOGERROR, "AUDIOTOPOLOGY probe result=LOST reason=parent-device-absent");
    return AESinkTopologyStatus::LOST;
  }

  if (resolution.result == PipewireEndpointResolution::NO_MATCH)
  {
    const auto status = ClassifyPipewireTopology(
        false, true, resolution.result, m_passthrough, false, false);
    CLog::Log(LOGDEBUG,
              "AUDIOTOPOLOGY probe result={} reason=old-incarnation-absent-successor-not-present",
              status == AESinkTopologyStatus::TRANSITIONING ? "TRANSITIONING" : "LOST");
    return status;
  }

  const auto& successor = candidates[resolution.index];
  const auto successorIt = nodes.find(successor.registryNodeId);
  if (successorIt == nodes.end())
    return AESinkTopologyStatus::LOST;

  bool codecMetadataPublished = true;
  bool rawCodecSupported = true;
  if (m_passthrough)
  {
    codecMetadataPublished = successorIt->second->HasIEC958Codecs();
    AEDataTypeList streamTypes;
    for (const auto& codec : successorIt->second->GetIEC958Codecs())
    {
      auto types = PWIEC958CodecToAEStreamInfoDataTypeList(codec);
      streamTypes.insert(streamTypes.end(), types.begin(), types.end());
    }

    const bool supported = SupportsRawFormat(m_requestedRawFormat, streamTypes);
    if (!codecMetadataPublished)
    {
      CLog::Log(LOGDEBUG,
                "AUDIOTOPOLOGY probe result=TRANSITIONING reason=successor-capability-not-ready");
      return AESinkTopologyStatus::TRANSITIONING;
    }
    CLog::Log(supported ? LOGDEBUG : LOGERROR,
              "AUDIOSINKRECOVERY admission raw=true streamType={} result={}",
              static_cast<int>(m_requestedRawFormat.m_streamInfo.m_type),
              supported ? "supported" : "unsupported");
    rawCodecSupported = supported;
  }

  const auto status = ClassifyPipewireTopology(
      false, parentDevicePresent, resolution.result, m_passthrough,
      codecMetadataPublished, rawCodecSupported);
  if (status == AESinkTopologyStatus::LOST && m_passthrough)
  {
    CLog::Log(LOGERROR,
              "AUDIOTOPOLOGY probe result=LOST reason=codec-unsupported");
  }
  else if (status == AESinkTopologyStatus::REPLACED)
  {
    CLog::Log(LOGDEBUG, "AUDIOTOPOLOGY probe result=REPLACED");
  }
  return status;
}

void CAESinkPipewire::Deinitialize()
{
  if (!m_stream)
  {
    m_pipewire.reset();
    return;
  }

  {
    auto& loop = m_pipewire->GetThreadLoop();
    PIPEWIRE::CLoopLockGuard lock(loop);

    if (!m_pipewire->IsConnectionLost())
      m_stream->Flush(false);

    m_stream.reset();
  }

  m_pipewire.reset();
}

double CAESinkPipewire::GetCacheTotal()
{
  return m_latency.count();
}

unsigned int CAESinkPipewire::AddPackets(uint8_t** data,
                                         unsigned int frames_in,
                                         unsigned int offset)
{
  // Legacy callers retain their frame-count API, but PipeWire itself no
  // longer waits for capacity here.  ActiveAE uses the status-bearing API.
  return TryAddPackets(data, frames_in, offset).acceptedFrames;
}

AESinkTransportResult CAESinkPipewire::TryAddPackets(uint8_t** data,
                                                      unsigned int frames,
                                                      unsigned int offset)
{
  if (!m_stream)
    return {AESinkTransportStatus::SINK_GONE, 0};

  if (m_pipewire->IsConnectionLost())
    return {AESinkTransportStatus::SINK_GONE, 0};

  if (m_stream->HasTerminalError())
    return {AESinkTransportStatus::SINK_GONE, 0};

  if (m_stream->GetState() != PW_STREAM_STATE_STREAMING)
    return {AESinkTransportStatus::WOULD_BLOCK, 0};

  if (m_stream->HasRealtimeTransport())
  {
    // A6.5_RT_PIPEWIRE_TRANSPORT
    //
    // ActiveAESink remains policy/authorization producer. This call copies
    // already-realised carrier frames into bounded sink-owned prepared
    // transport. PipeWire's RT callback consumes them at graph cadence.
    //
    // There is no PipeWire loop lock and no callback acknowledgement.
    if (!data ||
        !data[0] ||
        m_format.m_frameSize == 0)
    {
      return {
          AESinkTransportStatus::ERROR,
          0};
    }

    const uint8_t* src =
        data[0] +
        static_cast<size_t>(
            offset) *
            m_format.m_frameSize;

    // A6.5_RT02B2A_PREPARED_SEMANTICS
    //
    // Copying carrier frames into the preallocated SPSC transfers byte
    // ownership to the sink, but it is NOT physical backend acceptance.
    const auto prepared =
        m_stream->WriteRealtimeTransportTracked(
            src,
            frames);

    if (prepared.frames == 0)
    {
      return {
          AESinkTransportStatus::WOULD_BLOCK,
          0};
    }

    AESinkTransportResult result;

    result.status =
        AESinkTransportStatus::PREPARED;

    result.acceptedFrames =
        prepared.frames;

    result.preparedRange.epoch =
        prepared.epoch;

    result.preparedRange.beginFrame =
        prepared.beginFrame;

    result.preparedRange.endFrame =
        prepared.endFrame;

    return result;
  }

  auto& loop =
      m_pipewire->GetThreadLoop();

  PIPEWIRE::CLoopLockGuard lock(loop);

  if (!m_stream->NeedsData())
  {
    return {
        AESinkTransportStatus::WOULD_BLOCK,
        0};
  }

  // PCM compatibility path: one bounded actor-side attempt may fill at most
  // the current PipeWire buffer.
  pw_buffer* buffer =
      m_stream->GetBuffer();

  if (!buffer)
  {
    return {
        AESinkTransportStatus::WOULD_BLOCK,
        0};
  }

  spa_buffer* spaBuffer =
      buffer->buffer;

  spa_data* spaData =
      &spaBuffer->datas[0];

  const unsigned int maxFrames =
      spaData->maxsize /
      m_format.m_frameSize;

  if (maxFrames == 0)
  {
    CLog::Log(
        LOGERROR,
        "CAESinkPipewire::{} - stream buffer cannot hold one audio frame",
        __FUNCTION__);

    return {
        AESinkTransportStatus::ERROR,
        0};
  }

  const unsigned int requested =
      buffer->requested
          ? buffer->requested
          : frames;

  const unsigned int target =
      std::min(
          requested,
          maxFrames);

  if (buffer->size >= target)
  {
    return {
        AESinkTransportStatus::WOULD_BLOCK,
        0};
  }

  const unsigned int accepted =
      std::min(
          frames,
          static_cast<unsigned int>(
              target -
              buffer->size));

  if (accepted == 0)
  {
    return {
        AESinkTransportStatus::WOULD_BLOCK,
        0};
  }

  const size_t length =
      accepted *
      m_format.m_frameSize;

  void* dst =
      static_cast<uint8_t*>(
          spaData->data) +
      buffer->size *
          m_format.m_frameSize;

  void* src =
      data[0] +
      offset *
          m_format.m_frameSize;

  std::memcpy(
      dst,
      src,
      length);

  buffer->size += accepted;

  if (buffer->size >= target)
  {
    spaData->chunk->offset = 0;
    spaData->chunk->stride =
        m_format.m_frameSize;

    spaData->chunk->size =
        buffer->size *
        m_format.m_frameSize;

    m_stream->QueueBuffer();
  }

  return {
      accepted == frames
          ? AESinkTransportStatus::ACCEPTED
          : AESinkTransportStatus::PARTIAL,
      accepted};
}

AESinkPhysicalCursor CAESinkPipewire::GetPhysicalCursor() const
{
  if (!m_stream ||
      !m_stream->HasRealtimeTransport())
  {
    return {};
  }

  const auto cursor =
      m_stream->GetRealtimePhysicalCursor();

  return {
      cursor.epoch,
      cursor.submittedThroughFrame};
}

void CAESinkPipewire::SetTransportWakeup(CEvent* wakeup)
{
  m_transportWakeup = wakeup;
  if (m_stream)
    m_stream->SetTransportWakeup(wakeup);
}

// A6.5_RT02B2B3_PHYSICAL_FRONTIER
void CAESinkPipewire::GetDelay(AEDelayStatus& status)
{
  GetDelayInternal(
      status,
      true,
      nullptr);
}

AESinkPhysicalTiming CAESinkPipewire::GetPhysicalTiming()
{
  AESinkPhysicalTiming timing;

  // The stream qualifies cursor and physical-only delay against RT submission.
  GetDelayInternal(
      timing.delay,
      false,
      &timing.cursor);

  return timing;
}

void CAESinkPipewire::GetDelayInternal(
    AEDelayStatus& status,
    bool includePrepared,
    AESinkPhysicalCursor* physicalCursor)
{
  // A6_DELAY_STATUS_VALIDITY
  //
  // Every query begins with NO TIMING FACT.
  // SetDelay() below is the sole publication point.
  status.Invalidate();

  if (!m_stream)
    return;

  if (m_pipewire->IsConnectionLost())
    return;

  auto& loop = m_pipewire->GetThreadLoop();

  PIPEWIRE::CLoopLockGuard lock(loop);

  if (m_stream->GetState() != PW_STREAM_STATE_STREAMING)
    return;

  // The main-loop lock does not serialize the RT callback. Obtain the
  // receipt and timing through one submission-qualified stream observation.
  if (physicalCursor && !m_stream->HasRealtimeTransport())
    return;

  PIPEWIRE::PipewirePhysicalCursor cursor{};
  pw_time time{};
  uint64_t preparedFrames = 0;
  const int timeResult = m_stream->GetTime(
      time, physicalCursor ? &cursor : nullptr, includePrepared ? &preparedFrames : nullptr);

  // Receipt progress is independent of delay qualification. A rejected
  // timing sample must not erase already accepted physical media.
  if (physicalCursor)
  {
    physicalCursor->epoch = cursor.epoch;
    physicalCursor->submittedThroughFrame = cursor.submittedThroughFrame;
    if (!physicalCursor->IsValid())
      return;
  }

  if (timeResult < 0)
    return;

  if (m_format.m_sampleRate == 0 ||
      time.rate.num == 0 ||
      time.rate.denom == 0)
  {
    CLog::Log(
        LOGDEBUG,
        "AUDIOFRONTIER pipewire-delay-unavailable "
        "reason=invalid-rate sampleRate={} rate={}/{}",
        m_format.m_sampleRate,
        time.rate.num,
        time.rate.denom);

    return;
  }

  // A6_PIPEWIRE_WRAPPED_FRAME_VALIDITY
  //
  // PipeWire exposes queued/buffered as uint64_t, but upstream stream
  // position accounting passes queued through a signed int64_t before
  // publishing it into pw_time. A negative signed value therefore appears
  // in the upper half of uint64_t after conversion.
  //
  // Such a value cannot represent authoritative playback inventory.
  constexpr uint64_t MAX_SIGNED_FRAME_VALUE =
      static_cast<uint64_t>(
          std::numeric_limits<int64_t>::max());

  if (time.buffered > MAX_SIGNED_FRAME_VALUE ||
      time.queued > MAX_SIGNED_FRAME_VALUE)
  {
    CLog::Log(
        LOGDEBUG,
        "AUDIOFRONTIER pipewire-delay-unavailable "
        "reason=wrapped-frame-field buffered={} queued={}",
        time.buffered,
        time.queued);

    return;
  }

  // The two stream-domain terms must also be representable together
  // without crossing the signed accounting boundary.
  if (time.buffered >
      MAX_SIGNED_FRAME_VALUE - time.queued)
  {
    CLog::Log(
        LOGDEBUG,
        "AUDIOFRONTIER pipewire-delay-unavailable "
        "reason=wrapped-frame-sum buffered={} queued={}",
        time.buffered,
        time.queued);

    return;
  }

  const uint64_t nowNsec =
      m_stream->GetNsec();

  if (time.now <= 0 ||
      nowNsec < static_cast<uint64_t>(time.now))
  {
    CLog::Log(
        LOGDEBUG,
        "AUDIOFRONTIER pipewire-delay-unavailable "
        "reason=invalid-clock nowNsec={} snapshotNow={}",
        nowNsec,
        time.now);

    return;
  }

  pw_buffer* buffer =
      m_stream->PeekBuffer();

  if (buffer)
  {
    if (buffer->size >
        MAX_SIGNED_FRAME_VALUE - time.queued)
    {
      CLog::Log(
          LOGDEBUG,
          "AUDIOFRONTIER pipewire-delay-unavailable "
          "reason=wrapped-local-queue queued={} localBuffer={}",
          time.queued,
          buffer->size);

      return;
    }

    time.queued += buffer->size;

    // Keep this assertion explicit even though the guarded addition above
    // already guarantees it. This is the final publication boundary.
    if (time.queued > MAX_SIGNED_FRAME_VALUE)
    {
      CLog::Log(
          LOGDEBUG,
          "AUDIOFRONTIER pipewire-delay-unavailable "
          "reason=wrapped-post-local queued={}",
          time.queued);

      return;
    }
  }

  // A6.5_RT02B2B3_PHYSICAL_FRONTIER
  //
  // Ordinary GetDelay() includes PREPARED SPSC inventory so general Kodi
  // buffering/accounting does not move early merely because caller ownership
  // transferred to the sink.
  //
  // Physical frontier timing deliberately excludes that inventory: its
  // acceptedEndPts is anchored at the physical cursor, so only graph/backend
  // inventory may be subtracted from that accepted physical head.
  if (includePrepared)
  {
    if (preparedFrames >
        MAX_SIGNED_FRAME_VALUE -
            time.queued)
    {
      CLog::Log(
          LOGDEBUG,
          "AUDIOFRONTIER pipewire-delay-unavailable "
          "reason=wrapped-prepared-queue queued={} prepared={}",
          time.queued,
          preparedFrames);

      return;
    }

    time.queued +=
        preparedFrames;
  }

  const std::chrono::duration<double, std::ratio<1>> delay =
      PWTimeToAEDelay(
          time,
          m_format.m_sampleRate,
          nowNsec);

  if (!std::isfinite(delay.count()) ||
      delay.count() < 0.0)
  {
    CLog::Log(
        LOGDEBUG,
        "AUDIOFRONTIER pipewire-delay-unavailable "
        "reason=invalid-result delay={}",
        delay.count());

    return;
  }

  status.SetDelay(delay.count());

  if (includePrepared &&
      m_stream->HasRealtimeTransport())
  {
    const auto rtStats =
        m_stream->GetRealtimeStats();

    // Never log from RT Process(). Sample cumulative counters here at low
    // frequency so runtime qualification can prove physical graph cadence
    // without perturbing that callback.
    if (rtStats.processCallbacks >=
        m_lastRtStatsLogCallbacks + 64)
    {
      m_lastRtStatsLogCallbacks =
          rtStats.processCallbacks;

      if (rtStats.underruns != m_lastRecordedUnderruns)
      {
        m_lastRecordedUnderruns = rtStats.underruns;
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::AUDIO_CLOCK,
            KODI::UTILS::FlightEvent::STATE,
            1,
            static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_BACKEND_UNDERRUN),
            {rtStats.processCallbacks, rtStats.submittedFrames, rtStats.underruns,
             preparedFrames, m_format.m_sampleRate,
             static_cast<uint64_t>(m_passthrough), 0, 0, 0, 0, 0, 0});
      }

      CLog::Log(
          LOGDEBUG,
          "A6RT transport callbacks={} submittedFrames={} "
          "underruns={} preparedFrames={} sampleRate={}",
          rtStats.processCallbacks,
          rtStats.submittedFrames,
          rtStats.underruns,
          preparedFrames,
          m_format.m_sampleRate);
    }
  }
}

// A6_PHYSICAL_DISCARD
bool CAESinkPipewire::Discard()
{
  if (!m_stream)
    return true;

  if (m_pipewire->IsConnectionLost())
    return true;

  auto& loop = m_pipewire->GetThreadLoop();

  PIPEWIRE::CLoopLockGuard lock(loop);

  const int ret = m_stream->DiscardQueued();
  if (ret < 0)
  {
    CLog::Log(
        LOGERROR,
        "CAESinkPipewire::{} - non-draining physical discard failed: {}",
        __FUNCTION__,
        spa_strerror(ret));

    return false;
  }

  return true;
}

void CAESinkPipewire::Drain()
{
  if (!m_stream || m_pipewire->IsConnectionLost())
    return;

  auto& loop = m_pipewire->GetThreadLoop();

  PIPEWIRE::CLoopLockGuard lock(loop);

  m_stream->Flush(true);

  int ret = loop.Wait(1s);
  if (ret == -ETIMEDOUT)
  {
    CLog::Log(LOGDEBUG, "CAESinkPipewire::{} - wait timed out, already drained?", __FUNCTION__);
  }
}
