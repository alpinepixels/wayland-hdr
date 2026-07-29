/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ColorManagementCapabilities.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "Connection.h"
#include "utils/HDRCapabilities.h"

#include <functional>
#include <memory>

#include <wayland-client-protocol.hpp>
#include <wayland-extra-protocols.hpp>

struct VideoPicture;

namespace KODI::WINDOWING::WAYLAND
{

class CRegistry;

[[nodiscard]] WaylandColorCapabilityFeature NormalizeCapabilityFeature(
    wayland::color_manager_v1_feature feature);
[[nodiscard]] WaylandColorCapabilityTransfer NormalizeCapabilityTransfer(
    wayland::color_manager_v1_transfer_function transfer);
[[nodiscard]] WaylandColorCapabilityPrimaries NormalizeCapabilityPrimaries(
    wayland::color_manager_v1_primaries primaries);

struct WaylandColorManagerCallbackBundle
{
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_render_intent)>
      supportedIntent;
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_feature)>
      supportedFeature;
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_transfer_function)>
      supportedTransfer;
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_primaries)>
      supportedPrimaries;
  std::function<WaylandColorCapabilityUpdateStatus()> done;
};

[[nodiscard]] WaylandColorManagerCallbackBundle CreateColorManagerCallbackBundle(
    std::weak_ptr<CWaylandColorCapabilityCallbackState> callbackState, uint64_t bindingGeneration);
[[nodiscard]] bool IsWaylandColorCapabilityLoss(
    const WaylandColorCapabilityPublication& previous,
    WaylandColorCapabilityUpdateStatus removalStatus);

class CColorManager
{
public:
  using CapabilityLossHandler = std::function<void()>;

  explicit CColorManager(CConnection& connection,
                         CapabilityLossHandler capabilityLossHandler = {});
  ~CColorManager();

  void SetSurface(const wayland::surface_t& surface);
  void UnsetSurface();

  bool SetHDR(const VideoPicture* videoPicture);
  bool SetColorOutputSignal(const KODI::VIDEO::VideoOutputColorState& output);
  bool IsHDRDisplay() const;
  CHDRCapabilities GetDisplayHDRCapabilities() const;
  WaylandColorCapabilityPublication GetColorCapabilityPublication() const;

private:
  std::shared_ptr<CWaylandColorCapabilityCallbackState> m_callbackState{
      std::make_shared<CWaylandColorCapabilityCallbackState>()};
  CapabilityLossHandler m_capabilityLossHandler;

#ifdef HAS_WAYLAND_COLOR_MANAGEMENT
  void OnColorManagerAdded(uint32_t name, wayland::proxy_t&& proxy);
  void OnColorManagerRemoved(uint32_t name);

  void SetDisplayMetadata(wayland::image_description_creator_params_v1_t& descriptionCreator,
                          const VideoPicture* videoPicture);
  void SetLightMetadata(wayland::image_description_creator_params_v1_t& descriptionCreator,
                        const VideoPicture* videoPicture);

  CConnection& m_connection;

  std::unique_ptr<CRegistry> m_registry;
  uint32_t m_colorManagerGlobalName{0};
  uint64_t m_colorManagerBindingGeneration{0};
  wayland::color_manager_v1_t m_colorManager;
  wayland::color_management_surface_v1_t m_colorManagementSurface;
  wayland::color_management_output_v1_t m_output;
#endif
};

} // namespace KODI::WINDOWING::WAYLAND
