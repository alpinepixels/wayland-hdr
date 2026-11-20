/* Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "GamescopeHdrControl.h"
#include "utils/log.h"
#include <cstring>
#include <wayland-client.h>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
// Complete Gamescope control v8 wire layout. The original request and event
// opcodes must remain stable across protocol versions.
const wl_message CONTROL_REQUESTS[] = {
    {"destroy", "", nullptr},
    {"set_app_target_refresh_cycle", "2uu", nullptr},
    {"take_screenshot", "3suu", nullptr},
    {"display_sleep", "4uu", nullptr},
    {"set_look", "5hhu", nullptr},
    {"unset_look", "5", nullptr},
    {"request_app_performance_stats", "6u", nullptr},
    {"set_keyboard_layout", "7ss", nullptr},
};
const wl_message CONTROL_EVENTS[] = {
    {"feature_support", "uuu", nullptr},
    {"active_display_info", "2sssua", nullptr},
    {"screenshot_taken", "3s", nullptr},
    {"app_performance_stats", "6uuu", nullptr},
    {"active_display_luminance", "8uuuu", nullptr},
};
const wl_interface CONTROL_INTERFACE = {
    "gamescope_control", 8, 8, CONTROL_REQUESTS, 5, CONTROL_EVENTS};

} // namespace

CGamescopeHdrControl::~CGamescopeHdrControl() { Stop(); }

bool CGamescopeHdrControl::Start(wl_display* display)
{
  if (!display || m_display)
    return false;
  {
    std::scoped_lock lock(m_mutex);
    if (!m_state.Connect())
      return false;
  }
  m_display = display;
  m_registry = wl_display_get_registry(display);
  static const wl_registry_listener listeners = {OnGlobal, OnGlobalRemove};
  if (!m_registry || wl_registry_add_listener(m_registry, &listeners, this) != 0)
  {
    Stop();
    return false;
  }
  // Only at initialisation, before the Wayland event pump starts. First roundtrip
  // discovers the global, second obtains its initial active_display_info.
  if (wl_display_roundtrip(display) < 0 || wl_display_roundtrip(display) < 0)
  {
    Stop();
    return false;
  }
  return true; // Missing optional protocol is not a fatal window-system error.
}

void CGamescopeHdrControl::DestroyControl() noexcept
{
  if (!m_control)
    return;
  wl_proxy_marshal(m_control, 0); // gamescope_control.destroy
  wl_proxy_destroy(m_control);
  m_control = nullptr;
}

void CGamescopeHdrControl::Stop() noexcept
{
  // Caller has quiesced the Wayland event pump before destroying the connection.
  DestroyControl();
  if (m_registry)
    wl_registry_destroy(m_registry);
  m_registry = nullptr;
  m_display = nullptr;
  { std::scoped_lock lock(m_mutex); m_state.Disconnect(); }
  m_bindingContexts.clear();
}

void CGamescopeHdrControl::InvalidateConnection() noexcept
{
  // A broken Wayland socket cannot remain an HDR authority merely because the
  // last compositor report was true. Do not send a destructor on a failed socket.
  std::scoped_lock lock(m_mutex);
  m_state.Disconnect();
}

GamescopeHdrControlReport CGamescopeHdrControl::Snapshot() const
{
  std::scoped_lock lock(m_mutex);
  return m_state.Snapshot();
}

void CGamescopeHdrControl::OnGlobal(void* data, wl_registry* registry, uint32_t name,
                                    const char* interface, uint32_t version)
{
  auto& self = *static_cast<CGamescopeHdrControl*>(data);
  if (!interface || std::strcmp(interface, CONTROL_INTERFACE.name) != 0 || version < 2 ||
      self.m_control || registry != self.m_registry)
    return;
  const uint32_t boundVersion = std::min(version, uint32_t{8});
  auto* control = static_cast<wl_proxy*>(
      wl_registry_bind(registry, name, &CONTROL_INTERFACE, boundVersion));
  if (!control)
    return;
  uint64_t binding{};
  {
    std::scoped_lock lock(self.m_mutex);
    if (!self.m_state.Bind(name, boundVersion))
    {
      wl_proxy_marshal(control, 0);
      wl_proxy_destroy(control);
      return;
    }
    binding = self.m_state.Snapshot().bindingGeneration;
  }
  auto context = std::make_unique<BindingContext>();
  context->owner = &self;
  context->generation = binding;
  static void (*listeners[])(void) = {
      reinterpret_cast<void (*)(void)>(&OnFeature),
      reinterpret_cast<void (*)(void)>(&OnDisplayInfo),
      reinterpret_cast<void (*)(void)>(&OnScreenshot),
      reinterpret_cast<void (*)(void)>(&OnPerformance),
      reinterpret_cast<void (*)(void)>(&OnLuminance)};
  if (wl_proxy_add_listener(control, listeners, context.get()) != 0)
  {
    { std::scoped_lock lock(self.m_mutex); static_cast<void>(self.m_state.Remove(name)); }
    wl_proxy_marshal(control, 0);
    wl_proxy_destroy(control);
    return;
  }
  self.m_control = control;
  self.m_bindingContexts.push_back(std::move(context));
  CLog::Log(LOGDEBUG, "GAMESCOPE-CONTROL bound global={} binding={}", name, binding);
}

void CGamescopeHdrControl::OnGlobalRemove(void* data, wl_registry* registry, uint32_t name)
{
  auto& self = *static_cast<CGamescopeHdrControl*>(data);
  if (registry != self.m_registry)
    return;
  bool removed{};
  { std::scoped_lock lock(self.m_mutex); removed = self.m_state.Remove(name); }
  if (removed)
  {
    self.DestroyControl();
    CLog::Log(LOGDEBUG, "GAMESCOPE-CONTROL removed global={}", name);
  }
}

void CGamescopeHdrControl::OnFeature(void*, wl_proxy*, uint32_t, uint32_t, uint32_t) {}

void CGamescopeHdrControl::OnDisplayInfo(void* data, wl_proxy* control, const char* connector,
                                         const char*, const char*, uint32_t flags, wl_array*)
{
  auto& context = *static_cast<BindingContext*>(data);
  auto& self = *context.owner;
  if (self.m_control != control)
    return;
  bool updated{};
  { std::scoped_lock lock(self.m_mutex);
    updated = self.m_state.DisplayInfo(context.generation, flags, connector); }
  if (updated)
    CLog::Log(LOGDEBUG, "GAMESCOPE-CONTROL active_display_info hdr={} binding={}",
              (flags & 0x2u) != 0, context.generation);
}
} // namespace KODI::WINDOWING::WAYLAND

void KODI::WINDOWING::WAYLAND::CGamescopeHdrControl::OnScreenshot(
    void*, wl_proxy*, const char*) {}

void KODI::WINDOWING::WAYLAND::CGamescopeHdrControl::OnPerformance(
    void*, wl_proxy*, uint32_t, uint32_t, uint32_t) {}

void KODI::WINDOWING::WAYLAND::CGamescopeHdrControl::OnLuminance(
    void* data, wl_proxy* control, uint32_t flags,
    uint32_t minimum, uint32_t maximum, uint32_t reference)
{
  auto& context = *static_cast<BindingContext*>(data);
  auto& self = *context.owner;
  if (self.m_control != control)
    return;

  bool accepted{};
  {
    std::scoped_lock lock(self.m_mutex);
    accepted = self.m_state.Luminance(context.generation, flags,
                                      minimum, maximum, reference);
  }

  if (accepted)
    CLog::Log(LOGDEBUG,
              "GAMESCOPE-CONTROL-LUMINANCE flags={} min10000={} max={} reference={} binding={}",
              flags, minimum, maximum, reference, context.generation);
}
