/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

#include "cores/AudioEngine/Interfaces/AEStreamLifecycle.h"

#include "ActiveAESink.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Interfaces/AESound.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "guilib/DispResource.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"

#include <chrono>
#include <list>
#include <memory>
#include <optional>
#include <queue>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// ffmpeg
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

class IAESink;
class IAEEncoder;

namespace ActiveAE
{

constexpr std::chrono::milliseconds SINK_CONFIGURE_REPLY_TIMEOUT{7000};
constexpr std::chrono::milliseconds STREAM_CREATE_REPLY_TIMEOUT{10000};

class CActiveAESound;
class CActiveAEStream;
class CActiveAESettings;

struct AudioSettings
{
  std::string device;
  std::string driver;
  std::string passthroughdevice;
  int channels;
  bool ac3passthrough;
  bool ac3transcode;
  bool eac3passthrough;
  bool dtspassthrough;
  bool truehdpassthrough;
  bool dtshdpassthrough;
  bool usesdtscorefallback;
  bool stereoupmix;
  bool normalizelevels;
  bool passthrough;
  int config;
  int guisoundmode;
  unsigned int samplerate;
  AEQuality resampleQuality;
  double atempoThreshold;
  bool streamNoise;
  int silenceTimeoutMinutes;
  float mixSubLevel;
  bool lowLatencyMode;
};

bool IsPassthroughStreamEnabled(const AudioSettings& settings,
                                CAEStreamInfo::DataType streamType);
std::optional<CAEStreamInfo::DataType> ResolveTranscodePassthroughType(
    const AERawCapability& eac3Capability, const AERawCapability& ac3Capability);

struct SinkOutputContract
{
  std::string driver;
  std::string device;
  AEDataFormat dataFormat{AE_FMT_INVALID};
  CAEStreamInfo::DataType streamType{CAEStreamInfo::STREAM_TYPE_NULL};

  bool operator==(const SinkOutputContract& other) const
  {
    return driver == other.driver && device == other.device && dataFormat == other.dataFormat &&
           streamType == other.streamType;
  }
  bool operator!=(const SinkOutputContract& other) const { return !(*this == other); }
};

enum class TopologyChangeScope
{
  NONE,
  DEVICE_COUNT,
  FULL_DEVICE_CHANGE,
};

TopologyChangeScope MergeTopologyChangeScope(TopologyChangeScope current,
                                             TopologyChangeScope incoming);

bool ShouldStartTopologyArbitrationForDeviceCount(bool topologyArbitrationActive,
                                                   bool currentDeviceExists);

std::uint64_t AllocateTopologyArbitrationId(std::uint64_t& nextId);

struct TopologyArbitration
{
  std::uint64_t transactionId{0};
  TopologyChangeScope scope{TopologyChangeScope::NONE};
  bool probeInFlight{false};
  bool reprobeRequested{false};
};

bool IsTopologyResultForArbitration(const TopologyArbitration& arbitration,
                                    const SinkTopologyResult& result);
bool NoteTopologyArbitrationEvent(TopologyArbitration& arbitration,
                                  TopologyChangeScope scope);
bool ConsumeTopologyTransition(TopologyArbitration& arbitration);

SinkOutputContract MakeSinkOutputContract(const AEAudioFormat& format,
                                          const std::string& device);
void NormalizeStreamOutputContract(AEAudioFormat& format);

float CalculateStreamWorkingTarget(bool streamResampling,
                                   bool transcode,
                                   const AEAudioFormat& encoderFormat);

bool IsRejectedPassthroughContract(
    const std::vector<SinkOutputContract>& rejectedContracts,
    const SinkOutputContract& contract);
bool RememberRejectedPassthroughContract(
    std::vector<SinkOutputContract>& rejectedContracts,
    const SinkOutputContract& contract);
void ClearRejectedPassthroughContracts(
    std::vector<SinkOutputContract>& rejectedContracts);

enum class ProvisionalStreamResolution
{
  COMMITTED,
  ROLLED_BACK,
  ROLLBACK_FAILED,
};

[[nodiscard]] inline bool TakePendingReconfigure(bool& pending) noexcept
{
  if (!pending)
    return false;

  pending = false;
  return true;
}

ProvisionalStreamResolution ResolveProvisionalStream(bool activationSucceeded,
                                                     bool rollbackSucceeded);

class CActiveAEControlProtocol : public Protocol
{
public:
  CActiveAEControlProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    INIT = 0,
    RECONFIGURE,
    SUSPEND,
    DEVICECHANGE,
    DEFAULTDEVICECHANGE,
    DEVICECOUNTCHANGE,
    MUTE,
    VOLUME,
    PAUSESTREAM,
    RESUMESTREAM,
    FLUSHSTREAM,
    STREAMRGAIN,
    STREAMVOLUME,
    STREAMAMP,
    STREAMRESAMPLERATIO,
    STREAMRESAMPLEMODE,
    STREAMFADE,
    STREAMFFMPEGINFO,
    STOPSOUND,
    GETSTATE,
    DISPLAYLOST,
    DISPLAYRESET,
    APPFOCUSED,
    KEEPCONFIG,
    YIELDDEVICE,
    TIMEOUT,
  };
  enum InSignal
  {
    ACC,
    ERR,
    STATS,
  };
};

