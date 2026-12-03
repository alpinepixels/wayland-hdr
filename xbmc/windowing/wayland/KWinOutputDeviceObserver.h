/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "KWinEdidDigest.h"
#include "KWinKdeOutputProtocol.h"
#include "KWinModeCatalogue.h"
#include "KWinManualModeRequest.h"
#include "KWinNativeProxyRevalidation.h"
#include "KWinOutputObservation.h"
#include "Registry.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{
// Read-only KDE output-device v2 observer. It never binds an output-management
// protocol. Every event callback captures weak state rather than this, because
// Wayland dispatch and the application-owner thread are not interchangeable.
class CKWinOutputDeviceObserver
{
  struct Mode
  {
    wayland::kde_output_device_mode_v2_t proxy;
    std::int32_t width{};
    std::int32_t height{};
    std::int32_t refresh{};
    std::uint64_t nativeIdentity{};
    bool hasSize{};
    bool hasRefresh{};
    bool removed{};
  };
  struct Device
  {
    wayland::kde_output_device_v2_t proxy;
    std::uint64_t lifetime{};
    std::uint64_t completedGeneration{};
    std::uint64_t nextModeIdentity{};
    std::string connector;
    std::string uuid;
    std::string edid;
    std::uint32_t hdr{};
    bool hasHdr{};
    std::optional<bool> hdrSupported;
    std::optional<bool> wcgSupported;
    std::optional<bool> wcgEnabled;
    std::string replicationSourceUuid;
    bool hasReplicationSource{};
    bool removed{};
    std::uintptr_t currentMode{};
    bool modeIdentityExhausted{};
    std::map<std::uintptr_t, std::shared_ptr<Mode>> modes;
    KWinOutputDeviceEvidence published;
  };
  struct State
  {
    std::mutex mutex;
    wayland::kde_output_device_registry_v2_t registry;
    std::map<std::uint64_t, std::shared_ptr<Device>> devices;
    std::uint64_t nextLifetime{};
    bool registered{};
    bool compatibleProtocolObserved{};
    bool stopped{};
    bool ambiguousRegistry{};
    std::function<void()> ownerWake;
    std::uint64_t bindEvents{};
    std::uint64_t deviceEvents{};
    std::uint64_t doneEvents{};
    std::uint64_t completedEvents{};
    std::uint64_t lastDoneLifetime{};
    std::string lastDoneResult{"NONE"};
    // Scoped to this registry lifetime; never exposes native proxies.
    std::shared_ptr<const std::vector<KWinOutputDeviceEvidence>> completedSnapshot;
  };

public:
  CKWinOutputDeviceObserver() = default;
  CKWinOutputDeviceObserver(const CKWinOutputDeviceObserver&) = delete;
  CKWinOutputDeviceObserver& operator=(const CKWinOutputDeviceObserver&) = delete;

  // Must be invoked before CRegistry::Bind(). CRegistry::Request is optional
  // when the compositor does not advertise this read-only KDE interface.
  void Register(CRegistry& registry, std::function<void()> ownerWake = {})
  {
    auto state = std::make_shared<State>();
    state->ownerWake = std::move(ownerWake);
    {
      std::lock_guard lock(m_control);
      m_state = state;
    }
    std::weak_ptr<State> weak = state;
    registry.Request<wayland::kde_output_device_registry_v2_t>(
        21, 26,
        [weak](std::uint32_t, wayland::proxy_t&& proxy) {
          if (auto s = weak.lock())
          {
            std::lock_guard lock(s->mutex);
            if (s->stopped)
              return;
            s->compatibleProtocolObserved = true;
            if (s->registered)
            {
              s->ambiguousRegistry = true;
              return;
            }
            s->registered = true;
            ++s->bindEvents;
            s->registry = wayland::kde_output_device_registry_v2_t(proxy);
            s->registry.on_output() = [weak](wayland::kde_output_device_v2_t device) {
              OnDevice(weak, std::move(device));
            };
            s->registry.on_finished() = [weak]() {
              if (auto current = weak.lock())
              {
                std::lock_guard lock(current->mutex);
                current->stopped = true;
                current->devices.clear();
              }
            };
          }
        },
        [weak](std::uint32_t) {
          if (auto s = weak.lock())
          {
            std::lock_guard lock(s->mutex);
            s->stopped = true;
            s->devices.clear();
          }
        });
  }

