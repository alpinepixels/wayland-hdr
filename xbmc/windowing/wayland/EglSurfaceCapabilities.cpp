/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "EglSurfaceCapabilities.h"

#include <algorithm>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <tuple>

#include "system_egl.h"

#include <EGL/eglext.h>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
bool IsComponentTypeValid(WaylandEglComponentType type)
{
  switch (type)
  {
    case WaylandEglComponentType::UNKNOWN:
    case WaylandEglComponentType::FIXED:
    case WaylandEglComponentType::FLOAT:
      return true;
  }
  return false;
}

bool IsStatusValid(WaylandEglSurfaceCapabilityStatus status)
{
  switch (status)
  {
    case WaylandEglSurfaceCapabilityStatus::UNAVAILABLE:
    case WaylandEglSurfaceCapabilityStatus::INCOMPLETE:
    case WaylandEglSurfaceCapabilityStatus::AVAILABLE:
    case WaylandEglSurfaceCapabilityStatus::FAULT:
      return true;
  }
  return false;
}

bool IsCreationPathStatusValid(WaylandEglCreationPathStatus status)
{
  switch (status)
  {
    case WaylandEglCreationPathStatus::UNSUPPORTED:
    case WaylandEglCreationPathStatus::COMPLETE:
    case WaylandEglCreationPathStatus::INCOMPLETE_CREATION_PATH:
      return true;
  }
  return false;
}

bool HasMinimumChannels(const WaylandEglConfigCandidate& candidate)
{
  return candidate.channels.red >= 8 && candidate.channels.green >= 8 &&
         candidate.channels.blue >= 8 && candidate.channels.alpha >= 8 && candidate.depth >= 16;
}

bool IsInventoryStructurallyValid(const WaylandEglSurfaceInventory& inventory)
{
  return (!inventory.querySucceeded ||
          inventory.failure.operation == WaylandEglInventoryOperation::NONE) &&
         std::all_of(inventory.candidates.begin(), inventory.candidates.end(),
                     [](const WaylandEglConfigCandidate& candidate)
                     { return IsComponentTypeValid(candidate.componentType); });
}

std::optional<WaylandEglConfigCandidate> SelectCandidate(
    const WaylandEglSurfaceInventory& inventory, WaylandEglComponentType componentType)
{
  std::optional<WaylandEglConfigCandidate> selected;
  for (const auto& candidate : inventory.candidates)
  {
    if (!IsComponentTypeValid(candidate.componentType) || !candidate.windowSurface ||
        !candidate.requiredRenderableType || candidate.componentType != componentType ||
        !HasMinimumChannels(candidate))
      continue;

    if (!selected ||
        std::tie(candidate.channels.red, candidate.channels.green, candidate.channels.blue,
                 candidate.channels.alpha, candidate.depth) <
            std::tie(selected->channels.red, selected->channels.green, selected->channels.blue,
                     selected->channels.alpha, selected->depth))
      selected = candidate;
  }
  return selected;
}

WaylandEglConfigCapability MakeCapability(const WaylandEglConfigCandidate& candidate,
                                          bool colorspaceExtension)
{
  return {true,
          candidate.windowSurface,
          candidate.requiredRenderableType,
          colorspaceExtension,
          candidate.componentType,
          candidate.channels};
}

std::set<std::string> ParseExtensionTokens(const char* extensions)
{
  std::set<std::string> result;
  std::istringstream stream{extensions ? extensions : ""};
  for (std::string extension; stream >> extension;)
    result.emplace(std::move(extension));
  return result;
}

WaylandEglSurfaceInventory QueryFailure(IWaylandEglInventoryApi& api,
                                        WaylandEglInventoryOperation operation)
{
  WaylandEglSurfaceInventory result;
  result.failure = {operation, api.GetError()};
  return result;
}
} // namespace

CWaylandEglInventoryQuery::CWaylandEglInventoryQuery(IWaylandEglInventoryApi& api,
                                                     uint32_t requiredRenderableType,
                                                     uint32_t eglSuccess)
  : m_api(api),
    m_requiredRenderableType(requiredRenderableType),
    m_eglSuccess(eglSuccess)
{
}

