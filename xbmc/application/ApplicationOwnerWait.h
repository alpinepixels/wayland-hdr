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

#include "network/EventServer.h"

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
  std::optional<std::chrono::steady_clock::time_point> maintenanceDeadline;
  std::optional<std::chrono::steady_clock::time_point> displayAdaptationPollDeadline;
  uint64_t pendingFrameCallbackIdentity{};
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

//! One native owner wait: its deadlines, deferrals, initial wake result and release witness.
//! `current` is the wait's live deadline observation, which continuations refresh.
struct CApplication::NativeOwnerWait
{
  OwnerPresentationDeadlines* current{};
  bool exactExecution{};
  KODI::APPLICATION::NativeOwnerWaitCause waitCause{};
  std::optional<std::chrono::steady_clock::time_point> deadline;
  EVENTSERVER::CEventServer* eventServer{};
  std::chrono::steady_clock::time_point until;
  const OwnerPresentationWaitDeferrals* presentationDeferrals{};
  bool deferQueueTail{};
  bool deferPlayerCacheLevel{};
  bool exactReleaseWait{};
  const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>* reconciled{};
  const char* releaseWaitBlocker{};
  uint64_t releaseWaitIdentity{};
  bool callbackDeferred{};
  const CApplicationWakeSignal::WaitResult* result{};
};

struct CApplication::OwnerWaitTrace
{
  std::chrono::steady_clock::time_point bound;
  std::chrono::steady_clock::time_point base;
  KODI::APPLICATION::NativeOwnerWaitCause cause{};
  bool execution{};
  uint64_t callbackIdentity{};
};

struct CApplication::OwnerFeedbackContinuation
{
  const CApplicationWakeSignal::WaitResult* feedbackResult{};
  std::chrono::steady_clock::time_point feedbackUntil;
  bool feedbackDeferQueueTail{};
  bool feedbackDeferPlayerCacheLevel{};
  bool feedbackCallbackDeferred{};
  const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>* feedbackHints{};
  const OwnerPresentationWaitDeferrals* feedbackDeferrals{};
};

struct CApplication::OwnerPreparationContinuation
{
  const CApplicationWakeSignal::WaitResult* preparationResult{};
  const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>* preparationHints{};
  uint64_t callbackMarker{};
};
