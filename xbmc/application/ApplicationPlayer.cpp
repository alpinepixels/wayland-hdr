/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationPlayer.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/ApplicationRenderWaitPolicy.h"
#include "cores/DataCacheCore.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/VideoPlayer.h"
#include "cores/playercorefactory/PlayerCoreFactory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <typeinfo>

using namespace KODI;
using namespace std::chrono_literals;

namespace
{
std::atomic<std::uint64_t> g_playbackAdaptationIssuerLifetime{0};
std::atomic<std::uint64_t> g_playbackDisplaySessionSequence{0};

std::uint64_t NextPlaybackAdaptationIssuerLifetime()
{
  auto value = g_playbackAdaptationIssuerLifetime.load(std::memory_order_relaxed);
  while (value != std::numeric_limits<std::uint64_t>::max())
  {
    if (g_playbackAdaptationIssuerLifetime.compare_exchange_weak(value, value + 1,
                                                                 std::memory_order_relaxed))
      return value + 1;
  }
  return 0;
}

KODI::WINDOWING::PlaybackSessionIdentity NextPlaybackDisplaySessionIdentity()
{
  auto value = g_playbackDisplaySessionSequence.load(std::memory_order_relaxed);
  while (value != std::numeric_limits<std::uint64_t>::max())
  {
    if (g_playbackDisplaySessionSequence.compare_exchange_weak(value, value + 1,
                                                               std::memory_order_relaxed))
      return {value + 1};
  }
  return {};
}

constexpr auto MODE_INTENT_ADMISSION_WINDOW = 5s;
} // namespace

CApplicationPlayer::CApplicationPlayer()
  : m_adaptationIssuerLifetime{NextPlaybackAdaptationIssuerLifetime()},
    m_restorationIssuerLifetime{NextPlaybackAdaptationIssuerLifetime()}
{
}

void CApplicationPlayer::PublishPlaybackDisplayAdaptationEvidence(
    KODI::WINDOWING::PlaybackVideoContentEvidence evidence, bool itemBoundary, bool stopped)
{
  using namespace KODI::WINDOWING;
  if (!evidence.IsValid())
    return;

  auto* const winSystem = CServiceBroker::GetWinSystem();
  const auto session = evidence.session;
  const auto contentRevision = evidence.contentRevision;
  const auto nativeColourRequirement = evidence.nativeColourRequirement.value;

  {
    std::lock_guard lock{m_adaptationMailboxMutex};
    const auto& latest = m_latestPublishedAdaptationIdentity;
    if (latest.session.IsValid() &&
        (evidence.session.value < latest.session.value ||
         (evidence.session == latest.session &&
          (evidence.contentRevision.value < latest.contentRevision.value ||
           (m_latestPublishedAdaptationStopped && !stopped)))))
      return;
    bool boundary = itemBoundary;
    if (!stopped && m_adaptationMailbox && !m_adaptationMailbox->stopped &&
        m_adaptationMailbox->evidence.session == evidence.session)
      boundary = boundary || m_adaptationMailbox->itemBoundary;
    if (latest.session != evidence.session)
      m_latestPublishedAdaptationStopped = false;
    if (stopped)
      m_latestPublishedAdaptationStopped = true;
    m_latestPublishedAdaptationIdentity = {evidence.session, evidence.contentRevision};
    m_adaptationMailbox = AdaptationMailboxEntry{std::move(evidence), boundary, stopped};
    if (winSystem)
      winSystem->PublishPlaybackDisplayModeAuthorization(
          {session, contentRevision, boundary, stopped, nativeColourRequirement});
  }
  RequestPlaybackDisplayAdaptationEvaluation();
}

void CApplicationPlayer::RequestPlaybackDisplayAdaptationEvaluation() noexcept
{
  m_adaptationEvaluationRequested.store(true, std::memory_order_release);
}

void CApplicationPlayer::WithdrawUnsubmittedPlaybackIntent()
{
  if (!m_pendingAdaptationRequest)
    return;
  if (auto* const winSystem = CServiceBroker::GetWinSystem())
  {
    const auto result = winSystem->WithdrawPlaybackDisplayModeIntent(*m_pendingAdaptationRequest);
    CLog::Log(LOGDEBUG, "DISPLAY-ADAPTATION withdraw issuer={} sequence={} result={}",
              m_pendingAdaptationRequest->issuerLifetime, m_pendingAdaptationRequest->sequence,
              static_cast<int>(result));
  }
  m_pendingAdaptationRequest.reset();
}

void CApplicationPlayer::WithdrawUnsubmittedRestorationIntent()
{
  if (!m_pendingRestorationRequest)
    return;
  if (auto* const winSystem = CServiceBroker::GetWinSystem())
  {
    const auto result = winSystem->WithdrawPlaybackDisplayModeIntent(*m_pendingRestorationRequest);
    CLog::Log(LOGDEBUG, "DISPLAY-ADAPTATION restoration-withdraw issuer={} sequence={} result={}",
              m_pendingRestorationRequest->issuerLifetime, m_pendingRestorationRequest->sequence,
              static_cast<int>(result));
  }
  m_pendingRestorationRequest.reset();
}

