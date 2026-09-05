/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Utils/AEAudioFormat.h"
#include "Utils/AEDeviceInfo.h"
#include "Interfaces/AESink.h"

#include <functional>
#include <map>
#include <memory>
#include <stdint.h>
#include <string>
#include <vector>

class IAESink;

namespace AE
{

struct AESinkInfo
{
  std::string m_sinkName;
  AEDeviceInfoList m_deviceInfoList;
};

// A7_PIPEWIRE_TRANSIENT_CREATE_RETRY
// Preserve physical creation meaning across the factory boundary without
// changing every legacy backend's Create() signature.
enum class AESinkCreateStatus
{
  SUCCESS,
  FAILED,
  TRANSIENT_TOPOLOGY,
};

struct AESinkCreateResult
{
  std::unique_ptr<IAESink> sink;
  AESinkCreateStatus status{AESinkCreateStatus::FAILED};
  std::string openedDevice;
};

using CreateSink =
    std::function<std::unique_ptr<IAESink>(std::string& device, AEAudioFormat& desiredFormat)>;
using CreateSinkWithResult =
    std::function<AESinkCreateResult(std::string& device, AEAudioFormat& desiredFormat)>;
using Enumerate = std::function<void(AEDeviceInfoList& list, bool force)>;
using Cleanup = std::function<void()>;

struct AESinkRegEntry
{
  std::string sinkName;
  CreateSink createFunc;
  CreateSinkWithResult createWithResultFunc;
  Enumerate enumerateFunc;
  Cleanup cleanupFunc;
};

struct AESinkDevice
{
  std::string driver;
  std::string name;
  std::string friendlyName;

  bool IsSameDeviceAs(const AESinkDevice& d) const
  {
    return driver == d.driver && (name == d.name || friendlyName == d.friendlyName);
  }
};

class CAESinkFactory
{
public:
  static void RegisterSink(const AESinkRegEntry& regEntry);
  static void ClearSinks();
  static bool HasSinks();

  static AESinkDevice ParseDevice(const std::string& device);
  static std::unique_ptr<IAESink> Create(std::string& device, AEAudioFormat& desiredFormat);
  static AESinkCreateResult CreateWithResult(const std::string& device,
                                             AEAudioFormat& desiredFormat);
  static void EnumerateEx(std::vector<AESinkInfo>& list, bool force, const std::string& driver);
  static void Cleanup();

protected:
  static std::map<std::string, AESinkRegEntry> m_AESinkRegEntry;
};

}