WaylandEglSurfaceInventory CWaylandEglInventoryQuery::Query() const
{
  const uint32_t preexistingError = m_api.GetError();
  if (preexistingError != m_eglSuccess)
  {
    WaylandEglSurfaceInventory result;
    result.failure = {WaylandEglInventoryOperation::PREEXISTING_ERROR, preexistingError};
    return result;
  }

  const char* extensionString = m_api.QueryString(EGL_EXTENSIONS);
  if (!extensionString)
  {
    WaylandEglSurfaceInventory result;
    const uint32_t error = m_api.GetError();
    result.failure = {error == m_eglSuccess ? WaylandEglInventoryOperation::QUERY_STRING_UNAVAILABLE
                                            : WaylandEglInventoryOperation::QUERY_STRING,
                      error};
    return result;
  }

  const auto extensions = ParseExtensionTokens(extensionString);
  WaylandEglSurfaceInventory inventory;
  inventory.supportsGlColorspace = extensions.contains("EGL_KHR_gl_colorspace");
  inventory.supportsBt2020PqColorspace = extensions.contains("EGL_EXT_gl_colorspace_bt2020_pq");
  inventory.supportsFloatComponents = extensions.contains("EGL_EXT_pixel_format_float");

  int count{0};
  if (!m_api.GetConfigs(nullptr, 0, count))
    return QueryFailure(m_api, WaylandEglInventoryOperation::GET_CONFIG_COUNT);
  if (count < 0)
  {
    inventory.failure = {WaylandEglInventoryOperation::INVALID_VALUE, m_eglSuccess};
    return inventory;
  }

  std::vector<IWaylandEglInventoryApi::ConfigHandle> configs(static_cast<std::size_t>(count));
  int returnedCount{count};
  if (count > 0 && !m_api.GetConfigs(configs.data(), count, returnedCount))
    return QueryFailure(m_api, WaylandEglInventoryOperation::GET_CONFIGS);
  if (returnedCount < 0 || returnedCount > count)
  {
    inventory.failure = {WaylandEglInventoryOperation::INVALID_VALUE, m_eglSuccess};
    return inventory;
  }
  configs.resize(static_cast<std::size_t>(returnedCount));

  const auto getAttribute = [this](IWaylandEglInventoryApi::ConfigHandle config, uint32_t attribute,
                                   WaylandEglInventoryOperation operation, int& value,
                                   WaylandEglSurfaceInventory& failure) -> bool
  {
    if (m_api.GetConfigAttrib(config, attribute, value))
      return true;
    failure = QueryFailure(m_api, operation);
    return false;
  };

  for (const auto config : configs)
  {
    int surfaceType{0};
    int renderableType{0};
    int red{0};
    int green{0};
    int blue{0};
    int alpha{0};
    int depth{0};
    WaylandEglSurfaceInventory failure;
    if (!getAttribute(config, EGL_SURFACE_TYPE, WaylandEglInventoryOperation::GET_SURFACE_TYPE,
                      surfaceType, failure) ||
        !getAttribute(config, EGL_RENDERABLE_TYPE,
                      WaylandEglInventoryOperation::GET_RENDERABLE_TYPE, renderableType, failure) ||
        !getAttribute(config, EGL_RED_SIZE, WaylandEglInventoryOperation::GET_RED_SIZE, red,
                      failure) ||
        !getAttribute(config, EGL_GREEN_SIZE, WaylandEglInventoryOperation::GET_GREEN_SIZE, green,
                      failure) ||
        !getAttribute(config, EGL_BLUE_SIZE, WaylandEglInventoryOperation::GET_BLUE_SIZE, blue,
                      failure) ||
        !getAttribute(config, EGL_ALPHA_SIZE, WaylandEglInventoryOperation::GET_ALPHA_SIZE, alpha,
                      failure) ||
        !getAttribute(config, EGL_DEPTH_SIZE, WaylandEglInventoryOperation::GET_DEPTH_SIZE, depth,
                      failure))
      return failure;

    if (red < 0 || green < 0 || blue < 0 || alpha < 0 || depth < 0)
    {
      inventory.failure = {WaylandEglInventoryOperation::INVALID_VALUE, m_eglSuccess};
      return inventory;
    }

    WaylandEglComponentType componentType = WaylandEglComponentType::FIXED;
    if (inventory.supportsFloatComponents)
    {
      int componentAttribute{0};
      if (!getAttribute(config, EGL_COLOR_COMPONENT_TYPE_EXT,
                        WaylandEglInventoryOperation::GET_COMPONENT_TYPE, componentAttribute,
                        failure))
        return failure;
      if (componentAttribute == EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT)
        componentType = WaylandEglComponentType::FLOAT;
      else if (componentAttribute != EGL_COLOR_COMPONENT_TYPE_FIXED_EXT)
        componentType = WaylandEglComponentType::UNKNOWN;
    }

    inventory.candidates.push_back(
        {(surfaceType & EGL_WINDOW_BIT) != 0,
         (static_cast<uint32_t>(renderableType) & m_requiredRenderableType) ==
             m_requiredRenderableType,
         componentType,
         {static_cast<unsigned int>(red), static_cast<unsigned int>(green),
          static_cast<unsigned int>(blue), static_cast<unsigned int>(alpha)},
         static_cast<unsigned int>(depth)});
  }

  const uint32_t finalError = m_api.GetError();
  if (finalError != m_eglSuccess)
  {
    inventory.failure = {WaylandEglInventoryOperation::FINAL_ERROR_CHECK, finalError};
    return inventory;
  }

  inventory.querySucceeded = true;
  return inventory;
}