void CApplicationPlayer::ProgressPlaybackDisplayAdaptation()
{
  using namespace KODI::WINDOWING;

  std::optional<AdaptationMailboxEntry> update;
  {
    std::lock_guard lock{m_adaptationMailboxMutex};
    if (m_adaptationMailbox)
    {
      update = std::move(m_adaptationMailbox);
      m_adaptationMailbox.reset();
    }
  }

  if (update)
  {
    const auto& evidence = update->evidence;
    if (!m_adaptationSession.IsValid() || evidence.session.value >= m_adaptationSession.value)
    {
      const bool newSession = evidence.session != m_adaptationSession;
      if (newSession || update->itemBoundary || update->stopped)
        WithdrawUnsubmittedPlaybackIntent();

      if (newSession)
      {
        m_adaptationSession = evidence.session;
        if (!m_displaySessionIdentity.IsValid())
        {
          m_displaySessionIdentity = NextPlaybackDisplaySessionIdentity();
          m_displaySessionContract.reset();
          m_originalPhysicalBaseline.reset();
          m_lastKodiVerifiedMode.reset();
          m_hasKodiOwnedModeChange = false;
          m_restorationObligation = false;
          m_externalOwnershipSuperseded = false;
          m_restorationDisposition = PlaybackDisplayRestorationDisposition::NOT_REQUIRED;
        }
        m_adaptationItemStartPending = !update->stopped;
        m_adaptationItemStartRevision = {};
      }
      if (!update->stopped && m_pendingRestorationRequest)
        WithdrawUnsubmittedRestorationIntent();
      if (update->itemBoundary)
      {
        m_adaptationItemStartPending = true;
        // The open-file notice has no stream facts. Bind the item-start revision when the first
        // configured video stream and decoded scan evidence arrive.
        m_adaptationItemStartRevision = {};
      }
      m_adaptationPlaybackStopped = update->stopped;
      if (update->stopped)
      {
        m_adaptationEvidence.reset();
        m_adaptationItemStartPending = false;
        if (m_displaySessionContract &&
            m_displaySessionContract->Session() == m_displaySessionIdentity)
        {
          auto progress = m_displaySessionContract->Progress();
          progress.contentRevision = evidence.contentRevision;
          progress.pendingRequest.reset();
          progress.restorationObligation = m_restorationObligation;
          progress.restorationDisposition = m_restorationDisposition;
          if (auto updated = m_displaySessionContract->WithProgress(std::move(progress)))
            m_displaySessionContract = std::move(updated);
        }
      }
      else
      {
        m_adaptationEvidence = evidence;
        if (!m_displaySessionIdentity.IsValid())
        {
          m_displaySessionIdentity = NextPlaybackDisplaySessionIdentity();
          m_displaySessionContract.reset();
          m_originalPhysicalBaseline.reset();
          m_lastKodiVerifiedMode.reset();
          m_hasKodiOwnedModeChange = false;
          m_restorationObligation = false;
          m_externalOwnershipSuperseded = false;
          m_restorationDisposition = PlaybackDisplayRestorationDisposition::NOT_REQUIRED;
        }
        if (m_adaptationItemStartPending && !m_adaptationItemStartRevision.IsValid() &&
            evidence.effectivePresentationCadence.IsQualified())
          m_adaptationItemStartRevision = evidence.contentRevision;
        if (m_displaySessionContract &&
            m_displaySessionContract->Session() == m_displaySessionIdentity)
        {
          auto progress = m_displaySessionContract->Progress();
          progress.contentRevision = evidence.contentRevision;
          if (!m_pendingAdaptationRequest)
            progress.pendingRequest.reset();
          progress.restorationObligation = m_restorationObligation;
          progress.restorationDisposition = m_restorationDisposition;
          if (auto updated = m_displaySessionContract->WithProgress(std::move(progress)))
            m_displaySessionContract = std::move(updated);
        }
      }
      m_lastAdaptationEvidence.reset();
    }
  }

  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return;

  // Reconcile all exact requests, including work whose playback item has ended. Outcome reads
  // and consumption happen on the application owner, outside the evidence mailbox lock.
  const auto restorationScope =
      m_displaySessionContract && m_displaySessionContract->Session() == m_displaySessionIdentity
          ? m_displaySessionContract->RestorationScope()
          : PhysicalDisplayRestorationScope::MODE_ONLY;
  using ConfigurationComparison = PhysicalDisplayConfigurationComparison;

  for (auto request = m_trackedAdaptationRequests.begin();
       request != m_trackedAdaptationRequests.end();)
  {
    auto outcome = winSystem->GetPlaybackDisplayModeOutcome(request->intent.identity);
    if (!outcome)
    {
      ++request;
      continue;
    }
    if (!outcome->IsValid() || outcome->request != request->intent.identity ||
        outcome->origin != request->intent.origin ||
        !MatchesPlaybackDisplayConfigurationOutcome(*outcome, request->intent))
    {
      CLog::Log(LOGERROR,
                "DISPLAY-ADAPTATION invalid outcome issuer={} sequence={} outcomeValid={} "
                "matchesIntent={}",
                request->intent.identity.issuerLifetime, request->intent.identity.sequence,
                outcome->IsValid(),
                MatchesPlaybackDisplayConfigurationOutcome(*outcome, request->intent));
      ++request;
      continue;
    }

    if (request->lastObservedOutcome != outcome->outcome)
    {
      CLog::Log(LOGDEBUG,
                "DISPLAY-ADAPTATION outcome session={} issuer={} sequence={} state={} "
                "nativeRelease={} transaction={}",
                request->session.value, request->intent.identity.issuerLifetime,
                request->intent.identity.sequence, static_cast<int>(outcome->outcome),
                static_cast<int>(outcome->nativeConfiguration),
                outcome->transaction ? outcome->transaction->sequence : 0);
      request->lastObservedOutcome = outcome->outcome;
    }

    const bool submitted = outcome->HasOutstandingNativeReconciliation();
    if (submitted && request->restorationRequired)
    {
      m_restorationObligation = true;
      m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
    }
    if (submitted && m_pendingAdaptationRequest == request->intent.identity)
      m_pendingAdaptationRequest.reset();
    if (submitted && m_pendingRestorationRequest == request->intent.identity)
      m_pendingRestorationRequest.reset();

    std::optional<KodiVerifiedPhysicalDisplayMode> verified;
    if (outcome->IsPhysicallyVerified() && outcome->transaction && outcome->verifiedPhysicalState)
    {
      const auto record = MakeKodiVerifiedPhysicalConfiguration(
          *outcome, request->intent,
          request->displaySession.IsValid() ? request->displaySession : request->session,
          restorationScope);
      if (record)
      {
        verified = *record;
        m_lastKodiVerifiedMode = *record;
        const bool equalsOriginal =
            m_originalPhysicalBaseline &&
            ComparePhysicalDisplayConfiguration(record->observation, *m_originalPhysicalBaseline,
                                                restorationScope) == ConfigurationComparison::MATCH;
        m_hasKodiOwnedModeChange =
            request->intent.purpose != DisplayModeRequestPurpose::PLAYBACK_RESTORATION &&
            !equalsOriginal;
        if (request->restorationRequired && m_hasKodiOwnedModeChange)
        {
          m_restorationObligation = true;
          m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
        }
        if (m_displaySessionContract &&
            m_displaySessionContract->Session() == request->displaySession)
        {
          auto progress = m_displaySessionContract->Progress();
          progress.lastKodiVerifiedMode = *record;
          progress.pendingRequest.reset();
          progress.submittedTransaction.reset();
          progress.restorationObligation =
              progress.restorationObligation || m_restorationObligation;
          progress.restorationDisposition = m_restorationDisposition;
          if (auto updated = m_displaySessionContract->WithProgress(std::move(progress)))
            m_displaySessionContract = std::move(updated);
        }
      }
      else
      {
        CLog::Log(LOGERROR,
                  "DISPLAY-ADAPTATION physical verification did not match exact request "
                  "issuer={} sequence={}",
                  request->intent.identity.issuerLifetime, request->intent.identity.sequence);
        ++request;
        continue;
      }
    }

    if (submitted && outcome->transaction && m_displaySessionContract &&
        m_displaySessionContract->Session() == request->displaySession)
    {
      auto progress = m_displaySessionContract->Progress();
      if (submitted)
      {
        progress.pendingRequest.reset();
        progress.submittedTransaction =
            PlaybackSessionTransactionIdentity{request->displaySession, *outcome->transaction};
      }
      if (auto updated = m_displaySessionContract->WithProgress(std::move(progress)))
        m_displaySessionContract = std::move(updated);
    }

    if (outcome->CanStartAnotherNativeTransaction())
    {
      auto consumed = winSystem->ConsumePlaybackDisplayModeOutcome(request->intent.identity);
      if (consumed && consumed->IsValid() &&
          MatchesPlaybackDisplayConfigurationOutcome(*consumed, request->intent) &&
          consumed->CanStartAnotherNativeTransaction())
      {
        const bool restorationRequest =
            request->intent.purpose == DisplayModeRequestPurpose::PLAYBACK_RESTORATION;
        const bool restorationVerified =
            restorationRequest && consumed->IsPhysicallyVerified() && m_originalPhysicalBaseline &&
            ComparePhysicalDisplayConfiguration(*consumed->verifiedPhysicalState,
                                                *m_originalPhysicalBaseline, restorationScope) ==
                ConfigurationComparison::MATCH;
        const auto colourEffect = AssessTerminalColourConfigurationEffect(*consumed, request->intent);
        const bool unattributedColourEffect =
            colourEffect && *colourEffect != PhysicalDisplayConfigurationEffect::BASELINE_UNCHANGED;
        m_lastReconciledOutcome = std::move(consumed);
        if (unattributedColourEffect)
        {
          // The native callback is terminal, but this is not a Kodi-owned physical result.
          // Preserve the original obligation and historical owner; do not write over an
          // unattributed configuration. Shutdown will report terminal unrestorability.
          m_restorationObligation = true;
          m_hasKodiOwnedModeChange = false;
          m_restorationDisposition =
              PlaybackDisplayRestorationDisposition::COLOUR_EFFECT_UNATTRIBUTED;
          CLog::Log(LOGWARNING,
                    "DISPLAY-ADAPTATION terminal colour effect unattributed session={} effect={}",
                    request->displaySession.value, static_cast<int>(*colourEffect));
        }
        else if (colourEffect && restorationRequest)
        {
          // The failed restoration left its transaction baseline unchanged. Retain the
          // verified owner and report the failed restoration rather than retry forever.
          m_restorationObligation = true;
          m_restorationDisposition =
              PlaybackDisplayRestorationDisposition::COLOUR_RESTORATION_FAILED;
          CLog::Log(LOGWARNING,
                    "DISPLAY-ADAPTATION terminal colour restoration failed session={}",
                    request->displaySession.value);
        }
        else if (restorationVerified)
        {
          m_restorationObligation = false;
          m_restorationDisposition =
              PlaybackDisplayRestorationDisposition::RESTORATION_VERIFIED_AND_RELEASED;
          m_pendingRestorationRequest.reset();
        }
        else if (restorationRequest)
        {
          m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
          m_pendingRestorationRequest.reset();
        }
        if (m_displaySessionContract &&
            m_displaySessionContract->Session() == request->displaySession)
        {
          auto progress = m_displaySessionContract->Progress();
          progress.pendingRequest.reset();
          if (!m_lastReconciledOutcome->HasOutstandingNativeReconciliation())
            progress.submittedTransaction.reset();
          if (verified)
            progress.lastKodiVerifiedMode = *verified;
          progress.restorationObligation =
              progress.restorationObligation || m_restorationObligation;
          progress.restorationDisposition = m_restorationDisposition;
          if (auto updated = m_displaySessionContract->WithProgress(std::move(progress)))
            m_displaySessionContract = std::move(updated);
        }
        if (m_pendingAdaptationRequest == request->intent.identity)
        {
          if (m_lastReconciledOutcome->outcome ==
                  PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION &&
              request->initialRefreshOpportunityConsumed &&
              m_adaptationItemStartRevision.IsValid() &&
              request->intent.contentRevision == std::optional{m_adaptationItemStartRevision})
            m_adaptationItemStartPending = true;
          m_pendingAdaptationRequest.reset();
        }
        if (m_pendingRestorationRequest == request->intent.identity)
          m_pendingRestorationRequest.reset();
        request = m_trackedAdaptationRequests.erase(request);
        continue;
      }
    }
    ++request;
  }

  const auto backend = winSystem->GetPhysicalDisplayAdaptationBackendStatus();
  if (!UsesNativePlaybackDisplayAdaptation(backend))
    return;
  const auto& graphicsContext = winSystem->GetGfxContext();
  const bool fullscreenRoot = graphicsContext.IsFullScreenRoot();
  const bool fullscreenVideo = graphicsContext.IsFullScreenVideo();
  const bool queuedNextItem = m_nextItem.pItem != nullptr;

  // A terminal protocol result with unattributed physical effect must never be converted
  // into a fresh adaptation or restoration attempt within the same display session.
  if (m_restorationDisposition == PlaybackDisplayRestorationDisposition::COLOUR_EFFECT_UNATTRIBUTED ||
      m_restorationDisposition == PlaybackDisplayRestorationDisposition::COLOUR_RESTORATION_FAILED)
  {
    WithdrawUnsubmittedPlaybackIntent();
    WithdrawUnsubmittedRestorationIntent();
    if (m_adaptationPlaybackStopped && !queuedNextItem && m_trackedAdaptationRequests.empty() &&
        !backend.transactionOutstanding && m_displaySessionIdentity.IsValid())
    {
      // Native completion without physical attribution cannot authorize a
      // restoration. Explicitly close the exact baseline owner before allowing
      // the next independent playback session to acquire authority.
      winSystem->ReleasePlaybackDisplaySession(m_displaySessionIdentity);
      m_displaySessionIdentity = {};
    }
    return;
  }

  const auto snapshot = winSystem->GetQualifiedPhysicalDisplaySnapshot();
  PhysicalAuthorityKey authority;
  if (snapshot)
  {
    authority.association = snapshot->inventory.association;
    authority.catalogue = snapshot->inventory.catalogue;
    authority.state = snapshot->currentObservation ? snapshot->currentObservation->state
                                                   : DisplayQualificationState::UNKNOWN;
    if (snapshot->currentObservation)
    {
      authority.observation = snapshot->currentObservation->identity;
      authority.mode = snapshot->currentObservation->currentMode;
      authority.nativeMode = snapshot->currentObservation->currentNativeModeIdentity;
    }
  }

  const auto policy = CDisplaySettings::GetInstance().GetDisplayAdaptationPolicy(snapshot);
  const auto policyRevision = policy ? std::optional{policy->revision} : std::nullopt;
  if (policy && RequiresPlaybackModeRestoration(policy->refreshAdjustment) &&
      m_hasKodiOwnedModeChange && !m_externalOwnershipSuperseded)
  {
    m_restorationObligation = true;
    if (m_restorationDisposition == PlaybackDisplayRestorationDisposition::NOT_REQUIRED)
      m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
  }
  if (policy && RequiresPlaybackModeRestoration(policy->refreshAdjustment))
  {
    for (auto& tracked : m_trackedAdaptationRequests)
    {
      const auto outcome = winSystem->GetPlaybackDisplayModeOutcome(tracked.intent.identity);
      if (outcome &&
          (outcome->HasOutstandingNativeReconciliation() || outcome->IsPhysicallyVerified()))
      {
        tracked.restorationRequired = true;
        m_restorationObligation = true;
        m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
      }
    }
  }
  const bool requestedEvaluation =
      m_adaptationEvaluationRequested.exchange(false, std::memory_order_acq_rel);
  const bool inputsChanged = (requestedEvaluation && !m_lastAdaptationDecision) ||
                             m_lastAdaptationEvidence != m_adaptationEvidence ||
                             m_lastAdaptationPolicyRevision != policyRevision ||
                             m_lastAdaptationAuthority != std::optional{authority} ||
                             m_lastAdaptationBackendStatus != std::optional{backend} ||
                             m_lastItemStartPending != m_adaptationItemStartPending ||
                             m_lastAdaptationPlaybackStopped != m_adaptationPlaybackStopped ||
                             m_lastQueuedNextItem != queuedNextItem ||
                             m_lastRestorationObligation != m_restorationObligation ||
                             m_lastRestorationDisposition != m_restorationDisposition ||
                             m_lastFullscreenVideo != fullscreenVideo ||
                             m_lastFullscreenRoot != fullscreenRoot;
  if (!inputsChanged)
    return;

  m_lastAdaptationEvidence = m_adaptationEvidence;
  m_lastAdaptationPolicyRevision = policyRevision;
  m_lastAdaptationAuthority = authority;
  m_lastAdaptationBackendStatus = backend;
  m_lastItemStartPending = m_adaptationItemStartPending;
  m_lastAdaptationPlaybackStopped = m_adaptationPlaybackStopped;
  m_lastQueuedNextItem = queuedNextItem;
  m_lastRestorationObligation = m_restorationObligation;
  m_lastRestorationDisposition = m_restorationDisposition;
  m_lastFullscreenVideo = fullscreenVideo;
  m_lastFullscreenRoot = fullscreenRoot;

  const auto updateDisplaySessionProgress = [&]()
  {
    if (!m_displaySessionContract ||
        m_displaySessionContract->Session() != m_displaySessionIdentity)
      return;
    auto progress = m_displaySessionContract->Progress();
    if (m_adaptationEvidence)
      progress.contentRevision = m_adaptationEvidence->contentRevision;
    if (m_lastKodiVerifiedMode && m_lastKodiVerifiedMode->session == m_displaySessionIdentity)
      progress.lastKodiVerifiedMode = m_lastKodiVerifiedMode;
    progress.pendingRequest.reset();
    if (m_pendingAdaptationRequest)
      progress.pendingRequest =
          PlaybackSessionRequestIdentity{m_displaySessionIdentity, *m_pendingAdaptationRequest};
    else if (m_pendingRestorationRequest)
      progress.pendingRequest =
          PlaybackSessionRequestIdentity{m_displaySessionIdentity, *m_pendingRestorationRequest};
    progress.restorationObligation = m_restorationObligation;
    progress.restorationDisposition = m_restorationDisposition;
    if (auto updated = m_displaySessionContract->WithProgress(std::move(progress)))
      m_displaySessionContract = std::move(updated);
  };

  const auto hasUnresolvedNativeWork = [&]()
  {
    if (backend.transactionOutstanding)
      return true;
    return std::any_of(
        m_trackedAdaptationRequests.begin(), m_trackedAdaptationRequests.end(),
        [&](const auto& tracked)
        {
          const auto outcome = winSystem->GetPlaybackDisplayModeOutcome(tracked.intent.identity);
          if (!outcome || !MatchesPlaybackDisplayConfigurationOutcome(*outcome, tracked.intent) ||
              !outcome->CanStartAnotherNativeTransaction())
            return true;
          return outcome->outcome == PhysicalDisplayTransactionOutcomeKind::PENDING_ADMISSION;
        });
  };

  // A newer event-qualified physical observation that no longer matches Kodi's last verified
  // mode means physical ownership has changed. Do not restore over that external choice.
  if (!m_externalOwnershipSuperseded && m_lastKodiVerifiedMode && snapshot &&
      snapshot->HasQualifiedCurrentMode() && !hasUnresolvedNativeWork() &&
      snapshot->currentObservation->association.output.IsSamePhysicalDisplay(
          m_lastKodiVerifiedMode->observation.association.output))
  {
    const auto& current = *snapshot->currentObservation;
    const auto& verified = m_lastKodiVerifiedMode->observation;
    const bool newerObservation = current.identity.publisher != verified.identity.publisher ||
                                  current.identity.generation > verified.identity.generation;
    const auto comparison =
        CompareCurrentKodiVerifiedConfiguration(current, *m_lastKodiVerifiedMode);
    if (newerObservation && comparison == ConfigurationComparison::MISMATCH)
    {
      const bool alreadyAtOriginal =
          m_originalPhysicalBaseline &&
          ComparePhysicalDisplayConfiguration(current, *m_originalPhysicalBaseline,
                                              restorationScope) == ConfigurationComparison::MATCH;
      m_externalOwnershipSuperseded = true;
      m_hasKodiOwnedModeChange = false;
      m_restorationObligation = false;
      m_restorationDisposition =
          alreadyAtOriginal ? PlaybackDisplayRestorationDisposition::ALREADY_AT_ORIGINAL_MODE
                            : PlaybackDisplayRestorationDisposition::EXTERNAL_OWNERSHIP_SUPERSEDED;
      WithdrawUnsubmittedPlaybackIntent();
      WithdrawUnsubmittedRestorationIntent();
      CLog::Log(LOGDEBUG,
                "DISPLAY-ADAPTATION ownership=EXTERNAL session={} observationGeneration={} "
                "alreadyAtOriginal={}",
                m_displaySessionIdentity.value, current.identity.generation, alreadyAtOriginal);
      updateDisplaySessionProgress();
    }
  }

  if (m_externalOwnershipSuperseded)
  {
    WithdrawUnsubmittedPlaybackIntent();
    WithdrawUnsubmittedRestorationIntent();
    updateDisplaySessionProgress();
    if (m_adaptationPlaybackStopped && !queuedNextItem && m_trackedAdaptationRequests.empty() &&
        !backend.transactionOutstanding)
    {
      m_originalPhysicalBaseline.reset();
      m_lastKodiVerifiedMode.reset();
      m_hasKodiOwnedModeChange = false;
      winSystem->ReleasePlaybackDisplaySession(m_displaySessionIdentity);
      m_displaySessionIdentity = {};
    }
    return;
  }

  if (ShouldBeginPlaybackModeRestoration(m_adaptationPlaybackStopped, queuedNextItem,
                                         m_restorationObligation))
  {
    WithdrawUnsubmittedPlaybackIntent();
    if (m_pendingRestorationRequest)
    {
      m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUESTED;
      updateDisplaySessionProgress();
      return;
    }
    if (!m_displaySessionIdentity.IsValid())
    {
      m_restorationDisposition = PlaybackDisplayRestorationDisposition::ORIGINAL_MODE_UNAVAILABLE;
      updateDisplaySessionProgress();
      return;
    }
    const auto assessment = AssessPlaybackDisplayRestoration(
        m_originalPhysicalBaseline, m_lastKodiVerifiedMode, snapshot.get(),
        backend.physicalOutputAvailable, hasUnresolvedNativeWork(), restorationScope);
    m_restorationDisposition = assessment.disposition;
    if (assessment.disposition == PlaybackDisplayRestorationDisposition::ALREADY_AT_ORIGINAL_MODE)
    {
      m_restorationObligation = false;
      m_hasKodiOwnedModeChange = false;
      updateDisplaySessionProgress();
      goto finish_display_session;
    }
    if (assessment.disposition ==
        PlaybackDisplayRestorationDisposition::EXTERNAL_OWNERSHIP_SUPERSEDED)
    {
      // A different exact current mode without a matching Kodi-verified outcome belongs to an
      // external or unresolved owner. Preserve the disposition and never overwrite it.
      m_externalOwnershipSuperseded = true;
      m_restorationObligation = false;
      m_hasKodiOwnedModeChange = false;
      updateDisplaySessionProgress();
      return;
    }
    if (!assessment.target)
    {
      updateDisplaySessionProgress();
      return;
    }

    if (!policy || !policy->IsValid() || !backend.newRequestsPermitted ||
        !backend.nativeExecutionAvailable || !backend.currentModeQualified ||
        backend.transactionOutstanding)
    {
      m_restorationDisposition =
          PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE;
      updateDisplaySessionProgress();
      return;
    }

    if (m_restorationIssuerLifetime == 0 ||
        m_restorationRequestSequence == std::numeric_limits<std::uint64_t>::max())
    {
      CLog::Log(LOGERROR, "DISPLAY-ADAPTATION restoration request identity exhausted");
      m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
      updateDisplaySessionProgress();
      return;
    }

    const DisplayModeRequestIdentity identity{m_restorationIssuerLifetime,
                                              ++m_restorationRequestSequence};
    PhysicalDisplayModeIntent intent;
    intent.identity = identity;
    intent.origin = DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION;
    intent.purpose = DisplayModeRequestPurpose::PLAYBACK_RESTORATION;
    intent.session = m_displaySessionIdentity;
    intent.displaySession = m_displaySessionIdentity;
    intent.output = snapshot->inventory.association;
    intent.target = *assessment.target;
    intent.configuration = assessment.configuration;
    intent.admissionDeadline = std::chrono::steady_clock::now() + MODE_INTENT_ADMISSION_WINDOW;
    intent.policyRevision = policy->revision;
    if (!IsPlaybackDisplayConfigurationQualified(intent, *snapshot, backend,
                                                 std::chrono::steady_clock::now(),
                                                 DISPLAY_MODE_OBSERVATION_MAX_AGE))
    {
      m_restorationDisposition =
          PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE;
      updateDisplaySessionProgress();
      return;
    }

    const auto latestSnapshot = winSystem->GetQualifiedPhysicalDisplaySnapshot();
    const auto latestBackend = winSystem->GetPhysicalDisplayAdaptationBackendStatus();
    const auto latestPolicy =
        CDisplaySettings::GetInstance().GetDisplayAdaptationPolicy(latestSnapshot);
    if (!latestSnapshot || latestSnapshot->inventory.association != intent.output ||
        !latestSnapshot->inventory.Contains(intent.target) || latestBackend != backend ||
        !latestBackend.newRequestsPermitted || latestBackend.transactionOutstanding ||
        !latestPolicy || latestPolicy->revision != policy->revision ||
        !IsPlaybackDisplayConfigurationQualified(intent, *latestSnapshot, latestBackend,
                                                 std::chrono::steady_clock::now(),
                                                 DISPLAY_MODE_OBSERVATION_MAX_AGE))
    {
      m_restorationDisposition =
          PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE;
      updateDisplaySessionProgress();
      return;
    }

    const auto publication = winSystem->PublishPlaybackDisplayModeIntent(intent);
    if (publication != PhysicalDisplayIntentPublicationResult::ACCEPTED &&
        publication != PhysicalDisplayIntentPublicationResult::ACCEPTED_AND_SUPERSEDED_PENDING)
    {
      CLog::Log(LOGDEBUG,
                "DISPLAY-ADAPTATION restoration not published session={} issuer={} sequence={} "
                "result={}",
                m_displaySessionIdentity.value, identity.issuerLifetime, identity.sequence,
                static_cast<int>(publication));
      m_restorationDisposition =
          publication == PhysicalDisplayIntentPublicationResult::TEMPORARILY_UNAVAILABLE ||
                  publication == PhysicalDisplayIntentPublicationResult::DISABLED
              ? PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE
              : PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
      updateDisplaySessionProgress();
      return;
    }

    m_trackedAdaptationRequests.push_back(
        {intent, m_displaySessionIdentity, m_displaySessionIdentity, false, std::nullopt, {}, false});
    m_pendingRestorationRequest = identity;
    m_restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUESTED;
    updateDisplaySessionProgress();
    CLog::Log(LOGDEBUG,
              "DISPLAY-ADAPTATION restoration accepted session={} issuer={} sequence={} "
              "nativeMode={} mode={}x{}@{}",
              m_displaySessionIdentity.value, identity.issuerLifetime, identity.sequence,
              intent.target.nativeModeIdentity.value, intent.target.mode.pixelExtent.Width(),
              intent.target.mode.pixelExtent.Height(), intent.target.mode.refreshMilliHz);
    return;
  }

finish_display_session:
  if (m_adaptationPlaybackStopped && !queuedNextItem && !m_restorationObligation &&
      m_trackedAdaptationRequests.empty() && !backend.transactionOutstanding)
  {
    m_originalPhysicalBaseline.reset();
    m_lastKodiVerifiedMode.reset();
    m_hasKodiOwnedModeChange = false;
    winSystem->ReleasePlaybackDisplaySession(m_displaySessionIdentity);
    m_displaySessionIdentity = {};
    m_externalOwnershipSuperseded = false;
  }

  if (!m_adaptationEvidence || m_adaptationPlaybackStopped)
  {
    WithdrawUnsubmittedPlaybackIntent();
    return;
  }

  const auto& evidence = *m_adaptationEvidence;
  if (!evidence.IsValid() || evidence.session != m_adaptationSession)
  {
    WithdrawUnsubmittedPlaybackIntent();
    return;
  }

  // Preserve the legacy rule using current application state, so entering fullscreen after a
  // windowed playback start can enable adaptation. Changes to either state are change-detected.
  if (!IsPlaybackDisplayAdaptationEligible(fullscreenVideo, fullscreenRoot))
  {
    WithdrawUnsubmittedPlaybackIntent();
    return;
  }

  if (!policy || !policy->IsValid())
  {
    WithdrawUnsubmittedPlaybackIntent();
    CLog::Log(LOGDEBUG, "DISPLAY-ADAPTATION defer reason=INVALID_POLICY session={} revision={}",
              evidence.session.value, evidence.contentRevision.value);
    return;
  }

  const bool initialOnly = IsInitialOnlyDisplayRefreshAdjustment(policy->refreshAdjustment);
  const bool colourPolicyEnabled = policy->automaticHdr || policy->automaticSdr;
  const bool sessionCaptured = m_displaySessionContract &&
                               m_displaySessionContract->Session() == m_displaySessionIdentity;
  const auto requestScope = sessionCaptured
                                ? restorationScope
                                : colourPolicyEnabled && backend.colourRequestsPermitted
                                      ? PhysicalDisplayRestorationScope::MODE_AND_COLOUR
                                      : PhysicalDisplayRestorationScope::MODE_ONLY;
  const bool colourAware = requestScope == PhysicalDisplayRestorationScope::MODE_AND_COLOUR;
  const auto desiredHdr = colourAware ? ResolvePlaybackNativeHdrTarget(evidence, *policy)
                                      : std::nullopt;

  // Preserve an accepted exact request while its native owner waits. A change in the
  // prospective fact revokes colour-aware requests even within the same content revision.
  if (m_pendingAdaptationRequest)
  {
    const auto pending = std::find_if(
        m_trackedAdaptationRequests.begin(), m_trackedAdaptationRequests.end(),
        [&](const auto& tracked)
        { return tracked.intent.identity == *m_pendingAdaptationRequest; });
    const bool sameContext = pending != m_trackedAdaptationRequests.end() &&
                             pending->session == evidence.session &&
                             pending->intent.contentRevision == std::optional{evidence.contentRevision} &&
                             pending->intent.policyRevision == policyRevision;
    if (sameContext &&
        (initialOnly || pending->cadence == evidence.effectivePresentationCadence) &&
        (pending->intent.configuration.IsLegacyModeOnly() ||
         pending->intent.nativeColourRequirement == evidence.nativeColourRequirement.value))
      return;
    if (sameContext && initialOnly && pending->initialRefreshOpportunityConsumed &&
        m_adaptationItemStartRevision == evidence.contentRevision)
      m_adaptationItemStartPending = true;
    WithdrawUnsubmittedPlaybackIntent();
  }

  // A configured cadence may arrive before the prospective decoded colour decision.
  // Do not consume the refresh opportunity with a speculative colour-aware request.
  if (!HasPlaybackNativeColourDecisionForAdmission(requestScope, evidence, *policy))
    return;

  const bool refreshEligible = policy->refreshAdjustment != DisplayRefreshAdjustmentMode::OFF &&
      IsInitialOnlyPlaybackRequestEligible(policy->refreshAdjustment, m_adaptationItemStartPending,
                                          m_adaptationItemStartRevision, evidence.contentRevision,
                                          false);
  if (!snapshot || !snapshot->CanRequestMode() ||
      !HasPhysicalConfigurationEvidence(*snapshot->currentObservation, requestScope) ||
      (colourAware && !backend.colourRequestsPermitted))
    return;

  const auto& current = *snapshot->currentObservation;
  const auto retained = std::find_if(snapshot->inventory.modes.begin(), snapshot->inventory.modes.end(),
      [&](const auto& mode)
      { return mode.nativeModeIdentity == *current.currentNativeModeIdentity &&
               mode.mode.Equivalent(*current.currentMode); });
  if (retained == snapshot->inventory.modes.end())
    return;
  auto selectedMode = *retained;
  bool changeMode = false;
  bool refreshResolved = false;
  if (refreshEligible && evidence.effectivePresentationCadence.IsQualified())
  {
    const auto decision = SelectQualifiedPhysicalDisplayMode(
        *snapshot, evidence, *policy, std::chrono::steady_clock::now());
    m_lastAdaptationDecision = decision;
    CLog::Log(LOGDEBUG,
              "DISPLAY-ADAPTATION decision session={} contentRevision={} policyRevision={} "
              "action={} reason={} selected={} cadenceMultiple={} pulldown={}",
              evidence.session.value, evidence.contentRevision.value, policy->revision.value,
              static_cast<int>(decision.action), static_cast<int>(decision.reason),
              decision.selectedMode ? decision.selectedMode->nativeModeIdentity.value : "none",
              decision.cadenceMultiple.value_or(0),
              decision.usedThreeToTwoPulldown);

    for (const auto& candidate : snapshot->inventory.modes)
    {
      CLog::Log(LOGDEBUG,
                "DISPLAY-ADAPTATION inventory session={} contentRevision={} "
                "mode={} extent={}x{} refreshMilliHz={} preferred={} current={}",
                evidence.session.value, evidence.contentRevision.value,
                candidate.nativeModeIdentity.value,
                candidate.mode.pixelExtent.Width(),
                candidate.mode.pixelExtent.Height(),
                candidate.mode.refreshMilliHz,
                candidate.mode.preferred,
                candidate.SameMode(*retained));
    }
    if (decision.IsValid() && decision.selectedMode &&
        decision.session == std::optional{evidence.session} &&
        decision.contentRevision == std::optional{evidence.contentRevision} &&
        decision.policyRevision == policyRevision &&
        decision.output == std::optional{snapshot->inventory.association} &&
        decision.catalogue == std::optional{snapshot->inventory.catalogue} &&
        snapshot->inventory.Contains(*decision.selectedMode))
    {
      refreshResolved = decision.action == DisplayModeSelectionAction::RETAIN_CURRENT ||
                        decision.action == DisplayModeSelectionAction::SELECT_ALTERNATIVE;
      if (decision.action == DisplayModeSelectionAction::SELECT_ALTERNATIVE)
      {
        selectedMode = *decision.selectedMode;
        changeMode = true;
      }
    }
  }

  const auto configuration = BuildPlaybackConfigurationRequirement(requestScope, current,
                                                                    changeMode, desiredHdr);
  if (!configuration)
  {
    if (initialOnly && refreshResolved && !changeMode)
      m_adaptationItemStartPending = false;
    return;
  }
  if (!backend.newRequestsPermitted || backend.transactionOutstanding ||
      !backend.nativeExecutionAvailable || !backend.currentModeQualified)
    return;

  // Never overlap this controller's new request with unresolved native ownership. The outcome
  // change and release transition are observed above and trigger a fresh evaluation.
  if (std::any_of(
          m_trackedAdaptationRequests.begin(), m_trackedAdaptationRequests.end(),
          [&](const auto& tracked)
          {
            const auto outcome = winSystem->GetPlaybackDisplayModeOutcome(tracked.intent.identity);
            if (!outcome || !MatchesPlaybackDisplayConfigurationOutcome(*outcome, tracked.intent))
              return true;
            switch (outcome->outcome)
            {
              case PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED:
              case PhysicalDisplayTransactionOutcomeKind::REJECTED:
              case PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION:
              case PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION:
              case PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION:
              case PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED:
              case PhysicalDisplayTransactionOutcomeKind::CANCELLED_AFTER_SUBMISSION_RESOLVED:
                return !outcome->CanStartAnotherNativeTransaction();
              case PhysicalDisplayTransactionOutcomeKind::NOT_ADMITTED:
              case PhysicalDisplayTransactionOutcomeKind::PENDING_ADMISSION:
              case PhysicalDisplayTransactionOutcomeKind::PREPARED:
              case PhysicalDisplayTransactionOutcomeKind::SUBMITTED:
              case PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED:
              case PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION:
                return true;
            }
            return true;
          }))
    return;

  const auto latestSnapshot = winSystem->GetQualifiedPhysicalDisplaySnapshot();
  const auto latestBackend = winSystem->GetPhysicalDisplayAdaptationBackendStatus();
  const auto latestPolicy =
      CDisplaySettings::GetInstance().GetDisplayAdaptationPolicy(latestSnapshot);
  if (!latestSnapshot || !latestSnapshot->CanRequestMode() ||
      latestSnapshot->inventory.association != snapshot->inventory.association ||
      latestSnapshot->inventory.catalogue != snapshot->inventory.catalogue ||
      latestSnapshot->currentObservation != snapshot->currentObservation ||
      !latestSnapshot->inventory.Contains(selectedMode) || latestBackend != backend ||
      !latestBackend.newRequestsPermitted || latestBackend.transactionOutstanding ||
      !latestPolicy || latestPolicy->revision != policy->revision ||
      latestPolicy->refreshAdjustment != policy->refreshAdjustment)
    return;

  {
    std::lock_guard lock{m_adaptationMailboxMutex};
    const auto& latest = m_latestPublishedAdaptationIdentity;
    if (latest.session != evidence.session || latest.contentRevision != evidence.contentRevision ||
        (m_adaptationMailbox &&
         (m_adaptationMailbox->stopped || m_adaptationMailbox->itemBoundary ||
          m_adaptationMailbox->evidence != evidence)))
      return;
  }

  if (m_originalPhysicalBaseline &&
      !m_originalPhysicalBaseline->association.output.IsSamePhysicalDisplay(
          latestSnapshot->inventory.association.output))
  {
    CLog::Log(LOGDEBUG,
              "DISPLAY-ADAPTATION defer reason=RESTORATION_BASELINE_OTHER_PHYSICAL_OUTPUT "
              "session={} outputLifetime={}",
              evidence.session.value, latestSnapshot->inventory.association.output.outputLifetime);
    return;
  }
  if (!m_originalPhysicalBaseline)
  {
    if (!latestSnapshot->currentObservation || !latestSnapshot->HasQualifiedCurrentMode() ||
        latestSnapshot->currentObservation->association != latestSnapshot->inventory.association)
      return;
    if (!HasPhysicalConfigurationEvidence(*latestSnapshot->currentObservation, requestScope))
      return;
    m_originalPhysicalBaseline = latestSnapshot->currentObservation;
    CLog::Log(LOGDEBUG,
              "DISPLAY-ADAPTATION baseline captured session={} outputLifetime={} mode={}x{}@{} "
              "nativeMode={}",
              evidence.session.value, m_originalPhysicalBaseline->association.output.outputLifetime,
              m_originalPhysicalBaseline->currentMode->pixelExtent.Width(),
              m_originalPhysicalBaseline->currentMode->pixelExtent.Height(),
              m_originalPhysicalBaseline->currentMode->refreshMilliHz,
              m_originalPhysicalBaseline->currentNativeModeIdentity->value);
  }

  if (m_displaySessionContract && m_displaySessionContract->Session() != m_displaySessionIdentity)
    m_displaySessionContract.reset();
  if (!m_displaySessionContract)
  {
    m_displaySessionContract = PlaybackDisplaySessionContract::Begin(
        m_displaySessionIdentity, *m_originalPhysicalBaseline, evidence.contentRevision,
        std::chrono::steady_clock::now(), DISPLAY_MODE_OBSERVATION_MAX_AGE, requestScope);
  }
  if (!m_displaySessionContract)
    return;

  if (m_adaptationIssuerLifetime == 0 ||
      m_adaptationRequestSequence == std::numeric_limits<std::uint64_t>::max())
  {
    CLog::Log(LOGERROR, "DISPLAY-ADAPTATION request identity exhausted");
    return;
  }
  const DisplayModeRequestIdentity identity{m_adaptationIssuerLifetime,
                                            ++m_adaptationRequestSequence};
  PhysicalDisplayModeIntent intent;
  intent.identity = identity;
  intent.origin = DisplayModeRequestOrigin::PLAYBACK_POLICY;
  intent.purpose = DisplayModeRequestPurpose::PLAYBACK_ADAPTATION;
  intent.session = evidence.session;
  intent.displaySession = m_displaySessionIdentity;
  intent.output = snapshot->inventory.association;
  intent.target = selectedMode;
  intent.configuration = *configuration;
  intent.nativeColourRequirement = evidence.nativeColourRequirement.value;
  intent.admissionDeadline = std::chrono::steady_clock::now() + MODE_INTENT_ADMISSION_WINDOW;
  intent.contentRevision = evidence.contentRevision;
  intent.policyRevision = policy->revision;
  if (!IsPlaybackDisplayConfigurationQualified(intent, *latestSnapshot, latestBackend,
                                               std::chrono::steady_clock::now(),
                                               DISPLAY_MODE_OBSERVATION_MAX_AGE))
    return;

  const auto publication = winSystem->PublishPlaybackDisplayModeIntent(intent);
  if (publication != PhysicalDisplayIntentPublicationResult::ACCEPTED &&
      publication != PhysicalDisplayIntentPublicationResult::ACCEPTED_AND_SUPERSEDED_PENDING)
  {
    CLog::Log(LOGDEBUG,
              "DISPLAY-ADAPTATION request not published session={} issuer={} sequence={} "
              "result={}",
              evidence.session.value, identity.issuerLifetime, identity.sequence,
              static_cast<int>(publication));
    return;
  }

  const bool restorationRequired = (colourAware && configuration->hdr &&
                                    configuration->hdr != current.colour.hdrEnabled) ||
                                   RequiresPlaybackModeRestoration(policy->refreshAdjustment);
  m_trackedAdaptationRequests.push_back(
      {intent, evidence.session, m_displaySessionIdentity, restorationRequired, std::nullopt,
       evidence.effectivePresentationCadence, initialOnly && refreshResolved});
  m_pendingAdaptationRequest = identity;
  if (m_displaySessionContract)
  {
    auto progress = m_displaySessionContract->Progress();
    progress.contentRevision = evidence.contentRevision;
    progress.pendingRequest = PlaybackSessionRequestIdentity{m_displaySessionIdentity, identity};
    progress.restorationObligation = progress.restorationObligation || m_restorationObligation;
    if (auto updated = m_displaySessionContract->WithProgress(std::move(progress)))
      m_displaySessionContract = std::move(updated);
  }
  if (initialOnly && refreshResolved)
    m_adaptationItemStartPending = false;
  CLog::Log(LOGDEBUG,
            "DISPLAY-ADAPTATION request accepted session={} contentRevision={} policyRevision={} "
            "issuer={} sequence={} mode={}x{}@{} nativeMode={} disposition={} "
            "colourScope={} hdrTarget={}",
            evidence.session.value, evidence.contentRevision.value, policy->revision.value,
            identity.issuerLifetime, identity.sequence, intent.target.mode.pixelExtent.Width(),
            intent.target.mode.pixelExtent.Height(), intent.target.mode.refreshMilliHz,
            intent.target.nativeModeIdentity.value, static_cast<int>(publication), colourAware,
            configuration->hdr ? (*configuration->hdr ? "on" : "off") : "keep");
}