class CActiveAEDataProtocol : public Protocol
{
public:
  CActiveAEDataProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    NEWSOUND = 0,
    PLAYSOUND,
    FREESOUND,
    NEWSTREAM,
    FREESTREAM,
    STREAMSAMPLE,
    DRAINSTREAM,
  };
  enum InSignal
  {
    ACC,
    ERR,
    STREAMBUFFER,
    STREAMDRAINED,
  };
};

struct MsgStreamNew
{
  AEAudioFormat format;
  unsigned int options;
  IAEClockCallback *clock;
  AEStreamLifecycleRequest lifecycleRequest;
};

struct MsgStreamFree
{
  CActiveAEStream *stream;
  bool finish; // if true switch back to gui sound mode
};

struct MsgStreamSample
{
  CSampleBuffer *buffer;
  CActiveAEStream *stream;
};

struct MsgStreamParameter
{
  CActiveAEStream *stream;
  union
  {
    float float_par;
    double double_par;
    int int_par;
  } parameter;
};

struct MsgStreamFade
{
  CActiveAEStream *stream;
  float from;
  float target;
  unsigned int millis;
};

struct MsgStreamFFmpegInfo
{
  CActiveAEStream *stream;
  int profile;
  enum AVMatrixEncoding matrix_encoding;
  enum AVAudioServiceType audio_service_type;
};

bool ControlMessageReferencesStream(const Message& message, const CActiveAEStream* stream);
bool DataMessageReferencesStream(const Message& message, const CActiveAEStream* stream);

// A6.6_03A3B1_STATS_TIMELINE
//
// CEngineStats owns presentation authority while the exact downstream
// physical-projection representation remains defined in AudioTransport.h.
enum class AudioPresentationProjection : std::uint8_t;
struct PhysicalAudioReceipt;
class PostPhysicalPresentationTimeline;

class CEngineStats
{
public:
  // A6_C1_PRESENTATION_FRONTIER
  //
  // A backend-qualified MEDIA tail.
  //
  // acceptedEndPtsMs is the logical media PTS at the end of the
  // physically accepted IEC-carrier prefix.
  //
  // physicalDelay is copied at the same post-backend observation and
  // continues to decay using AEDelayStatus::GetDelay().
  struct AudioPresentationFrontier
  {
    bool valid{false};

    std::uint64_t streamId{0};
    std::uint64_t generation{0};
    std::uint64_t sequence{0};

    // Source-MEDIA lineage is intentionally independent of the concrete
    // ActiveAE transport submission sequence above.
    AudioSourceOrdinalSpan sourceSpan{};
    // Exact source-history authority for the same retained head-owning span.
    // This is a resolution capability, not a second lifetime authority.
    std::shared_ptr<AudioSubmissionAuthority> sourceAuthority;

    std::shared_ptr<const PhysicalOutputRealization> outputRealization;
    bool iecPacked{false};

    double acceptedEndPtsMs{0.0};
    AEDelayStatus physicalDelay{};

    // A6.6_03A3B1_STATS_TIMELINE
    AudioPresentationProjection projection{};

    // Filled by the 03A3B3 frontier-read cutover.
    // Until then existing frontier behavior remains unchanged.
    double presentationHeadPtsMs{0.0};

    unsigned int acceptedCarrierFrames{0};
    unsigned int totalCarrierFrames{0};
    unsigned int carrierRate{0};

    double sourceDurationMs{0.0};
  };

