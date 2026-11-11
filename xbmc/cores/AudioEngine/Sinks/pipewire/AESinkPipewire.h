/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AESink.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireStream.h"
#include "cores/AudioEngine/Utils/AEDeviceInfo.h"
#include "threads/Event.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace KODI
{
namespace PIPEWIRE
{
class CPipewireStream;
class CPipewire;
struct PipewireTarget;
}
} // namespace KODI

namespace AE
{
struct AESinkCreateResult;

namespace SINK
{

// An explicit PipeWire endpoint must advertise the requested IEC958 codec.
// The codec capability is independent of PCM speaker topology; HBR carrier
// lane geometry is Kodi's internal IEC61937 transport detail.
enum class PipewireRawFormatAdmission
{
  SUPPORTED,
  STREAM_TYPE_UNADVERTISED,
};

struct PipewireEndpointIdentity
{
  // Parent Audio/Device device.name is the durable physical-device identity.
  // The child PW_KEY_DEVICE_ID is only the current live-graph lookup key used
  // to obtain this name; it is not persisted or compared across sessions.
  std::string parentDeviceName;

  // Physical ALSA route within that parent device. This is the route portion
  // of the durable physical endpoint identity.
  std::string alsaPath;

  // Child-node facts retained for diagnostics and bounded legacy fallback.
  std::string objectPath;
};

struct PipewireEndpointCandidate
{
  PipewireEndpointIdentity identity;
  std::string mediaClass;
  std::string nodeName;
  std::string objectId;
  std::string objectSerial;
  uint32_t registryNodeId{0};
  bool iec958CodecsPublished{false};
};

enum class PipewireEndpointResolution
{
  NO_MATCH,
  UNIQUE_MATCH,
  AMBIGUOUS,
};

struct PipewireEndpointResolutionResult
{
  PipewireEndpointResolution result{PipewireEndpointResolution::NO_MATCH};
  std::size_t index{0};
};

PipewireEndpointResolutionResult ResolvePipewireEndpoint(
    const PipewireEndpointIdentity& identity,
    const std::vector<PipewireEndpointCandidate>& candidates);

bool ShouldRebindPipewireEndpoint(bool terminalError,
                                  bool oldTargetPresent,
                                  bool replacementAttempted,
                                  PipewireEndpointResolution resolution);

AESinkTopologyStatus ClassifyPipewireTopology(
    bool oldTargetPresent,
    bool parentDevicePresent,
    PipewireEndpointResolution resolution,
    bool passthrough,
    bool codecMetadataPublished,
    bool rawCodecSupported);

bool IsSamePipewireIncarnation(
    const KODI::PIPEWIRE::PipewireTarget& original,
    const PipewireEndpointCandidate& candidate);

class CAESinkPipewire : public IAESink
{
public:
  CAESinkPipewire() = default;
  ~CAESinkPipewire() override;

  static bool Register();
  static std::unique_ptr<IAESink> Create(std::string& device, AEAudioFormat& desiredFormat);
  static AESinkCreateResult CreateWithResult(std::string& device,
                                             AEAudioFormat& desiredFormat);
  static void EnumerateDevicesEx(AEDeviceInfoList& list, bool force = false);
  static void Destroy();
  static unsigned int RequiredRawCarrierChannels(CAEStreamInfo::DataType streamType);
  static unsigned int PassthroughCarrierChannelCount(const AEAudioFormat& format);
  static bool HasValidPassthroughCarrierGeometry(const AEAudioFormat& format);
  static PipewireRawFormatAdmission EvaluateRawFormatAdmission(
      const AEAudioFormat& format,
      const AEDataTypeList& streamTypes);
  static bool SupportsRawFormat(const AEAudioFormat& format,
                                const AEDataTypeList& streamTypes);
  static bool HasRecoveryContext(bool recoveryContextValid, bool streamPresent);
  static bool IsPipewireConnectionHealthy(bool hasCurrent, bool currentLost);
  static bool ShouldAcquirePipewireConnection(bool hasCurrent, bool currentLost);
  static bool CanRecoverPipewireSameGeneration(bool hasConnection,
                                               bool connectionLost,
                                               bool recoveryContextValid,
                                               bool streamPresent);

  // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
  // The exact failure diagnosed here is not codec rejection: PipeWire
  // returned a terminal activation error while the admitted RAW endpoint
  // incarnation remained advertised.
  static bool IsTransientInitialActivationFailure(bool passthrough,
                                                  bool terminalError,
                                                  bool oldTargetPresent);

  // overrides via IAESink
  const char* GetName() override { return "PIPEWIRE"; }

  bool Initialize(AEAudioFormat& format, std::string& device) override;
  void Deinitialize() override;

  double GetCacheTotal() override;
  void GetDelay(AEDelayStatus& status) override;

  // A6.5_RT02B2A_PREPARED_SEMANTICS
  AESinkPhysicalCursor GetPhysicalCursor() const override;

  // A6.5_RT02B2B3_PHYSICAL_FRONTIER
  AESinkPhysicalTiming GetPhysicalTiming() override;

  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override;
  AESinkTransportResult TryAddPackets(uint8_t** data,
                                      unsigned int frames,
                                      unsigned int offset) override;
  bool RecoverFromSinkGone(std::string& deviceName) override;
  AESinkTopologyStatus ProbeTopology() override;
  void SetTransportWakeup(CEvent* wakeup) override;

  // A6_PHYSICAL_DISCARD
  bool Discard() override;

  void Drain() override;

private:
  enum class ActivationResult
  {
    FAILED,
    TERMINAL_ERROR,
    SUCCESS,
  };

  ActivationResult ActivateTarget(const KODI::PIPEWIRE::PipewireTarget& target,
                                  const PipewireEndpointIdentity& identity,
                                  const std::string& deviceName,
                                  const AEAudioFormat& format,
                                  bool passthrough);

  // Shared PipeWire timing implementation.
  //
  // includePrepared=true:
  //   ordinary sink delay used by general buffering/accounting.
  //
  // includePrepared=false:
  //   physical frontier delay: graph/backend inventory only.
  //
  // When physicalCursor is non-null it is sampled under the SAME
  // PipeWire thread-loop lock as pw_time.
  void GetDelayInternal(AEDelayStatus& status,
                        bool includePrepared,
                        AESinkPhysicalCursor* physicalCursor);

  AEAudioFormat m_format;
  std::chrono::duration<double, std::ratio<1>> m_latency;

  std::unique_ptr<KODI::PIPEWIRE::CPipewireStream> m_stream;
  std::shared_ptr<KODI::PIPEWIRE::CPipewire> m_pipewire;
  CEvent* m_transportWakeup{nullptr};

  // Retained only for explicit endpoint recovery. parentDeviceName is the
  // parent Audio/Device device.name; it is durable endpoint identity, while
  // the target below contains only current child-incarnation facts.
  PipewireEndpointIdentity m_endpointIdentity;
  KODI::PIPEWIRE::PipewireTarget m_targetSelection;
  AEAudioFormat m_requestedRawFormat;
  // A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
  bool m_initializationTransientTopology{false};
  bool m_recoveryContextValid{false};
  bool m_passthrough{false};

  // Non-RT sampling point for cumulative RT diagnostics.
  uint64_t m_lastRtStatsLogCallbacks{0};
  uint64_t m_lastRecordedUnderruns{0};
};

} // namespace SINK
} // namespace AE