std::shared_ptr<const IPlayer> CApplicationPlayer::GetInternal() const
{
  std::unique_lock lock(m_playerLock);
  return m_pPlayer;
}

std::shared_ptr<IPlayer> CApplicationPlayer::GetInternal()
{
  std::unique_lock lock(m_playerLock);
  return m_pPlayer;
}

bool CApplicationPlayer::ClosePlayer()
{
  m_seekHandler.ResetAndClearSeekStepValue();
  m_nextItem.pItem.reset();
  return ReleasePlayer(GetInternal(), true);
}

void CApplicationPlayer::ResetPlayer()
{
  // Natural playback end must observe the same terminal renderer handoff as
  // explicit stop; the destructor is too late to retain a failed close.
  ReleasePlayer(GetInternal(), false);
}

bool CApplicationPlayer::CloseFile(const std::shared_ptr<IPlayer>& player, bool reopen)
{
  if (!player)
    return true;
  player->CloseFile(reopen);
  const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player);
  // The video player's idle-output request may be pending independently of
  // renderer shutdown. Only an incomplete renderer handoff retains the player.
  return !video || !video->HasPendingRendererShutdown();
}

bool CApplicationPlayer::ReleasePlayer(const std::shared_ptr<IPlayer>& player, bool close)
{
  if (!player)
    return true;
  if ((close || std::dynamic_pointer_cast<CVideoPlayer>(player)) && !CloseFile(player))
    return false;

  std::unique_lock lock(m_playerLock);
  if (m_pPlayer == player)
  {
    m_pPlayer.reset();
    lock.unlock();
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
  return true;
}

void CApplicationPlayer::CreatePlayer(const CPlayerCoreFactory &factory, const std::string &player, IPlayerCallback& callback)
{
  std::unique_lock lock(m_playerLock);
  if (IsPlaybackAdmissionOpen() && !m_pPlayer)
  {
    CDataCacheCore::GetInstance().Reset();
    m_pPlayer = factory.CreatePlayer(player, callback);
    const bool created = static_cast<bool>(m_pPlayer);
    lock.unlock();
    if (created)
    {
      if (auto port = CServiceBroker::GetAppPort())
        port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
    }
  }
}

std::string CApplicationPlayer::GetCurrentPlayer() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return player->m_name;
  }
  return "";
}

