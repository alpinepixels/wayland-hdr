/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PipewireRegistry.h"

#include "PipewireCore.h"
#include "PipewireNode.h"
#include "utils/log.h"

#include <algorithm>
#include <stdexcept>

#include <pipewire/device.h>
#include <pipewire/keys.h>
#include <pipewire/node.h>
#include <pipewire/type.h>

using namespace KODI;
using namespace PIPEWIRE;

CPipewireRegistry::CPipewireRegistry(CPipewireCore& core)
  : m_core(core), m_registryEvents(CreateRegistryEvents())
{
  m_registry.reset(pw_core_get_registry(core.Get(), PW_VERSION_REGISTRY, 0));
  if (!m_registry)
  {
    CLog::Log(LOGERROR, "CPipewireRegistry: failed to create registry: {}", strerror(errno));
    throw std::runtime_error("CPipewireRegistry: failed to create registry");
  }

  pw_registry_add_listener(m_registry.get(), &m_registryListener, &m_registryEvents, this);
}

CPipewireRegistry::~CPipewireRegistry() = default;

void CPipewireRegistry::OnGlobalAdded(void* userdata,
                                      uint32_t id,
                                      uint32_t permissions,
                                      const char* type,
                                      uint32_t version,
                                      const struct spa_dict* props)
{
  auto& registry = *reinterpret_cast<CPipewireRegistry*>(userdata);

  if (strcmp(type, PW_TYPE_INTERFACE_Device) == 0)
  {
    const char* mediaClass = props ? spa_dict_lookup(props, PW_KEY_MEDIA_CLASS) : nullptr;
    if (!mediaClass || strcmp(mediaClass, "Audio/Device") != 0)
      return;

    const char* deviceName = props ? spa_dict_lookup(props, PW_KEY_DEVICE_NAME) : nullptr;
    registry.m_audioDeviceNames[id] = deviceName ? deviceName : "";
    CLog::Log(LOGDEBUG, "CPipewireRegistry::{} - Audio/Device id={} name='{}'", __FUNCTION__, id,
              registry.m_audioDeviceNames[id]);
    return;
  }

  if (strcmp(type, PW_TYPE_INTERFACE_Node) != 0)
    return;

  const char* mediaClass = props ? spa_dict_lookup(props, PW_KEY_MEDIA_CLASS) : nullptr;
  if (!mediaClass)
    return;

  if (strcmp(mediaClass, "Audio/Sink") != 0)
    return;

  auto& nodes = registry.GetNodes();

  nodes[id] = std::make_unique<CPipewireNode>(registry, id, type);

  CLog::Log(LOGDEBUG, "CPipewireRegistry::{} - id={}", __FUNCTION__, id);
}

void CPipewireRegistry::OnGlobalRemoved(void* userdata, uint32_t id)
{
  auto& registry = *reinterpret_cast<CPipewireRegistry*>(userdata);
  auto& nodes = registry.GetNodes();

  auto it = nodes.find(id);
  if (it != nodes.end())
  {
    const auto& [nodeId, node] = *it;
    CLog::Log(LOGDEBUG, "CPipewireRegistry::{} - id={}", __FUNCTION__, nodeId);

    nodes.erase(it);
  }

  registry.m_audioDeviceNames.erase(id);
}

std::string CPipewireRegistry::GetAudioDeviceName(uint32_t id) const
{
  const auto it = m_audioDeviceNames.find(id);
  return it == m_audioDeviceNames.end() ? std::string{} : it->second;
}

bool CPipewireRegistry::HasAudioDeviceName(const std::string& name) const
{
  if (name.empty())
    return false;

  return std::any_of(m_audioDeviceNames.begin(), m_audioDeviceNames.end(),
                     [&name](const auto& entry) { return entry.second == name; });
}

pw_registry_events CPipewireRegistry::CreateRegistryEvents()
{
  pw_registry_events registryEvents = {};
  registryEvents.version = PW_VERSION_REGISTRY_EVENTS;
  registryEvents.global = OnGlobalAdded;
  registryEvents.global_remove = OnGlobalRemoved;

  return registryEvents;
}