  void Reset(unsigned int sampleRate, bool pcm);
  void InvalidateSink();

  // A6_DELAY_STATUS_VALIDITY
  void InvalidateSinkDelay();

  // Retire the dynamic physical facts of a replaced sink incarnation while
  // preserving any receiver-owned discard barrier already in effect.
  void RetirePhysicalSinkDomain();

  // A6_C1_PRESENTATION_FRONTIER_API
  //
  // Non-media physical output contaminates the MEDIA timeline mapping.
  // Subsequent MEDIA carrier duration is observed until FIFO geometry
  // proves the contaminant is behind the presentation head.
  //
  // A discontinuity waits for the receiver-owned physical DISCARD before
  // allowing a new frontier to become authoritative.
  void ConfirmAudioPresentationDiscard(bool discarded);

  void ObserveAudioPresentationNonMedia();

  void ObserveAudioPresentationPhysicalProgress(
      double acceptedDurationMs,
      const AEDelayStatus& physicalDelay);

  // A6.6_03A3B1_STATS_TIMELINE
  bool ObserveAudioPresentationPhysicalReceipt(
      const PhysicalAudioReceipt& receipt);

  void ClearAudioPresentationPhysicalHistory();

  bool PublishAudioPresentationFrontier(
      const AudioPresentationFrontier& frontier);

  bool GetAudioPresentationFrontier(
      AudioPresentationFrontier& frontier);

  bool GetAudioPresentationInfo(
      KODI::AUDIO::AudioPresentationInfo& info);

  // Resolve source provenance only through the exact authority and span
  // carried by one current presentation frontier.
  std::optional<QualifiedAudioSource> ResolvePresentedAudioSource(
      const AudioPresentationFrontier& frontier) const;

  // Retire sink-buffer accounting for a carrier which was destroyed by an
  // out-of-band sink-domain transition. This intentionally does not publish
  // timing or presentation authority.
  void RetireSinkSamples(int samples);

  void UpdateSinkDelay(const AEDelayStatus& status, int samples);
  void AddSamples(int samples, const std::list<CActiveAEStream*>& streams);
  void GetDelay(AEDelayStatus& status);
  void AddStream(unsigned int streamid);
  void RemoveStream(unsigned int streamid);
  void UpdateStream(CActiveAEStream *stream);
  void GetDelay(AEDelayStatus& status, CActiveAEStream *stream);
  void GetSyncInfo(CAESyncInfo& info, CActiveAEStream *stream);
  float GetCacheTime(CActiveAEStream *stream);
  float GetCacheTotal();
  float GetMaxDelay() const;
  float GetWaterLevel();
  void SetSuspended(bool state);
  void SetCurrentSinkFormat(const AEAudioFormat& SinkFormat);
  void SetSinkCacheTotal(float time) { m_sinkCacheTotal = time; }
  void SetSinkLatency(float time) { m_sinkLatency = time; }
  void SetSinkNeedIec(bool needIEC) { m_sinkNeedIecPack = needIEC; }
  bool IsSuspended();
  AEAudioFormat GetCurrentSinkFormat();

private:
  enum class PresentedAudioSourceResolutionStatus
  {
    UNAVAILABLE,
    RESOLVED,
    REVOKED,
  };

  struct PresentedAudioSourceResolution
  {
    PresentedAudioSourceResolutionStatus status{
        PresentedAudioSourceResolutionStatus::UNAVAILABLE};
    std::optional<QualifiedAudioSource> source;
  };

  struct AudioPresentationForensicState
  {
    bool frontierValid{false};
    std::uint64_t streamId{0};
    std::uint64_t generation{0};
    AudioPresentationProjection projection{AudioPresentationProjection::NONE};
    bool sourceSpanValid{false};
    bool sourceAuthorityPresent{false};
    std::uint64_t authorityGeneration{0};
    PresentedAudioSourceResolutionStatus resolution{
        PresentedAudioSourceResolutionStatus::UNAVAILABLE};
    bool sourcePresent{false};
    bool outputRealizationPresent{false};
    bool outputPresent{false};
    bool iecPacked{false};
    bool timelinePresent{false};
    bool timelineEmpty{true};
    std::uint64_t timelineStreamId{0};
    std::uint64_t timelineGeneration{0};
    bool operator==(const AudioPresentationForensicState&) const = default;
  };