  [[nodiscard]] bool HasCompatibleProtocol() const
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }
    if (!state)
      return false;
    std::lock_guard lock(state->mutex);
    return state->compatibleProtocolObserved;
  }

  // Read-only diagnostic copied on the application owner thread. No callbacks log
  // while holding the Wayland observer state mutex.
  [[nodiscard]] std::string DiagnosticSnapshot() const
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }
    if (!state)
      return "state=NO_STATE";
    std::lock_guard lock(state->mutex);
    std::uint64_t completedDevices = 0;
    for (const auto& [id, device] : state->devices)
    {
      (void)id;
      if (!device->removed && device->published.complete)
        ++completedDevices;
    }
    return "state=REQUESTED registryBound=" + std::to_string(state->registered) +
           " bindEvents=" + std::to_string(state->bindEvents) +
           " ambiguous=" + std::to_string(state->ambiguousRegistry) +
           " stopped=" + std::to_string(state->stopped) +
           " deviceEvents=" + std::to_string(state->deviceEvents) +
           " liveDevices=" + std::to_string(state->devices.size()) +
           " doneEvents=" + std::to_string(state->doneEvents) +
           " completedEvents=" + std::to_string(state->completedEvents) +
           " completedDevices=" + std::to_string(completedDevices) +
           " lastDoneLifetime=" + std::to_string(state->lastDoneLifetime) +
           " lastDoneResult=" + state->lastDoneResult;
  }

  // Retain the completed inventory until a device publication or its validity changes.
  // A complete device's value is immutable within its lifetime/completed generation.
  [[nodiscard]] std::shared_ptr<const std::vector<KWinOutputDeviceEvidence>> CompletedSnapshot() const
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }
    if (!state)
      return {};
    std::lock_guard lock(state->mutex);
    if (state->stopped || state->ambiguousRegistry)
    {
      state->completedSnapshot.reset();
      return {};
    }

    if (state->completedSnapshot)
    {
      const auto& previous = *state->completedSnapshot;
      std::size_t index = 0;
      bool unchanged = true;
      for (const auto& [id, device] : state->devices)
      {
        (void)id;
        if (device->removed || !device->published.complete)
          continue;
        if (index == previous.size() ||
            previous[index].deviceLifetime != device->published.deviceLifetime ||
            previous[index].completedGeneration != device->published.completedGeneration)
        {
          unchanged = false;
          break;
        }
        ++index;
      }
      if (unchanged && index == previous.size())
        return state->completedSnapshot;
    }

    auto next = std::make_shared<std::vector<KWinOutputDeviceEvidence>>();
    next->reserve(state->devices.size());
    for (const auto& [id, device] : state->devices)
    {
      (void)id;
      if (!device->removed && device->published.complete)
        next->push_back(device->published);
    }
    state->completedSnapshot = std::move(next);
    return state->completedSnapshot;
  }

  // Preserve the value API for callers requiring an independent snapshot.
  [[nodiscard]] std::vector<KWinOutputDeviceEvidence> Completed() const
  {
    const auto snapshot = CompletedSnapshot();
    return snapshot ? *snapshot : std::vector<KWinOutputDeviceEvidence>{};
  }

  // Mode actuation requires proving there is no unknown mirror relationship
  // on any connected output. Unlike Completed(), this fails unless the whole
  // live registry inventory is complete in one observer-lock snapshot.
  [[nodiscard]] std::optional<std::vector<KWinOutputDeviceEvidence>>
  CompleteInventory() const
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }
    if (!state)
      return std::nullopt;
    std::lock_guard lock(state->mutex);
    if (state->stopped || state->ambiguousRegistry || !state->registered)
      return std::nullopt;

    std::vector<KWinOutputDeviceEvidence> result;
    result.reserve(state->devices.size());
    for (const auto& [id, device] : state->devices)
    {
      (void)id;
      if (!device || device->removed || !device->published.complete)
        return std::nullopt;
      result.push_back(device->published);
    }
    return result;
  }

  // I4D: Revalidate a policy proposal against the actual native proxies.
  // Called with value-only evidence; no proxy or borrowed pointer escapes.
  // This is non-actuating and does not reserve a transaction.
  [[nodiscard]] KWinNativeValidation ValidateNative(
      const KWinSelectedOutputObservation& observation,
      const KWinOutputRequest& request,
      const KWinOutputRequestResult& proposal) const
  {
    if (observation.status != KWinOutputObservationStatus::CURRENT ||
        !observation.device)
      return KWinNativeValidation::NOT_READY;

    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }

    if (!state)
      return KWinNativeValidation::NOT_READY;

    std::lock_guard lock(state->mutex);

    if (state->stopped || state->ambiguousRegistry || !state->registered)
      return KWinNativeValidation::NOT_READY;

    const auto& expected = *observation.device;
    std::shared_ptr<Device> selected;
    std::uint32_t matches = 0;

    // A device lifetime identifies the native observer instance.
    // Never select the first device or use a connector alone.
    for (const auto& [id, device] : state->devices)
    {
      (void)id;

      if (!device || device->lifetime != expected.deviceLifetime)
        continue;

      ++matches;
      selected = device;
    }

    if (matches == 0)
      return KWinNativeValidation::STALE;

    if (matches != 1 || !selected)
      return KWinNativeValidation::IDENTITY_MISMATCH;

    KWinNativeDeviceView native;
    native.published = selected->published;
    native.proxyValid = static_cast<bool>(selected->proxy);
    native.removed = selected->removed;
    native.publishedComplete = selected->published.complete;

    native.modes.reserve(selected->modes.size());

    for (const auto& [key, mode] : selected->modes)
    {
      (void)key;

      if (!mode)
        return KWinNativeValidation::NOT_READY;

      native.modes.push_back(
          {{mode->width, mode->height, mode->refresh},
           static_cast<bool>(mode->proxy),
           mode->removed,
           mode->hasSize,
           mode->hasRefresh,
           mode->nativeIdentity});
    }

    // Both the native snapshot construction and validation occur
    // under the same device-observer state lock.
    return ValidateKWinNativeView(
        observation, request, proposal, native);
  }


  // J6C: validate and use native proxies within one observer lock.
  //
  // The operation must be synchronous, nonblocking and must not
  // retain proxy references or call back into this observer.
  // It must execute on the Wayland owner/dispatch sequence.
  //
  // The caller retains responsibility for configuration ownership,
  // management authority, token admission and submission.
  using NativeOperation = std::function<void(
      const wayland::kde_output_device_v2_t&,
      const wayland::kde_output_device_mode_v2_t*)>;

  [[nodiscard]] KWinNativeValidation WithValidatedNative(
      const KWinSelectedOutputObservation& observation,
      const KWinOutputRequest& request,
      const KWinOutputRequestResult& proposal,
      const NativeOperation& operation) const
  {
    if (!operation ||
        observation.status != KWinOutputObservationStatus::CURRENT ||
        !observation.device)
      return KWinNativeValidation::NOT_READY;

    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }

    if (!state)
      return KWinNativeValidation::NOT_READY;

    std::lock_guard lock(state->mutex);

    if (state->stopped || state->ambiguousRegistry ||
        !state->registered)
      return KWinNativeValidation::NOT_READY;

    const auto& expected = *observation.device;
    std::shared_ptr<Device> selected;
    std::uint32_t matches = 0;

    for (const auto& [id, device] : state->devices)
    {
      (void)id;

      if (!device || device->lifetime != expected.deviceLifetime)
        continue;

      ++matches;
      selected = device;
    }

    if (matches == 0)
      return KWinNativeValidation::STALE;

    if (matches != 1 || !selected)
      return KWinNativeValidation::IDENTITY_MISMATCH;

    KWinNativeDeviceView native;
    native.published = selected->published;
    native.proxyValid = static_cast<bool>(selected->proxy);
    native.removed = selected->removed;
    native.publishedComplete = selected->published.complete;

    native.modes.reserve(selected->modes.size());

    for (const auto& [key, mode] : selected->modes)
    {
      (void)key;

      if (!mode)
        return KWinNativeValidation::NOT_READY;

      native.modes.push_back(
          {{mode->width, mode->height, mode->refresh},
           static_cast<bool>(mode->proxy),
           mode->removed,
           mode->hasSize,
           mode->hasRefresh,
           mode->nativeIdentity});
    }

    const auto result = ValidateKWinNativeView(
        observation, request, proposal, native);

    if (result != KWinNativeValidation::ACCEPT)
      return result;

    if (!selected->proxy || selected->removed)
      return KWinNativeValidation::NOT_READY;

    const wayland::kde_output_device_mode_v2_t* target = nullptr;

    if (proposal.changeMode)
    {
      std::uint32_t modeMatches = 0;

      for (const auto& [key, mode] : selected->modes)
      {
        (void)key;

        if (!mode || mode->removed || !mode->proxy ||
            !mode->hasSize || !mode->hasRefresh)
          continue;

        if (mode->nativeIdentity == request.targetMode.nativeModeIdentity &&
            mode->width == request.targetMode.width &&
            mode->height == request.targetMode.height &&
            mode->refresh == request.targetMode.refreshMilliHz)
        {
          ++modeMatches;
          target = &mode->proxy;
        }
      }

      // Do not choose an arbitrary native mode when several
      // proxies advertise the same numerical mode.
      if (modeMatches != 1 || !target)
        return KWinNativeValidation::NOT_READY;
    }

    // Recheck cross-output replication under the same lock as the native callback.
    // Another output may have become a replica since the preceding inventory read.
    if (request.RequiresColourWitness())
    {
      std::vector<KWinOutputDeviceEvidence> inventory;
      inventory.reserve(state->devices.size());
      for (const auto& [id, device] : state->devices)
      {
        (void)id;
        if (!device || device->removed || !device->published.complete)
          return KWinNativeValidation::NOT_READY;
        inventory.push_back(device->published);
      }
      if (!KWinOutputCanBeChangedIndependently(expected.uuid, expected.deviceLifetime,
                                               expected.replicationSourceKnown,
                                               expected.replicationSourceUuid, inventory))
        return KWinNativeValidation::STALE;
    }

    // No native reference escapes this synchronous call.
    operation(selected->proxy, target);

    return KWinNativeValidation::ACCEPT;
  }

  // Invoke while the normal Wayland shutdown has made callback dispatch quiescent.
  void Stop()
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = std::move(m_state);
    }
    if (state)
    {
      std::lock_guard lock(state->mutex);
      state->stopped = true;
      state->devices.clear();
      state->registry.proxy_release();
    }
  }