bool WaylandEglConfigCapability::IsStructurallyValid() const
{
  if (!IsComponentTypeValid(componentType))
    return false;

  if (!supported)
  {
    return !windowSurface && !requiredRenderableType && !colorspaceExtension &&
           componentType == WaylandEglComponentType::UNKNOWN &&
           channels == WaylandEglChannelDepths{};
  }

  return windowSurface && requiredRenderableType &&
         componentType != WaylandEglComponentType::UNKNOWN && channels.red >= 8 &&
         channels.green >= 8 && channels.blue >= 8 && channels.alpha >= 8;
}

bool WaylandEglSurfaceCapabilitySnapshot::IsStructurallyValid() const
{
  if (semanticGeneration == 0 || !IsStatusValid(status) || !sdr.IsStructurallyValid() ||
      !pqInventory.IsStructurallyValid() || !IsCreationPathStatusValid(pqCreationPath) || nativeHlg)
    return false;

  if (status != WaylandEglSurfaceCapabilityStatus::AVAILABLE)
    return !sdr.supported && !pqInventory.supported &&
           pqCreationPath == WaylandEglCreationPathStatus::UNSUPPORTED && !floatComponentSupport;

  if (sdr.supported &&
      (sdr.componentType != WaylandEglComponentType::FIXED || sdr.colorspaceExtension))
    return false;

  if (pqInventory.supported &&
      (pqInventory.componentType != WaylandEglComponentType::FLOAT ||
       !pqInventory.colorspaceExtension || !floatComponentSupport ||
       pqCreationPath != WaylandEglCreationPathStatus::INCOMPLETE_CREATION_PATH))
    return false;
  if (!pqInventory.supported && pqCreationPath != WaylandEglCreationPathStatus::UNSUPPORTED)
    return false;
  return true;
}

WaylandEglSurfaceCapabilitySnapshot NormalizeWaylandEglSurfaceInventory(
    const WaylandEglSurfaceInventory& inventory, uint64_t semanticGeneration)
{
  WaylandEglSurfaceCapabilitySnapshot result;
  result.semanticGeneration = semanticGeneration;
  if (!inventory.querySucceeded)
  {
    result.status = WaylandEglSurfaceCapabilityStatus::FAULT;
    return result;
  }

  result.status = WaylandEglSurfaceCapabilityStatus::AVAILABLE;
  result.floatComponentSupport = inventory.supportsFloatComponents;

  if (const auto candidate = SelectCandidate(inventory, WaylandEglComponentType::FIXED))
    result.sdr = MakeCapability(*candidate, false);

  if (inventory.supportsGlColorspace && inventory.supportsBt2020PqColorspace &&
      inventory.supportsFloatComponents)
  {
    if (const auto candidate = SelectCandidate(inventory, WaylandEglComponentType::FLOAT))
    {
      result.pqInventory = MakeCapability(*candidate, true);
      result.pqCreationPath = WaylandEglCreationPathStatus::INCOMPLETE_CREATION_PATH;
    }
  }

  return result;
}