  struct AudioTimelineAppendForensicState
  {
    PostPhysicalPresentationTimeline::AppendFailure failure{
        PostPhysicalPresentationTimeline::AppendFailure::NONE};
    bool timelineEmpty{true};
    std::uint64_t streamId{0};
    std::uint64_t generation{0};
    bool operator==(const AudioTimelineAppendForensicState&) const = default;
  };

  // Caller holds m_lock.
  bool GetAudioPresentationFrontierLocked(
      AudioPresentationFrontier& frontier);

  // Caller holds m_lock.
  PresentedAudioSourceResolution ResolvePresentedAudioSourceLocked(
      const AudioPresentationFrontier& frontier) const;

  std::optional<AudioPresentationForensicState> m_audioPresentationForensicState;
  std::optional<AudioTimelineAppendForensicState> m_audioTimelineAppendForensicState;

  void ClearAudioPresentationPhysicalHistoryLocked();

protected:
  float m_sinkCacheTotal;
  float m_sinkLatency;
  int m_bufferedSamples;
  unsigned int m_sinkSampleRate;
  AEDelayStatus m_sinkDelay;

  // A6_C1_PRESENTATION_FRONTIER_STATE
  AudioPresentationFrontier m_audioPresentationFrontier{};

  // A6.6_03A3B1_STATS_TIMELINE
  //
  // Retained downstream-of-PHYSICAL presentation history.
  std::shared_ptr<PostPhysicalPresentationTimeline>
      m_audioPresentationTimeline;

  bool m_audioPresentationContaminated{false};

  double m_audioPresentationPhysicalAfterContaminationMs{0.0};

  // Set synchronously by discontinuity invalidation and cleared only
  // after receiver-owned sink DISCARD reports success.
  bool m_audioPresentationAwaitingDiscard{false};

  bool m_suspended;
  AEAudioFormat m_sinkFormat;
  bool m_sinkAvailable{false};
  bool m_pcmOutput;
  bool m_sinkNeedIecPack{false};
  mutable CCriticalSection m_lock;
  struct StreamStats
  {
    unsigned int m_streamId;
    double m_bufferedTime;
    double m_resampleRatio;
    double m_syncError;
    unsigned int m_errorTime;
    CAESyncInfo::AESyncState m_syncState;
  };
  std::vector<StreamStats> m_streamStats;
};

class CActiveAE : public IAE, public IDispResource, private CThread
{
protected:
  friend class CActiveAESound;
  friend class CActiveAEStream;
  friend class CSoundPacket;
  friend class CActiveAEBufferPoolResample;

public:
  CActiveAE();
  ~CActiveAE() override;
  void Start() override;
  void Shutdown() override;
  bool Suspend() override;
  bool Resume() override;
  bool IsSuspended() override;
  bool YieldDevice() override;
  bool ReclaimDevice() override;
  void OnSettingsChange();
  uint64_t BeginPassthroughSettingsChange() override;

  float GetVolume() override;
  void SetVolume(const float volume) override;
  void SetMute(const bool enabled) override;
  bool IsMuted() override;

  /* returns a new stream for data in the specified format */
  IAE::StreamPtr MakeStream(AEAudioFormat& audioFormat,
                            unsigned int options = 0,
                            IAEClockCallback* clock = NULL) override;

  IAE::StreamPtr MakeStreamWithLifecycle(
      AEAudioFormat& audioFormat,
      unsigned int options,
      IAEClockCallback* clock,
      const AEStreamLifecycleRequest& lifecycleRequest) override;

  /* returns a new sound object */
  IAE::SoundPtr MakeSound(const std::string& file) override;

  void EnumerateOutputDevices(AEDeviceList &devices, bool passthrough) override;
  bool SupportsRaw(AEAudioFormat &format) override;
  AERawCapability GetRawCapability(AEAudioFormat& format) override;
  bool SupportsSilenceTimeout() override;
  bool UsesDtsCoreFallback() override;
  bool HasStereoAudioChannelCount() override;
  bool HasHDAudioChannelCount() override;
  bool SupportsQualityLevel(enum AEQuality level) override;
  bool IsSettingVisible(const std::string &settingId) override;
  void KeepConfiguration(unsigned int millis) override;
  void DeviceChange() override;
  void DefaultDeviceChange() override;
  void DeviceCountChange(const std::string& driver) override;
  bool GetCurrentSinkFormat(AEAudioFormat &SinkFormat) override;
  bool GetAudioPresentationInfo(
      KODI::AUDIO::AudioPresentationInfo& info) override;