bool CApplicationPlayer::OpenFile(const CFileItem& item, const CPlayerOptions& options,
                                  const CPlayerCoreFactory &factory,
                                  const std::string &playerName, IPlayerCallback& callback)
{
  if (!IsPlaybackAdmissionOpen())
    return false;

  m_seekHandler.ResetAndClearSeekStepValue();

  // get player type
  std::string newPlayer;
  if (!playerName.empty())
    newPlayer = playerName;
  else
    newPlayer = factory.GetDefaultPlayer(item);

  // check if we need to close current player
  // VideoPlayer can open a new file while playing
  std::shared_ptr<IPlayer> player = GetInternal();
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player);
      video && video->HasPendingRendererShutdown())
    return false;
  CLog::Log(LOGINFO,
            "VIDEOPLAYER-BOOTSTRAP phase=APPPLAYER_OPEN requestedCore={} currentPlayerPresent={} "
            "currentCore={} currentType={} currentIsPlaying={}",
            newPlayer, player != nullptr, player ? player->m_name : "none",
            player ? player->m_type : "none", player && player->IsPlaying());
  if (player && player->IsPlaying())
  {
    bool needToClose = false;

    if (item.IsDiscImage() || VIDEO::IsDVDFile(item))
      needToClose = true;

    if (player->m_name != newPlayer)
      needToClose = true;

    if (player->m_type != "video" && player->m_type != "remote")
      needToClose = true;

    if (needToClose)
    {
      m_nextItem.pItem = std::make_shared<CFileItem>(item);
      m_nextItem.options = options;
      m_nextItem.playerName = newPlayer;
      m_nextItem.callback = &callback;

      if (!CloseFile(player))
      {
        m_nextItem.pItem.reset();
        return false;
      }
      if (!IsPlaybackAdmissionOpen())
      {
        m_nextItem = {};
        return false;
      }

      if (player->m_name != newPlayer)
      {
        std::unique_lock lock(m_playerLock);
        if (m_pPlayer == player)
        {
          m_pPlayer.reset();
          lock.unlock();
          if (auto port = CServiceBroker::GetAppPort())
            port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
        }
      }
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=APPPLAYER_OPEN_RESULT "
                "reason=DEFERRED_UNTIL_CURRENT_PLAYER_CLOSE return=1 currentCore={} requestedCore={}",
                player->m_name, newPlayer);
      return true;
    }
  }
  else if (player && player->m_name != newPlayer)
  {
    if (!ReleasePlayer(player, true))
      return false;
    player.reset();
  }

  if (!IsPlaybackAdmissionOpen())
    return false;

  if (!player)
  {
    CreatePlayer(factory, newPlayer, callback);
    player = GetInternal();
    if (!player)
    {
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=APPPLAYER_OPEN_RESULT "
                "reason=PLAYER_FACTORY_RETURNED_NO_PLAYER return=0 requestedCore={}",
                newPlayer);
      return false;
    }
  }

  if (!IsPlaybackAdmissionOpen())
    return false;

  bool ret = player->OpenFile(item, options);
  CLog::Log(LOGINFO,
            "VIDEOPLAYER-BOOTSTRAP phase=APPPLAYER_OPEN_RESULT reason=PLAYER_OPEN_RETURNED "
            "return={} currentCore={} currentType={} currentIsPlaying={}",
            ret, player->m_name, player->m_type, player->IsPlaying());

  m_nextItem.pItem.reset();

  // reset caching timers
  m_audioStreamUpdate.SetExpired();
  m_videoStreamUpdate.SetExpired();
  m_subtitleStreamUpdate.SetExpired();

  return ret;
}