CWaylandEglSurfaceCapabilityState::CWaylandEglSurfaceCapabilityState()
{
  m_snapshot.status = WaylandEglSurfaceCapabilityStatus::UNAVAILABLE;
  m_snapshot.semanticGeneration = 1;
}

WaylandEglSurfaceCapabilityUpdateResult CWaylandEglSurfaceCapabilityState::BeginDisplayLifetime(
    uint64_t displayLifetimeGeneration)
{
  std::scoped_lock lock(m_mutex);
  const auto currentThread = std::this_thread::get_id();
  if (m_ownerThread != std::thread::id{} && m_ownerThread != currentThread)
    return {WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD, 0};
  if (m_ownerThread == std::thread::id{})
    m_ownerThread = currentThread;
  if (m_activeDisplayGeneration != 0)
  {
    SetFaultLocked(WaylandEglSurfaceCapabilityFault::INVALID_STATE);
    return {WaylandEglSurfaceCapabilityUpdateStatus::INVALID_STATE, m_activeDisplayGeneration};
  }
  if (displayLifetimeGeneration == 0)
    return {WaylandEglSurfaceCapabilityUpdateStatus::INVALID_STATE, 0};

  WaylandEglSurfaceCapabilitySnapshot candidate;
  candidate.status = WaylandEglSurfaceCapabilityStatus::INCOMPLETE;
  candidate.semanticGeneration = m_snapshot.semanticGeneration;
  const auto status = PublishLocked(candidate);
  if (status == WaylandEglSurfaceCapabilityUpdateStatus::GENERATION_EXHAUSTED)
    return {status, 0};

  m_activeDisplayGeneration = displayLifetimeGeneration;
  m_fault = WaylandEglSurfaceCapabilityFault::NONE;
  m_queryFailure = {};
  return {WaylandEglSurfaceCapabilityUpdateStatus::UPDATED, displayLifetimeGeneration};
}

WaylandEglSurfaceCapabilityUpdateStatus CWaylandEglSurfaceCapabilityState::Probe(
    uint64_t displayGeneration, const IWaylandEglSurfaceInventoryQuery& query)
{
  {
    std::scoped_lock lock(m_mutex);
    if (m_ownerThread != std::thread::id{} && m_ownerThread != std::this_thread::get_id())
      return WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD;
    if (displayGeneration == 0 || displayGeneration != m_activeDisplayGeneration)
      return WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY;
  }

  const auto inventory = query.Query();
  return PublishInventory(displayGeneration, inventory);
}

WaylandEglSurfaceCapabilityUpdateStatus CWaylandEglSurfaceCapabilityState::PublishInventory(
    uint64_t displayGeneration, const WaylandEglSurfaceInventory& inventory)
{
  std::scoped_lock lock(m_mutex);
  if (m_ownerThread != std::thread::id{} && m_ownerThread != std::this_thread::get_id())
    return WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD;
  if (displayGeneration == 0 || displayGeneration != m_activeDisplayGeneration)
    return WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY;

  if (!inventory.querySucceeded)
  {
    WaylandEglSurfaceCapabilitySnapshot candidate;
    candidate.status = WaylandEglSurfaceCapabilityStatus::FAULT;
    candidate.semanticGeneration = m_snapshot.semanticGeneration;
    const auto status = PublishLocked(candidate);
    if (status == WaylandEglSurfaceCapabilityUpdateStatus::GENERATION_EXHAUSTED)
      return status;
    m_queryFailure = inventory.failure;
    if (inventory.failure.operation == WaylandEglInventoryOperation::PREEXISTING_ERROR)
    {
      SetFaultLocked(WaylandEglSurfaceCapabilityFault::PREEXISTING_EGL_ERROR);
      return WaylandEglSurfaceCapabilityUpdateStatus::PREEXISTING_EGL_ERROR;
    }
    SetFaultLocked(WaylandEglSurfaceCapabilityFault::QUERY_FAILED);
    return WaylandEglSurfaceCapabilityUpdateStatus::QUERY_FAILED;
  }

  if (!IsInventoryStructurallyValid(inventory))
  {
    SetFaultLocked(WaylandEglSurfaceCapabilityFault::INVALID_INVENTORY);
    return WaylandEglSurfaceCapabilityUpdateStatus::INVALID_INVENTORY;
  }

  auto candidate = NormalizeWaylandEglSurfaceInventory(inventory, m_snapshot.semanticGeneration);
  if (!candidate.IsStructurallyValid())
  {
    SetFaultLocked(WaylandEglSurfaceCapabilityFault::INVALID_INVENTORY);
    return WaylandEglSurfaceCapabilityUpdateStatus::INVALID_INVENTORY;
  }

  const auto status = PublishLocked(candidate);
  if (status == WaylandEglSurfaceCapabilityUpdateStatus::UPDATED ||
      status == WaylandEglSurfaceCapabilityUpdateStatus::UNCHANGED)
  {
    m_fault = WaylandEglSurfaceCapabilityFault::NONE;
    m_queryFailure = {};
  }
  return status;
}

