/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AESink.h"
#include "cores/AudioEngine/Utils/AEDeviceInfo.h"

#include <chrono>

namespace KODI
{
namespace PIPEWIRE
{
class CPipewireStream;
}
} // namespace KODI

namespace AE
{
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

class CAESinkPipewire : public IAESink
{
public:
  CAESinkPipewire() = default;
  ~CAESinkPipewire() override;

  static bool Register();
  static std::unique_ptr<IAESink> Create(std::string& device, AEAudioFormat& desiredFormat);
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

  // overrides via IAESink
  const char* GetName() override { return "PIPEWIRE"; }

  bool Initialize(AEAudioFormat& format, std::string& device) override;
  void Deinitialize() override;

  double GetCacheTotal() override;
  void GetDelay(AEDelayStatus& status) override;

  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override;
  void Drain() override;

private:
  AEAudioFormat m_format;
  std::chrono::duration<double, std::ratio<1>> m_latency;

  std::unique_ptr<KODI::PIPEWIRE::CPipewireStream> m_stream;
};

} // namespace SINK
} // namespace AE