void CApplicationPlayer::OpenNext(const CPlayerCoreFactory &factory)
{
  // Consume the deferred request before opening. Its item
  // remains alive independently of reentrant retirement.
  auto next = std::move(m_nextItem);
  m_nextItem = {};

  if (!IsPlaybackAdmissionOpen())
    return;

  if (next.pItem && next.callback)
    OpenFile(*next.pItem, next.options, factory,
             next.playerName, *next.callback);
}

bool CApplicationPlayer::HasPlayer() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return player != nullptr;
}

int CApplicationPlayer::GetChapter(bool* notificationQualified) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  if (player)
    return player->GetChapter();
  else
    return -1;
}

int CApplicationPlayer::GetChapterCount(bool* notificationQualified) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  if (player)
    return player->GetChapterCount();
  else
    return 0;
}

void CApplicationPlayer::GetChapterName(std::string& strChapterName,
                                        int chapterIdx,
                                        bool* notificationQualified) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  if (player)
    player->GetChapterName(strChapterName, chapterIdx);
}

int64_t CApplicationPlayer::GetChapterPos(int chapterIdx) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetChapterPos(chapterIdx);

  return -1;
}

std::vector<std::chrono::milliseconds> CApplicationPlayer::GetBookmarks() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetBookmarks();
  return {};
}