private:
  static std::uintptr_t ModeKey(const wayland::kde_output_device_mode_v2_t& proxy)
  {
    return reinterpret_cast<std::uintptr_t>(proxy.c_ptr());
  }

  static std::shared_ptr<Mode> EnsureMode(const std::weak_ptr<State>& weak,
                                         const std::shared_ptr<Device>& device,
                                         wayland::kde_output_device_mode_v2_t proxy)
  {
    const auto key = ModeKey(proxy);
    if (!key)
      return {};
    auto found = device->modes.find(key);
    if (found != device->modes.end())
      return found->second;
    auto mode = std::make_shared<Mode>();
    mode->proxy = std::move(proxy);
    if (device->nextModeIdentity == std::numeric_limits<std::uint64_t>::max())
      device->modeIdentityExhausted = true;
    else
      mode->nativeIdentity = ++device->nextModeIdentity;
    device->modes.emplace(key, mode);
    std::weak_ptr<Device> weakDevice = device;
    std::weak_ptr<Mode> weakMode = mode;
    mode->proxy.on_size() = [weak, weakDevice, weakMode](std::int32_t w, std::int32_t h) {
      if (auto state = weak.lock())
      {
        std::lock_guard lock(state->mutex);
        const auto d = weakDevice.lock();
        const auto m = weakMode.lock();
        if (!state->stopped && d && !d->removed && m && !m->removed)
        {
          m->width = w; m->height = h; m->hasSize = true;
          d->published.complete = false;
        }
      }
    };
    mode->proxy.on_refresh() = [weak, weakDevice, weakMode](std::int32_t hz) {
      if (auto state = weak.lock())
      {
        std::lock_guard lock(state->mutex);
        const auto d = weakDevice.lock();
        const auto m = weakMode.lock();
        if (!state->stopped && d && !d->removed && m && !m->removed)
        {
          m->refresh = hz; m->hasRefresh = true;
          d->published.complete = false;
        }
      }
    };
    mode->proxy.on_removed() = [weak, weakDevice, weakMode]() {
      if (auto state = weak.lock())
      {
        std::lock_guard lock(state->mutex);
        const auto d = weakDevice.lock();
        const auto m = weakMode.lock();
        if (!state->stopped && d && m)
        {
          m->removed = true;
          d->published.complete = false;
        }
      }
    };
    return mode;
  }

  static void OnDevice(const std::weak_ptr<State>& weak,
                       wayland::kde_output_device_v2_t proxy)
  {
    const auto state = weak.lock();
    if (!state)
      return;
    auto device = std::make_shared<Device>();
    std::uint64_t id{};
    {
      std::lock_guard lock(state->mutex);
      if (state->stopped || state->nextLifetime == std::numeric_limits<std::uint64_t>::max())
        return;
      id = ++state->nextLifetime;
      ++state->deviceEvents;
      device->lifetime = id;
      device->proxy = std::move(proxy);
      state->devices.emplace(id, device);
    }
    std::weak_ptr<Device> weakDevice = device;
    device->proxy.on_name() = [weak, weakDevice](std::string name) {
      Update(weak, weakDevice, [&](Device& d){d.connector = std::move(name);});
    };
    device->proxy.on_uuid() = [weak, weakDevice](std::string uuid) {
      Update(weak, weakDevice, [&](Device& d){d.uuid = std::move(uuid);});
    };
    device->proxy.on_edid() = [weak, weakDevice](std::string encoded) {
      Update(weak, weakDevice, [&](Device& d){d.edid = std::move(encoded);});
    };
    device->proxy.on_high_dynamic_range() = [weak, weakDevice](std::uint32_t hdr) {
      Update(weak, weakDevice, [&](Device& d){d.hdr = hdr; d.hasHdr = hdr <= 1;});
    };
    device->proxy.on_capabilities() = [weak, weakDevice](wayland::kde_output_device_v2_capability caps) {
      Update(weak, weakDevice, [&](Device& d) {
        const bool hdrSupported = caps & wayland::kde_output_device_v2_capability::high_dynamic_range;
        const bool wcgSupported = caps & wayland::kde_output_device_v2_capability::wide_color_gamut;
        d.hdrSupported = hdrSupported;
        d.wcgSupported = wcgSupported;
      });
    };
    device->proxy.on_wide_color_gamut() = [weak, weakDevice](std::uint32_t wcg) {
      Update(weak, weakDevice, [&](Device& d) {
        d.wcgEnabled = wcg <= 1 ? std::optional<bool>{wcg != 0} : std::nullopt;
      });
    };
    device->proxy.on_replication_source() = [weak, weakDevice](std::string sourceUuid) {
      Update(weak, weakDevice, [&](Device& d) {
        d.replicationSourceUuid = std::move(sourceUuid);
        d.hasReplicationSource = true;
      });
    };
    device->proxy.on_mode() = [weak, weakDevice](wayland::kde_output_device_mode_v2_t mode) {
      if (auto s = weak.lock())
      {
        std::lock_guard lock(s->mutex);
        if (auto d = weakDevice.lock(); d && !s->stopped && !d->removed)
        {
          d->published.complete = false;
          EnsureMode(weak, d, std::move(mode));
        }
      }
    };
    device->proxy.on_current_mode() = [weak, weakDevice](wayland::kde_output_device_mode_v2_t mode) {
      if (auto s = weak.lock())
      {
        std::lock_guard lock(s->mutex);
        if (auto d = weakDevice.lock(); d && !s->stopped && !d->removed)
        {
          d->published.complete = false;
          d->currentMode = ModeKey(mode);
          EnsureMode(weak, d, std::move(mode));
        }
      }
    };
    device->proxy.on_done() = [weak, weakDevice]() {
      const auto s = weak.lock();
      if (!s)
        return;
      bool observed = false;
      {
        std::lock_guard lock(s->mutex);
        if (auto d = weakDevice.lock(); d && !s->stopped && !d->removed)
        {
          observed = true;
          ++s->doneEvents;
          s->lastDoneLifetime = d->lifetime;
          d->published.complete = false;
          if (d->completedGeneration == std::numeric_limits<std::uint64_t>::max())
            s->lastDoneResult = "GENERATION_EXHAUSTED";
          else
          {
            ++d->completedGeneration;
            const auto it = d->modes.find(d->currentMode);
            if (it == d->modes.end())
              s->lastDoneResult = "CURRENT_MODE_MISSING";
            else if (it->second->removed || !it->second->hasSize || !it->second->hasRefresh)
              s->lastDoneResult = it->second->removed ? "MODE_REMOVED" :
                  !it->second->hasSize ? "MODE_SIZE_MISSING" : "MODE_REFRESH_MISSING";
            else if (!d->hasHdr)
              s->lastDoneResult = "HDR_EVENT_MISSING";
            else
            {
              const auto bytes = DecodeKWinEdid(d->edid);
              if (bytes.empty() || d->connector.empty() || d->uuid.empty())
                s->lastDoneResult = bytes.empty() ? "EDID_INVALID_OR_MISSING" :
                    d->connector.empty() ? "CONNECTOR_MISSING" : "UUID_MISSING";
              else
              {
                std::vector<KWinObservedModeState> observedModes;
                observedModes.reserve(d->modes.size());

                for (const auto& [key, mode] : d->modes)
                {
                  observedModes.push_back(
                      {mode->width, mode->height, mode->refresh,
                       mode->hasSize, mode->hasRefresh, mode->removed,
                       mode->nativeIdentity, key == d->currentMode});
                }

                auto catalogue = BuildKWinModeCatalogue(observedModes);
                catalogue.complete = catalogue.complete && !d->modeIdentityExhausted;

                d->published = {d->connector, d->uuid, KWinSha256(bytes),
                                it->second->width, it->second->height, it->second->refresh,
                                d->hdr != 0, d->lifetime, d->completedGeneration, true};
                d->published.completedAt = std::chrono::steady_clock::now();
                d->published.hdrSupported = d->hdrSupported;
                d->published.wcgSupported = d->wcgSupported;
                d->published.wcgEnabled = d->wcgEnabled;
                d->published.availableModes = std::move(catalogue.modes);
                d->published.modeCatalogueComplete = catalogue.complete;
                d->published.currentModeIdentity = catalogue.currentModeIdentity;
                d->published.replicationSourceKnown = d->hasReplicationSource;
                d->published.replicationSourceUuid = d->replicationSourceUuid;
                ++s->completedEvents;
                s->lastDoneResult = "COMPLETE";
              }
            }
          }
        }
      }
      if (observed)
        NotifyOwner(s);
    };
    device->proxy.on_removed() = [weak, weakDevice, id]() {
      const auto s = weak.lock();
      if (s)
      {
        bool removed = false;
        {
          std::lock_guard lock(s->mutex);
          if (auto d = weakDevice.lock())
          {
            d->removed = true;
            d->published.complete = false;
            removed = true;
          }
          s->devices.erase(id);
        }
        if (removed)
          NotifyOwner(s);
      }
    };
  }

  static void NotifyOwner(const std::shared_ptr<State>& state)
  {
    std::function<void()> wake;
    {
      std::lock_guard lock(state->mutex);
      if (!state->stopped)
        wake = state->ownerWake;
    }
    if (wake)
      wake();
  }

  template<typename Function>
  static void Update(const std::weak_ptr<State>& weak, const std::weak_ptr<Device>& weakDevice,
                     Function&& operation)
  {
    if (auto state = weak.lock())
    {
      std::lock_guard lock(state->mutex);
      if (auto d = weakDevice.lock(); d && !state->stopped && !d->removed)
      {
        operation(*d);
        d->published.complete = false;
      }
    }
  }

  mutable std::mutex m_control;
  std::shared_ptr<State> m_state;
};
}
