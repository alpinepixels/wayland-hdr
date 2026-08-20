/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "windowing/wayland/OpenGLContextLifetime.h"

#include <cstdint>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

struct StandaloneTerminalOwnershipTransferInput
{
  bool alreadyTransferred{false};
  bool graphPresent{false};
  bool nativeResourcesRetired{false};
  bool observerPresent{false};
  bool currentWindowSystemAvailable{false};
  bool sameWindowSystemIdentity{false};
  uint64_t contextGeneration{};
};

struct StandaloneTerminalOwnershipTransferDecision
{
  RendererTerminalPhysicalOwnershipTransferStatus status{
      RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR};
  bool releaseRendererOwners{false};
};

template<typename RetainObserver>
[[nodiscard]] StandaloneTerminalOwnershipTransferDecision
EvaluateStandaloneTerminalOwnershipTransfer(
    const StandaloneTerminalOwnershipTransferInput& input,
    RetainObserver&& retainObserver)
{
  if (input.alreadyTransferred)
    return {RendererTerminalPhysicalOwnershipTransferStatus::ALREADY_TRANSFERRED, false};

  if (!input.graphPresent || input.nativeResourcesRetired)
    return {RendererTerminalPhysicalOwnershipTransferStatus::NOT_REQUIRED, false};

  if (!input.observerPresent || input.contextGeneration == 0)
    return {RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR, false};

  if (!input.currentWindowSystemAvailable)
    return {RendererTerminalPhysicalOwnershipTransferStatus::CONTEXT_UNAVAILABLE, false};

  if (!input.sameWindowSystemIdentity)
    return {RendererTerminalPhysicalOwnershipTransferStatus::STALE_CONTEXT, false};

  const auto retention = std::forward<RetainObserver>(retainObserver)(input.contextGeneration);

  using KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus;
  switch (retention.status)
  {
    case OpenGLContextObserverRetentionStatus::RETAINED:
      return {RendererTerminalPhysicalOwnershipTransferStatus::TRANSFERRED, true};
    case OpenGLContextObserverRetentionStatus::ALREADY_RETAINED:
      return {RendererTerminalPhysicalOwnershipTransferStatus::ALREADY_TRANSFERRED, true};
    case OpenGLContextObserverRetentionStatus::STALE_GENERATION:
      return {RendererTerminalPhysicalOwnershipTransferStatus::STALE_CONTEXT, false};
    case OpenGLContextObserverRetentionStatus::CONTEXT_UNAVAILABLE:
    case OpenGLContextObserverRetentionStatus::WRONG_STATE:
      return {RendererTerminalPhysicalOwnershipTransferStatus::CONTEXT_UNAVAILABLE, false};
    case OpenGLContextObserverRetentionStatus::INVALID_OBSERVER:
    case OpenGLContextObserverRetentionStatus::ID_EXHAUSTED:
      return {RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR, false};
  }

  return {RendererTerminalPhysicalOwnershipTransferStatus::RETENTION_REJECTED, false};
}

} // namespace KODI::VIDEO::LIBPLACEBO