void CApplicationPlayer::SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
{
  const std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetBookmarks(bookmarks);
}

bool CApplicationPlayer::HasAudio() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasAudio());
}

bool CApplicationPlayer::HasVideo() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasVideo());
}

bool CApplicationPlayer::HasGame() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasGame());
}

PLAYLIST::Id CApplicationPlayer::GetPreferredPlaylist() const
{
  if (IsPlayingVideo())
    return PLAYLIST::Id::TYPE_VIDEO;

  if (IsPlayingAudio())
    return PLAYLIST::Id::TYPE_MUSIC;

  return PLAYLIST::Id::TYPE_NONE;
}

bool CApplicationPlayer::HasRDS() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasRDS());
}

bool CApplicationPlayer::IsPaused() const
{
  return (GetPlaySpeed() == 0);
}

bool CApplicationPlayer::IsPlaying(bool* notificationQualified) const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return (player && player->IsPlaying());
}

bool CApplicationPlayer::IsPausedPlayback(bool* notificationQualified) const
{
  if (!notificationQualified)
    return IsPlaying() && GetPlaySpeed() == 0;

  const auto player = GetInternal();
  if (!player)
  {
    *notificationQualified = true; // player admission/removal publishes GUI work
    return false;
  }
  const float speed = CDataCacheCore::GetInstance().GetSpeed();
  // Nonzero speed proves false independently of the core's IsPlaying state.
  // A zero-speed core still has an opaque lifecycle; retain its fallback.
  *notificationQualified = speed != 0.0f;
  return speed == 0.0f && player->IsPlaying();
}

bool CApplicationPlayer::IsPlayingAudio(bool* notificationQualified) const
{
  if (!notificationQualified)
    return IsPlaying() && !HasVideo() && HasAudio();
  const auto player = GetInternal();
  *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return player && player->IsPlaying() && !player->HasVideo() && player->HasAudio();
}

bool CApplicationPlayer::IsPlayingVideo(bool* notificationQualified) const
{
  if (!notificationQualified)
    return IsPlaying() && HasVideo();
  const auto player = GetInternal();
  *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return player && player->IsPlaying() && player->HasVideo();
}