  void RegisterAudioCallback(IAudioCallback* pCallback) override;
  void UnregisterAudioCallback(IAudioCallback* pCallback) override;

  void OnLostDisplay() override;
  void OnResetDisplay() override;
  void OnAppFocusChange(bool focus) override;

private:
  bool FreeStream(IAEStream* stream, bool finish) override;
  void FreeSound(IAESound* sound) override;

protected:
  IAE::SoundPtr PublishSound(std::shared_ptr<CActiveAESound> sound);
  void PlaySound(CActiveAESound *sound);
  static uint8_t **AllocSoundSample(SampleConfig &config, int &samples, int &bytes_per_sample, int &planes, int &linesize);
  static void FreeSoundSample(uint8_t **data);
  void GetDelay(AEDelayStatus& status, CActiveAEStream *stream) { m_stats.GetDelay(status, stream); }
  void GetSyncInfo(CAESyncInfo& info, CActiveAEStream *stream) { m_stats.GetSyncInfo(info, stream); }
  float GetCacheTime(CActiveAEStream *stream) { return m_stats.GetCacheTime(stream); }
  float GetCacheTotal() { return m_stats.GetCacheTotal(); }
  float GetMaxDelay() { return m_stats.GetMaxDelay(); }
  void FlushStream(CActiveAEStream *stream);
  void PauseStream(CActiveAEStream *stream, bool pause);
  void StopSound(CActiveAESound *sound);
  void SetStreamAmplification(CActiveAEStream *stream, float amplify);
  void SetStreamReplaygain(CActiveAEStream *stream, float rgain);
  void SetStreamVolume(CActiveAEStream *stream, float volume);
  void SetStreamResampleRatio(CActiveAEStream *stream, double ratio);
  void SetStreamResampleMode(CActiveAEStream *stream, int mode);
  void SetStreamFFmpegInfo(CActiveAEStream *stream, int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type);
  void SetStreamFade(CActiveAEStream *stream, float from, float target, unsigned int millis);

protected:
  void Process() override;
  void StateMachine(int signal, Protocol *port, Message *msg);
  bool InitSink(
      const AEStreamLifecycleRequest* lifecycleRequest = nullptr);
  bool SendYieldDevice(bool yield);
  void DrainSink();
  void UnconfigureSink();
  void Dispose();
  void LoadSettings();
  uint64_t InvalidatePassthroughCapability();
  void PublishPassthroughCapability(uint64_t requestedGeneration);
  void RejectPassthroughContract(const SinkOutputContract& contract);
  void ValidateOutputDevices(bool saveChanges);
  void HandleDeviceCountChange(const std::string& driver, bool defaultDeviceChanged);
  bool NeedReconfigureBuffers();
  bool NeedReconfigureSink();
  void ApplySettingsToFormat(AEAudioFormat& format,
                             const AudioSettings& settings,
                             int* mode = NULL);
  void Configure(
      AEAudioFormat* desiredFmt = NULL,
      const AEStreamLifecycleRequest* lifecycleRequest = nullptr);
  bool RollbackProvisionalStream(CActiveAEStream* stream);
  AEAudioFormat GetInputFormat(AEAudioFormat *desiredFmt = NULL);
  CActiveAEStream* CreateStream(MsgStreamNew *streamMsg);

  IAE::StreamPtr MakeStreamInternal(
      AEAudioFormat& audioFormat,
      unsigned int options,
      IAEClockCallback* clock,
      const AEStreamLifecycleRequest& lifecycleRequest);
  void PurgeMessagesForStream(CActiveAEStream* stream);
  void DiscardStream(CActiveAEStream *stream);
  void SFlushStream(CActiveAEStream *stream);
  void FlushEngine();
  void FlushEngine(bool pcm);
  void ClearDiscardedBuffers();
  void SStopSound(CActiveAESound *sound);
  void DiscardSound(CActiveAESound *sound);
  void ChangeResamplers();
  void ConfigureDemandDrivenBuffering();
  void StartTopologyArbitration(TopologyChangeScope scope);
  void SendTopologyProbe(std::uint64_t transactionId, const char* trigger);
  void HandleTopologyResult(const SinkTopologyResult& result);
  void FallbackTopologyChange(TopologyChangeScope scope);

