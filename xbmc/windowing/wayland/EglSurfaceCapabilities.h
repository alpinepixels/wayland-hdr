/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <compare>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{
enum class WaylandEglSurfaceCapabilityStatus
{
  UNAVAILABLE,
  INCOMPLETE,
  AVAILABLE,
  FAULT,
};

enum class WaylandEglSurfaceCapabilityFault
{
  NONE,
  INVALID_STATE,
  WRONG_THREAD,
  STALE_DISPLAY,
  PREEXISTING_EGL_ERROR,
  QUERY_FAILED,
  INVALID_INVENTORY,
  GENERATION_EXHAUSTED,
  DISPLAY_UNAVAILABLE,
  STALE_DISPLAY_LIFETIME,
};

enum class WaylandEglSurfaceCapabilityUpdateStatus
{
  UPDATED,
  UNCHANGED,
  WRONG_THREAD,
  STALE_DISPLAY,
  PREEXISTING_EGL_ERROR,
  INVALID_STATE,
  QUERY_FAILED,
  INVALID_INVENTORY,
  GENERATION_EXHAUSTED,
};

enum class WaylandEglComponentType
{
  UNKNOWN,
  FIXED,
  FLOAT,
};

enum class WaylandEglCreationPathStatus
{
  UNSUPPORTED,
  COMPLETE,
  INCOMPLETE_CREATION_PATH,
};

enum class WaylandEglInventoryOperation
{
  NONE,
  PREEXISTING_ERROR,
  QUERY_STRING,
  QUERY_STRING_UNAVAILABLE,
  GET_CONFIG_COUNT,
  GET_CONFIGS,
  GET_SURFACE_TYPE,
  GET_RENDERABLE_TYPE,
  GET_RED_SIZE,
  GET_GREEN_SIZE,
  GET_BLUE_SIZE,
  GET_ALPHA_SIZE,
  GET_DEPTH_SIZE,
  GET_COMPONENT_TYPE,
  FINAL_ERROR_CHECK,
  INVALID_VALUE,
};

struct WaylandEglInventoryFailure
{
  WaylandEglInventoryOperation operation{WaylandEglInventoryOperation::NONE};
  uint32_t eglError{0};

  auto operator<=>(const WaylandEglInventoryFailure&) const = default;
};

struct WaylandEglChannelDepths
{
  unsigned int red{0};
  unsigned int green{0};
  unsigned int blue{0};
  unsigned int alpha{0};

  auto operator<=>(const WaylandEglChannelDepths&) const = default;
};

struct WaylandEglConfigCandidate
{
  bool windowSurface{false};
  bool requiredRenderableType{false};
  WaylandEglComponentType componentType{WaylandEglComponentType::UNKNOWN};
  WaylandEglChannelDepths channels;
  unsigned int depth{0};

  auto operator<=>(const WaylandEglConfigCandidate&) const = default;
};

struct WaylandEglSurfaceInventory
{
  bool querySucceeded{false};
  bool supportsGlColorspace{false};
  bool supportsBt2020PqColorspace{false};
  bool supportsFloatComponents{false};
  std::vector<WaylandEglConfigCandidate> candidates;
  WaylandEglInventoryFailure failure;
};

struct WaylandEglConfigCapability
{
  bool supported{false};
  bool windowSurface{false};
  bool requiredRenderableType{false};
  bool colorspaceExtension{false};
  WaylandEglComponentType componentType{WaylandEglComponentType::UNKNOWN};
  WaylandEglChannelDepths channels;

  [[nodiscard]] bool IsStructurallyValid() const;
  auto operator<=>(const WaylandEglConfigCapability&) const = default;
};

struct WaylandEglSurfaceCapabilitySnapshot
{
  WaylandEglSurfaceCapabilityStatus status{WaylandEglSurfaceCapabilityStatus::UNAVAILABLE};
  WaylandEglConfigCapability sdr;
  WaylandEglConfigCapability pqInventory;
  WaylandEglCreationPathStatus pqCreationPath{WaylandEglCreationPathStatus::UNSUPPORTED};
  bool nativeHlg{false};
  bool floatComponentSupport{false};
  uint64_t semanticGeneration{0};

  [[nodiscard]] bool HasOutputRange() const { return false; }
  [[nodiscard]] bool IsStructurallyValid() const;
  auto operator<=>(const WaylandEglSurfaceCapabilitySnapshot&) const = default;
};

struct WaylandEglSurfaceCapabilityPublication
{
  WaylandEglSurfaceCapabilitySnapshot snapshot;
  uint64_t activeDisplayGeneration{0};
  WaylandEglSurfaceCapabilityFault fault{WaylandEglSurfaceCapabilityFault::NONE};
  WaylandEglInventoryFailure queryFailure;

  [[nodiscard]] bool IsTrustworthy(uint64_t currentDisplayLifetimeGeneration) const
  {
    return fault == WaylandEglSurfaceCapabilityFault::NONE && snapshot.IsStructurallyValid() &&
           activeDisplayGeneration != 0 &&
           activeDisplayGeneration == currentDisplayLifetimeGeneration;
  }
};

struct WaylandEglSurfaceCapabilityUpdateResult
{
  WaylandEglSurfaceCapabilityUpdateStatus status{
      WaylandEglSurfaceCapabilityUpdateStatus::INVALID_STATE};
  uint64_t displayGeneration{0};
};

class IWaylandEglSurfaceInventoryQuery
{
public:
  virtual ~IWaylandEglSurfaceInventoryQuery() = default;
  virtual WaylandEglSurfaceInventory Query() const = 0;
};

class IWaylandEglInventoryApi
{
public:
  using ConfigHandle = uintptr_t;

  virtual ~IWaylandEglInventoryApi() = default;
  virtual uint32_t GetError() = 0;
  virtual const char* QueryString(uint32_t name) = 0;
  virtual bool GetConfigs(ConfigHandle* configs, int capacity, int& count) = 0;
  virtual bool GetConfigAttrib(ConfigHandle config, uint32_t attribute, int& value) = 0;
};

class CWaylandEglInventoryQuery final : public IWaylandEglSurfaceInventoryQuery
{
public:
  CWaylandEglInventoryQuery(IWaylandEglInventoryApi& api,
                            uint32_t requiredRenderableType,
                            uint32_t eglSuccess);

  WaylandEglSurfaceInventory Query() const override;

private:
  IWaylandEglInventoryApi& m_api;
  uint32_t m_requiredRenderableType{0};
  uint32_t m_eglSuccess{0};
};

WaylandEglSurfaceCapabilitySnapshot NormalizeWaylandEglSurfaceInventory(
    const WaylandEglSurfaceInventory& inventory, uint64_t semanticGeneration);

class CWaylandEglSurfaceCapabilityState
{
public:
  CWaylandEglSurfaceCapabilityState();

  // BeginDisplayLifetime, Probe and ResetDisplay are called by the EGL/windowing owner thread.
  // Probe performs the read-only native query without holding this state's publication mutex and
  // revalidates the exact display generation before publishing its copied result.
  WaylandEglSurfaceCapabilityUpdateResult BeginDisplayLifetime(uint64_t displayLifetimeGeneration);
  WaylandEglSurfaceCapabilityUpdateStatus Probe(uint64_t displayGeneration,
                                                const IWaylandEglSurfaceInventoryQuery& query);
  WaylandEglSurfaceCapabilityUpdateStatus PublishInventory(
      uint64_t displayGeneration, const WaylandEglSurfaceInventory& inventory);
  WaylandEglSurfaceCapabilityUpdateStatus ResetDisplay(uint64_t displayGeneration);

  [[nodiscard]] bool IsOwnerThread() const;

  void SetSemanticGenerationForTest(uint64_t generation);

private:
  friend class CWinSystemWaylandEGLContext;
  friend struct EglSurfaceCapabilityTestAccess;
  [[nodiscard]] WaylandEglSurfaceCapabilityPublication GetPublication() const;
  [[nodiscard]] static bool HasSameSemanticContent(
      const WaylandEglSurfaceCapabilitySnapshot& left,
      const WaylandEglSurfaceCapabilitySnapshot& right);
  WaylandEglSurfaceCapabilityUpdateStatus PublishLocked(
      const WaylandEglSurfaceCapabilitySnapshot& candidate);
  void SetFaultLocked(WaylandEglSurfaceCapabilityFault fault);

  mutable std::mutex m_mutex;
  WaylandEglSurfaceCapabilitySnapshot m_snapshot;
  uint64_t m_activeDisplayGeneration{0};
  WaylandEglSurfaceCapabilityFault m_fault{WaylandEglSurfaceCapabilityFault::NONE};
  WaylandEglInventoryFailure m_queryFailure;
  std::thread::id m_ownerThread;
};
} // namespace KODI::WINDOWING::WAYLAND