bool CApplicationPlayer::IsPlayingGame(bool* notificationQualified) const
{
  const auto player = GetInternal();
  // VideoPlayer inherits the fixed false HasGame() implementation. Its lifecycle
  // is irrelevant to this negative answer. Other cores retain their own authority.
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return player && player->IsPlaying() && player->HasGame();
}

bool CApplicationPlayer::IsPlayingRDS() const
{
  return (IsPlaying() && HasRDS());
}

bool CApplicationPlayer::IsLiveStream(bool* notificationQualified) const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  if (player)
    return player->IsLiveStream();

  return false;
}

bool CApplicationPlayer::IsStreaming() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsStreaming();

  return false;
}

void CApplicationPlayer::Pause()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->Pause();
  }
}

void CApplicationPlayer::SetMute(bool bOnOff)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetMute(bOnOff);
}

void CApplicationPlayer::SetVolume(float volume)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetVolume(volume);
}

void CApplicationPlayer::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->Seek(bPlus, bLargeStep, bChapterOverride);
}

void CApplicationPlayer::SeekPercentage(float fPercent)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SeekPercentage(fPercent);
}

bool CApplicationPlayer::IsPassthrough() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->IsPassthrough());
}

bool CApplicationPlayer::CanSeek(bool* notificationQualified) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return (player && player->CanSeek());
}

bool CApplicationPlayer::SeekScene(Direction seekDirection)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->SeekScene(seekDirection));
}

void CApplicationPlayer::SeekTime(int64_t iTime)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SeekTime(iTime);
}

void CApplicationPlayer::SeekTimeRelative(int64_t iTime)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    // use relative seeking if implemented by player
    if (!player->SeekTimeRelative(iTime))
    {
      int64_t abstime = GetTime() + iTime;
      player->SeekTime(abstime);
    }
  }
}

int64_t CApplicationPlayer::GetTime(bool observeGuiSeconds) const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetPlayTime(observeGuiSeconds);
  else
    return 0;
}

int64_t CApplicationPlayer::GetMinTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetMinTime();
  else
    return 0;
}

int64_t CApplicationPlayer::GetMaxTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetMaxTime();
  else
    return 0;
}

time_t CApplicationPlayer::GetStartTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetStartTime();
  else
    return 0;
}

int64_t CApplicationPlayer::GetTotalTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    const auto timing = CDataCacheCore::GetInstance().GetPlayTimesSnapshot();
    return timing.max - timing.min;
  }
  else
    return 0;
}

bool CApplicationPlayer::IsCaching(bool* notificationQualified) const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return player && player->IsCaching();
}

bool CApplicationPlayer::IsInMenu() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->IsInMenu());
}

MenuType CApplicationPlayer::GetSupportedMenuType() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (!player)
  {
    return MenuType::NONE;
  }
  return player->GetSupportedMenuType();
}

int CApplicationPlayer::GetCacheLevel(bool* notificationQualified) const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return player ? player->GetCacheLevel() : 0;
}

int CApplicationPlayer::GetSubtitleCount() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetSubtitleCount();
  else
    return 0;
}

int CApplicationPlayer::GetAudioStream()
{
  if (!m_audioStreamUpdate.IsTimePast())
    return m_iAudioStream;

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    m_iAudioStream = player->GetAudioStream();
    m_audioStreamUpdate.Set(1000ms);
    return m_iAudioStream;
  }
  else
    return 0;
}

int CApplicationPlayer::GetSubtitle()
{
  if (!m_subtitleStreamUpdate.IsTimePast())
    return m_iSubtitleStream;

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    m_iSubtitleStream = player->GetSubtitle();
    m_subtitleStreamUpdate.Set(1000ms);
    return m_iSubtitleStream;
  }
  else
    return 0;
}

bool CApplicationPlayer::GetSubtitleVisible() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  return player && player->GetSubtitleVisible();
}

bool CApplicationPlayer::CanPause(bool* notificationQualified) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  return (player && player->CanPause());
}

bool CApplicationPlayer::HasTeletextCache() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->HasTeletextCache();
  else
    return false;
}

std::shared_ptr<TextCacheStruct_t> CApplicationPlayer::GetTeletextCache()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->GetTeletextCache();
  else
    return {};
}

float CApplicationPlayer::GetPercentage(bool observeGuiPercentage) const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    float fPercent = CDataCacheCore::GetInstance().GetPlayPercentage(observeGuiPercentage);
    return std::max(0.0f, std::min(fPercent, 100.0f));
  }
  else
    return 0.0;
}

float CApplicationPlayer::GetCachePercentage() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetCachePercentage();
  else
    return 0.0;
}

void CApplicationPlayer::SetSpeed(float speed)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetSpeed(speed);
}

void CApplicationPlayer::OnAudioOutputSettingsChanged(uint64_t generation)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->OnAudioOutputSettingsChanged(generation);
}

void CApplicationPlayer::SetTempo(float tempo)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetTempo(tempo);
}

void CApplicationPlayer::FrameAdvance(int frames)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->FrameAdvance(frames);
}

std::string CApplicationPlayer::GetPlayerState()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->GetPlayerState();
  else
    return "";
}

bool CApplicationPlayer::QueueNextFile(const CFileItem &file)
{
  if (!IsPlaybackAdmissionOpen())
    return false;

  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->QueueNextFile(file));
}

bool CApplicationPlayer::SetPlayerState(const std::string& state)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->SetPlayerState(state));
}

void CApplicationPlayer::OnNothingToQueueNotify()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->OnNothingToQueueNotify();
}

void CApplicationPlayer::GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetVideoStreamInfo(streamId, info);
}

void CApplicationPlayer::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetAudioStreamInfo(index, info);
}

int CApplicationPlayer::GetPrograms(std::vector<ProgramInfo> &programs)
{
  int ret = 0;
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    ret = player->GetPrograms(programs);
  return ret;
}

void CApplicationPlayer::SetProgram(int progId)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetProgram(progId);
}

int CApplicationPlayer::GetProgramsCount() const
{
  int ret = 0;
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    ret = player->GetProgramsCount();
  return ret;
}

bool CApplicationPlayer::OnAction(const CAction &action)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->OnAction(action));
}

int CApplicationPlayer::GetAudioStreamCount() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetAudioStreamCount();
  else
    return 0;
}

int CApplicationPlayer::GetVideoStream()
{
  if (!m_videoStreamUpdate.IsTimePast())
    return m_iVideoStream;

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    m_iVideoStream = player->GetVideoStream();
    m_videoStreamUpdate.Set(1000ms);
    return m_iVideoStream;
  }
  else
    return 0;
}

int CApplicationPlayer::GetVideoStreamCount() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetVideoStreamCount();
  else
    return 0;
}

void CApplicationPlayer::SetAudioStream(int iStream)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetAudioStream(iStream);
    m_iAudioStream = iStream;
    m_audioStreamUpdate.Set(1000ms);
  }
}

void CApplicationPlayer::GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetSubtitleStreamInfo(index, info);
}

void CApplicationPlayer::SetSubtitle(int iStream)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetSubtitle(iStream);
    m_iSubtitleStream = iStream;
    m_subtitleStreamUpdate.Set(1000ms);
  }
}

void CApplicationPlayer::SetSubtitleVisible(bool bVisible)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetSubtitleVisible(bVisible);
  }
}

void CApplicationPlayer::SetSubtitleVerticalPosition(int value, bool save)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetSubtitleVerticalPosition(value, save);
  }
}

void CApplicationPlayer::SetTime(int64_t time)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->SetTime(time);
}

void CApplicationPlayer::SetTotalTime(int64_t time)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetTotalTime(time);
}

void CApplicationPlayer::SetVideoStream(int iStream)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetVideoStream(iStream);
    m_iVideoStream = iStream;
    m_videoStreamUpdate.Set(1000ms);
  }
}

void CApplicationPlayer::AddSubtitle(const std::string& strSubPath)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->AddSubtitle(strSubPath);
}

void CApplicationPlayer::SetSubTitleDelay(float fValue)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetSubTitleDelay(fValue);
}

void CApplicationPlayer::SetAVDelay(float fValue)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetAVDelay(fValue);
}

void CApplicationPlayer::SetDynamicRangeCompression(long drc)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetDynamicRangeCompression(drc);
}

void CApplicationPlayer::LoadPage(int p, int sp, unsigned char* buffer)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->LoadPage(p, sp, buffer);
}

void CApplicationPlayer::GetAudioCapabilities(std::vector<IPlayerAudioCaps>& caps) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetAudioCapabilities(caps);
}

void CApplicationPlayer::GetSubtitleCapabilities(std::vector<IPlayerSubtitleCaps>& caps) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetSubtitleCapabilities(caps);
}

int  CApplicationPlayer::SeekChapter(int iChapter)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->SeekChapter(iChapter);
  else
    return 0;
}

void CApplicationPlayer::SetPlaySpeed(float speed)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (!player)
    return;

  if (!IsPlayingAudio() && !IsPlayingVideo())
    return ;

  SetSpeed(speed);
}

float CApplicationPlayer::GetPlaySpeed() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return CDataCacheCore::GetInstance().GetSpeed();
  }
  else
    return 0;
}

float CApplicationPlayer::GetPlayTempo() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return CDataCacheCore::GetInstance().GetTempo();
  }
  else
    return 0;
}

bool CApplicationPlayer::SupportsTempo(bool* notificationQualified) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (notificationQualified)
    *notificationQualified = !player || typeid(*player) == typeid(CVideoPlayer);
  if (player)
    return player->SupportsTempo();
  else
    return false;
}