  bool RunStages();
  bool HasWork();
  CSampleBuffer* SyncStream(CActiveAEStream *stream);

  void ResampleSounds();
  bool ResampleSound(CActiveAESound *sound);
  void MixSounds(CSoundPacket &dstSample);
  void Deamplify(CSoundPacket &dstSample);

  bool CompareFormat(const AEAudioFormat& lhs, const AEAudioFormat& rhs);

  CEvent m_inMsgEvent;
  CEvent m_outMsgEvent;
  CActiveAEControlProtocol m_controlPort;
  CActiveAEDataProtocol m_dataPort;
  int m_state;
  bool m_bStateMachineSelfTrigger;
  std::chrono::milliseconds m_extTimeout;
  bool m_extError;
  unsigned int m_extErrorRetries{0};
  bool m_extDrain;
  XbmcThreads::EndTime<> m_extDrainTimer;
  std::chrono::milliseconds m_extKeepConfig;
  bool m_extDeferData;
  bool m_reconfigurePending{false};
  std::queue<time_t> m_extLastDeviceChange;
  std::optional<TopologyArbitration> m_topologyArbitration;
  std::uint64_t m_nextTopologyArbitrationId{1};
  bool m_extSuspended = false;
  bool m_isWinSysReg = false;

  enum
  {
    MODE_RAW,
    MODE_TRANSCODE,
    MODE_PCM
  }m_mode;

  CActiveAESink m_sink;
  AEAudioFormat m_sinkFormat;
  AEAudioFormat m_sinkRequestFormat;
  AEAudioFormat m_encoderFormat;
  AEAudioFormat m_internalFormat;
  AEAudioFormat m_inputFormat;
  AudioSettings m_settings;
  CCriticalSection m_passthroughCapabilityLock;
  AudioSettings m_passthroughCapabilitySettings;
  bool m_passthroughCapabilityCurrent{false};
  uint64_t m_passthroughCapabilityGeneration{0};
  uint64_t m_passthroughCapabilityPublishedGeneration{0};
  std::vector<SinkOutputContract> m_rejectedPassthroughContracts;
  CEngineStats m_stats;
  IAEEncoder *m_encoder;
  std::string m_currDevice;
  std::optional<SinkOutputContract> m_activeSinkContract;
  uint64_t m_sinkRequestId{0};
  std::string m_openedDevice;
  std::string m_openedDriver;
  bool m_currentDeviceFollowsDefault{false};
  std::unique_ptr<CActiveAESettings> m_settingsHandler;

  // buffers
  std::unique_ptr<CActiveAEBufferPoolResample> m_sinkBuffers;
  std::unique_ptr<CActiveAEBufferPoolResample> m_vizBuffers;
  std::unique_ptr<CActiveAEBufferPool> m_vizBuffersInput;
  std::unique_ptr<CActiveAEBufferPool>
      m_silenceBuffers; // needed to drive gui sounds if we have no streams
  std::unique_ptr<CActiveAEBufferPool> m_encoderBuffers;

  // streams
  std::list<CActiveAEStream*> m_streams;
  std::list<std::unique_ptr<CActiveAEBufferPool>> m_discardBufferPools;
  unsigned int m_streamIdGen;

  // gui sounds
  // Client ownership and message admission share a lock.
  // Actor-owned registration and playback state remain
  // confined to the engine thread until it has joined.
  CCriticalSection m_soundClientLock;
  bool m_soundAdmissionOpen{true};
  std::unordered_map<IAESound*, std::shared_ptr<CActiveAESound>> m_soundClients;

  struct SoundState
  {
    std::shared_ptr<CActiveAESound> sound;
    int samples_played;
  };
  std::list<SoundState> m_sounds_playing;
  std::vector<std::shared_ptr<CActiveAESound>> m_sounds;

  float m_volume; // volume on a 0..1 scale corresponding to a proportion along the dB scale
  float m_volumeScaled; // multiplier to scale samples in order to achieve the volume specified in m_volume
  bool m_muted;
  bool m_sinkHasVolume;

  // viz
  std::vector<IAudioCallback*> m_audioCallback;
  bool m_vizInitialized;
  CCriticalSection m_vizLock;

  // polled via the interface
  float m_aeVolume;
  bool m_aeMuted;
  bool m_aeGUISoundForce;

  float m_targetBufferLevel{0.0f};
  float m_initialTargetBufferLevel{0.0f};
};
};
