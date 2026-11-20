/* Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "GamescopeHdrControlState.h"
#include <memory>
#include <mutex>
#include <vector>

struct wl_display;
struct wl_registry;
struct wl_proxy;
struct wl_array;

namespace KODI::WINDOWING::WAYLAND
{
// Observes Gamescope's optional v2 protocol on Kodi's existing Wayland connection.
class CGamescopeHdrControl final
{
public:
  CGamescopeHdrControl() = default;
  CGamescopeHdrControl(const CGamescopeHdrControl&) = delete;
  CGamescopeHdrControl& operator=(const CGamescopeHdrControl&) = delete;
  ~CGamescopeHdrControl();
  [[nodiscard]] bool Start(wl_display* display);
  void Stop() noexcept;
  void InvalidateConnection() noexcept;
  [[nodiscard]] GamescopeHdrControlReport Snapshot() const;
  [[nodiscard]] wl_display* Display() const noexcept { return m_display; }

private:
  struct BindingContext
  {
    CGamescopeHdrControl* owner{};
    uint64_t generation{};
  };
  static void OnGlobal(void*, wl_registry*, uint32_t, const char*, uint32_t);
  static void OnGlobalRemove(void*, wl_registry*, uint32_t);
  static void OnFeature(void*, wl_proxy*, uint32_t, uint32_t, uint32_t);
  static void OnDisplayInfo(void*, wl_proxy*, const char*, const char*, const char*,
                            uint32_t, wl_array*);
  static void OnScreenshot(void*, wl_proxy*, const char*);
  static void OnPerformance(void*, wl_proxy*, uint32_t, uint32_t, uint32_t);
  static void OnLuminance(void*, wl_proxy*, uint32_t, uint32_t,
                          uint32_t, uint32_t);
  void DestroyControl() noexcept;

  wl_display* m_display{}; // borrowed from CConnection
  wl_registry* m_registry{};
  wl_proxy* m_control{};
  GamescopeHdrControlState m_state;
  mutable std::mutex m_mutex;
  // Retain retired contexts until dispatch is stopped; old events cannot rebind.
  std::vector<std::unique_ptr<BindingContext>> m_bindingContexts;
};
} // namespace KODI::WINDOWING::WAYLAND