void CApplicationPlayer::FrameMove()
{
  ProgressPlaybackDisplayAdaptation();
  std::shared_ptr<IPlayer> player = GetInternal();
  // Keep the exact participant alive while platform activation owns the
  // deferral. Once released, resume only the terminal output handoff.
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player);
      video && video->CanRetryRendererShutdown() &&
      std::chrono::steady_clock::now() >= m_nextTerminalRendererRetry)
  {
    m_nextTerminalRendererRetry = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(100);
    if (ReleasePlayer(player, true))
      player.reset();
  }
  if (player)
  {
    if (CDataCacheCore::GetInstance().IsPlayerStateChanged())
      // CApplicationMessenger would be overhead because we are already in gui thread
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_STATE_CHANGED);
  }
}

bool CApplicationPlayer::UsesNativeOwnerMediaExecution() const
{
  const auto player = GetInternal();
  const auto* const winSystem = CServiceBroker::GetWinSystem();
  return KODI::APPLICATION::ShouldUseNativeOwnerMediaExecution(
      winSystem && winSystem->UsesNativeOwnerMediaExecution(),
      static_cast<bool>(std::dynamic_pointer_cast<const CVideoPlayer>(player)));
}

bool CApplicationPlayer::ProgressOwnerReadyVideoSelection()
{
  const auto player = GetInternal();
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player))
    return video->ProgressOwnerReadyVideoSelection();
  return false;
}

void CApplicationPlayer::ProgressOwnerVideoAdmission()
{
  const auto player = GetInternal();
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player))
    video->ProgressOwnerVideoAdmission();
}

void CApplicationPlayer::ProgressOwnerVideoConfiguration()
{
  const auto player = GetInternal();
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player))
    video->ProgressOwnerVideoConfiguration();
}

void CApplicationPlayer::ProgressOwnerMediaMaintenance()
{
  const auto player = GetInternal();
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player))
    video->ProgressOwnerMediaMaintenance();
}

void CApplicationPlayer::ProgressOwnerProcessingReexecution()
{
  const auto player = GetInternal();
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player))
    video->ProgressOwnerProcessingReexecution();
}

bool CApplicationPlayer::ProgressOwnerRendererRetirement()
{
  const auto player = GetInternal();
  if (const auto video = std::dynamic_pointer_cast<CVideoPlayer>(player))
    return video->ProgressOwnerRendererRetirement();
  return false;
}

KODI::WINDOWING::PlaybackDisplayShutdownAssessment
CApplicationPlayer::ProgressPlaybackDisplayAdaptationForShutdown()
{
  using namespace KODI::WINDOWING;
  ProgressPlaybackDisplayAdaptation();

  const auto* const winSystem = CServiceBroker::GetWinSystem();
  const bool nativeConfigurationOwned =
      winSystem && winSystem->GetPhysicalDisplayAdaptationBackendStatus().transactionOutstanding;
  const bool requestOutstanding = m_pendingAdaptationRequest.has_value() ||
                                  m_pendingRestorationRequest.has_value() ||
                                  !m_trackedAdaptationRequests.empty();
  const bool sessionActive = m_displaySessionIdentity.IsValid() && !m_adaptationPlaybackStopped;
  const auto progress = AssessPlaybackDisplayShutdownProgress(
      sessionActive, requestOutstanding || nativeConfigurationOwned, m_restorationObligation,
      m_restorationDisposition);
  return {progress, m_restorationDisposition, m_restorationObligation, requestOutstanding,
          nativeConfigurationOwned};
}

void CApplicationPlayer::Render(bool clear, uint32_t alpha, bool gui)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->Render(clear, alpha, gui);
}

bool CApplicationPlayer::FlushRenderer(bool saveBuffers)
{
  return FlushRenderer({saveBuffers ? RenderFlushReason::TIMELINE_INVALIDATION
                                    : RenderFlushReason::RECONFIGURE});
}

bool CApplicationPlayer::FlushRenderer(const RenderFlushRequest& request)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->FlushRenderer(request);

  return false;
}

void CApplicationPlayer::SetRenderViewMode(int mode, float zoom, float par, float shift, bool stretch)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetRenderViewMode(mode, zoom, par, shift, stretch);
}

float CApplicationPlayer::GetRenderAspectRatio() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetRenderAspectRatio();
  else
    return 1.0;
}

bool CApplicationPlayer::GetRects(CRect& source, CRect& dest, CRect& view) const
{
  const std::shared_ptr<const IPlayer> player{GetInternal()};
  if (player)
  {
    player->GetRects(source, dest, view);
    return true;
  }
  else
    return false;
}

unsigned int CApplicationPlayer::GetOrientation() const
{
  const std::shared_ptr<const IPlayer> player{GetInternal()};
  if (player)
    return player->GetOrientation();
  else
    return 0;
}

void CApplicationPlayer::TriggerUpdateResolution()
{
  RequestPlaybackDisplayAdaptationEvaluation();
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->TriggerUpdateResolution();
}

bool CApplicationPlayer::IsRenderingVideo() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsRenderingVideo();
  else
    return false;
}

bool CApplicationPlayer::IsRenderingGuiLayer() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CServiceBroker::GetDataCacheCore().GetGuiRender();
  else
    return false;
}

bool CApplicationPlayer::IsRenderingVideoLayer() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CServiceBroker::GetDataCacheCore().GetVideoRender();
  else
    return false;
}

bool CApplicationPlayer::CanSkipPlayerGuiPassForRetainedVideo(bool* subtitleWork) const
{
  if (subtitleWork)
    *subtitleWork = false;
  const std::shared_ptr<const IPlayer> player = GetInternal();
  // No player owns no player-side GUI obligation. This is not a video or
  // presentation admission certificate; the caller still qualifies its scope.
  return !player || player->CanSkipPlayerGuiPassForRetainedVideo(subtitleWork);
}

bool CApplicationPlayer::HasVisibleOverlay() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->HasVisibleOverlay();
  else
    return false;
}

bool CApplicationPlayer::Supports(EINTERLACEMETHOD method) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->Supports(method);
  else
    return false;
}

EINTERLACEMETHOD CApplicationPlayer::GetDeinterlacingMethodDefault() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetDeinterlacingMethodDefault();
  else
    return EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE;
}

bool CApplicationPlayer::Supports(ESCALINGMETHOD method) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->Supports(method);
  else
    return false;
}

int CApplicationPlayer::GetActiveRenderMethod() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetActiveRenderMethod();
  else
    return RENDER_METHOD_AUTO;
}

bool CApplicationPlayer::Supports(ERENDERFEATURE feature) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->Supports(feature);
  else
    return false;
}

bool CApplicationPlayer::IsExternalPlaying() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    if (player->IsPlaying() && player->m_type == "external")
      return true;
  }
  return false;
}

bool CApplicationPlayer::IsRemotePlaying() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    if (player->IsPlaying() && player->m_type == "remote")
      return true;
  }
  return false;
}

std::string CApplicationPlayer::GetName() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return player->m_name;
  }
  return {};
}

CVideoSettings CApplicationPlayer::GetVideoSettings() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return player->GetVideoSettings();
  }
  return CVideoSettings();
}

KODI::VIDEO::VideoSettingsPlaybackState
CApplicationPlayer::GetVideoSettingsPlaybackState() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();

  if (player)
    return player->GetVideoSettingsPlaybackState();

  return {};
}

KODI::VIDEO::VideoPresentationInfo CApplicationPlayer::GetVideoPresentationInfo() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetVideoPresentationInfo();

  return {};
}

void CApplicationPlayer::SetVideoSettings(CVideoSettings& settings)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    return player->SetVideoSettings(settings);
  }
}

CSeekHandler& CApplicationPlayer::GetSeekHandler()
{
  return m_seekHandler;
}

const CSeekHandler& CApplicationPlayer::GetSeekHandler() const
{
  return m_seekHandler;
}

void CApplicationPlayer::SetUpdateStreamDetails()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  CVideoPlayer* vp = dynamic_cast<CVideoPlayer*>(player.get());
  if (vp)
    vp->SetUpdateStreamDetails();
}

bool CApplicationPlayer::HasGameAgent() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->HasGameAgent();

  return false;
}

bool CApplicationPlayer::SupportsDiscControl() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->SupportsDiscControl();

  return false;
}

unsigned int CApplicationPlayer::RenderCaptureAlloc()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  return player ? player->RenderCaptureAlloc() : 0;
}

void CApplicationPlayer::RenderCapture(unsigned int captureId,
                                       unsigned int width,
                                       unsigned int height,
                                       int flags)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->RenderCapture(captureId, width, height, flags);
}

void CApplicationPlayer::RenderCaptureRelease(unsigned int captureId)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->RenderCaptureRelease(captureId);
}

bool CApplicationPlayer::RenderCaptureGetPixels(unsigned int captureId,
                                                 unsigned int millis,
                                                 uint8_t* buffer,
                                                 unsigned int size)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  return player ? player->RenderCaptureGetPixels(captureId, millis, buffer, size) : false;
}

bool CApplicationPlayer::IsDiscEjected() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsDiscEjected();

  return false;
}

std::string CApplicationPlayer::DiscLabel() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->DiscLabel();

  return "";
}

bool CApplicationPlayer::IsTrayEmpty() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsTrayEmpty();

  return false;
}

int CApplicationPlayer::GetSubtitleDelay() const
{
  // converts subtitle delay to a percentage
  const auto& advSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const auto delay = this->GetVideoSettings().m_SubtitleDelay;
  const auto range = advSettings->m_videoSubsDelayRange;
  return static_cast<int>(0.5f + (delay + range) / (2.f * range) * 100.0f);
}

int CApplicationPlayer::GetAudioDelay() const
{
  // converts audio delay to a percentage
  const auto& advSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const auto delay = this->GetVideoSettings().m_AudioDelay;
  const auto range = advSettings->m_videoAudioDelayRange;
  return static_cast<int>(0.5f + (delay + range) / (2.f * range) * 100.0f);
}
