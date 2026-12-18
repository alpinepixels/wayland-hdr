/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Internal to Application.cpp: state shared by the owner wait primitives of one
// WaitForOwnerOpportunity call, and their requests. Borrowed pointers only; nothing here
// outlives the call or owns wake, presentation or render authority.

#include "application/Application.h"
#include "application/ApplicationRenderWaitPolicy.h"
#include "application/ApplicationWakeSignal.h"
#include "windowing/WinSystem.h"

#include <chrono>
#include <cstdint>
#include <optional>

struct CApplication::OwnerWaitScope
{
  CApplicationMessageHandling* appWakePort{};
  CWinSystemBase* currentWinSystem{};
  uint64_t appIteration{};
  uint64_t wakeGeneration{};
  RenderPassIdleCounters* counters{};
  const std::optional<KODI::GUILIB::GUIProcessingObservation>* ownerObservation{};
  std::optional<std::chrono::steady_clock::time_point> ownerMaintenanceDeadline;
  bool scopedRenderLoop{};
  //! The pass being waited for; attached once WaitForOwnerOpportunity has one.
  RenderPassOpportunity* pass{};
  //! currentGuiActive() memo for this pass; owner servicing resets it.
  std::optional<bool> guiActiveObservation;
};

struct CApplication::OwnerPortWait
{
  uint64_t generation{};
  std::chrono::steady_clock::time_point deadline;
  bool deferQueueTail{};
  std::optional<CApplicationWakeSignal::NativeMediaWaitHints> reconciled;
  uint64_t deferredFrameCallbackIdentity{};
};

struct CApplication::OwnerWorkWait
{
  uint64_t observedGeneration{};
  std::chrono::steady_clock::time_point deadline;
  float boundMs{};
  bool deferQueueTail{};
  bool exactExecution{};
  std::optional<CApplicationWakeSignal::NativeMediaWaitHints> reconciled;
  OwnerPresentationWaitDeferrals presentationDeferrals{};
  bool* callbackDeferred{};
  uint64_t carriedCallbackIdentity{};
};