WaylandEglSurfaceCapabilityUpdateStatus CWaylandEglSurfaceCapabilityState::ResetDisplay(
    uint64_t displayGeneration)
{
  std::scoped_lock lock(m_mutex);
  if (m_ownerThread != std::thread::id{} && m_ownerThread != std::this_thread::get_id())
    return WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD;
  if (displayGeneration == 0 || displayGeneration != m_activeDisplayGeneration)
    return WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY;

  WaylandEglSurfaceCapabilitySnapshot candidate;
  candidate.status = WaylandEglSurfaceCapabilityStatus::UNAVAILABLE;
  candidate.semanticGeneration = m_snapshot.semanticGeneration;
  const auto status = PublishLocked(candidate);
  if (status == WaylandEglSurfaceCapabilityUpdateStatus::GENERATION_EXHAUSTED)
    return status;

  m_activeDisplayGeneration = 0;
  m_fault = WaylandEglSurfaceCapabilityFault::NONE;
  m_queryFailure = {};
  return status;
}

WaylandEglSurfaceCapabilityPublication CWaylandEglSurfaceCapabilityState::GetPublication() const
{
  std::scoped_lock lock(m_mutex);
  return {m_snapshot, m_activeDisplayGeneration, m_fault, m_queryFailure};
}

bool CWaylandEglSurfaceCapabilityState::IsOwnerThread() const
{
  std::scoped_lock lock(m_mutex);
  return m_ownerThread != std::thread::id{} && m_ownerThread == std::this_thread::get_id();
}

void CWaylandEglSurfaceCapabilityState::SetSemanticGenerationForTest(uint64_t generation)
{
  std::scoped_lock lock(m_mutex);
  m_snapshot.semanticGeneration = generation;
}

bool CWaylandEglSurfaceCapabilityState::HasSameSemanticContent(
    const WaylandEglSurfaceCapabilitySnapshot& left,
    const WaylandEglSurfaceCapabilitySnapshot& right)
{
  return left.status == right.status && left.sdr == right.sdr &&
         left.pqInventory == right.pqInventory && left.pqCreationPath == right.pqCreationPath &&
         left.nativeHlg == right.nativeHlg &&
         left.floatComponentSupport == right.floatComponentSupport;
}

WaylandEglSurfaceCapabilityUpdateStatus CWaylandEglSurfaceCapabilityState::PublishLocked(
    const WaylandEglSurfaceCapabilitySnapshot& candidate)
{
  if (HasSameSemanticContent(m_snapshot, candidate))
    return WaylandEglSurfaceCapabilityUpdateStatus::UNCHANGED;
  if (m_snapshot.semanticGeneration == std::numeric_limits<uint64_t>::max())
  {
    SetFaultLocked(WaylandEglSurfaceCapabilityFault::GENERATION_EXHAUSTED);
    return WaylandEglSurfaceCapabilityUpdateStatus::GENERATION_EXHAUSTED;
  }

  auto published = candidate;
  published.semanticGeneration = m_snapshot.semanticGeneration + 1;
  m_snapshot = std::move(published);
  return WaylandEglSurfaceCapabilityUpdateStatus::UPDATED;
}

void CWaylandEglSurfaceCapabilityState::SetFaultLocked(WaylandEglSurfaceCapabilityFault fault)
{
  m_fault = fault;
}
} // namespace KODI::WINDOWING::WAYLAND
