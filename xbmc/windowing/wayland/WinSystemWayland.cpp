/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "KWinNativeConfigurationOwner.h"
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
#include "MutterDisplayConfigDiscovery.h"
#include "MutterSharedDisplaySnapshot.h"
#include <wayland-client-core.h>
#endif
#include "CompileInfo.h"
#include "Connection.h"
#include "DisplayOutputSnapshot.h"
#include "GamescopeHdrControl.h"
#include "KWinOutputPolicyProjection.h"
#include "OSScreenSaverIdleInhibitUnstableV1.h"
#include "OptionalsReg.h"
#include "PresentationFeedbackTiming.h"
#include "Registry.h"
#include "ServiceBroker.h"
#include "ShellSurfaceWlShell.h"
#include "ShellSurfaceXdgShell.h"
#include "ShellSurfaceXdgShellUnstableV6.h"
#include "Util.h"
#include "VideoSyncWpPresentation.h"
#include "WaylandGraphicsDeviceFeedback.h"
#include "WaylandRuntimeStateProtocol.h"
#include "WinEventsWayland.h"
#include "WinSystemWayland.h"
#include "WindowDecorator.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "cores/RetroPlayer/process/wayland/RPProcessInfoWayland.h"
#include "cores/VideoPlayer/Process/wayland/ProcessInfoWayland.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoReferenceClock.h"
#include "guilib/DispResource.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/InputManager.h"
#include "input/touch/generic/GenericTouchActionHandler.h"
#include "input/touch/generic/GenericTouchInputHandler.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/ActorProtocol.h"
#include "utils/FlightRecorder.h"
#include "utils/MathUtils.h"
#include "utils/StringUtils.h"
#include "utils/TimeUtils.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/PhysicalDisplayModeProjection.h"
#include "windowing/linux/OSScreenSaverFreedesktop.h"

#include "platform/linux/TimeUtils.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <string_view>
#include <thread>
#include <tuple>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::WAYLAND;
using namespace std::placeholders;
using namespace std::chrono_literals;

namespace
{
// O3B.1 is opt-in, rate-limited diagnostic observation only. It never affects
// output authorization, scheduling, playback, or the current Media Info model.
[[nodiscard]] bool MediaInfoO3B1SampleDue() noexcept
{
  static const bool enabled = [] {
    const char* value = std::getenv("KODI_MEDIAINFO_O3B1");
    return value && value[0] == '1' && value[1] == '\0';
  }();
  if (!enabled)
    return false;
  using Clock = std::chrono::steady_clock;
  static std::atomic<std::int64_t> nextLogNs{0};
  static std::atomic<unsigned> count{0};
  const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                       Clock::now().time_since_epoch()).count();
  auto next = nextLogNs.load(std::memory_order_relaxed);
  if (now < next ||
      !nextLogNs.compare_exchange_strong(next, now + 5000000000LL,
                                         std::memory_order_relaxed))
    return false;
  return count.fetch_add(1, std::memory_order_relaxed) < 24;
}


std::uint64_t NextKWinDisplayAdapterLifetime()
{
  static std::atomic<std::uint64_t> next{1};
  const auto lifetime = next.fetch_add(1, std::memory_order_relaxed);
  return lifetime == 0 ? 0 : lifetime;
}

RESOLUTION FindMatchingCustomResolution(CSizeInt size, float refreshRate)
{
  for (size_t res{RES_DESKTOP}; res < CDisplaySettings::GetInstance().ResolutionInfoSize(); ++res)
  {
    auto const& resInfo = CDisplaySettings::GetInstance().GetResolutionInfo(res);
    if (resInfo.iWidth == size.Width() && resInfo.iHeight == size.Height() && MathUtils::FloatEquals(resInfo.fRefreshRate, refreshRate, 0.0005f))
    {
      return static_cast<RESOLUTION> (res);
    }
  }
  return RES_INVALID;
}

struct OutputScaleComparer
{
  bool operator()(std::shared_ptr<COutput> const& output1, std::shared_ptr<COutput> const& output2)
  {
    return output1->GetScale() < output2->GetScale();
  }
};

/// Scope guard for Actor::Message
class MessageHandle : public KODI::UTILS::CScopeGuard<Actor::Message*, nullptr, void(Actor::Message*)>
{
public:
  MessageHandle() : CScopeGuard{std::bind(&Actor::Message::Release, std::placeholders::_1), nullptr} {}
  explicit MessageHandle(Actor::Message* message) : CScopeGuard{std::bind(&Actor::Message::Release, std::placeholders::_1), message} {}
  Actor::Message* Get() { return static_cast<Actor::Message*> (*this); }
};

/**
 * Protocol for communication between Wayland event thread and main thread
 *
 * Many messages received from the Wayland compositor must be processed at a
 * defined time between frame rendering, such as resolution switches. Thus
 * they are pushed to the main thread for processing.
 *
 * The protocol is strictly uni-directional from event to main thread at the moment,
 * so \ref Actor::Protocol is mainly used as an event queue.
 */
namespace WinSystemWaylandMessagePayload
{
struct MsgOutputAuthorityInvalidation
{
  CWinSystemWayland::OutputAuthorityInvalidation event;
  uint64_t identity;
};

struct MsgConfigure
{
  std::uint32_t serial;
  CSizeInt surfaceSize;
  IShellSurface::StateBitset state;
};

};

}

#if defined(TARGET_LINUX) && defined(HAS_DBUS)
namespace KODI::WINDOWING::WAYLAND
{
// Initial production binding, deliberately read-only. Wayland event callbacks
// publish values under a short mutex; only MessagePump dispatches D-Bus.
class MutterProductionObservation
{
public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  using Kind = PhysicalDisplayTransactionOutcomeKind;

  MutterProductionObservation(MUTTER::PrivateBus bus,
                              std::uint64_t lifetime,
                              MUTTER::PeerCredentials peer,
                              MUTTER::MutterPlaybackRouting& routing,
                              bool enabled)
    : m_lifetime(lifetime), m_routing(routing), m_enabled(enabled), m_association(lifetime),
      m_discovery(std::move(bus), lifetime, lifetime, peer, false)
  {
    // The routing object has not been published to worker ingress yet.
    m_routing.observationPending = !m_discovery.Invalid();
  }

  void SetSurface(std::uint64_t surface)
  {
    std::scoped_lock lock{m_mutex, m_routing.mutex};
    if (m_association.Surface() != surface)
    {
      m_association.SetSurface(surface);
      m_mode.reset();
      m_verifyReadEvidence.reset();
      m_routing.InvalidateObservation();
    }
  }

  void ObserveOutput(std::uint32_t global, const std::string& connector,
                     std::optional<PhysicalDisplayMode> mode, bool temporaryLeave = false)
  {
    std::scoped_lock lock{m_mutex, m_routing.mutex};
    const auto before = ReadEvidence();
    const bool reconciling = m_routing.outcome &&
                             m_routing.outcome->HasOutstandingNativeReconciliation();
    if (!reconciling)
      m_association.DiscardSuspended();
    if (temporaryLeave && reconciling && m_admissionEvidence &&
        (!before || SameAssociation(*before, *m_admissionEvidence)))
      m_association.Suspend();
    else
      m_association.Observe(global, connector);
    m_mode = m_association.Current() ? std::move(mode) : std::nullopt;
    if (before != ReadEvidence())
    {
      m_verifyReadEvidence.reset();
      m_routing.InvalidateObservation();
    }
  }

  void RemoveOutput(std::uint32_t global)
  {
    std::scoped_lock lock{m_mutex, m_routing.mutex};
    const auto before = ReadEvidence();
    m_association.Remove(global);
    if (!m_association.Current())
      m_mode.reset();
    if (before != ReadEvidence())
    {
      m_verifyReadEvidence.reset();
      m_routing.InvalidateObservation();
    }
  }

  void Pump(wl_display* display, bool kwinPresent, bool presentationTransitionInFlight)
  {
    PumpNative(display, kwinPresent, presentationTransitionInFlight);
    std::scoped_lock lock{m_mutex, m_routing.mutex};
    const auto evidence = ReadEvidence();
    // A pending discovery/read has no application wake-port notification.
    // Do not confuse absence of an admitted write with absence of owner work.
    m_routing.observationPending =
        !m_discovery.Invalid() &&
        (!m_discovery.Ready() ||
         (evidence && (!m_idleObservation || m_idleEvidence != evidence)));
  }

private:
  void PumpNative(wl_display* display, bool kwinPresent, bool presentationTransitionInFlight)
  {
    std::unique_lock evidenceLock{m_mutex, std::defer_lock};
    std::unique_lock routingLock{m_routing.mutex, std::defer_lock};
    std::lock(evidenceLock, routingLock);
    auto now = Clock::now();
    if (now < m_nextPump && !kwinPresent && !m_routing.Outstanding())
      return;
    m_nextPump = now + std::chrono::milliseconds(10);
    const auto observeEnvironment = [&] {
      const auto peer = display && !wl_display_get_error(display)
                            ? MUTTER::ReadWaylandPeer(wl_display_get_fd(display)) : std::nullopt;
      m_discovery.ObserveEnvironment(m_lifetime, m_lifetime, peer, kwinPresent);
    };
    observeEnvironment();

    // Once native ownership is selected, loss of that authority must not
    // fall through into legacy actuation or a different compositor backend.
    if (m_enabled && m_discovery.Gate().Current() && !kwinPresent)
      m_routing.selected = true;
    if (m_routing.outcome &&
        m_routing.outcome->outcome == Kind::UNRESOLVED_AFTER_SUBMISSION)
    {
      m_routing.InvalidateObservation();
      return; // retain unresolved possible-send evidence; no speculative recovery
    }

    const auto policySnapshot = m_routing.snapshot;
    routingLock.unlock();
    evidenceLock.unlock();
    // No setting callbacks under the association or routing lock. Sample the
    // policy before dispatch so newly invalidated observations are published
    // without an intervening setting callback.
    const auto policy = m_enabled ? CDisplaySettings::GetInstance().GetDisplayAdaptationPolicy(
                                      policySnapshot) : std::nullopt;
    const auto revision = policy ? std::optional{policy->revision} : std::nullopt;
    // Discovery and its private bus are application-owner-only. Incoming
    // replies/signals cannot issue a native configuration mutation here.
    // Let Wayland association invalidations and value-only routing ingress
    // progress independently; neither accesses the discovery transport.
    m_discovery.Pump(Clock::now());
    std::lock(evidenceLock, routingLock);
    now = Clock::now();
    observeEnvironment();
    const auto evidence = ReadEvidence();
    if (m_enabled && m_discovery.Gate().Current() && !kwinPresent)
      m_routing.selected = true;

    // Revalidate current evidence and worker authorization after dispatch.
    // Only this locked phase may cross the native possible-send boundary.
    if (m_routing.outcome && (m_routing.outcome->outcome == Kind::PREPARED ||
                             m_routing.outcome->HasOutstandingNativeReconciliation()))
    {
      if (m_routing.outcome->outcome == Kind::UNRESOLVED_AFTER_SUBMISSION)
      {
        m_routing.InvalidateObservation();
        return;
      }
      ProgressNative(now, revision, evidence);
      return;
    }

    if (m_routing.releaseSession)
    {
      if (m_routing.releaseFailed)
        return;
      if (m_discovery.ReleaseBaseline(m_routing.releaseSession->value))
        m_routing.releaseSession.reset();
      else
      {
        m_routing.releaseFailed = true;
        m_routing.InvalidateObservation();
        return;
      }
    }
    if (m_discovery.Invalid())
    {
      m_publisher.Invalidate();
      m_pendingEvidence.reset();
      m_idleObservation.reset();
      m_routing.InvalidateObservation();
      if (m_routing.outcome && m_routing.outcome->outcome == Kind::PENDING_ADMISSION)
        m_routing.FinishBeforeSubmission(Kind::FAILED_BEFORE_SUBMISSION);
      if (!m_reportedUnavailable)
      {
        m_reportedUnavailable = true;
        CLog::Log(LOGDEBUG, "MUTTER-DISPLAY observation=UNAVAILABLE reason={}",
                  m_discovery.FailureDescription());
      }
      return;
    }

    if (!evidence)
    {
      m_publisher.Invalidate();
      m_idleObservation.reset();
      m_routing.InvalidateObservation();
    }
    if (m_idleObservation && (m_idleObservation->monitorRevision != m_discovery.MonitorRevision() ||
                            m_idleObservation->permissionRevision != m_discovery.PermissionRevision()))
    {
      m_idleObservation.reset();
      m_routing.InvalidateObservation();
    }

    if (m_routing.outcome && m_routing.outcome->outcome == Kind::PENDING_ADMISSION)
    {
      // Do not start a native modeset while the renderer owns a sealed
      // activation. Expiration and authorization revocation still take the
      // ordinary BeginNative rejection path; this is not a lease extension.
      if (m_routing.DeferNativePreparation(presentationTransitionInFlight, now, revision))
        return;
      BeginNative(now, revision, evidence);
      return;
    }

    if (auto observation = m_discovery.TakeObservation())
    {
      const auto* transaction = m_discovery.Transaction();
      const bool canSubmit = m_enabled && m_discovery.CanAuthorize() &&
          (!transaction || transaction->State() == MUTTER::NativeTransactionState::IDLE);
      // Exact evidence at read admission and completion, including native mode.
      // Physical colour observation is independent of whole-desktop write qualification.
      if (evidence && m_pendingEvidence == evidence)
      {
        // Keep exact Wayland evidence pinned, but do not hold the shared
        // routing lock while reconstructing the writable desktop catalogue.
        // The idle publisher is private to this owner; worker ingress can
        // only queue intents, which are revalidated before native admission.
        routingLock.unlock();
        const auto hdr = MUTTER::ObservePhysicalHdr(
            m_discovery.Gate(), observation->owner, evidence->output, observation->state,
            evidence->mode.pixelExtent.Width(), evidence->mode.pixelExtent.Height(),
            evidence->mode.refreshMilliHz);
        const bool nativeQualified = hdr.has_value() &&
            PublishObservation(observation->owner, observation->state, *evidence,
                               observation->observedAt, canSubmit);
        routingLock.lock();
        const bool reportChanged = !m_idleObservation || m_idleEvidence != evidence ||
            m_routing.observedOutputHdr != hdr ||
            m_lastReport.has_value() != nativeQualified;
        m_idleObservation = std::move(observation);
        m_idleEvidence = evidence;
        m_routing.observedOutputHdr = hdr;
        if (nativeQualified)
        {
          if (m_routing.selected)
          {
            m_routing.snapshot = m_publisher.Current();
            m_routing.permitted = canSubmit;
          }
          const auto& current = *m_publisher.Current()->currentObservation;
          const auto key = std::make_tuple(evidence->output.associationGeneration,
                                           current.currentNativeModeIdentity->value,
                                           current.colour.nativeMode->identity.value,
                                           m_discovery.Allowed());
          if (m_lastReport != key)
          {
            m_lastReport = key;
            CLog::Log(LOGDEBUG,
                      "MUTTER-DISPLAY observation=ASSOCIATED connector={} mode={} "
                      "nativeColour={} permission={} nativeAdaptation={}",
                      evidence->output.connector, std::get<1>(key), std::get<2>(key),
                      std::get<3>(key), m_enabled);
          }
        }
        else
        {
          m_publisher.Invalidate();
          m_routing.snapshot.reset();
          m_routing.permitted = false;
          m_lastReport.reset();
          if (reportChanged)
            CLog::Log(LOGDEBUG,
                      "MUTTER-DISPLAY observation={} connector={} nativeConfiguration=UNQUALIFIED",
                      hdr ? (*hdr ? "HDR" : "SDR") : "UNKNOWN", evidence->output.connector);
        }
      }
      else
      {
        m_idleObservation.reset();
        m_publisher.Invalidate();
        m_routing.InvalidateObservation();
        m_lastReport.reset();
      }
      m_pendingEvidence.reset();
      m_nextRead = now + std::chrono::milliseconds(250);
      return; // give the policy owner an admission opportunity before replacing this read
    }

    if (evidence && now >= m_nextRead && m_discovery.RequestSnapshot())
    {
      m_pendingEvidence = evidence;
      // Retain the previous read's revisions until the replacement completes. A
      // monitor or permission change must still revoke its physical colour witness.
      // The discovery step and permission flag independently prohibit native writes.
      m_routing.permitted = false;
      m_nextRead = now + std::chrono::milliseconds(250);
    }
  }

private:
  struct Evidence
  {
    MUTTER::WaylandOutputEvidence output;
    std::uint64_t surface;
    PhysicalDisplayMode mode;
    bool operator==(const Evidence&) const = default;
  };

  // Caller holds both the evidence and routing locks. Keeping them through
  // ProgressTransaction's nonblocking possible-send boundary closes the client
  // race with both worker authorization and Wayland association invalidation.
  std::optional<Evidence> ReadEvidence() const
  {
    if (!m_association.Current() || !m_mode)
      return std::nullopt;
    return Evidence{*m_association.Current(), m_association.Surface(), *m_mode};
  }

  static bool SameAssociation(const Evidence& a, const Evidence& b)
  {
    return a.output == b.output && a.surface == b.surface;
  }

  bool PublishObservation(const MUTTER::NativeOwnerIdentity& owner,
                          const MUTTER::Snapshot& state,
                          const Evidence& evidence, Time observedAt, bool permitted)
  {
    const auto associated = MUTTER::AssociateMonitor(m_discovery.Gate(), owner, evidence.output,
                                                     state);
    if (!associated)
      return false;
    const auto monitor = std::find_if(state.monitors.begin(), state.monitors.end(),
        [&](const MUTTER::Monitor& m) { return m.identity == associated->monitor; });
    if (monitor == state.monitors.end())
      return false;
    const auto mode = std::find_if(monitor->modes.begin(), monitor->modes.end(),
        [](const MUTTER::Mode& m) { return m.current; });
    if (mode == monitor->modes.end() || !MUTTER::PositiveFinite(mode->refreshHz) ||
        mode->refreshHz * 1000.0 > std::numeric_limits<std::int32_t>::max())
      return false;
    // Mutter truncates the wl_output milli-Hz value and the shared policy
    // rounds the native double. Require agreement within that exact conversion.
    const auto difference = std::llround(mode->refreshHz * 1000.0) -
                            evidence.mode.refreshMilliHz;
    if (CSizeInt{mode->width, mode->height} != evidence.mode.pixelExtent ||
        difference < -1 || difference > 1)
      return false;
    if (!m_sdrEvidence || !SameAssociation(*m_sdrEvidence, evidence))
      m_sdrPreference.reset();
    if (monitor->colorMode && (*monitor->colorMode == 0 || *monitor->colorMode == 2))
    {
      m_sdrPreference = static_cast<MUTTER::NativeColorMode>(*monitor->colorMode);
      m_sdrEvidence = evidence;
    }
    if (m_sdrPreference && !MUTTER::SupportsColor(*monitor, *m_sdrPreference))
      m_sdrPreference.reset();
    return m_publisher.Publish(m_discovery.Gate(), owner, evidence.output, evidence.surface,
                               state, observedAt, permitted, m_sdrPreference);
  }

  void BeginNative(Time now, std::optional<DisplayAdaptationPolicyRevision> revision,
                   const std::optional<Evidence>& evidence)
  {
    if (!m_routing.Authorized(now, revision))
    {
      m_routing.FinishBeforeSubmission(m_routing.intent->IsExpired(now)
          ? Kind::EXPIRED_BEFORE_SUBMISSION : Kind::SUPERSEDED_BEFORE_SUBMISSION);
      return;
    }
    if (!evidence || evidence != m_idleEvidence || !m_idleObservation ||
        !m_routing.snapshot || m_routing.admitted != m_routing.snapshot->currentObservation ||
        !m_discovery.CanAuthorize() || !m_discovery.Gate().Current())
    {
      m_routing.FinishBeforeSubmission(Kind::FAILED_BEFORE_SUBMISSION);
      return;
    }
    auto admission = m_publisher.Project(*m_routing.intent, now, m_discovery.Gate(), true,
                                         m_discovery.Transaction());
    if (!admission || admission->observed != m_idleObservation->state ||
        !m_routing.Prepare({"mutter-display-config", m_idleObservation->owner.uniqueBusOwner},
                           m_lifetime))
    {
      m_routing.FinishBeforeSubmission(Kind::REJECTED);
      return;
    }
    const bool restore = m_routing.intent->purpose == DisplayModeRequestPurpose::PLAYBACK_RESTORATION;
    const bool began = restore ? m_discovery.BeginRestoration(admission->displaySession.value,
                                                            *m_idleObservation, now)
                               : m_discovery.BeginTransaction(admission->displaySession.value,
                                    std::move(admission->request), *m_idleObservation, now);
    m_admissionEvidence = evidence;
    m_idleObservation.reset();
    m_routing.permitted = false;
    m_verifyDeadline = {};
    m_verifyReadEvidence.reset();
    if (!began)
    {
      CLog::Log(LOGDEBUG, "MUTTER-DISPLAY transaction begin rejected restore={}", restore);
      m_routing.FinishBeforeSubmission(Kind::FAILED_BEFORE_SUBMISSION);
    }
  }

  void ProgressNative(Time now, std::optional<DisplayAdaptationPolicyRevision> revision,
                      const std::optional<Evidence>& evidence)
  {
    using State = MUTTER::NativeTransactionState;
    using Result = MUTTER::NativeTransactionResult;
    m_discovery.ProgressDispatchedTransaction(now, m_routing.Authorized(now, revision) &&
                                                   evidence && evidence == m_admissionEvidence);
    const auto* transaction = m_discovery.Transaction();
    if (!transaction)
    {
      m_routing.FinishBeforeSubmission(Kind::FAILED_BEFORE_SUBMISSION);
      return;
    }
    if (transaction->MayHaveUnverifiedMutation() || transaction->Result() == Result::VERIFIED ||
        transaction->Result() == Result::APPLY_DENIED)
      m_routing.Submitted();
    if (transaction->State() == State::PENDING)
      return;
    if (const auto& failure = transaction->Failure();
        failure && failure->ticket != m_lastReportedFailureTicket)
    {
      m_lastReportedFailureTicket = failure->ticket;
      CLog::Log(LOGDEBUG,
                "MUTTER-DISPLAY transaction failure ticket={} phase={} reason={} detail={} "
                "result={} mutationOutstanding={}",
                failure->ticket, static_cast<int>(failure->phase), failure->reason, failure->detail,
                static_cast<int>(transaction->Result()), transaction->MayHaveUnverifiedMutation());
    }
    if (transaction->Result() == Result::APPLY_DENIED)
    {
      // The server rejected before mutation. Do not manufacture an unchanged
      // physical witness from the reply: independently read and reconcile it.
      if (m_verifyDeadline == Time{})
        m_verifyDeadline = now + std::chrono::seconds(5);
      const auto resolve = [&](std::optional<PhysicalDisplayModeObservation> observation) {
        if (!m_routing.ResolveDenied(transaction->DeniedAt(), std::move(observation)))
          m_routing.Unresolved();
        m_routing.InvalidateObservation();
        m_verifyReadEvidence.reset();
        m_nextRead = now;
      };
      if (!evidence || !m_admissionEvidence || !SameAssociation(*evidence, *m_admissionEvidence) ||
          !transaction->DeniedBaseline() || m_discovery.Invalid() || now >= m_verifyDeadline)
      {
        resolve(std::nullopt);
        return;
      }
      if (auto observation = m_discovery.TakeObservation())
      {
        // Never rebase native restoration ownership on a different serial or
        // an externally changed layout. Without the exact full native baseline,
        // report a terminal denial with unattributed physical effect.
        if (observation->owner != transaction->Identity() ||
            observation->state != *transaction->DeniedBaseline())
        {
          resolve(std::nullopt);
          return;
        }
        if (m_verifyReadEvidence == evidence && observation->observedAt > transaction->DeniedAt() &&
            PublishObservation(observation->owner, observation->state, *evidence,
                               observation->observedAt, false))
        {
          resolve(m_publisher.Current()->currentObservation);
          return;
        }
        m_verifyReadEvidence.reset();
      }
      if (m_discovery.RequestSnapshot())
        m_verifyReadEvidence = evidence;
      return;
    }
    if (transaction->Result() == Result::VERIFIED)
    {
      if (m_verifyDeadline == Time{})
        m_verifyDeadline = now + std::chrono::seconds(5);
      const auto finishUnverified = [&](const char* reason) {
        CLog::Log(LOGDEBUG, "MUTTER-DISPLAY independent verification failed reason={}", reason);
        // Only a conclusive correlated native completion can use this terminal
        // outcome. An uncertain possible send still retains ownership.
        if (!m_routing.ResolveAcknowledgedUnverified(*transaction))
          m_routing.Unresolved();
        m_association.DiscardSuspended();
        m_publisher.Invalidate();
        m_routing.InvalidateObservation();
        m_verifyReadEvidence.reset();
        m_nextRead = now;
      };
      if (!transaction->CompletedSnapshot() || m_discovery.Invalid() || now >= m_verifyDeadline)
      {
        finishUnverified("NATIVE_VERIFICATION_UNAVAILABLE_OR_DEADLINE");
        return;
      }
      // The output can temporarily leave the surface during a modeset. While
      // absent no evidence is exposed and no new native write is authorized.
      if (!evidence)
        return;
      if (!m_admissionEvidence || !SameAssociation(*evidence, *m_admissionEvidence))
      {
        finishUnverified("OUTPUT_ASSOCIATION_REPLACED");
        return;
      }
      // The native owner's correlated post-apply read proves its own mutation.
      // Obtain a second, revision-qualified idle read before publishing shared
      // physical success: monitor events may have overtaken the native reply,
      // or Wayland's mode publication may not have arrived yet.
      if (auto observation = m_discovery.TakeObservation())
      {
        const bool exact = observation->owner == transaction->Identity() &&
                           MUTTER::SameSnapshotExceptPreferredScale(
                               *transaction->CompletedSnapshot(), observation->state);
        if (!exact)
        {
          finishUnverified("NATIVE_STATE_CHANGED_AFTER_COMPLETION");
          return;
        }
        if (m_verifyReadEvidence == evidence && observation->observedAt > transaction->CompletedAt() &&
            PublishObservation(observation->owner, observation->state, *evidence,
                               observation->observedAt, false) &&
            m_routing.Verified(*m_publisher.Current()->currentObservation))
        {
          m_routing.snapshot = m_publisher.Current();
          m_routing.observedOutputHdr =
              m_routing.snapshot->currentObservation->colour.hdrEnabled;
          m_routing.permitted = false;
          m_nextRead = now;
          m_verifyReadEvidence.reset();
          return;
        }
        m_verifyReadEvidence.reset();
      }
      if (m_discovery.RequestSnapshot())
        m_verifyReadEvidence = evidence;
      return;
    }
    if (transaction->MayHaveUnverifiedMutation() ||
        m_routing.outcome->HasOutstandingNativeReconciliation())
    {
      m_routing.Unresolved();
      m_routing.InvalidateObservation();
      return;
    }
    m_routing.FinishBeforeSubmission(transaction->Result() == Result::REVOKED
        ? (m_routing.intent->IsExpired(now) ? Kind::EXPIRED_BEFORE_SUBMISSION
                                           : Kind::SUPERSEDED_BEFORE_SUBMISSION)
        : Kind::FAILED_BEFORE_SUBMISSION);
    m_routing.InvalidateObservation();
    m_nextRead = now;
  }

  std::uint64_t m_lastReportedFailureTicket{};
  const std::uint64_t m_lifetime;
  MUTTER::MutterPlaybackRouting& m_routing;
  const bool m_enabled;
  std::mutex m_mutex;
  MUTTER::WaylandOutputAssociationTracker m_association;
  std::optional<PhysicalDisplayMode> m_mode;
  MUTTER::MutterDisplayConfigDiscovery m_discovery;
  MUTTER::MutterSharedDisplaySnapshot m_publisher;
  std::optional<Evidence> m_pendingEvidence, m_idleEvidence, m_admissionEvidence, m_sdrEvidence;
  std::optional<Evidence> m_verifyReadEvidence;
  std::optional<MUTTER::MutterDisplayConfigDiscovery::Observation> m_idleObservation;
  std::optional<MUTTER::NativeColorMode> m_sdrPreference;
  std::optional<std::tuple<std::uint64_t, std::string, std::string, bool>> m_lastReport;
  Time m_nextPump{}, m_nextRead{}, m_verifyDeadline{};
  bool m_reportedUnavailable{};
};
} // namespace KODI::WINDOWING::WAYLAND
#endif

CWinSystemWayland::CWinSystemWayland()
: CWinSystemBase{}, m_protocol{"WinSystemWaylandInternal"}
{
  m_winEvents = std::make_unique<CWinEventsWayland>();
  m_kwinDisplayAdapterLifetime = NextKWinDisplayAdapterLifetime();
}

CWinSystemWayland::~CWinSystemWayland() noexcept = default;

bool CWinSystemWayland::InitWindowSystem()
{
  const char* env = getenv("WAYLAND_DISPLAY");
  if (!env)
  {
    CLog::Log(LOGDEBUG, "CWinSystemWayland::{} - WAYLAND_DISPLAY env not set", __FUNCTION__);
    return false;
  }

  wayland::set_log_handler([](const std::string& message)
                           { CLog::Log(LOGWARNING, "wayland-client log message: {}", message); });

  CLog::LogF(LOGINFO, "Connecting to Wayland server");
  m_connection = std::make_unique<CConnection>();
  if (!m_connection->HasDisplay())
    return false;

  VIDEOPLAYER::CProcessInfoWayland::Register();
  RETRO::CRPProcessInfoWayland::Register();

  m_registry = std::make_unique<CRegistry>(*m_connection);
  m_graphicsDeviceFeedback = std::make_unique<CWaylandGraphicsDeviceFeedback>();

  m_registry->RequestSingleton(m_compositor, 1, 4);
  m_registry->RequestSingleton(m_shm, 1, 1);
  m_registry->RequestSingleton(m_viewporter, 1, 1, false);
  m_registry->RequestSingleton(m_fractionalScaleManager, 1, 1, false);
  m_registry->RequestSingleton(m_presentation, 1, 1, false);
  m_registry->RequestSingleton(m_graphicsDeviceFeedback->Protocol(), 4, 6, false);
  // version 2 adds done() -> required
  // version 3 adds destructor -> optional
  // version 4 adds name() and description() -> optional
#if WAYLANDPP_VERSION_MAJOR >= 1
  constexpr std::uint32_t maxOutputVersion = 4;
#else
  constexpr std::uint32_t maxOutputVersion = 3;
#endif
  m_registry->Request<wayland::output_t>(2, maxOutputVersion,
                                         std::bind(&CWinSystemWayland::OnOutputAdded, this, _1, _2),
                                         std::bind(&CWinSystemWayland::OnOutputRemoved, this, _1));

  // Capability-driven, read-only KWin output discovery. CRegistry::Request is
  // optional when the compositor does not advertise the protocol. This does
  // not bind output-management configuration or submit a display change.
  const auto wakeApplicationOwner = []
  {
    if (const auto appPort = CServiceBroker::GetAppPort())
      appPort->NotifyWorkAvailable(ApplicationWakeReason::OUTPUT_ENVIRONMENT);
  };
  m_kwinOutputObserver = std::make_unique<CKWinOutputDeviceObserver>();
  m_kwinOutputObserver->Register(*m_registry, wakeApplicationOwner);
  m_kwinManagementObserver = std::make_unique<CKWinOutputManagementObserver>();
  m_kwinManagementObserver->Register(*m_registry, wakeApplicationOwner);
  CLog::Log(LOGDEBUG, "KWOUTPUT-CATALOGUE discovery=REQUESTED mode=READ_ONLY");

  m_registry->Bind();
  // Owner construction is local bookkeeping only. It creates no configuration and has no
  // mutation permission; the exact internal request token remains the actuation gate.
  if (HasNativePhysicalDisplayAdaptationCapability(
          m_kwinOutputObserver->HasCompatibleProtocol(),
          m_kwinManagementObserver->HasCompatibleProtocol()))
  {
    m_kwinNativeConfigurationOwner =
        std::make_unique<KODI::WINDOWING::WAYLAND::KWinNativeConfigurationOwner>(
            wakeApplicationOwner);
    m_kwinNativeOwnerLifetime = m_kwinDisplayAdapterLifetime;
    CLog::Log(LOGINFO, "KWOUTPUT-NATIVE-OWNER lifecycle=CREATED configuration=false submitted=false");
  }


#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  // Native Mutter display adaptation is on by default, as KWin output management is: a GNOME
  // user has no reasonable way to discover an opt-in. KODI_MUTTER_NATIVE_ADAPTATION=0 disables
  // mutation for troubleshooting. Never connect to the bus for either path on a qualified KWin
  // session.
  const char* mutterProbe = std::getenv("KODI_MUTTER_READ_ONLY_PROBE");
  const char* mutterNative = std::getenv("KODI_MUTTER_NATIVE_ADAPTATION");
  const bool mutterEnabled = !mutterNative || std::string_view(mutterNative) != "0";
  // Read-only observation is the output colour witness for HDR policy on Mutter, so it runs
  // by default. KODI_MUTTER_READ_ONLY_PROBE=0 disables it (native mutation still observes).
  const bool mutterObserve = !mutterProbe || std::string_view(mutterProbe) != "0";
  if ((mutterEnabled || mutterObserve) &&
      !m_kwinNativeConfigurationOwner)
  {
    auto* display = reinterpret_cast<wl_display*>(m_connection->GetDisplay().c_ptr());
    const auto peer = MUTTER::ReadWaylandPeer(wl_display_get_fd(display));
    if (peer)
    {
      // Connection registration can block: do this only during initialization,
      // not from the playback/render owner pump. No service autostart is used.
      MUTTER::PrivateBus bus(dbus_bus_get_private(DBUS_BUS_SESSION, nullptr));
      if (bus)
      {
        m_mutterObservation = std::make_unique<MutterProductionObservation>(
            std::move(bus), NextKWinDisplayAdapterLifetime(), *peer,
            m_mutterRouting, mutterEnabled);
        m_mutterRouting.requested.store(mutterEnabled, std::memory_order_release);
        m_mutterRouting.observing.store(true, std::memory_order_release);
      }
    }
  }
#endif

  // wp_presentation.clock_id is an initial event. Install its listener before any
  // optional discovery probe can dispatch events on this display.
  if (m_presentation)
  {
    m_presentation.on_clock_id() = [this](std::uint32_t clockId)
    {
      CLog::Log(LOGINFO, "Wayland presentation clock: {}", clockId);
      m_presentationClock = static_cast<clockid_t> (clockId);
      m_presentationClockKnown = true;
    };
  }

  // Optional native-Gamescope report only for Kodi's Vulkan window system.
  // OpenGL/other windowing paths retain their original discovery and roundtrips.
  if (GetName() == "wayland-vulkan")
  {
    m_gamescopeHdrControl = std::make_unique<CGamescopeHdrControl>();
    if (!m_gamescopeHdrControl->Start(
            reinterpret_cast<wl_display*>(m_connection->GetDisplay().c_ptr())))
    {
      // A failed probe must not break the ordinary KWin/SDR route.
      m_gamescopeHdrControl.reset();
      CLog::Log(LOGWARNING, "GAMESCOPE-CONTROL initial observation unavailable");
    }
  }

  // Do another roundtrip to get initial wl_output information
  m_connection->GetDisplay().roundtrip();
  if (m_outputs.empty())
  {
    throw std::runtime_error("No outputs received from compositor");
  }

  if (!m_viewporter)
  {
    m_fractionalScaleManager = wayland::fractional_scale_manager_v1_t();
  }

  // Event loop is started in CreateWindow

  // pointer is by default not on this window, will be immediately rectified
  // by the enter() events if it is
  CServiceBroker::GetInputManager().SetMouseActive(false);
  // Always use the generic touch action handler
  CGenericTouchInputHandler::GetInstance().RegisterHandler(&CGenericTouchActionHandler::GetInstance());

  CServiceBroker::GetSettingsComponent()
      ->GetSettings()
      ->GetSetting(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE)
      ->SetVisible(!UsesCompositorManagedHdrOutput());

  m_colorManager = std::make_unique<CColorManager>(
      *m_connection,
      [this]
      {
        QueueOutputAuthorityInvalidation(
            OutputAuthorityInvalidation::PLATFORM_CAPABILITY_LOSS);
      },
      [this]
      {
        QueueOutputAuthorityInvalidation(
            OutputAuthorityInvalidation::OUTPUT_ADAPTER_CHANGE);
      });
  return CWinSystemBase::InitWindowSystem();
}

bool CWinSystemWayland::DestroyWindowSystem()
{
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  {
    std::lock_guard lock{m_mutterRouting.mutex};
    if (m_mutterRouting.Outstanding())
    {
      CLog::Log(LOGERROR, "MUTTER-DISPLAY destruction=FAILED outstanding native work");
      return false;
    }
  }
#endif
  // DestroyWindow closes output admission and waits for every exact physical
  // preparation/retirement obligation before the color manager, surface, or
  // Wayland connection can be destroyed. A failed close is a terminal
  // quiescence failure, not permission to discard the reconciliation owner.
  if (!DestroyWindow())
  {
    CLog::Log(LOGERROR,
              "WAYLAND-QUIESCENCE destruction=FAILED stage=WINDOW_CLOSE unresolved output work");
    return false;
  }
  if (m_systemNeutralOutputCompletionLedger)
    m_systemNeutralOutputCompletionLedger->CancelPending();
  SetSystemNeutralOutputCompletionLedger({});
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  m_mutterObservation.reset();
  {
    std::lock_guard lock{m_mutterRouting.mutex};
    m_mutterRouting.Reset();
  }
#endif
  // Destroy our optional v2 proxy before its borrowed wl_display is disconnected.
  m_gamescopeHdrControl.reset();

  // Revoke native-holder authority and release native resources
  // before either KDE observer and the display connection.
  if (m_kwinNativeConfigurationOwner)
  {
    const bool hadConfiguration =
        m_kwinNativeConfigurationOwner->HasConfiguration();
    const auto phase = m_kwinNativeConfigurationOwner->Phase();

    m_kwinNativeConfigurationOwner->Stop();
    m_kwinNativeConfigurationOwner.reset();

    CLog::Log(LOGDEBUG,
              "KWOUTPUT-NATIVE-OWNER lifecycle=STOPPED "
              "hadConfiguration={} terminalPhase={}",
              hadConfiguration, static_cast<int>(phase));
  }

  if (m_kwinOutputObserver)
    m_kwinOutputObserver->Stop();
  m_kwinOutputObserver.reset();
  if (m_kwinManagementObserver)
    m_kwinManagementObserver->Stop();
  m_kwinManagementObserver.reset();
  m_colorManager.reset();
  // wl_display_disconnect frees all proxy objects, so we have to make sure
  // all stuff is gone on the C++ side before that
  m_cursorSurface = wayland::surface_t{};
  m_cursorBuffer = wayland::buffer_t{};
  m_cursorImage = wayland::cursor_image_t{};
  m_cursorTheme = wayland::cursor_theme_t{};
  m_outputsInPreparation.clear();
  m_outputs.clear();
  {
    std::scoped_lock lock(m_gamescopeOutputMirrorMutex);
    m_gamescopeLiveOutputGlobals.clear();
    if (m_gamescopeRegistryGeneration == std::numeric_limits<uint64_t>::max())
      m_gamescopeRegistryGenerationExhausted = true;
    else
      ++m_gamescopeRegistryGeneration;
  }
  m_gamescopeVirtualOutputAssociation.Revoke();
  m_gamescopeSurfaceExplicitLeave.store(true, std::memory_order_release);
  if (m_frameCallback && KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto surface = GetPresentationSurfaceIdentity();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::RETIRE, 0,
        116, {FrameCallbackTraceGeneration(), surface ? surface->generation : 0, 1});
  }
  m_frameCallback = wayland::callback_t{};
  m_frameCallbackOutstandingSinceNs.store(0, std::memory_order_release);
  m_screenSaverManager.reset();

  m_seatInputProcessing.reset();

  if (m_registry)
  {
    if (m_graphicsDeviceFeedback)
      m_graphicsDeviceFeedback->Stop();
    m_registry->UnbindSingletons();
  }
  m_registry.reset();
  m_connection.reset();

  CGenericTouchInputHandler::GetInstance().UnregisterHandler();

  // Preserve the base side effect, but this fully completed Wayland teardown
  // must not inherit the base class's placeholder failure result.
  static_cast<void>(CWinSystemBase::DestroyWindowSystem());
  CLog::Log(LOGINFO, "WAYLAND-QUIESCENCE destruction=COMPLETE");
  return true;
}

bool CWinSystemWayland::PrepareRenderFrame()
{
  uint64_t completedCallbackGeneration{};
  const bool ready = QueryFrameCallbackForRender(completedCallbackGeneration);
  return RecordRenderFrameCallbackPermission(ready, completedCallbackGeneration);
}

bool CWinSystemWayland::RecordRenderFrameCallbackPermission(
    bool ready, uint64_t completedCallbackGeneration) noexcept
{
  m_renderFrameCallbackGateEvaluated = true;
  m_renderFrameCallbackPermission = ready;
  m_renderFrameCallbackGeneration = completedCallbackGeneration;
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto surface = GetPresentationSurfaceIdentity();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        ready ? KODI::UTILS::FlightEvent::COMPLETE : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(ready),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::FRAME_CALLBACK_RENDER_GATE),
        {KODI::UTILS::CurrentFlightApplicationIteration(), completedCallbackGeneration,
         FrameCallbackTraceGeneration(), surface ? surface->generation : 0,
         static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
         static_cast<uint64_t>(ready), 1, 0, 0, 0, 0, 0});
  }
  return ready;
}

bool CWinSystemWayland::ConsumeRenderFrameCallbackPermission(
    bool& ready, uint64_t& callbackGeneration) noexcept
{
  if (!m_renderFrameCallbackGateEvaluated)
    return false;
  ready = m_renderFrameCallbackPermission;
  callbackGeneration = m_renderFrameCallbackGeneration;
  m_renderFrameCallbackGateEvaluated = false;
  m_renderFrameCallbackPermission = false;
  m_renderFrameCallbackGeneration = 0;
  return true;
}

bool CWinSystemWayland::CreateNewWindow(const std::string& name,
                                        bool fullScreen,
                                        RESOLUTION_INFO& res)
{
  CLog::LogF(LOGINFO, "Starting {} size {}x{}", fullScreen ? "full screen" : "windowed", res.iWidth,
             res.iHeight);

  if (m_nextPresentationSurfaceGeneration == std::numeric_limits<std::uint64_t>::max())
  {
    CLog::LogF(LOGERROR, "Presentation surface identity generation exhausted");
    return false;
  }

  m_gamescopeVirtualOutputAssociation.Revoke();
  m_gamescopeSurfaceExplicitLeave.store(false, std::memory_order_release);
  m_surface = m_compositor.create_surface();
  if (!m_surface)
  {
    CLog::LogF(LOGERROR, "Unable to create the main Wayland presentation surface");
    return false;
  }
  if (m_graphicsDeviceFeedback && m_graphicsDeviceFeedback->Protocol())
  {
    if (m_graphicsDeviceFeedback->Start(m_surface))
      m_connection->GetDisplay().roundtrip();
    else
      CLog::Log(LOGWARNING, "WAYLAND graphics-device feedback unavailable for surface");
  }
  m_presentationSurfaceIdentity =
      PresentationSurfaceIdentity{++m_nextPresentationSurfaceGeneration};
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  if (m_mutterObservation)
    m_mutterObservation->SetSurface(m_presentationSurfaceIdentity->generation);
#endif
  m_surface.on_enter() = [this](const wayland::output_t& wloutput) {
    if (auto output = FindOutputByWaylandOutput(wloutput))
    {
      CLog::Log(LOGDEBUG, "Entering output \"{}\" with scale {} and {:.3f} dpi",
                UserFriendlyOutputName(output), output->GetScale(), output->GetCurrentDpi());
      std::unique_lock lock(m_surfaceOutputsMutex);
      m_surfaceOutputs.emplace(output);
      lock.unlock();
      UpdateDisplayOutputAuthority();
      if (m_viewport)
        WinSystemWaylandProtocol::QueueOutputGeometry(m_protocol);
      if (m_colorManager)
        static_cast<void>(
            m_colorManager->SetOutput(output->GetGlobalName(), output->GetWaylandOutput()));
      OnOutputEnvironmentMayHaveChanged();
      UpdateBufferScale();
      UpdateTouchDpi();
    }
    else
    {
      // An enter for an unconfigured output is not an absent enter event.
      m_gamescopeSurfaceExplicitLeave.store(true, std::memory_order_release);
      CLog::Log(LOGWARNING, "Entering output that was not configured yet, ignoring");
    }
  };
  m_surface.on_leave() = [this](const wayland::output_t& wloutput) {
    // An explicit leave defeats the missing-enter fallback for this surface.
    m_gamescopeSurfaceExplicitLeave.store(true, std::memory_order_release);
    if (auto output = FindOutputByWaylandOutput(wloutput))
    {
      CLog::Log(LOGDEBUG, "Leaving output \"{}\" with scale {}", UserFriendlyOutputName(output),
                output->GetScale());
      std::shared_ptr<COutput> replacementOutput;
      {
        std::unique_lock lock(m_surfaceOutputsMutex);
        m_surfaceOutputs.erase(output);
        if (!m_surfaceOutputs.empty())
          replacementOutput = *m_surfaceOutputs.begin();
      }
      UpdateDisplayOutputAuthority();
      if (m_viewport)
        WinSystemWaylandProtocol::QueueOutputGeometry(m_protocol);

      if (m_colorManager && m_colorManager->UnsetOutput(output->GetGlobalName()) &&
          replacementOutput)
      {
        static_cast<void>(m_colorManager->SetOutput(
            replacementOutput->GetGlobalName(), replacementOutput->GetWaylandOutput()));
      }
      OnOutputEnvironmentMayHaveChanged();

      UpdateBufferScale();
      UpdateTouchDpi();
    }
    else
    {
      CLog::Log(LOGWARNING, "Leaving output that was not configured yet, ignoring");
    }
  };

  if (m_viewporter)
  {
    m_viewport = m_viewporter.get_viewport(m_surface);
  }

  if (m_fractionalScaleManager)
  {
    m_fractionalScale = m_fractionalScaleManager.get_fractional_scale(m_surface);
    m_fractionalScale.on_preferred_scale() = [this](std::uint32_t scale)
    {
      constexpr double WAYLAND_SCALE_FACTOR = 120.0;
      const double newScale = scale / WAYLAND_SCALE_FACTOR;
      CLog::LogF(LOGINFO, "Received new preferred scale: {}", newScale);
      if (newScale > 0.0)
      {
        CLog::Log(LOGINFO, "WAYLAND_RUNTIME_STATE BUFFER_SCALE queued scale={}", newScale);
        WinSystemWaylandProtocol::QueueBufferScale(m_protocol, newScale);
      }
    };
  }

  m_windowDecorator = std::make_unique<CWindowDecorator>(*this, *m_connection, m_surface);

  m_seatInputProcessing = std::make_unique<CSeatInputProcessing>(m_surface, *this);
  m_seatRegistry = std::make_unique<CRegistry>(*m_connection);
  // version 2 adds name event -> optional
  // version 4 adds wl_keyboard repeat_info -> optional
  // version 5 adds discrete axis events in wl_pointer -> unused
  m_seatRegistry->Request<wayland::seat_t>(1, 5, std::bind(&CWinSystemWayland::OnSeatAdded, this, _1, _2), std::bind(&CWinSystemWayland::OnSeatRemoved, this, _1));
  m_seatRegistry->Bind();

  if (m_seats.empty())
  {
    CLog::Log(LOGWARNING, "Wayland compositor did not announce a wl_seat - you will not have any input devices for the time being");
  }

  if (fullScreen)
  {
    m_shellModeIntent = ShellModeIntent::FULLSCREEN;
    m_shellSurfaceState.set(IShellSurface::STATE_FULLSCREEN);
  }
  else
  {
    m_shellModeIntent = ShellModeIntent::WINDOWED;
  }
  // Assume we're active on startup until someone tells us otherwise
  m_shellSurfaceState.set(IShellSurface::STATE_ACTIVATED);
  // Try with this resolution if compositor does not say otherwise
  UpdateSizeVariables({res.iWidth, res.iHeight}, m_scale, m_shellSurfaceState, false);

  // Use AppName as the desktop file name. This is required to lookup the app icon of the same name.
  m_shellSurface.reset(CreateShellSurface(name));

  if (fullScreen)
  {
    // Try to start on correct monitor and with correct buffer scale
    auto output = FindOutputByUserFriendlyName(CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR));
    auto wlOutput = output ? output->GetWaylandOutput() : wayland::output_t{};
    m_lastSetOutput = wlOutput;
    m_shellSurface->SetFullScreen(wlOutput, res.fRefreshRate);
    if (!m_fractionalScaleManager && output && m_surface.can_set_buffer_scale())
    {
      m_scale = output->GetScale();
      ApplyBufferScale();
    }
  }

  // Just remember initial width/height for context creation in OnConfigure
  // This is used for sizing the EGLSurface
  m_shellSurfaceInitializing = true;
  m_shellSurface->Initialize();
  m_shellSurfaceInitializing = false;

  // Apply window decorations if necessary
  m_windowDecorator->SetState(m_configuredSize, m_scale, m_shellSurfaceState);

  // Set initial opaque region and window geometry
  ApplyOpaqueRegion();
  ApplyWindowGeometry();

  // Keep physical display mode compatibility state separate from the drawable.
  if (m_displayOutputSnapshot && m_displayOutputSnapshot->currentMode)
  {
    const auto& mode = *m_displayOutputSnapshot->currentMode;
    const auto projection = ProjectPhysicalDisplayMode(mode);
    UpdateDesktopResolution(res, res.strOutput, projection.pixelExtent.Width(),
                            projection.pixelExtent.Height(), projection.refreshRate, 0);
    m_appliedPhysicalDisplayMode = mode;
    CLog::LogF(LOGDEBUG,
               "StartupDisplay: physicalAuthority=authoritative physicalMode={}x{}@{}mHz "
               "drawable={}x{} source=DisplayOutputSnapshot",
               mode.pixelExtent.Width(), mode.pixelExtent.Height(), mode.refreshMilliHz,
               m_bufferSize.Width(), m_bufferSize.Height());
  }
  else
  {
    CLog::LogF(LOGDEBUG,
               "StartupDisplay: physicalAuthority=unavailable drawable={}x{} "
               "compatibilityMode=preserved fabricatedMode=no",
               m_bufferSize.Width(), m_bufferSize.Height());
  }
  res.bFullScreen = fullScreen;

  // Now start processing events
  //
  // There are two stages to the event handling:
  // * Initialization (which ends here): Everything runs synchronously and init
  //   code that needs events processed must call roundtrip().
  //   This is done for simplicity because it is a lot easier than to make
  //   everything event-based and thread-safe everywhere in the startup code,
  //   which is also not really necessary.
  // * Runtime (which starts here): Every object creation from now on
  //   needs to take great care to be thread-safe:
  //   Since the event pump is always running now, there is a tiny window between
  //   creating an object and attaching the C++ event handlers during which
  //   events can get queued and dispatched for the object but the handlers have
  //   not been set yet. Consequently, the events would get lost.
  //   However, this does not apply to objects that are created in response to
  //   compositor events. Since the callbacks are called from the event processing
  //   thread and ran strictly sequentially, no other events are dispatched during
  //   the runtime of a callback. Luckily this applies to global binding like
  //   wl_output and wl_seat and thus to most if not all runtime object creation
  //   cases we have to support.
  //   There is another problem when Wayland objects are destructed from the main
  //   thread: An event handler could be running in parallel, resulting in certain
  //   doom. So objects should only be deleted in response to compositor events, too.
  //   They might be hiding behind class member variables, so be wary.
  //   Note that this does not apply to global teardown since the event pump is
  //   stopped then.
  CWinEventsWayland::SetDisplay(&m_connection->GetDisplay());

  m_colorManager->SetSurface(
      m_surface, m_presentationSurfaceIdentity.value_or(PresentationSurfaceIdentity{}),
      m_presentationGeometry.drawableGeneration.value_or(PresentationDrawableGeneration{}));

  return true;
}

IShellSurface* CWinSystemWayland::CreateShellSurface(const std::string& name)
{
  IShellSurface* shell = CShellSurfaceXdgShell::TryCreate(*this, *m_connection, m_surface, name,
                                                          std::string(CCompileInfo::GetAppName()));
  if (!shell)
  {
    shell = CShellSurfaceXdgShellUnstableV6::TryCreate(*this, *m_connection, m_surface, name,
                                                       std::string(CCompileInfo::GetAppName()));
  }
  if (!shell)
  {
    CLog::LogF(LOGWARNING, "Compositor does not support xdg_shell protocol (stable or unstable v6) "
                           "- falling back to wl_shell, not all features might work");
    shell = new CShellSurfaceWlShell(*this, *m_connection, m_surface, name,
                                     std::string(CCompileInfo::GetAppName()));
  }

  return shell;
}

bool CWinSystemWayland::PrepareWaylandWindowDestruction()
{
  const bool replacedSurface = static_cast<bool>(m_surface);

  if (replacedSurface)
    m_outputAuthorityInvalidationHandlers.Invoke(
        OutputAuthorityInvalidationEvent{
            OutputAuthorityInvalidation::SURFACE_REPLACEMENT,
            m_nextOutputAuthorityInvalidationId.fetch_add(1, std::memory_order_relaxed)});

  if (m_colorManager)
  {
    m_colorManager->BeginOwnerAdmissionClose();
    if (!RetireGuiCompositeResourcesForWindowDestruction())
    {
      CLog::Log(LOGERROR, "WAYLAND-QUIESCENCE destruction=FAILED stage=GUI_RETIREMENT");
      return false;
    }
    if (!m_colorManager->WaitForOwnerAdmissionQuiescence())
    {
      CLog::Log(LOGERROR,
                "WAYLAND-QUIESCENCE destruction=FAILED stage=OWNER_ADMISSION_CLOSE unresolved cleanup");
      return false;
    }
    m_colorManager->UnsetSurface();
  }

  return true;
}

void CWinSystemWayland::CompleteWaylandWindowDestruction()
{
  // Close owner admission only after every accepted preparation has exact
  // owner-thread physical completion, including derived current-context GUI
  // retirement.
  CWinEventsWayland::SetDisplay(nullptr);

  // Surface teardown cancels the exact callback request. Its generation is advanced before
  // destroying either proxy, so a late listener can never leave readiness for a successor.
  InvalidateFrameCallback(2);

  if (m_graphicsDeviceFeedback)
    m_graphicsDeviceFeedback->Stop();

  m_shellSurface.reset();
  // waylandpp automatically calls wl_surface_destroy when the last reference is removed
  m_viewport = wayland::viewport_t();
  m_fractionalScale = wayland::fractional_scale_v1_t();
  m_surface = wayland::surface_t();
  m_presentationSurfaceIdentity.reset();
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  if (m_mutterObservation)
    m_mutterObservation->SetSurface(0);
#endif
  m_gamescopeVirtualOutputAssociation.Revoke();
  m_gamescopeSurfaceExplicitLeave.store(true, std::memory_order_release);
  m_windowDecorator.reset();
  {
    std::unique_lock lock(m_seatsMutex);
    m_seats.clear();
  }
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  m_lastSetOutput.proxy_release();
  m_surfaceOutputs.clear();
  m_displayOutputSnapshot.reset();
  m_displayOutputAuthorityState = DisplayOutputAuthorityState::UNAVAILABLE;
  if (m_kwinPhysicalModeCataloguePublisher.Invalidate())
    m_kwinModeResolutionCatalogue.clear();
  m_surfaceSubmissions.clear();
  m_seatRegistry.reset();
}

bool CWinSystemWayland::DestroyWindow()
{
  if (!PrepareWaylandWindowDestruction())
    return false;

  CompleteWaylandWindowDestruction();

  return true;
}

bool CWinSystemWayland::CanDoWindowed()
{
  return true;
}

std::vector<std::string> CWinSystemWayland::GetConnectedOutputs()
{
  std::unique_lock lock(m_outputsMutex);
  std::vector<std::string> outputs;
  outputs.emplace_back(OUTPUT_NAME_DEFAULT);
  std::ranges::transform(m_outputs, std::back_inserter(outputs),
                         [this](decltype(m_outputs)::value_type const& pair)
                         { return UserFriendlyOutputName(pair.second); });

  return outputs;
}

bool CWinSystemWayland::UseLimitedColor()
{
  // Ignore legacy output-range preferences on compositor-managed paths.
  if (UsesCompositorManagedHdrOutput())
    return false;

  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE);
}

KODI::VIDEO::GuiCompositeParticipantStatus
CWinSystemWayland::SubmitGuiCompositePreparationRequest(
    const KODI::VIDEO::GuiCompositePreparationRequest& request)
{
  return m_colorManager ? m_colorManager->SubmitGuiCompositePreparationRequest(request)
                        : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

KODI::VIDEO::GuiCompositeParticipantStatus CWinSystemWayland::ReportGuiCompositePreparation(
    const KODI::VIDEO::GuiCompositePreparationRequest& request,
    KODI::VIDEO::GuiCompositeBackendPreparationResult result,
    std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> resource)
{
  return m_colorManager ? m_colorManager->ReportGuiCompositePreparation(request, result,
                                                                          std::move(resource))
                        : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
CWinSystemWayland::GetGuiCompositeParticipantSnapshot() const
{
  return m_colorManager ? m_colorManager->GetGuiCompositeParticipantSnapshot() : std::nullopt;
}

KODI::VIDEO::GuiCompositeParticipantStatus
CWinSystemWayland::AdoptPresentedNativeGuiReplacement(
    const KODI::VIDEO::GuiCompositeParticipantCandidate& successor,
    const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
    const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
    bool publish)
{
  return m_colorManager
             ? m_colorManager->AdoptPresentedNativeGuiReplacement(
                   successor, predecessor, predecessorTarget, publish)
             : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

KODI::VIDEO::GuiCompositeParticipantStatus
CWinSystemWayland::WithdrawPresentedNativeGuiPredecessor(
    const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
    const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
    const KODI::VIDEO::PresentationTargetUseCorrelation& successorTarget,
    bool publish)
{
  return m_colorManager
             ? m_colorManager->WithdrawPresentedNativeGuiPredecessor(
                   predecessor, predecessorTarget, successorTarget, publish)
             : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

KODI::VIDEO::GuiCompositeParticipantStatus CWinSystemWayland::BeginGuiConsumerUse(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
    const KODI::VIDEO::PresentationTargetUseCorrelation& target)
{
  return m_colorManager ? m_colorManager->BeginGuiConsumerUse(resource, target)
                        : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

KODI::VIDEO::GuiCompositeParticipantStatus CWinSystemWayland::EndGuiConsumerUse(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
    const KODI::VIDEO::PresentationTargetUseCorrelation& target)
{
  return m_colorManager ? m_colorManager->EndGuiConsumerUse(resource, target)
                        : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

KODI::VIDEO::GuiCompositeParticipantStatus CWinSystemWayland::CompleteGuiCompositeRetirement(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
    KODI::VIDEO::GuiCompositeRetirementCompletion completion)
{
  return m_colorManager ? m_colorManager->CompleteGuiCompositeRetirement(resource, completion)
                        : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

KODI::VIDEO::GuiCompositeParticipantStatus
CWinSystemWayland::MarkActiveGuiCompositePhysicalUnavailable(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource)
{
  return m_colorManager ? m_colorManager->MarkActiveGuiCompositePhysicalUnavailable(resource)
                        : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

KODI::VIDEO::GuiCompositeParticipantStatus CWinSystemWayland::RevokeGuiCompositeCandidate(
    const KODI::VIDEO::GuiCompositeParticipantCandidate& candidate)
{
  return m_colorManager ? m_colorManager->RevokeGuiCompositeCandidate(candidate)
                        : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
}

void CWinSystemWayland::UpdateResolutions()
{
  CWinSystemBase::UpdateResolutions();

  CDisplaySettings::GetInstance().ClearCustomResolutions();

  // Mimic X11:
  // Only show resolutions for the currently selected output
  std::string userOutput = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR);

  std::unique_lock lock(m_outputsMutex);

  if (m_outputs.empty())
  {
    // *Usually* this should not happen - just give up
    return;
  }

  auto output = FindOutputByUserFriendlyName(userOutput);
  if (!output && m_lastSetOutput)
  {
    // Fallback to current output
    output = FindOutputByWaylandOutput(m_lastSetOutput);
  }
  if (!output)
  {
    // Well just use the first one
    output = m_outputs.begin()->second;
  }

  std::string outputName = UserFriendlyOutputName(output);

  auto const& modes = output->GetModes();
  auto const& currentMode = output->GetCurrentMode();
  auto physicalSize = output->GetPhysicalSize();
  CLog::LogF(LOGINFO,
             "User wanted output \"{}\", we now have \"{}\" size {}x{} mm with {} mode(s):",
             userOutput, outputName, physicalSize.Width(), physicalSize.Height(), modes.size());

  for (auto const& mode : modes)
  {
    bool isCurrent = (mode == currentMode);
    float pixelRatio = output->GetPixelRatioForMode(mode);
    CLog::LogF(LOGINFO, "- {}x{} @{:.3f} Hz pixel ratio {:.3f}{}", mode.size.Width(),
               mode.size.Height(), mode.refreshMilliHz / 1000.0f, pixelRatio,
               isCurrent ? " current" : "");

    RESOLUTION_INFO res;
    const auto projection = ProjectPhysicalDisplayMode(
        PhysicalDisplayMode{mode.size, mode.refreshMilliHz, isCurrent, false});
    UpdateDesktopResolution(res, outputName, projection.pixelExtent.Width(),
                            projection.pixelExtent.Height(), projection.refreshRate, 0);
    res.fPixelRatio = pixelRatio;

    if (isCurrent)
    {
      CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP) = res;
    }
    else
    {
      CDisplaySettings::GetInstance().AddResolutionInfo(res);
    }
  }

  CDisplaySettings::GetInstance().ApplyCalibrations();
}

std::shared_ptr<COutput> CWinSystemWayland::FindOutputByUserFriendlyName(const std::string& name)
{
  std::unique_lock lock(m_outputsMutex);
  auto outputIt = std::find_if(m_outputs.begin(), m_outputs.end(),
                               [this, &name](decltype(m_outputs)::value_type const& entry)
                               {
                                 return (name == UserFriendlyOutputName(entry.second));
                               });

  if (outputIt == m_outputs.end())
  {
    // Preserve monitor selections saved before wl_output v4 names were used.
    outputIt = std::find_if(m_outputs.begin(), m_outputs.end(),
                            [this, &name](decltype(m_outputs)::value_type const& entry)
                            { return name == UserFriendlyOutputName(entry.second, true); });
  }

  if (outputIt != m_outputs.end())
    return outputIt->second;
  if (name == OUTPUT_NAME_DEFAULT)
    return nullptr;

  std::string_view label{name};
  const auto position = label.rfind(" @");
  if (position != std::string_view::npos)
  {
    const auto coordinates = label.substr(position + 2);
    const auto separator = coordinates.find('x');
    if (separator != std::string_view::npos &&
        coordinates.find_first_not_of("-0123456789x") == std::string_view::npos &&
        StringUtils::IsInteger(coordinates.substr(0, separator)) &&
        StringUtils::IsInteger(coordinates.substr(separator + 1)))
      label = label.substr(0, position);
  }

  // Descriptions can change; accept only a unique complete output-name match.
  std::shared_ptr<COutput> match;
  for (const auto& [id, output] : m_outputs)
  {
    const auto connector = output->GetName();
    if (connector.empty())
      continue;

    const auto suffix = StringUtils::Format(" ({})", connector);
    const auto matches = [&](std::string_view value)
    { return value == connector || (value.size() > suffix.size() && value.ends_with(suffix)); };
    if (!matches(name) && !matches(label))
      continue;
    if (match)
      return nullptr;
    match = output;
  }
  return match;
}

std::shared_ptr<COutput> CWinSystemWayland::FindOutputByWaylandOutput(wayland::output_t const& output)
{
  std::unique_lock lock(m_outputsMutex);
  auto outputIt = std::find_if(m_outputs.begin(), m_outputs.end(),
                               [&output](decltype(m_outputs)::value_type const& entry)
                               {
                                 return (output == entry.second->GetWaylandOutput());
                               });

  return (outputIt == m_outputs.end() ? nullptr : outputIt->second);
}

/**
 * Change resolution and window state on Kodi request
 *
 * This function is used for updating resolution when Kodi initiates a resolution
 * change, such as when changing between full screen and windowed mode or when
 * selecting a different monitor or resolution in the settings.
 *
 * Size updates originating from compositor events (such as configure or buffer
 * scale changes) should not use this function, but \ref SetResolutionInternal
 * instead.
 *
 * \param fullScreen whether to go full screen or windowed
 * \param res resolution to set
 * \return whether the requested resolution was actually set - is false e.g.
 *         when already in full screen mode since the application cannot
 *         set the size then
 */
bool CWinSystemWayland::SetResolutionExternal(bool fullScreen, RESOLUTION_INFO const& res)
{
  // In fullscreen modes, we never change the surface size on Kodi's request,
  // but only when the compositor tells us to. At least xdg_shell specifies
  // that with state fullscreen the dimensions given in configure() must
  // always be observed.
  // This does mean that the compositor has no way of knowing which resolution
  // we would (in theory) want. Since no compositor implements dynamic resolution
  // switching at the moment, this is not a problem. If it is some day implemented
  // in compositors, this code must be changed to match the behavior that is
  // expected then anyway.

  // We can honor the Kodi-requested size only if we are not bound by configure rules,
  // which applies for maximized and fullscreen states.
  // Also, setting an unconfigured size when just going fullscreen makes no sense.
  // Give precedence to the size we have still pending, if any.
  bool mustHonorSize{m_waitingForApply || m_shellSurfaceState.test(IShellSurface::STATE_MAXIMIZED) || m_shellSurfaceState.test(IShellSurface::STATE_FULLSCREEN) || fullScreen};

  CLog::LogF(LOGINFO, "Kodi asked to switch mode to {}x{} @{:.3f} Hz on output \"{}\" {}",
             res.iWidth, res.iHeight, res.fRefreshRate, res.strOutput,
             fullScreen ? "full screen" : "windowed");

  m_shellModeIntent = fullScreen ? ShellModeIntent::FULLSCREEN : ShellModeIntent::WINDOWED;

  if (fullScreen)
  {
    // Try to match output
    auto output = FindOutputByUserFriendlyName(res.strOutput);
    auto wlOutput = output ? output->GetWaylandOutput() : wayland::output_t{};
    if (!m_shellSurfaceState.test(IShellSurface::STATE_FULLSCREEN) || (m_lastSetOutput != wlOutput))
    {
      // Remember the output we set last so we don't set it again until we
      // either go windowed or were on a different output
      m_lastSetOutput = wlOutput;

      if (output)
      {
        CLog::LogF(LOGDEBUG, "Resolved output \"{}\" to bound Wayland global {}", res.strOutput,
                   output->GetGlobalName());
      }
      else
      {
        CLog::LogF(LOGINFO,
                   "Could not match output \"{}\" to a currently available Wayland output, falling "
                   "back to default output",
                   res.strOutput);
      }

      CLog::LogF(LOGDEBUG, "Setting full-screen with refresh rate {:.3f}", res.fRefreshRate);
      m_shellSurface->SetFullScreen(wlOutput, res.fRefreshRate);
    }
    else
    {
      CLog::LogF(LOGDEBUG, "Not setting full screen: already full screen on requested output");
    }
  }
  else
  {
    if (m_shellSurfaceState.test(IShellSurface::STATE_FULLSCREEN))
    {
      CLog::LogF(LOGDEBUG, "Setting windowed");
      m_shellSurface->SetWindowed();
    }
    else
    {
      CLog::LogF(LOGDEBUG, "Not setting windowed: already windowed");
    }
  }

  // Set Kodi-provided size only if we are free to choose any size, otherwise
  // wait for the compositor configure
  if (!mustHonorSize)
  {
    CLog::LogF(LOGDEBUG, "Directly setting windowed size {}x{} on Kodi request", res.iWidth,
               res.iHeight);
    // Kodi is directly setting window size, apply
    auto updateResult = UpdateSizeVariables({res.iWidth, res.iHeight}, m_scale, m_shellSurfaceState, false);
    ApplySizeUpdate(updateResult);
  }

  bool wasInitialSetFullScreen{m_isInitialSetFullScreen};
  m_isInitialSetFullScreen = false;

  // Need to return true
  // * when this SetFullScreen() call was free to change the context size (and possibly did so)
  // * on first SetFullScreen so GraphicsContext gets resolution
  // Otherwise, Kodi must keep the old resolution.
  return !mustHonorSize || wasInitialSetFullScreen;
}

bool CWinSystemWayland::ResizeWindow(int, int, int, int)
{
  // CGraphicContext is "smart" and calls ResizeWindow or SetFullScreen depending
  // on some state like whether we were already fullscreen. But actually the processing
  // here is always identical, so we are using a common function to handle both.
  const auto& res = CDisplaySettings::GetInstance().GetResolutionInfo(RES_WINDOW);
  // The newWidth/newHeight parameters are taken from RES_WINDOW anyway, so we can just
  // ignore them
  return SetResolutionExternal(false, res);
}

bool CWinSystemWayland::SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool)
{
  return SetResolutionExternal(fullScreen, res);
}

void CWinSystemWayland::ApplySizeUpdate(SizeUpdateInformation update)
{
  if (update.bufferScaleChanged)
  {
    // Buffer scale must also match egl size configuration
    ApplyBufferScale();
  }
  if (update.surfaceSizeChanged || update.bufferSizeChanged)
  {
    // The viewport source follows the buffer extent independently of
    // logical surface size. Scale changes already update the viewport.
    if (m_viewport && !update.bufferScaleChanged)
    {
      ApplyViewportSizes();
    }
  }
  if (update.surfaceSizeChanged)
  {
    // Update opaque region here so size always matches the configured egl surface
    ApplyOpaqueRegion();
  }
  if (update.configuredSizeChanged)
  {
    // Update window decoration state
    m_windowDecorator->SetState(m_configuredSize, m_scale, m_shellSurfaceState);
    ApplyWindowGeometry();
  }
  // Set always, because of initialization order GL context has to keep track of
  // whether the size changed. If we skip based on update.bufferSizeChanged here,
  // GL context will never get its initial size set.
  const auto presentation = GetPresentationGeometry();
  if (!presentation)
  {
    CLog::Log(LOGERROR, "WAYLAND: presentation geometry unavailable while applying size update");
    return;
  }
  SetContextSize(presentation->drawableExtent);
}

std::optional<PresentationGeometry> CWinSystemWayland::GetPresentationGeometry() const
{
  if (!m_presentationGeometry.IsValid())
    return std::nullopt;
  return m_presentationGeometry;
}

std::optional<PresentationSurfaceIdentity> CWinSystemWayland::GetPresentationSurfaceIdentity() const
{
  return m_presentationSurfaceIdentity;
}

std::optional<WaylandNativeSurfaceSnapshot>
CWinSystemWayland::GetVulkanNativeSurfaceSnapshot() const
{
  if (!m_connection || !m_surface || !m_presentationSurfaceIdentity ||
      !m_presentationGeometry.IsValid())
    return std::nullopt;
  WaylandNativeSurfaceSnapshot snapshot;
  snapshot.display = reinterpret_cast<wl_display*>(m_connection->GetDisplay().c_ptr());
  snapshot.surface = reinterpret_cast<wl_surface*>(m_surface.c_ptr());
  snapshot.surfaceIdentity = *m_presentationSurfaceIdentity;
  snapshot.geometry = m_presentationGeometry;
  if (m_graphicsDeviceFeedback)
  {
    snapshot.graphicsDeviceIdentity = m_graphicsDeviceFeedback->Identity();
    snapshot.graphicsDeviceGeneration = m_graphicsDeviceFeedback->Generation();
  }
  return snapshot.IsValid() ? std::optional{snapshot} : std::nullopt;
}

std::optional<GamescopeHdrControlReport>
CWinSystemWayland::GetCurrentGamescopeHdrControlReport() const
{
  if (!m_gamescopeHdrControl || !m_connection ||
      m_gamescopeHdrControl->Display() !=
          reinterpret_cast<wl_display*>(m_connection->GetDisplay().c_ptr()))
    return std::nullopt;

  auto report = m_gamescopeHdrControl->Snapshot();
  return report.IsCurrentReport()
             ? std::optional<GamescopeHdrControlReport>{std::move(report)}
             : std::nullopt;
}

void CWinSystemWayland::InvalidateGamescopeHdrConnection() noexcept
{
  if (m_gamescopeHdrControl)
    m_gamescopeHdrControl->InvalidateConnection();
}

GamescopeHdrOutputObservation CWinSystemWayland::ObserveGamescopeHdrOutput(
    std::optional<PresentationSurfaceIdentity> acceptedPresentedSurface)
{
  GamescopeHdrOutputObservation observation;
  if (!m_gamescopeHdrControl || !m_connection ||
      m_gamescopeHdrControl->Display() !=
          reinterpret_cast<wl_display*>(m_connection->GetDisplay().c_ptr()))
  {
    m_gamescopeVirtualOutputAssociation.Revoke();
    return observation;
  }
  observation.control = m_gamescopeHdrControl->Snapshot();

  // The normal wl_surface.enter path always takes precedence. Do not weaken
  // canonical output selection for KWin or any other Wayland compositor.
  std::shared_ptr<COutput> entered;
  bool noEnteredOutputs{};
  {
    std::unique_lock lock(m_surfaceOutputsMutex);
    if (m_surfaceOutputs.size() > 1)
    {
      m_gamescopeVirtualOutputAssociation.Revoke();
      return observation;
    }
    noEnteredOutputs = m_surfaceOutputs.empty();
    if (!noEnteredOutputs)
      entered = *m_surfaceOutputs.begin();
  }
  if (entered)
  {
    m_gamescopeVirtualOutputAssociation.Revoke();
    {
      std::unique_lock lock(m_outputsMutex);
      if (m_outputs.size() != 1)
        return observation;
      const auto found = m_outputs.find(entered->GetGlobalName());
      if (found == m_outputs.end() || found->second != entered)
        return observation;
    }
    {
      std::scoped_lock mirrorLock(m_gamescopeOutputMirrorMutex);
      if (entered->GetGlobalName() != m_gamescopeSelectedGlobal)
        return observation;
      observation.outputGeneration = m_gamescopeSelectedOutputGeneration;
    }
  }
  else
  {
    // Gamescope's native nested output may never send wl_surface.enter.
    // This branch supplies *observation identity only*, not a canonical
    // DisplayOutputSnapshot. It requires a previously accepted, exact-surface
    // PRESENTED receipt; fullscreen intent and a connector string are insufficient.
    const auto native = GetVulkanNativeSurfaceSnapshot();
    GamescopeVirtualOutputEvidence evidence;
    evidence.connectionGeneration = observation.control.connectionGeneration;
    evidence.bindingGeneration = observation.control.bindingGeneration;
    evidence.displayInfoGeneration = observation.control.displayInfoGeneration;
    evidence.currentHdrReport = observation.control.IsCurrentReport() &&
                                observation.control.hdrSupported;
    evidence.noEnteredOutputs = noEnteredOutputs;
    evidence.noExplicitSurfaceLeave =
        !m_gamescopeSurfaceExplicitLeave.load(std::memory_order_acquire);
    evidence.exactSurfacePresented = native && native->IsValid() &&
                                     acceptedPresentedSurface &&
                                     native->surfaceIdentity == *acceptedPresentedSurface;
    evidence.surfaceGeneration = native ? native->surfaceIdentity.generation : 0;
    {
      std::scoped_lock lock(m_gamescopeOutputMirrorMutex);
      evidence.registryGeneration = m_gamescopeRegistryGenerationExhausted
                                        ? 0 : m_gamescopeRegistryGeneration;
      if (m_gamescopeLiveOutputGlobals.size() == 1)
      {
        evidence.oneLiveRegistryOutput = true;
        evidence.outputGlobalName = *m_gamescopeLiveOutputGlobals.begin();
      }
    }
    {
      std::unique_lock lock(m_outputsMutex);
      evidence.oneConfiguredOutput = m_outputs.size() == 1 &&
                                     m_outputs.contains(evidence.outputGlobalName);
    }
    // A registry callback may have raced the two independent snapshots.
    {
      std::scoped_lock lock(m_gamescopeOutputMirrorMutex);
      if (m_gamescopeRegistryGenerationExhausted ||
          evidence.registryGeneration != m_gamescopeRegistryGeneration ||
          m_gamescopeLiveOutputGlobals.size() != 1 ||
          !m_gamescopeLiveOutputGlobals.contains(evidence.outputGlobalName))
        evidence.oneLiveRegistryOutput = false;
    }
    // Recheck the asynchronous leave edge after reading the registry mirror.
    evidence.noExplicitSurfaceLeave = evidence.noExplicitSurfaceLeave &&
        !m_gamescopeSurfaceExplicitLeave.load(std::memory_order_acquire);
    observation.outputGeneration = m_gamescopeVirtualOutputAssociation.Observe(evidence);
    if (observation.outputGeneration &&
        observation.outputGeneration != m_gamescopeLastLoggedAssociationGeneration)
    {
      m_gamescopeLastLoggedAssociationGeneration = observation.outputGeneration;
      CLog::Log(LOGDEBUG,
                "GAMESCOPE-OUTPUT-ASSOCIATION source=single-registry-presented global={} "
                "surface={} registry={} generation={}",
                evidence.outputGlobalName, evidence.surfaceGeneration,
                evidence.registryGeneration, observation.outputGeneration);
    }
  }
  observation.outputAuthoritative = observation.outputGeneration != 0;
  if (!observation.outputAuthoritative)
    return observation;

  // A competing Wayland colour manager always retains precedence. An incomplete,
  // untrusted or contradictory publication is UNKNOWN rather than evidence of absence.
  if (m_colorManager)
  {
    const auto publication = m_colorManager->GetColorCapabilityPublication();
    if (publication.IsTrustworthy() &&
        publication.snapshot.status == WaylandColorCapabilityStatus::UNAVAILABLE &&
        publication.activeGlobalName == 0)
    {
      observation.waylandColorAuthorityKnown = true;
    }
    else if (publication.IsTrustworthy() &&
             publication.snapshot.status == WaylandColorCapabilityStatus::AVAILABLE &&
             publication.activeGlobalName != 0)
    {
      observation.waylandColorAuthorityKnown = true;
      observation.waylandColorAuthorityAvailable = true;
    }
  }
  return observation;
}

WaylandCandidateImageDescriptionAuthoritySnapshot
CWinSystemWayland::GetCandidateImageDescriptionAuthoritySnapshot() const
{
  return m_colorManager ? m_colorManager->GetCandidateImageDescriptionAuthoritySnapshot()
                        : WaylandCandidateImageDescriptionAuthoritySnapshot{};
}

std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
CWinSystemWayland::PrepareCandidateImageDescription(
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeCandidate,
    uint64_t runtimeGeneration,
    KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy,
    KODI::VIDEO::OutputImageDescriptionContract parameters,
    PresentationSurfaceIdentity surface,
    PresentationDrawableGeneration drawable)
{
  return m_colorManager
             ? m_colorManager->PrepareCandidateImageDescription(
                   runtimeCandidate, runtimeGeneration, outputPolicy, std::move(parameters), surface,
                   drawable)
             : nullptr;
}

bool CWinSystemWayland::SetCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& identity)
{
  return m_colorManager &&
         m_colorManager->SetCandidatePqAttachmentAuthority(identity);
}

bool CWinSystemWayland::ReplaceCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& previous,
    const WaylandCandidateImageDescriptionIdentity& successor)
{
  return m_colorManager &&
         m_colorManager->ReplaceCandidatePqAttachmentAuthority(previous, successor);
}

bool CWinSystemWayland::ClearCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& identity)
{
  return m_colorManager && m_colorManager->ClearCandidatePqAttachmentAuthority(identity);
}

bool CWinSystemWayland::UnsetRuntimeSurfaceImageDescription(
    PresentationSurfaceIdentity surface,
    KODI::WINDOWING::PresentationDrawableGeneration drawable)
{
  return m_colorManager &&
         m_colorManager->UnsetRuntimeSurfaceImageDescription(surface, drawable);
}

void CWinSystemWayland::SetVulkanRuntimeOwnsSurfaceTransaction(bool ownsSurface)
{
  if (m_colorManager)
    m_colorManager->SetVulkanRuntimeOwnsSurfaceTransaction(ownsSurface);
}

bool CWinSystemWayland::IssueVulkanOwnedSdrUnset(
    const WaylandSdrPresentationBinding& binding)
{
  return m_colorManager && m_colorManager->IssueVulkanOwnedSdrUnset(binding);
}

bool CWinSystemWayland::BindVulkanOwnedSdrDescriptionPresentation(
    const WaylandSdrPresentationBinding& binding)
{
  return m_colorManager && m_colorManager->BindVulkanOwnedSdrDescriptionPresentation(binding);
}

const char* CWinSystemWayland::LastVulkanSdrSettlementRejection() const noexcept
{
  return m_colorManager ? m_colorManager->LastVulkanSdrSettlementRejection() : nullptr;
}

bool CWinSystemWayland::ReconcileVulkanOwnedSdrPresentation(
    const WaylandSdrPresentationBinding& binding, bool presented)
{
  return m_colorManager &&
         m_colorManager->ReconcileVulkanOwnedSdrPresentation(binding, presented);
}

bool CWinSystemWayland::FailVulkanOwnedSdrReservation(PresentationSurfaceIdentity surface)
{
  return m_colorManager && m_colorManager->FailVulkanOwnedSdrReservation(surface);
}

bool CWinSystemWayland::HasOpenVulkanSdrReservation(PresentationSurfaceIdentity surface) const
{
  return m_colorManager && m_colorManager->HasOpenVulkanSdrReservation(surface);
}

bool CWinSystemWayland::HasPendingVulkanOwnedSdrPresentation(
    PresentationSurfaceIdentity surface) const
{
  return m_colorManager && m_colorManager->HasPendingVulkanOwnedSdrPresentation(surface);
}

std::optional<KODI::VIDEO::VideoRealizedOutputObservation>
CWinSystemWayland::GetVideoRealizedOutputObservation() const
{
  const auto active = GetActiveOutputSnapshot();
  if (MediaInfoO3B1SampleDue())
    CLog::Log(LOGINFO,
              "MEDIAINFO-O3B1 owner snapshot={} valid={} encoding={} "
              "lifetime={} binding={} imageGen={} auth={}:{}:{}",
              active.has_value(), active && active->IsValid(),
              active && active->committedEncoding
                  ? static_cast<int>(*active->committedEncoding) : -1,
              active ? active->identity.outputLifetimeGeneration : 0,
              active ? active->identity.bindingGeneration : 0,
              active && active->identity.imageDescription
                  ? active->identity.imageDescription->imageDescriptionMailboxRequestGeneration : 0,
              active ? active->identity.authorization.identity.epoch : 0,
              active ? active->identity.authorization.identity.sequence : 0,
              active ? active->identity.authorization.identity.timelineGeneration : 0);
  if (!active || !active->IsValid())
    return std::nullopt;

  KODI::VIDEO::VideoRealizedOutputObservation observation;
  observation.status = KODI::VIDEO::VideoRealizedOutputStatus::ACTIVE;
  observation.outputLifetimeGeneration = active->identity.outputLifetimeGeneration;
  observation.bindingGeneration = active->identity.bindingGeneration;
  observation.imageDescriptionGeneration =
      active->identity.imageDescription
          ? active->identity.imageDescription->imageDescriptionMailboxRequestGeneration
          : 0;
  observation.authorization = active->identity.authorization;
  // Copy only the encoding proven by the active physical-output coordinator.
  // RenderManager still rejects non-current frame/target authorizations.
  observation.encoding = active->committedEncoding;
  if (active->identity.IsSdrUnset() && active->committedEncoding ==
          KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      active->sdrPhysicalCompletion && active->sdrPhysicalCompletion->IsValid())
  {
    const auto& proof = *active->sdrPhysicalCompletion;
    observation.sdrPhysicalCompletion = KODI::VIDEO::VideoRealizedSdrPhysicalCompletion{
        proof.ticketId, proof.surfaceMailboxRequestGeneration, proof.surfaceLifetimeToken,
        proof.outputLifetimeGeneration, proof.bindingGeneration, proof.surface, proof.drawable,
        proof.presentedTarget};
  }

  return observation;
}

void CWinSystemWayland::ApplyOpaqueRegion()
{
  // Mark everything opaque so the compositor can render it faster
  CLog::LogF(LOGDEBUG, "Setting opaque region size {}x{}", m_surfaceSize.Width(),
             m_surfaceSize.Height());
  wayland::region_t opaqueRegion{m_compositor.create_region()};
  opaqueRegion.add(0, 0, m_surfaceSize.Width(), m_surfaceSize.Height());
  m_surface.set_opaque_region(opaqueRegion);
}

void CWinSystemWayland::ReassertMainSurfaceOpaqueRegion()
{
  ApplyOpaqueRegion();
}

void CWinSystemWayland::ApplyWindowGeometry()
{
  m_shellSurface->SetWindowGeometry(m_windowDecorator->GetWindowGeometry());
}

void CWinSystemWayland::ProcessMessages()
{
  if (m_colorManager)
    static_cast<void>(m_colorManager->ProcessOutputImageDescriptionPreparationEvents(8));

  if (m_waitingForApply)
  {
    // Do not put multiple size updates into the pipeline, this would only make
    // it more complicated without any real benefit. Wait until the size was reconfigured,
    // then process events again.
    return;
  }

  Actor::Message* message{};
  MessageHandle lastConfigureMessage;
  int skippedConfigures{-1};
  double newScale{m_scale};
  bool receivedBufferScale{};
  bool outputGeometryChanged{};

  while (m_protocol.ReceiveOutMessage(&message))
  {
    MessageHandle guard{message};
    switch (message->signal)
    {
      case WinSystemWaylandProtocol::CONFIGURE:
        // Do not directly process configures, get the last one queued:
        // While resizing, the compositor will usually send a configure event
        // each time the mouse moves without any throttling (i.e. multiple times
        // per rendered frame).
        // Going through all those and applying them would waste a lot of time when
        // we already know that the size is not final and will change again anyway.
        skippedConfigures++;
        lastConfigureMessage = std::move(guard);
        break;
      case WinSystemWaylandProtocol::OUTPUT_HOTPLUG:
      {
        CLog::LogF(LOGDEBUG, "Output hotplug, re-reading resolutions");
        UpdateResolutions();
        std::unique_lock lock(m_outputsMutex);
        auto const& desktopRes = CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP);
        auto output = FindOutputByUserFriendlyName(desktopRes.strOutput);
        if (!output)
        {
          CLog::LogF(LOGWARNING,
                     "Output hotplug left no matching current output for '{}'",
                     desktopRes.strOutput);
          break;
        }
        auto const& wlOutput = output->GetWaylandOutput();
        // Maybe the output that was added was the one we should be on?
        if (m_bFullScreen && m_lastSetOutput != wlOutput)
        {
          CLog::LogF(LOGDEBUG, "Output hotplug resulted in monitor set in settings appearing, switching");
          // Switch to this output
          m_lastSetOutput = wlOutput;
          m_shellModeIntent = ShellModeIntent::FULLSCREEN;
          m_shellSurface->SetFullScreen(wlOutput, desktopRes.fRefreshRate);
          // SetOutput will result in a configure that updates the actual context size
        }
      }
        break;
      case WinSystemWaylandProtocol::BUFFER_SCALE:
        // Never update buffer scale if not possible to set it
        receivedBufferScale = WinSystemWaylandProtocol::ReadBufferScale(
                                  *message, m_surface.can_set_buffer_scale(), newScale) ||
                              receivedBufferScale;
        break;
      case WinSystemWaylandProtocol::OUTPUT_GEOMETRY:
        outputGeometryChanged = true;
        break;
      case WinSystemWaylandProtocol::OUTPUT_AUTHORITY_INVALIDATION:
      {
        const auto notification =
            reinterpret_cast<WinSystemWaylandMessagePayload::MsgOutputAuthorityInvalidation*>(
                message->data);
        if (m_colorManager)
          m_colorManager->NotifyIdleSdrRecoveryOwnerAvailable();
        m_outputAuthorityInvalidationHandlers.Invoke(
            OutputAuthorityInvalidationEvent{notification->event, notification->identity});
        // A command owner may already have consumed this exact identity for immediate
        // post-dispatch reconciliation. Otherwise the normal callback path has now observed it.
        // Remove the reverse association only after callbacks run, so a reentrant dispatch owner
        // can still collect the identity from its in-flight notification record.
        {
          std::scoped_lock lock(m_outputInvalidationCorrelationMutex);
          for (auto it = m_outputInvalidationIdsByCommand.begin();
               it != m_outputInvalidationIdsByCommand.end();)
          {
            std::erase(it->second, notification->identity);
            if (it->second.empty())
              it = m_outputInvalidationIdsByCommand.erase(it);
            else
              ++it;
          }
        }
        break;
      }
    }
  }

  if (lastConfigureMessage)
  {
    if (skippedConfigures > 0)
    {
      CLog::LogF(LOGDEBUG, "Skipped {} configures", skippedConfigures);
    }
    // Wayland will tell us here the size of the surface that was actually created,
    // which might be different from what we expected e.g. when fullscreening
    // on an output we chose - the compositor might have decided to use a different
    // output for example
    // It is very important that the EGL native module and the rendering system use the
    // Wayland-announced size for rendering or corrupted graphics output will result.
    auto configure = reinterpret_cast<WinSystemWaylandMessagePayload::MsgConfigure*> (lastConfigureMessage.Get()->data);
    CLog::LogF(LOGDEBUG, "Configure serial {}: size {}x{} state {}", configure->serial,
               configure->surfaceSize.Width(), configure->surfaceSize.Height(),
               IShellSurface::StateToString(configure->state));


    CSizeInt size = configure->surfaceSize;
    bool sizeIncludesDecoration = true;

    if (size.IsZero())
    {
      auto const& windowed = CDisplaySettings::GetInstance().GetResolutionInfo(RES_WINDOW);
      const auto resolution = ResolveZeroSizeConfigure(
          m_configuredSize, {windowed.iWidth, windowed.iHeight}, newScale, m_shellModeIntent,
          configure->state.test(IShellSurface::STATE_FULLSCREEN));
      size = resolution.size;
      sizeIncludesDecoration = resolution.sizeIncludesDecoration;
      if (!sizeIncludesDecoration)
        CLog::LogF(LOGDEBUG, "Adapting Kodi windowed size {}x{}", size.Width(), size.Height());
    }

    if (receivedBufferScale)
      CLog::Log(LOGINFO,
                "WAYLAND_RUNTIME_STATE BUFFER_SCALE consumed old_scale={} new_scale={}",
                m_scale, newScale);
    SetResolutionInternal(size, newScale, configure->state, sizeIncludesDecoration, true, configure->serial);
  }
  // If we were also configured, scale is already taken care of. But it could
  // also be a scale change without configure, so apply that.
  else if (m_scale != newScale)
  {
    if (receivedBufferScale)
      CLog::Log(LOGINFO,
                "WAYLAND_RUNTIME_STATE BUFFER_SCALE consumed old_scale={} new_scale={}",
                m_scale, newScale);
    SetResolutionInternal(m_configuredSize, newScale, m_shellSurfaceState, true, false);
  }
  // The surface entered or left an output without a configure or scale change. A fullscreen
  // buffer follows the output it covers, so re-derive the geometry when that changes it.
  else if (outputGeometryChanged && !m_configuredSize.IsZero() &&
           CalculateSizes(m_configuredSize, m_scale, m_shellSurfaceState, true).bufferSize !=
               m_bufferSize)
  {
    CLog::Log(LOGINFO, "WAYLAND_RUNTIME_STATE OUTPUT_GEOMETRY re-deriving buffer geometry");
    SetResolutionInternal(m_configuredSize, m_scale, m_shellSurfaceState, true, false);
  }
  else if (receivedBufferScale)
  {
    CLog::Log(LOGINFO,
              "WAYLAND_RUNTIME_STATE BUFFER_SCALE consumed old_scale={} new_scale={} unchanged=1",
              m_scale, newScale);
  }
}

ZeroSizeConfigureResolution CWinSystemWayland::ResolveZeroSizeConfigure(
    CSizeInt configuredSize,
    CSizeInt windowedBufferSize,
    double scale,
    ShellModeIntent intent,
    bool compositorFullscreen)
{
  if (compositorFullscreen || intent == ShellModeIntent::FULLSCREEN)
    return {configuredSize, true};

  return {{static_cast<int>(std::round(static_cast<double>(windowedBufferSize.Width()) / scale)),
            static_cast<int>(std::round(static_cast<double>(windowedBufferSize.Height()) / scale))},
          false};
}

void CWinSystemWayland::ApplyShellSurfaceState(IShellSurface::StateBitset state)
{
  m_windowDecorator->SetState(m_configuredSize, m_scale, state);
  m_shellSurfaceState = state;
  // Enabling or disabling decorations changes the window geometry even when the
  // configured size stays the same, in which case ApplySizeUpdate() does not
  // reapply it and a stale decorated geometry would offset the whole window
  ApplyWindowGeometry();
}

void CWinSystemWayland::OnConfigure(std::uint32_t serial, CSizeInt size, IShellSurface::StateBitset state)
{
  if (m_shellSurfaceInitializing)
  {
    CLog::LogF(LOGDEBUG, "Initial configure serial {}: size {}x{} state {}", serial, size.Width(),
               size.Height(), IShellSurface::StateToString(state));
    m_shellSurfaceState = state;
    if (!size.IsZero())
    {
      UpdateSizeVariables(size, m_scale, m_shellSurfaceState, true);
    }
    AckConfigure(serial);
  }
  else
  {
    WinSystemWaylandMessagePayload::MsgConfigure msg{serial, size, state};
    m_protocol.SendOutMessage(WinSystemWaylandProtocol::CONFIGURE, &msg, sizeof(msg));
  }
}

void CWinSystemWayland::AckConfigure(std::uint32_t serial)
{
  // Send ack if we have a new serial number or this is the first time
  // this function is called
  if (serial != m_lastAckedSerial || !m_firstSerialAcked)
  {
    CLog::LogF(LOGDEBUG, "Acking serial {}", serial);
    m_shellSurface->AckConfigure(serial);
    m_lastAckedSerial = serial;
    m_firstSerialAcked = true;
  }
}

/**
 * Recalculate sizes from given parameters, apply them and update Kodi CDisplaySettings
 * resolution if necessary
 *
 * This function should be called when events internal to the windowing system
 * such as a compositor configure lead to a size change.
 *
 * Call only from main thread.
 *
 * \param size configured size, can be zero if compositor does not have a preference
 * \param scale new buffer scale
 * \param sizeIncludesDecoration whether size includes the size of the window decorations if present
 */
void CWinSystemWayland::SetResolutionInternal(CSizeInt size,
                                              double scale,
                                              IShellSurface::StateBitset state,
                                              bool sizeIncludesDecoration,
                                              bool mustAck,
                                              std::uint32_t configureSerial)
{
  // This should never be called while a size set is pending
  assert(!m_waitingForApply);

  bool fullScreen{state.test(IShellSurface::STATE_FULLSCREEN)};
  auto sizes = CalculateSizes(size, scale, state, sizeIncludesDecoration);

  CLog::LogF(LOGDEBUG, "Set size for serial {}: {}x{} {} decoration at scale {} state {}",
             configureSerial, size.Width(), size.Height(),
             sizeIncludesDecoration ? "including" : "excluding", scale,
             IShellSurface::StateToString(state));

  std::optional<PhysicalDisplayMode> currentPhysicalMode;
  if (m_displayOutputSnapshot && m_displayOutputSnapshot->currentMode)
    currentPhysicalMode = m_displayOutputSnapshot->currentMode;

  std::optional<PresentationGeometry> previousGeometry;
  if (m_presentationGeometry.IsValid())
    previousGeometry = m_presentationGeometry;
  PresentationGeometry candidateGeometry{sizes.configuredSize, sizes.surfaceSize,
                                         sizes.bufferSize, scale, std::nullopt, std::nullopt};
  const auto transition = ClassifyDisplayPresentationTransition(
      m_appliedPhysicalDisplayMode, currentPhysicalMode, previousGeometry, candidateGeometry,
      m_bFullScreen, fullScreen);
  const auto action = ResolveDisplayTransitionAction(transition);

  m_next.mustBeAcked = mustAck;
  m_next.configureSerial = configureSerial;
  m_next.configuredSize = sizes.configuredSize;
  m_next.scale = scale;
  m_next.shellSurfaceState = state;

  // A windowed drawable change also changes Kodi's GUI coordinate system. Keep
  // the physical mode classification separate, but use the established resize
  // handshake so the application updates its resolution before ApplyNextState.
  const auto gui = CServiceBroker::GetGUI();
  const bool windowedResize =
      gui && gui->GetWindowManager().Initialized() &&
      WinSystemWaylandProtocol::NeedsWindowedResize(
          m_bFullScreen, fullScreen, m_surfaceSize, sizes.surfaceSize, m_bufferSize,
          sizes.bufferSize);
  // Physical authority may first become available after startup, including in the
  // configure that changes the fullscreen drawable. In that case the transition
  // classifier correctly does not claim a physical mode change, but the GUI still
  // needs to adopt the exact observed mode instead of drawing in its old coordinates.
  const bool fullscreenModeReconciliation =
      gui && gui->GetWindowManager().Initialized() && currentPhysicalMode &&
      WinSystemWaylandProtocol::NeedsFullscreenModeReconciliation(
          m_bFullScreen, fullScreen,
          transition.physicalMode == ObservationTransition::BECAME_AVAILABLE,
          m_bufferSize, sizes.bufferSize,
          {GetGfxContext().GetWidth(), GetGfxContext().GetHeight()},
          currentPhysicalMode->pixelExtent);
  if (action == DisplayTransitionAction::MODE_CHANGE || windowedResize ||
      fullscreenModeReconciliation)
  {
    if (action == DisplayTransitionAction::MODE_CHANGE || fullscreenModeReconciliation)
      m_nextPhysicalDisplayMode = currentPhysicalMode;
    if (fullscreenModeReconciliation)
      CLog::LogF(LOGDEBUG, "Reconciling fullscreen GUI extent with observed mode {}x{}",
                 sizes.bufferSize.Width(), sizes.bufferSize.Height());
    RESOLUTION res{RES_INVALID};
    if (fullScreen && currentPhysicalMode)
    {
      const auto projection = ProjectPhysicalDisplayMode(*currentPhysicalMode);
      res = FindMatchingCustomResolution(projection.pixelExtent, projection.refreshRate);
      if (res == RES_INVALID)
      {
        RESOLUTION_INFO newResInfo;
        UpdateDesktopResolution(newResInfo,
                                CDisplaySettings::GetInstance().GetCurrentResolutionInfo().strOutput,
                                projection.pixelExtent.Width(), projection.pixelExtent.Height(),
                                projection.refreshRate, 0);
        CDisplaySettings::GetInstance().AddResolutionInfo(newResInfo);
        CDisplaySettings::GetInstance().ApplyCalibrations();
        res = static_cast<RESOLUTION>(CDisplaySettings::GetInstance().ResolutionInfoSize() - 1);
      }
    }

    if (!fullScreen)
    {
      if (m_bFullScreen)
      {
        XBMC_Event msg{};
        msg.type = XBMC_MODECHANGE;
        msg.mode.res = RES_WINDOW;
        SetWindowResolution(sizes.bufferSize.Width(), sizes.bufferSize.Height());
        // FIXME
        dynamic_cast<CWinEventsWayland&>(*m_winEvents).MessagePush(&msg);
        m_waitingForApply = true;
        CLog::LogF(LOGDEBUG, "Queued change to windowed mode size {}x{}", sizes.bufferSize.Width(),
                   sizes.bufferSize.Height());
      }
      else
      {
        XBMC_Event msg{};
        msg.type = XBMC_VIDEORESIZE;
        msg.resize = {sizes.surfaceSize.Width(), sizes.surfaceSize.Height(), scale};
        // FIXME
        dynamic_cast<CWinEventsWayland&>(*m_winEvents).MessagePush(&msg);
        m_waitingForApply = true;
        CLog::LogF(LOGDEBUG, "Queued change to windowed buffer size {}x{}",
                   sizes.bufferSize.Width(), sizes.bufferSize.Height());
      }
    }
    else
    {
      XBMC_Event msg{};
      msg.type = XBMC_MODECHANGE;
      msg.mode.res = res == RES_INVALID ? RES_DESKTOP : res;
      // FIXME
      dynamic_cast<CWinEventsWayland&>(*m_winEvents).MessagePush(&msg);
      m_waitingForApply = true;
      CLog::LogF(LOGDEBUG, "Queued display transition physical={} fullscreen={} resolution {}",
                 transition.physicalMode == ObservationTransition::CHANGED ? "changed" : "unchanged",
                 fullScreen ? "yes" : "no", msg.mode.res);
    }
  }
  else
  {
    CLog::LogF(LOGDEBUG, "DisplayTransition: physical={} presentation={} fullscreenChanged={} action=apply-presentation",
               static_cast<int>(transition.physicalMode),
               static_cast<int>(transition.presentationGeometry),
               transition.fullscreenChanged ? "yes" : "no");
    ApplyNextState();
  }
}

void CWinSystemWayland::FinishModeChange(RESOLUTION res)
{
  const auto& resInfo = CDisplaySettings::GetInstance().GetResolutionInfo(res);

  ApplyNextState();

  m_fRefreshRate = resInfo.fRefreshRate;
  m_bFullScreen = resInfo.bFullScreen;
  if (m_nextPhysicalDisplayMode)
    m_appliedPhysicalDisplayMode = m_nextPhysicalDisplayMode;
  m_nextPhysicalDisplayMode.reset();
  m_waitingForApply = false;
}

void CWinSystemWayland::FinishWindowResize(int, int)
{
  ApplyNextState();
  if (m_nextPhysicalDisplayMode)
    m_appliedPhysicalDisplayMode = m_nextPhysicalDisplayMode;
  m_nextPhysicalDisplayMode.reset();
  m_waitingForApply = false;
}

void CWinSystemWayland::ApplyNextState()
{
  CLog::LogF(LOGDEBUG, "Applying next state: serial {} configured size {}x{} scale {} state {}",
             m_next.configureSerial, m_next.configuredSize.Width(), m_next.configuredSize.Height(),
             m_next.scale, IShellSurface::StateToString(m_next.shellSurfaceState));

  ApplyShellSurfaceState(m_next.shellSurfaceState);
  auto updateResult = UpdateSizeVariables(m_next.configuredSize, m_next.scale, m_next.shellSurfaceState, true);
  ApplySizeUpdate(updateResult);

  if (m_next.mustBeAcked)
  {
    AckConfigure(m_next.configureSerial);
  }
}

CWinSystemWayland::Sizes CWinSystemWayland::CalculateSizes(CSizeInt size,
                                                           double scale,
                                                           IShellSurface::StateBitset state,
                                                           bool sizeIncludesDecoration)
{
  Sizes result;

  // Clamp to a sensible range
  constexpr int MIN_WIDTH{300};
  constexpr int MIN_HEIGHT{200};
  if (size.Width() < MIN_WIDTH)
  {
    CLog::LogF(LOGWARNING, "Width {} is very small, clamping to {}", size.Width(), MIN_WIDTH);
    size.SetWidth(MIN_WIDTH);
  }
  if (size.Height() < MIN_HEIGHT)
  {
    CLog::LogF(LOGWARNING, "Height {} is very small, clamping to {}", size.Height(), MIN_HEIGHT);
    size.SetHeight(MIN_HEIGHT);
  }

  // Depending on whether the size has decorations included (i.e. comes from the
  // compositor or from Kodi), we need to calculate differently
  if (sizeIncludesDecoration)
  {
    result.configuredSize = size;
    result.surfaceSize = m_windowDecorator->CalculateMainSurfaceSize(size, state);
  }
  else
  {
    result.surfaceSize = size;
    result.configuredSize = m_windowDecorator->CalculateFullSurfaceSize(size, state);
  }

  result.bufferSize = WinSystemWaylandProtocol::ScaleExtent(result.surfaceSize, scale);

  // With viewport scaling the buffer extent is free; give a fullscreen surface the output's own
  // pixel grid instead of the rounded logical x scale approximation of it.
  if (m_viewport && state.test(IShellSurface::STATE_FULLSCREEN))
  {
    if (const auto native = FullscreenOutputExtent())
    {
      const auto fullscreen =
          WinSystemWaylandProtocol::FullscreenBufferExtent(result.surfaceSize, scale, *native);
      if (fullscreen != result.bufferSize)
      {
        CLog::Log(LOGINFO,
                  "WAYLAND fullscreen buffer uses the native output extent {}x{} (scaled {}x{} "
                  "from {}x{} at {})",
                  fullscreen.Width(), fullscreen.Height(), result.bufferSize.Width(),
                  result.bufferSize.Height(), result.surfaceSize.Width(),
                  result.surfaceSize.Height(), scale);
        result.bufferSize = fullscreen;
      }
    }
  }

  return result;
}

void CWinSystemWayland::ProgressKWinNativeModeTransactions(
    const KWinSelectedOutputObservation& observation)
{
  if (!m_kwinNativeConfigurationOwner || !m_kwinOutputObserver || !m_kwinManagementObserver)
    return;

  using Phase = KWinTransactionPhase;
  using RequestStatus = KWinManualModeRequestStatus;
  const auto now = std::chrono::steady_clock::now();
  const bool manualPermission =
      KWinNativeTransactionGateEnabled(getenv("KODI_W3_KWIN_TRANSACTION_ENABLE"));
  const bool nativeExecutionAvailable = m_kwinNativeConfigurationOwner && m_kwinOutputObserver &&
                                       m_kwinManagementObserver &&
                                       m_kwinManagementObserver->CanCreateConfiguration();

  const auto publishOutcome = [&](PhysicalDisplayTransactionOutcome outcome)
  {
    const auto identity = outcome.request;
    const auto origin = m_kwinPhysicalDisplayAdaptation.RequestOrigin(identity);
    if (!origin)
    {
      CLog::Log(LOGERROR,
                "KWOUTPUT-MODE-OUTCOME publication failed: unknown request identity={} sequence={}",
                identity.issuerLifetime, identity.sequence);
      return false;
    }
    outcome.origin = *origin;
    if (!m_kwinPhysicalDisplayAdaptation.PublishOutcome(std::move(outcome)))
    {
      CLog::Log(LOGERROR, "KWOUTPUT-MODE-OUTCOME publication failed request={} sequence={}",
                identity.issuerLifetime, identity.sequence);
      return false;
    }
    return true;
  };
  const auto publishPreSubmission =
      [&](const DisplayModeRequestIdentity& identity, PhysicalDisplayTransactionOutcomeKind kind)
  {
    PhysicalDisplayTransactionOutcome outcome;
    outcome.request = identity;
    outcome.outcome = kind;
    publishOutcome(std::move(outcome));
  };
  const auto classifyUnsubmittedRequest = [&](const DisplayModeRequestIdentity& identity,
                                              PhysicalDisplayTransactionOutcomeKind otherwise)
  {
    return m_kwinPhysicalDisplayAdaptation.ClassifyUnsubmitted(
        identity, std::chrono::steady_clock::now(), otherwise);
  };
  const auto publishCurrentTransactionOutcome =
      [&](PhysicalDisplayTransactionOutcomeKind kind, NativeConfigurationReleaseState nativeState,
          std::optional<PhysicalDisplayModeObservation> verified = {},
          std::optional<PhysicalDisplayResolutionEvidence> evidence = {})
  {
    if (!m_kwinSharedTransactionIdentity || !m_kwinTransactionRequestIdentity.IsValid())
      return false;
    if (m_kwinTransactionLastPublishedOutcome == kind &&
        m_kwinTransactionLastPublishedReleaseState == nativeState)
      return true;

    PhysicalDisplayTransactionOutcome outcome;
    outcome.request = m_kwinTransactionRequestIdentity;
    outcome.outcome = kind;
    outcome.transaction = m_kwinSharedTransactionIdentity;
    if (m_kwinTransactionSharedIntent &&
        !m_kwinTransactionSharedIntent->configuration.IsLegacyModeOnly())
    {
      if (!m_kwinTransactionBaseline)
        return false;
      outcome.configurationBaseline = BuildKWinConfigurationBaseline(
          *m_kwinSharedTransactionIdentity, *m_kwinTransactionSharedIntent,
          *m_kwinTransactionBaseline);
      if (!outcome.configurationBaseline)
        return false;
    }
    outcome.nativeConfiguration = nativeState;
    outcome.verifiedPhysicalState = std::move(verified);
    outcome.resolutionEvidence = std::move(evidence);
    if (!publishOutcome(std::move(outcome)))
      return false;
    m_kwinTransactionLastPublishedOutcome = kind;
    m_kwinTransactionLastPublishedReleaseState = nativeState;
    return true;
  };

  // The request file is a small, user-owned, atomic-replacement interface for
  // explicit qualification only. No request file or gate means no actuation.
  if (manualPermission && (m_kwinNextRequestPoll == std::chrono::steady_clock::time_point{} ||
                           now >= m_kwinNextRequestPoll))
  {
    m_kwinNextRequestPoll = now + std::chrono::milliseconds{500};
    const char* runtimeDirectory = getenv("XDG_RUNTIME_DIR");
    if (runtimeDirectory && runtimeDirectory[0] == '/')
    {
      const std::string path = std::string(runtimeDirectory) + "/kodi-kwin-mode-request";
      const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
      if (fd >= 0)
      {
        struct stat fileStatus
        {
        };
        const bool validFile = fstat(fd, &fileStatus) == 0 && S_ISREG(fileStatus.st_mode) &&
                               fileStatus.st_uid == geteuid() &&
                               (fileStatus.st_mode & 0077) == 0 && fileStatus.st_size > 0 &&
                               fileStatus.st_size <= 256;
        char buffer[257]{};
        ssize_t count = -1;
        if (validFile)
        {
          do
          {
            count = read(fd, buffer, sizeof(buffer));
          } while (count < 0 && errno == EINTR);
        }
        close(fd);

        const auto request = validFile && count > 0 && count <= 256
                                 ? ParseKWinManualModeRequest(
                                       std::string_view(buffer, static_cast<std::size_t>(count)))
                                 : std::nullopt;
        if (!request)
        {
          const std::string diagnostic = validFile ? "INVALID_REQUEST_FILE_CONTENT"
                                                   : "INVALID_REQUEST_FILE_METADATA";
          if (diagnostic != m_kwinLastRequestDiagnostic)
          {
            m_kwinLastRequestDiagnostic = diagnostic;
            CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=REJECTED reason={}", diagnostic);
          }
        }
        else if (KWinRequestSequenceIsNew(*request, m_kwinLastManualRequestSequence))
        {
          const auto previousPending = m_kwinPhysicalDisplayAdaptation.Pending();
          const auto requestIdentity =
              DisplayModeRequestIdentity{m_kwinDisplayAdapterLifetime, request->requestSequence};
          const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
          const auto queued =
              m_kwinPhysicalDisplayAdaptation.PublishManual(*request, requestIdentity, deadline);
          if (queued == KWinIntentPublishResult::ACCEPTED ||
              queued == KWinIntentPublishResult::SUPERSEDED_PENDING)
          {
            if (previousPending)
              CLog::Log(LOGDEBUG,
                        "KWOUTPUT-MODE-REQUEST state=SUPERSEDED requestSequence={} "
                        "byRequestSequence={}",
                        previousPending->identity.sequence, request->requestSequence);
            m_kwinLastManualRequestSequence = request->requestSequence;
            m_kwinLastRequestDiagnostic.clear();
            CLog::Log(LOGDEBUG,
                      "KWOUTPUT-MODE-REQUEST state=QUEUED requestSequence={} surface={} "
                      "outputGlobal={} catalogue={} device={} edid={} deviceLifetime={} "
                      "nativeMode={} target={}x{}@{}mHz",
                      request->requestSequence, request->presentationSurfaceGeneration,
                      request->waylandOutputGlobal, request->catalogueGeneration, request->uuid,
                      request->edidDigest, request->deviceLifetime, request->nativeModeIdentity,
                      request->width, request->height, request->refreshMilliHz);
          }
          else
          {
            CLog::Log(LOGDEBUG,
                      "KWOUTPUT-MODE-REQUEST state=REJECTED requestSequence={} "
                      "reason=COMMON_PENDING_ADMISSION result={}",
                      request->requestSequence, static_cast<int>(queued));
          }
        }
        else if (request->requestSequence < m_kwinLastManualRequestSequence)
        {
          const auto diagnostic = "NON_MONOTONIC_SEQUENCE:" +
                                  std::to_string(request->requestSequence);
          if (diagnostic != m_kwinLastRequestDiagnostic)
          {
            m_kwinLastRequestDiagnostic = diagnostic;
            CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=REJECTED reason={}", diagnostic);
          }
        }
      }
      else if (errno != ENOENT)
      {
        const auto diagnostic = "REQUEST_FILE_OPEN_FAILED:" + std::to_string(errno);
        if (diagnostic != m_kwinLastRequestDiagnostic)
        {
          m_kwinLastRequestDiagnostic = diagnostic;
          CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=REJECTED reason={}", diagnostic);
        }
      }
    }
  }

  // Pending admission and submitted native ownership have independent
  // lifetimes. Expiry here must never release a submitted configuration.
  auto pendingRequest = m_kwinPhysicalDisplayAdaptation.Pending();
  if (pendingRequest && now >= pendingRequest->deadline)
  {
    const auto expiredIdentity = pendingRequest->identity;
    if (m_kwinPhysicalDisplayAdaptation.ClearPending(expiredIdentity))
    {
      CLog::Log(LOGDEBUG,
                "KWOUTPUT-MODE-REQUEST state=EXPIRED requestSequence={} "
                "reason=ADMISSION_DEADLINE submitted=false",
                expiredIdentity.sequence);
      publishPreSubmission(expiredIdentity,
                           PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION);
      m_kwinLastRequestDiagnostic.clear();
      pendingRequest.reset();
    }
    else
      pendingRequest = m_kwinPhysicalDisplayAdaptation.Pending();
  }

  // Reject a queued request as soon as its physical surface/output authority
  // is known to have changed. Temporary lack of a completed snapshot waits.
  if (pendingRequest && pendingRequest->manualIngress)
  {
    const auto& request = *pendingRequest->manualIngress;
    if (!m_presentationSurfaceIdentity ||
        m_presentationSurfaceIdentity->generation !=
            request.presentationSurfaceGeneration ||
        (observation.waylandOutputGlobal != 0 &&
         observation.waylandOutputGlobal != request.waylandOutputGlobal))
    {
      const auto staleIdentity = pendingRequest->identity;
      if (m_kwinPhysicalDisplayAdaptation.ClearPending(staleIdentity))
      {
        CLog::Log(
            LOGDEBUG,
            "KWOUTPUT-MODE-REQUEST state=REJECTED reason=STALE_SURFACE_OUTPUT_AUTHORITY "
            "requestSequence={} surface={} observedSurface={} outputGlobal={} observedOutput={} "
            "device={} edid={} deviceLifetime={} catalogue={} nativeMode={} "
            "target={}x{}@{}mHz",
            request.requestSequence, request.presentationSurfaceGeneration,
            m_presentationSurfaceIdentity ? m_presentationSurfaceIdentity->generation : 0,
            request.waylandOutputGlobal, observation.waylandOutputGlobal, request.uuid,
            request.edidDigest, request.deviceLifetime, request.catalogueGeneration,
            request.nativeModeIdentity, request.width, request.height, request.refreshMilliHz);
        publishPreSubmission(staleIdentity, PhysicalDisplayTransactionOutcomeKind::REJECTED);
        pendingRequest.reset();
      }
      else
        pendingRequest = m_kwinPhysicalDisplayAdaptation.Pending();
    }
    else if (const auto& catalogue = m_kwinPhysicalModeCataloguePublisher.Get(); catalogue &&
             (catalogue->presentationSurfaceGeneration !=
                  request.presentationSurfaceGeneration ||
              catalogue->waylandOutputGlobal != request.waylandOutputGlobal ||
              catalogue->catalogueGeneration != request.catalogueGeneration ||
              catalogue->uuid != request.uuid ||
              catalogue->edidDigest != request.edidDigest ||
              catalogue->deviceLifetime != request.deviceLifetime))
    {
      const auto staleIdentity = pendingRequest->identity;
      if (m_kwinPhysicalDisplayAdaptation.ClearPending(staleIdentity))
      {
        CLog::Log(LOGDEBUG,
                  "KWOUTPUT-MODE-REQUEST state=REJECTED reason=STALE_CATALOGUE_AUTHORITY "
                  "requestSequence={} requestCatalogue={} currentCatalogue={} "
                  "requestDevice={} currentDevice={} requestUuid={} currentUuid={} "
                  "requestEdid={} currentEdid={}",
                  request.requestSequence, request.catalogueGeneration,
                  catalogue->catalogueGeneration, request.deviceLifetime, catalogue->deviceLifetime,
                  request.uuid, catalogue->uuid, request.edidDigest, catalogue->edidDigest);
        publishPreSubmission(staleIdentity, PhysicalDisplayTransactionOutcomeKind::REJECTED);
        pendingRequest.reset();
      }
      else
        pendingRequest = m_kwinPhysicalDisplayAdaptation.Pending();
    }
  }

  auto& owner = *m_kwinNativeConfigurationOwner;
  if (m_kwinTransactionBaseline && m_kwinTransactionToken != 0)
  {
    const auto phaseBefore = owner.Phase();
    const bool active = phaseBefore == Phase::SUBMITTED || phaseBefore == Phase::ACKED;

    // A prior owner-thread pass can only leave PREPARED behind after a failed pre-submit
    // cancellation/release attempt. Retry that same exact transaction; never abandon its proxy.
    if (phaseBefore == Phase::PREPARED && !m_kwinTransactionWasSubmitted)
      (void)owner.CancelPrepared(m_kwinTransactionToken);

    if (active && !owner.Superseded())
    {
      const auto& baseline = *m_kwinTransactionBaseline;
      const auto& currentCatalogue = m_kwinPhysicalModeCataloguePublisher.Get();
      const bool changedSurface =
          !m_presentationSurfaceIdentity ||
          m_presentationSurfaceIdentity->generation !=
              baseline.presentationSurfaceGeneration;
      const bool changedOutput = observation.waylandOutputGlobal != 0 &&
                                 observation.waylandOutputGlobal !=
                                     baseline.waylandOutputGlobal;
      const bool changedCatalogue =
          !currentCatalogue ||
          currentCatalogue->catalogueGeneration != baseline.catalogueGeneration ||
          currentCatalogue->deviceLifetime != baseline.identity.deviceLifetime ||
          currentCatalogue->uuid != baseline.identity.uuid ||
          currentCatalogue->edidDigest != baseline.identity.edidDigest;
      bool newerRequestSupersedes = false;
      if (pendingRequest)
      {
        if (pendingRequest->manualIngress)
        {
          const auto& desired = *pendingRequest->manualIngress;
          newerRequestSupersedes =
              desired.nativeModeIdentity != (m_kwinTransactionIntent
                                                 ? m_kwinTransactionIntent->targetNativeModeIdentity
                                                 : 0) ||
              desired.presentationSurfaceGeneration != baseline.presentationSurfaceGeneration ||
              desired.waylandOutputGlobal != baseline.waylandOutputGlobal ||
              desired.HasColourConfiguration() ||
              (m_kwinTransactionSharedIntent &&
               !m_kwinTransactionSharedIntent->configuration.IsLegacyModeOnly());
        }
        else if (pendingRequest->intent)
        {
          const auto& desired = *pendingRequest->intent;
          newerRequestSupersedes = !m_kwinTransactionSharedIntent ||
                                   !SameKWinDesiredConfiguration(
                                       desired, *m_kwinTransactionSharedIntent);
        }
      }
      if (changedSurface || changedOutput || changedCatalogue || newerRequestSupersedes)
      {
        if (owner.MarkSuperseded(m_kwinTransactionToken))
          CLog::Log(LOGDEBUG,
                    "KWOUTPUT-MODE-TXN state=SUPERSEDED transaction={} "
                    "surfaceChanged={} outputChanged={} catalogueChanged={} "
                    "newerRequest={} stillReconciling=true",
                    m_kwinTransactionToken, changedSurface, changedOutput, changedCatalogue,
                    pendingRequest.has_value());
      }
    }

    if (active)
    {
      const auto& baseline = *m_kwinTransactionBaseline;
      const KWinOutputDeviceEvidence* exactDevice = nullptr;
      std::size_t exactMatches = 0;
      // CompleteInventory() consists only of immutable, completed `done` batches. The exact
      // generation watermark prevents a batch already observed before ACK from being replayed as
      // post-ACK mismatch evidence. A new completed generation is passed to the reconciler.
      const auto latestDevices = m_kwinOutputObserver->CompleteInventory();
      if (latestDevices)
      {
        for (const auto& device : *latestDevices)
        {
          if (device.uuid == baseline.identity.uuid &&
              device.edidDigest == baseline.identity.edidDigest &&
              device.deviceLifetime == baseline.identity.deviceLifetime)
          {
            ++exactMatches;
            exactDevice = &device;
          }
        }
      }

      if (exactMatches == 1 && exactDevice && exactDevice->complete &&
          exactDevice->currentModeIdentity != 0 &&
          exactDevice->completedGeneration > baseline.deviceGeneration &&
          exactDevice->completedGeneration > m_kwinTransactionLastDeviceGeneration)
      {
        KWinTransactionOutput physical = baseline;
        physical.deviceGeneration = exactDevice->completedGeneration;
        // The device-completion generation is the per-output freshness witness;
        // global selected-output publication can stop changing during reassociation.
        physical.publicationGeneration = exactDevice->completedGeneration;
        physical.width = exactDevice->width;
        physical.height = exactDevice->height;
        physical.refreshMilliHz = exactDevice->refreshMilliHz;
        physical.hdr = exactDevice->hdrEnabled;
        physical.hdrSupported = exactDevice->hdrSupported;
        physical.wcgSupported = exactDevice->wcgSupported;
        physical.wcgEnabled = exactDevice->wcgEnabled;
        physical.currentModeIdentity = exactDevice->currentModeIdentity;
        physical.observedAt = exactDevice->completedAt;
        const auto sharedPhysicalObservation =
            m_kwinTransactionSharedIntent ? BuildKWinCompletedPhysicalObservation(
                                                m_kwinTransactionSharedIntent->output, *exactDevice)
                                          : std::nullopt;
        if (sharedPhysicalObservation && m_kwinSharedTransactionIdentity)
        {
          m_kwinTransactionLastDeviceGeneration =
              std::max(m_kwinTransactionLastDeviceGeneration, exactDevice->completedGeneration);
          const auto phaseBeforeObservation = owner.Phase();
          const bool verified = owner.Observe(m_kwinTransactionToken, physical);
          if (verified)
            m_kwinTransactionVerifiedObservation = *sharedPhysicalObservation;
          else if (phaseBeforeObservation == Phase::ACKED && owner.Phase() == Phase::FAILED)
          {
            m_kwinTransactionResolutionEvidence = PhysicalDisplayResolutionEvidence{
                PhysicalDisplayResolutionEvidenceKind::POST_ACKNOWLEDGEMENT_PHYSICAL_MISMATCH,
                *m_kwinSharedTransactionIdentity, *sharedPhysicalObservation};
          }
          CLog::Log(LOGDEBUG,
                    "KWOUTPUT-MODE-TXN state=PHYSICAL_OBSERVATION transaction={} "
                    "verified={} phase={} uuid={} edid={} deviceLifetime={} deviceGeneration={} "
                    "surface={} outputGlobal={} catalogue={} mode={}x{}@{}mHz "
                    "currentModeIdentity={} targetModeIdentity={} timedOut={} superseded={} hdr={} wcg={}",
                    m_kwinTransactionToken, verified, static_cast<int>(owner.Phase()),
                    physical.identity.uuid, physical.identity.edidDigest,
                    physical.identity.deviceLifetime, physical.deviceGeneration,
                    physical.presentationSurfaceGeneration, physical.waylandOutputGlobal,
                    physical.catalogueGeneration, physical.width, physical.height,
                    physical.refreshMilliHz, physical.currentModeIdentity,
                    m_kwinTransactionIntent ? m_kwinTransactionIntent->targetNativeModeIdentity : 0,
                    owner.TimedOut(), owner.Superseded(), physical.hdr,
                    physical.wcgEnabled ? static_cast<int>(*physical.wcgEnabled) : -1);
        }
      }

      if ((owner.Phase() == Phase::SUBMITTED || owner.Phase() == Phase::ACKED) &&
          !owner.TimedOut() && now - m_kwinTransactionStarted >= std::chrono::seconds{20})
      {
        if (owner.MarkTimedOut(m_kwinTransactionToken))
        {
          CLog::Log(LOGDEBUG,
                    "KWOUTPUT-MODE-TXN state=TIMED_OUT_UNRESOLVED transaction={} "
                    "phase={} retainConfiguration=true pendingRequest={}",
                    m_kwinTransactionToken, static_cast<int>(owner.Phase()),
                    pendingRequest.has_value());
          (void)publishCurrentTransactionOutcome(
              PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION,
              NativeConfigurationReleaseState::OWNED);
        }
      }
      // Terminal callback plus a fresh exact completed batch (or a bounded explicit
      // unknown-effect result) may resolve native ownership. A timeout alone cannot.
      if (m_kwinTransactionIntent && m_kwinTransactionIntent->RequiresColourWitness())
        (void)owner.ResolveColourTerminal(
            m_kwinTransactionToken, now,
            exactMatches == 1 && exactDevice && exactDevice->complete
                ? std::optional{exactDevice->completedGeneration}
                : std::nullopt);
    }

    const auto phaseAfter = owner.Phase();
    if (phaseAfter != m_kwinTransactionLastReportedPhase)
    {
      CLog::Log(LOGDEBUG,
                "KWOUTPUT-MODE-TXN state=PHASE transaction={} from={} to={} "
                "timedOut={} superseded={} failureReason={}",
                m_kwinTransactionToken, static_cast<int>(m_kwinTransactionLastReportedPhase),
                static_cast<int>(phaseAfter), owner.TimedOut(), owner.Superseded(),
                owner.FailureReason());
      m_kwinTransactionLastReportedPhase = phaseAfter;
    }

    // OnApplied() may reconcile the cached pre-ACK completed batch directly to VERIFIED. Take
    // the witness from that reconciler; never substitute the latest device inventory here.
    if (phaseAfter == Phase::VERIFIED && !m_kwinTransactionVerifiedObservation &&
        m_kwinTransactionSharedIntent)
    {
      const auto exactWitness = owner.VerifiedObservation(m_kwinTransactionToken);
      if (exactWitness)
        m_kwinTransactionVerifiedObservation = BuildKWinVerifiedPhysicalObservation(
            m_kwinTransactionSharedIntent->output, *exactWitness);
    }

    if (phaseAfter == Phase::ACKED)
    {
      (void)publishCurrentTransactionOutcome(PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED,
                                             NativeConfigurationReleaseState::OWNED);
    }

    if (owner.TimedOut() && active)
    {
      (void)publishCurrentTransactionOutcome(
          PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION,
          NativeConfigurationReleaseState::OWNED);
    }

    if (phaseAfter == Phase::VERIFIED || phaseAfter == Phase::FAILED ||
        phaseAfter == Phase::CANCELLED)
    {
      using Outcome = PhysicalDisplayTransactionOutcomeKind;
      std::optional<Outcome> terminalOutcome;
      std::optional<PhysicalDisplayModeObservation> verifiedObservation;
      std::optional<PhysicalDisplayResolutionEvidence> resolutionEvidence;
      bool mayRelease = false;

      if (phaseAfter == Phase::VERIFIED && !m_kwinTransactionWasSubmitted &&
          m_kwinTransactionVerifiedObservation)
      {
        // Defensive only: a verified phase is normally post-submit.
        terminalOutcome = Outcome::PHYSICALLY_VERIFIED;
        verifiedObservation = m_kwinTransactionVerifiedObservation;
        mayRelease = true;
      }
      else if (phaseAfter == Phase::VERIFIED && m_kwinTransactionVerifiedObservation)
      {
        terminalOutcome = Outcome::PHYSICALLY_VERIFIED;
        verifiedObservation = m_kwinTransactionVerifiedObservation;
        mayRelease = true;
      }
      else if (phaseAfter == Phase::FAILED && m_kwinTransactionWasSubmitted)
      {
        if (!m_kwinTransactionResolutionEvidence && m_kwinSharedTransactionIdentity &&
            m_kwinTransactionIntent && m_kwinTransactionIntent->RequiresColourWitness())
        {
          const auto terminal = owner.ColourTerminalResolution(m_kwinTransactionToken);
          if (terminal && m_kwinTransactionSharedIntent && m_kwinTransactionBaseline)
            m_kwinTransactionResolutionEvidence = BuildKWinColourTerminalResolutionEvidence(
                *m_kwinSharedTransactionIdentity, *m_kwinTransactionSharedIntent,
                *m_kwinTransactionBaseline, *terminal);
        }
        else if (!m_kwinTransactionResolutionEvidence && m_kwinSharedTransactionIdentity)
        {
          // FAILED can only be produced by the token-bound native `failed` callback or by
          // the exact post-ACK observation path above. The latter records its physical
          // mismatch witness before this boundary.
          m_kwinTransactionResolutionEvidence = PhysicalDisplayResolutionEvidence{
              PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK,
              *m_kwinSharedTransactionIdentity, std::nullopt};
        }
        if (m_kwinTransactionResolutionEvidence)
        {
          terminalOutcome = Outcome::FAILED_AFTER_SUBMISSION_RESOLVED;
          resolutionEvidence = m_kwinTransactionResolutionEvidence;
          mayRelease = true;
        }
      }
      else if (!m_kwinTransactionWasSubmitted)
      {
        // A locally cancelled PREPARED transaction is terminal only after the native
        // configuration is genuinely released. Its cause was captured at cancellation.
        terminalOutcome = m_kwinPreSubmissionOutcome;
        mayRelease = true;
      }

      if (terminalOutcome && mayRelease)
      {
        // A resolved pre-submission failure cannot be published while the native configuration
        // is still owned: that terminal publication would falsely declare the request complete.
        // Keep the already published PREPARED/OWNED record until the owner's release succeeds.
        if (m_kwinTransactionWasSubmitted)
        {
          if (!publishCurrentTransactionOutcome(*terminalOutcome,
                                                NativeConfigurationReleaseState::OWNED,
                                                verifiedObservation, resolutionEvidence))
            return;
        }
        const bool released = owner.ReleaseConfiguration();
        const bool expectedPreSubmissionWait = !m_kwinTransactionWasSubmitted && !released;
        CLog::Log(released || expectedPreSubmissionWait ? LOGDEBUG : LOGERROR,
                  "KWOUTPUT-MODE-TXN state=TERMINAL transaction={} phase={} "
                  "configurationReleased={}",
                  m_kwinTransactionToken, static_cast<int>(phaseAfter), released);
        if (released)
        {
          if (!publishCurrentTransactionOutcome(*terminalOutcome,
                                                NativeConfigurationReleaseState::RELEASED,
                                                verifiedObservation, resolutionEvidence))
            return;
          (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(
              m_kwinTransactionRequestIdentity);
          m_kwinTransactionBaseline.reset();
          m_kwinTransactionIntent.reset();
          m_kwinTransactionSharedIntent.reset();
          m_kwinTransactionRequestIdentity = {};
          m_kwinSharedTransactionIdentity.reset();
          m_kwinTransactionVerifiedObservation.reset();
          m_kwinTransactionResolutionEvidence.reset();
          m_kwinTransactionLastPublishedOutcome.reset();
          m_kwinTransactionLastPublishedReleaseState = NativeConfigurationReleaseState::NOT_CREATED;
          m_kwinTransactionWasSubmitted = false;
          m_kwinTransactionWasManual = false;
          m_kwinPreSubmissionOutcome = Outcome::FAILED_BEFORE_SUBMISSION;
          m_kwinTransactionToken = 0;
          m_kwinTransactionLastDeviceGeneration = 0;
          m_kwinTransactionStarted = {};
          m_kwinTransactionLastReportedPhase = Phase::IDLE;
        }
      }
      else
      {
        // A timeout, local supersession, or cancellation without a backend resolution witness
        // is not proof that a submitted native request has stopped affecting the display.
        if (m_kwinTransactionWasSubmitted)
          (void)publishCurrentTransactionOutcome(Outcome::UNRESOLVED_AFTER_SUBMISSION,
                                                 NativeConfigurationReleaseState::OWNED);
      }
    }
  }

  // Only one native mutation may remain unresolved. A superseding request is
  // retained as the newest desired transaction and is revalidated when the old
  // compositor request reaches a real terminal outcome.
  pendingRequest = m_kwinPhysicalDisplayAdaptation.Pending();
  if (m_kwinTransactionBaseline || !pendingRequest)
    return;

  const auto requestIdentity = pendingRequest->identity;
  const bool isManualRequest =
      pendingRequest->origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
  const bool requestPermission = isManualRequest
                                     ? KWinPhysicalModeRequestPermissionEnabled(
                                           pendingRequest->origin, manualPermission)
                                     : KWinPlaybackModeRequestPermissionEnabled(
                                           nativeExecutionAvailable);
  const bool colourRequest =
      (pendingRequest->manualIngress && pendingRequest->manualIngress->HasColourConfiguration()) ||
      (pendingRequest->intent && !pendingRequest->intent->configuration.IsLegacyModeOnly());
  const auto colourPermission = [&] {
    const bool protocolSupported =
        m_kwinManagementObserver && m_kwinManagementObserver->CanCreateConfiguration(4);
    if (isManualRequest)
      return KWinManualColourPermissionEnabled(
          KWinNativeTransactionGateEnabled(getenv("KODI_W3_KWIN_TRANSACTION_ENABLE")),
          protocolSupported, getenv("KODI_W3_KWIN_COLOUR_TRANSACTION_ENABLE"));
    return KWinPlaybackColourRequestPermissionEnabled(
        KWinPlaybackModeRequestPermissionEnabled(
            m_kwinNativeConfigurationOwner && m_kwinOutputObserver && m_kwinManagementObserver &&
                m_kwinManagementObserver->CanCreateConfiguration()),
        protocolSupported);
  };
  const auto rejectPending = [&](const char* reason)
  {
    if (!m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity))
      return;
    CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=REJECTED requestSequence={} reason={}",
              requestIdentity.sequence, reason);
    publishPreSubmission(requestIdentity, PhysicalDisplayTransactionOutcomeKind::REJECTED);
  };
  if (!requestPermission || (colourRequest && !colourPermission()))
  {
    rejectPending("REQUEST_PERMISSION_REVOKED");
    return;
  }

  const auto& catalogue = m_kwinPhysicalModeCataloguePublisher.Get();
  if (!catalogue || observation.status != KWinOutputObservationStatus::CURRENT ||
      !observation.device)
  {
    const auto diagnostic =
        "WAITING_FOR_CURRENT_OBSERVATION:" + std::to_string(requestIdentity.sequence);
    if (diagnostic != m_kwinLastRequestDiagnostic)
    {
      m_kwinLastRequestDiagnostic = diagnostic;
      CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=WAITING reason={}", diagnostic);
    }
    return;
  }

  const auto inventory = m_kwinOutputObserver->CompleteInventory();
  if (!inventory)
  {
    const auto diagnostic =
        "WAITING_FOR_COMPLETE_DEVICE_INVENTORY:" + std::to_string(requestIdentity.sequence);
    if (diagnostic != m_kwinLastRequestDiagnostic)
    {
      m_kwinLastRequestDiagnostic = diagnostic;
      CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=WAITING reason={}", diagnostic);
    }
    return;
  }

  const auto sharedSnapshot = m_kwinPhysicalDisplayAdaptation.Snapshot();
  if (!sharedSnapshot)
  {
    const auto diagnostic =
        "WAITING_FOR_QUALIFIED_SHARED_SNAPSHOT:" + std::to_string(requestIdentity.sequence);
    if (diagnostic != m_kwinLastRequestDiagnostic)
    {
      m_kwinLastRequestDiagnostic = diagnostic;
      CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=WAITING reason={}", diagnostic);
    }
    return;
  }

  std::optional<PhysicalDisplayModeIntent> sharedIntent = pendingRequest->intent;
  if (sharedIntent && (sharedIntent->output != sharedSnapshot->inventory.association ||
                       !sharedSnapshot->inventory.Contains(sharedIntent->target)))
  {
    rejectPending("STALE_SHARED_OUTPUT_OR_MODE_AUTHORITY");
    return;
  }

  std::optional<KWinManualModeRequest> nativeRequest;
  if (pendingRequest->manualIngress)
    nativeRequest = *pendingRequest->manualIngress;
  else if (sharedIntent)
    nativeRequest =
        ProjectKWinIntentToNativeRequest(*sharedIntent, *sharedSnapshot, *catalogue, observation,
                                       colourPermission());
  if (!nativeRequest)
  {
    if (pendingRequest->manualIngress)
    {
      rejectPending("MANUAL_REQUEST_CANNOT_BIND_SHARED_INTENT");
      return;
    }
    const auto diagnostic =
        "WAITING_FOR_EXACT_NATIVE_MODE_MAPPING:" + std::to_string(requestIdentity.sequence);
    if (diagnostic != m_kwinLastRequestDiagnostic)
    {
      m_kwinLastRequestDiagnostic = diagnostic;
      CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=WAITING reason={}", diagnostic);
    }
    return;
  }
  const auto manualRequest = *nativeRequest;

  const KWinQualifiedPhysicalMode* targetMode = nullptr;
  const auto manualStatus = ValidateKWinManualModeRequest(
      manualRequest, true, *catalogue, *inventory, targetMode);
  if (manualStatus != RequestStatus::ACCEPT || !targetMode)
  {
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-REQUEST state=REJECTED requestSequence={} reason={} "
              "surface={} outputGlobal={} catalogue={} deviceLifetime={} nativeMode={}",
              manualRequest.requestSequence, static_cast<int>(manualStatus),
              manualRequest.presentationSurfaceGeneration, manualRequest.waylandOutputGlobal,
              manualRequest.catalogueGeneration, manualRequest.deviceLifetime,
              manualRequest.nativeModeIdentity);
    rejectPending("NATIVE_CATALOGUE_ADMISSION_REJECTED");
    return;
  }

  if (!sharedIntent && pendingRequest->manualIngress)
  {
    sharedIntent =
        BuildManualPhysicalModeIntent(manualRequest, requestIdentity, pendingRequest->deadline,
                                      *catalogue, observation, *sharedSnapshot);
    if (!sharedIntent)
    {
      rejectPending("MANUAL_INTENT_QUALIFICATION_REJECTED");
      return;
    }
    if (!m_kwinPhysicalDisplayAdaptation.SetPendingIntent(requestIdentity, *sharedIntent))
    {
      const auto currentPending = m_kwinPhysicalDisplayAdaptation.Pending();
      if (currentPending && currentPending->identity == requestIdentity)
        rejectPending("MANUAL_INTENT_QUALIFICATION_REJECTED");
      return; // A newer request already superseded this admission.
    }
    pendingRequest = m_kwinPhysicalDisplayAdaptation.Pending();
  }

  if (!sharedIntent ||
      !IsKWinNativeIntentQualified(*sharedIntent, *sharedSnapshot, std::chrono::steady_clock::now(),
                                   !isManualRequest && colourPermission()))
  {
    if (sharedIntent && (!sharedSnapshot->HasQualifiedCurrentMode() ||
                         !sharedSnapshot->capabilities.CanRequestAndVerifyModes()))
    {
      const auto diagnostic = "WAITING_FOR_EVENT_QUALIFIED_PHYSICAL_AUTHORITY:" +
                              std::to_string(requestIdentity.sequence);
      if (diagnostic != m_kwinLastRequestDiagnostic)
      {
        m_kwinLastRequestDiagnostic = diagnostic;
        CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=WAITING reason={}", diagnostic);
      }
      return;
    }
    rejectPending("SHARED_INTENT_QUALIFICATION_REJECTED");
    return;
  }

  const auto presentation = GetPresentationTargetAuthority().Snapshot();

  const bool activePresent = presentation.active.has_value();
  const bool surfacePresent = m_presentationSurfaceIdentity.has_value();
  const bool drawablePresent = m_presentationGeometry.drawableGeneration.has_value();

  const bool activeSurfaceCurrent =
      activePresent && surfacePresent &&
      presentation.active->identity.surface == *m_presentationSurfaceIdentity;

  const bool activeDrawableCurrent =
      activePresent && drawablePresent &&
      presentation.active->identity.drawable == *m_presentationGeometry.drawableGeneration;

  // A compatible PREPARING target may coexist with a physically ACTIVE
  // target during ordinary video playback. Native display admission does
  // not promote, cancel or otherwise modify either presentation target.
  const bool preparingCompatible =
      !presentation.preparing ||
      (activeSurfaceCurrent && activeDrawableCurrent &&
       presentation.preparing->identity.surface == *m_presentationSurfaceIdentity &&
       presentation.preparing->identity.drawable ==
           *m_presentationGeometry.drawableGeneration);

  const bool retirementClear = !presentation.retiring;

  const bool presentationCurrent =
      activeSurfaceCurrent && activeDrawableCurrent &&
      preparingCompatible && retirementClear;

  const auto describeTarget = [](const auto& target) {
    if (!target)
      return std::string{"0/0:0"};
    return std::to_string(target->generation.value) + "/" +
           std::to_string(target->identity.surface.generation) + ":" +
           std::to_string(target->identity.drawable.value);
  };

  const auto activeIdentity = describeTarget(presentation.active);
  const auto preparingIdentity = describeTarget(presentation.preparing);
  const auto retiringIdentity = describeTarget(presentation.retiring);

  const auto diagnostic =
      std::string{presentationCurrent ? "PRESENTATION_ADMITTED:"
                                      : "WAITING_FOR_CURRENT_PRESENTATION:"} +
      std::to_string(manualRequest.requestSequence) + ":" +
      activeIdentity + ":" + preparingIdentity + ":" + retiringIdentity + ":" +
      std::to_string(activeSurfaceCurrent) + ":" +
      std::to_string(activeDrawableCurrent) + ":" +
      std::to_string(preparingCompatible) + ":" +
      std::to_string(retirementClear);

  if (diagnostic != m_kwinLastRequestDiagnostic)
  {
    m_kwinLastRequestDiagnostic = diagnostic;
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-REQUEST state={} requestSequence={} "
              "reason={} activePresent={} surfacePresent={} drawablePresent={} "
              "activeSurfaceCurrent={} activeDrawableCurrent={} "
              "preparingCompatible={} retirementClear={} "
              "active={} preparing={} retiring={}",
              presentationCurrent ? "ADMITTED" : "WAITING",
              manualRequest.requestSequence, diagnostic,
              activePresent, surfacePresent, drawablePresent,
              activeSurfaceCurrent, activeDrawableCurrent,
              preparingCompatible, retirementClear,
              activeIdentity, preparingIdentity, retiringIdentity);
  }

  if (!presentationCurrent)
    return;

  const auto& device = *observation.device;
  const auto projectedRequest = BuildKWinOutputConfigurationRequest(
      *sharedIntent, *sharedSnapshot, *catalogue, observation, m_kwinDisplayAdapterLifetime,
      std::chrono::steady_clock::now());
  if (!projectedRequest)
  {
    rejectPending("SHARED_CONFIGURATION_PROJECTION_REJECTED");
    return;
  }
  const auto& request = *projectedRequest;

  const bool colourControlSupported = colourRequest && colourPermission();
  const auto proposal = ResolveKWinObservedRequest(
      observation, *catalogue, request, colourControlSupported, false, colourControlSupported);
  if (proposal.decision != KWinOutputRequestDecision::PROPOSED)
  {
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-REQUEST state=REJECTED requestSequence={} "
              "reason=POLICY decision={} detail={}",
              manualRequest.requestSequence, static_cast<int>(proposal.decision),
              proposal.reason ? proposal.reason : "unknown");
    rejectPending("KWIN_POLICY_REJECTED");
    return;
  }

  const auto nativeResult = m_kwinOutputObserver->ValidateNative(observation, request, proposal);
  if (nativeResult != KWinNativeValidation::ACCEPT)
  {
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-REQUEST state=REJECTED requestSequence={} "
              "reason=NATIVE_REVALIDATION result={} nativeModeIdentity={}",
              manualRequest.requestSequence, static_cast<int>(nativeResult),
              request.targetMode.nativeModeIdentity);
    rejectPending("NATIVE_PROXY_REVALIDATION_REJECTED");
    return;
  }

  if (m_kwinNextNativeTransactionSequence == std::numeric_limits<std::uint64_t>::max() ||
      m_kwinNativeOwnerLifetime == 0)
  {
    rejectPending("NATIVE_TRANSACTION_IDENTITY_EXHAUSTED");
    return;
  }
  const std::uint64_t token = ++m_kwinNextNativeTransactionSequence;
  const PhysicalDisplayTransactionIdentity sharedTransaction{
      BackendScopedDisplayIdentity{"kwin-native-configuration-owner", "singleton"},
      m_kwinNativeOwnerLifetime, token, requestIdentity};
  if (!sharedTransaction.IsValid())
  {
    rejectPending("INVALID_SHARED_TRANSACTION_IDENTITY");
    return;
  }

  KWinTransactionOutput baseline;
  baseline.identity = {device.uuid, device.edidDigest, device.deviceLifetime};
  baseline.deviceGeneration = device.completedGeneration;
  baseline.publicationGeneration = device.completedGeneration;
  baseline.catalogueGeneration = catalogue->catalogueGeneration;
  baseline.presentationSurfaceGeneration = catalogue->presentationSurfaceGeneration;
  baseline.waylandOutputGlobal = catalogue->waylandOutputGlobal;
  baseline.currentModeIdentity = device.currentModeIdentity;
  baseline.width = device.width;
  baseline.height = device.height;
  baseline.refreshMilliHz = device.refreshMilliHz;
  baseline.hdr = device.hdrEnabled;
  baseline.hdrSupported = device.hdrSupported;
  baseline.wcgSupported = device.wcgSupported;
  baseline.wcgEnabled = device.wcgEnabled;
  baseline.observedAt = device.completedAt;

  std::optional<PhysicalDisplayTransactionConfigurationBaseline> configurationBaseline;
  if (!sharedIntent->configuration.IsLegacyModeOnly())
  {
    configurationBaseline = BuildKWinConfigurationBaseline(sharedTransaction, *sharedIntent,
                                                           baseline);
    if (!configurationBaseline)
    {
      rejectPending("NATIVE_CONFIGURATION_BASELINE_REJECTED");
      return;
    }
  }

  const auto publishRequestOutcome =
      [&](PhysicalDisplayTransactionOutcomeKind kind, NativeConfigurationReleaseState nativeState,
          bool hasTransaction, std::optional<PhysicalDisplayModeObservation> verified = {},
          std::optional<PhysicalDisplayResolutionEvidence> evidence = {})
  {
    if (hasTransaction && m_kwinSharedTransactionIdentity == std::optional{sharedTransaction} &&
        m_kwinTransactionLastPublishedOutcome == kind &&
        m_kwinTransactionLastPublishedReleaseState == nativeState)
      return;
    PhysicalDisplayTransactionOutcome outcome;
    outcome.request = requestIdentity;
    outcome.outcome = kind;
    outcome.nativeConfiguration = nativeState;
    if (hasTransaction)
    {
      outcome.transaction = sharedTransaction;
      outcome.configurationBaseline = configurationBaseline;
    }
    outcome.verifiedPhysicalState = std::move(verified);
    outcome.resolutionEvidence = std::move(evidence);
    if (publishOutcome(std::move(outcome)) && hasTransaction &&
        m_kwinSharedTransactionIdentity == std::optional{sharedTransaction})
    {
      m_kwinTransactionLastPublishedOutcome = kind;
      m_kwinTransactionLastPublishedReleaseState = nativeState;
    }
  };

  const auto nativeIntent = BuildKWinConfigurationTransactionIntent(proposal);
  if (!nativeIntent)
  {
    rejectPending("NATIVE_CONFIGURATION_INTENT_REJECTED");
    return;
  }
  const auto& intent = *nativeIntent;

  auto configuration = m_kwinManagementObserver->CreateConfiguration();
  if (!configuration)
  {
    const auto diagnostic = "WAITING_FOR_NATIVE_CONFIGURATION:" +
                            std::to_string(manualRequest.requestSequence);
    if (diagnostic != m_kwinLastRequestDiagnostic)
    {
      m_kwinLastRequestDiagnostic = diagnostic;
      CLog::Log(LOGDEBUG, "KWOUTPUT-MODE-REQUEST state=WAITING reason={}", diagnostic);
    }
    return;
  }

  const auto preparationResult = m_kwinPhysicalDisplayAdaptation.BeginNativePreparation(
      requestIdentity, std::chrono::steady_clock::now());
  if (preparationResult != KWinPendingSubmissionResult::CLAIMED)
  {
    // The native configuration has been created but the exact pending intent expired or was
    // replaced while it was being built. Release the local protocol object before publishing.
    configuration.reset();
    auto outcome =
        preparationResult == KWinPendingSubmissionResult::EXPIRED
            ? PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION
        : preparationResult == KWinPendingSubmissionResult::SUPERSEDED
            ? PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION
            : classifyUnsubmittedRequest(
                  requestIdentity, PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION);
    (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
    publishRequestOutcome(outcome, NativeConfigurationReleaseState::RELEASED, true);
    return;
  }

  const bool prepared = owner.Begin(token, baseline, intent);
  if (!prepared)
  {
    // This configuration was created but was never adopted by the shared owner. Release its
    // local proxy now, before publishing the failed attempt as released.
    configuration.reset();
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-TXN state=REJECTED requestSequence={} transaction={} "
              "reason=NATIVE_OWNER_BEGIN_REJECTED localConfigurationReleased=true",
              manualRequest.requestSequence, token);
    const auto outcome = classifyUnsubmittedRequest(
        requestIdentity, PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION);
    (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
    (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
    publishRequestOutcome(outcome, NativeConfigurationReleaseState::RELEASED, true);
    return;
  }
  if (prepared)
  {
    // Retain the exact transaction as soon as the callback lifecycle exists. If a
    // later pre-submit check fails, configuration retirement remains observable.
    m_kwinTransactionBaseline = baseline;
    m_kwinTransactionIntent = intent;
    m_kwinTransactionToken = token;
    m_kwinTransactionRequestIdentity = requestIdentity;
    m_kwinSharedTransactionIdentity = sharedTransaction;
    m_kwinTransactionWasManual = isManualRequest;
    m_kwinTransactionWasSubmitted = false;
    m_kwinPreSubmissionOutcome = PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
    m_kwinTransactionVerifiedObservation.reset();
    m_kwinTransactionResolutionEvidence.reset();
    m_kwinTransactionLastPublishedOutcome.reset();
    m_kwinTransactionLastPublishedReleaseState = NativeConfigurationReleaseState::NOT_CREATED;
    if (sharedIntent)
      m_kwinTransactionSharedIntent = *sharedIntent;
    m_kwinTransactionLastDeviceGeneration = baseline.deviceGeneration;
    m_kwinTransactionLastReportedPhase = Phase::PREPARED;
  }
  bool adopted = false;
  if (prepared)
    adopted = owner.Adopt(token, std::move(*configuration));
  if (!adopted)
  {
    if (prepared)
      (void)owner.CancelPrepared(token);
    m_kwinPreSubmissionOutcome = classifyUnsubmittedRequest(
        requestIdentity, PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION);
    const bool released = owner.ReleaseConfiguration();
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-TXN state=REJECTED requestSequence={} transaction={} "
              "reason=PREPARATION_FAILED prepared={} adopted={} released={}",
              manualRequest.requestSequence, token, prepared, adopted, released);
    if (prepared && !released)
      publishRequestOutcome(PhysicalDisplayTransactionOutcomeKind::PREPARED,
                            NativeConfigurationReleaseState::OWNED, true);
    else
    {
      (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
      publishRequestOutcome(m_kwinPreSubmissionOutcome,
                            prepared ? NativeConfigurationReleaseState::RELEASED
                                     : NativeConfigurationReleaseState::NOT_CREATED,
                            prepared);
      if (prepared)
      {
        (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
        m_kwinTransactionBaseline.reset();
        m_kwinTransactionIntent.reset();
        m_kwinTransactionSharedIntent.reset();
        m_kwinTransactionToken = 0;
        m_kwinTransactionRequestIdentity = {};
        m_kwinSharedTransactionIdentity.reset();
        m_kwinTransactionVerifiedObservation.reset();
        m_kwinTransactionResolutionEvidence.reset();
        m_kwinTransactionLastPublishedOutcome.reset();
        m_kwinTransactionLastPublishedReleaseState = NativeConfigurationReleaseState::NOT_CREATED;
        m_kwinTransactionWasSubmitted = false;
        m_kwinTransactionWasManual = false;
        m_kwinTransactionLastReportedPhase = Phase::IDLE;
      }
    }
    (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
    return;
  }

  publishRequestOutcome(PhysicalDisplayTransactionOutcomeKind::PREPARED,
                        NativeConfigurationReleaseState::OWNED, true);

  // Configuration creation is deliberately separated from native selection.
  // Re-read every authority that can change before entering the observer's
  // locked native-proxy callback; a catalogue generation is not a lease.
  const auto& finalCatalogue = m_kwinPhysicalModeCataloguePublisher.Get();
  const auto finalInventory = m_kwinOutputObserver->CompleteInventory();
  const KWinQualifiedPhysicalMode* finalTargetMode = nullptr;
  const auto finalAuthority =
      finalCatalogue && finalInventory && m_presentationSurfaceIdentity &&
              m_presentationSurfaceIdentity->generation ==
                  manualRequest.presentationSurfaceGeneration &&
              observation.status == KWinOutputObservationStatus::CURRENT &&
              observation.waylandOutputGlobal == manualRequest.waylandOutputGlobal
          ? ValidateKWinManualModeRequest(manualRequest, true, *finalCatalogue,
                                          *finalInventory, finalTargetMode)
          : RequestStatus::STALE_AUTHORITY;
  const bool sameTargetFacts = finalTargetMode && targetMode &&
                               finalTargetMode->nativeModeIdentity ==
                                   targetMode->nativeModeIdentity &&
                               finalTargetMode->width == targetMode->width &&
                               finalTargetMode->height == targetMode->height &&
                               finalTargetMode->refreshMilliHz == targetMode->refreshMilliHz;
  const auto finalProposal =
      finalAuthority == RequestStatus::ACCEPT && sameTargetFacts && finalCatalogue
          ? ResolveKWinObservedRequest(observation, *finalCatalogue, request,
                                       colourControlSupported && colourPermission(), false,
                                       colourControlSupported && colourPermission())
          : KWinOutputRequestResult{};
  const auto finalNativeIntent = BuildKWinConfigurationTransactionIntent(finalProposal);
  const auto finalNativeValidation =
      finalProposal.decision == KWinOutputRequestDecision::PROPOSED
          ? m_kwinOutputObserver->ValidateNative(observation, request, finalProposal)
          : KWinNativeValidation::NOT_READY;
  if (finalAuthority != RequestStatus::ACCEPT || !sameTargetFacts ||
      finalProposal.decision != KWinOutputRequestDecision::PROPOSED ||
      finalNativeValidation != KWinNativeValidation::ACCEPT ||
      !finalNativeIntent || *finalNativeIntent != intent)
  {
    const bool cancelled = owner.CancelPrepared(token);
    m_kwinPreSubmissionOutcome = classifyUnsubmittedRequest(
        requestIdentity, PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION);
    const bool released = owner.ReleaseConfiguration();
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-TXN state=REJECTED requestSequence={} transaction={} "
              "reason=FINAL_AUTHORITY_REVALIDATION manualStatus={} sameTargetFacts={} "
              "policyDecision={} nativeValidation={} cancelled={} released={} "
              "device={} edid={} surface={} outputGlobal={} catalogue={} nativeMode={}",
              manualRequest.requestSequence, token, static_cast<int>(finalAuthority),
              sameTargetFacts, static_cast<int>(finalProposal.decision),
              static_cast<int>(finalNativeValidation), cancelled, released,
              manualRequest.uuid, manualRequest.edidDigest,
              manualRequest.presentationSurfaceGeneration,
              manualRequest.waylandOutputGlobal, manualRequest.catalogueGeneration,
              manualRequest.nativeModeIdentity);
    if (released)
    {
      (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
      (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
      publishRequestOutcome(m_kwinPreSubmissionOutcome, NativeConfigurationReleaseState::RELEASED,
                            true);
      m_kwinTransactionBaseline.reset();
      m_kwinTransactionIntent.reset();
      m_kwinTransactionSharedIntent.reset();
      m_kwinTransactionToken = 0;
      m_kwinTransactionRequestIdentity = {};
      m_kwinSharedTransactionIdentity.reset();
      m_kwinTransactionVerifiedObservation.reset();
      m_kwinTransactionResolutionEvidence.reset();
      m_kwinTransactionLastPublishedOutcome.reset();
      m_kwinTransactionLastPublishedReleaseState = NativeConfigurationReleaseState::NOT_CREATED;
      m_kwinTransactionWasSubmitted = false;
      m_kwinTransactionWasManual = false;
      m_kwinTransactionLastReportedPhase = Phase::IDLE;
    }
    else
      publishRequestOutcome(PhysicalDisplayTransactionOutcomeKind::PREPARED,
                            NativeConfigurationReleaseState::OWNED, true);
    (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
    return;
  }

  bool callbackInvoked = false;
  bool nativeModeValid = false;
  bool submitPermissionValid = true;
  bool submissionClaimed = false;
  bool requestClaimedNativeBoundary = false;
  KWinPendingSubmissionResult pendingSubmissionResult = KWinPendingSubmissionResult::BUSY;
  const auto admissionDeadline = pendingRequest->deadline;
  KWinNativeSubmitResult submitResult = KWinNativeSubmitResult::REJECTED;
  const auto executionResult = m_kwinOutputObserver->WithValidatedNative(
      observation, request, finalProposal,
      [&](const wayland::kde_output_device_v2_t& nativeDevice,
          const wayland::kde_output_device_mode_v2_t* nativeMode) {
        callbackInvoked = true;
        nativeModeValid = !finalProposal.changeMode ||
                          (nativeMode && static_cast<bool>(*nativeMode));
        if (std::chrono::steady_clock::now() >= admissionDeadline)
        {
          CLog::Log(LOGDEBUG,
                    "KWOUTPUT-MODE-REQUEST state=EXPIRED requestSequence={} "
                    "reason=ADMISSION_DEADLINE_AT_SUBMIT_BOUNDARY submitted=false",
                    token);
          return;
        }
        const bool currentNativeExecutionAvailable =
            m_kwinNativeConfigurationOwner && m_kwinOutputObserver && m_kwinManagementObserver &&
            m_kwinManagementObserver->CanCreateConfiguration();
        const bool currentManualPermission =
            KWinNativeTransactionGateEnabled(getenv("KODI_W3_KWIN_TRANSACTION_ENABLE"));
        submitPermissionValid = isManualRequest
                                    ? KWinPhysicalModeRequestPermissionEnabled(
                                          pendingRequest->origin, currentManualPermission)
                                    : KWinPlaybackModeRequestPermissionEnabled(
                                          currentNativeExecutionAvailable);
        if (colourRequest && !colourPermission())
          submitPermissionValid = false;
        if (!submitPermissionValid)
        {
          CLog::Log(LOGDEBUG,
                    "KWOUTPUT-MODE-REQUEST state=REJECTED requestSequence={} "
                    "reason=REQUEST_PERMISSION_REVOKED_AT_SUBMIT_BOUNDARY submitted=false",
                    requestIdentity.sequence);
          return;
        }
        if (nativeDevice && nativeModeValid)
        {
          pendingSubmissionResult = m_kwinPhysicalDisplayAdaptation.CommitNativeSubmission(
              requestIdentity, std::chrono::steady_clock::now());
          if (pendingSubmissionResult == KWinPendingSubmissionResult::CLAIMED)
          {
            submissionClaimed = true;
            requestClaimedNativeBoundary = true;
            submitResult = owner.SubmitConfiguration(token, nativeDevice, nativeMode);
            if (submitResult != KWinNativeSubmitResult::REJECTED)
            {
              (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
              submissionClaimed = false;
            }
          }
        }
      });

  if (executionResult != KWinNativeValidation::ACCEPT ||
      submitResult == KWinNativeSubmitResult::REJECTED)
  {
    const bool submittedOrUncertain =
        owner.Phase() == Phase::SUBMITTED || owner.Phase() == Phase::ACKED;
    if (submittedOrUncertain)
    {
      if (submissionClaimed)
        (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
      m_kwinTransactionWasSubmitted = true;
      m_kwinTransactionStarted = std::chrono::steady_clock::now();
      m_kwinTransactionLastReportedPhase = owner.Phase();
      publishRequestOutcome(PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION,
                            NativeConfigurationReleaseState::OWNED, true);
      (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
      CLog::Log(LOGDEBUG,
                "KWOUTPUT-MODE-TXN state=ISSUE_UNCERTAIN transaction={} requestSequence={} "
                "executionResult={} callbackInvoked={} nativeModeValid={} retained=true",
                token, requestIdentity.sequence, static_cast<int>(executionResult), callbackInvoked,
                nativeModeValid);
      return;
    }

    if (submissionClaimed)
      (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
    if (owner.Phase() == Phase::PREPARED)
      (void)owner.CancelPrepared(token);
    if (pendingSubmissionResult == KWinPendingSubmissionResult::EXPIRED ||
        std::chrono::steady_clock::now() >= admissionDeadline)
      m_kwinPreSubmissionOutcome = PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION;
    else if (pendingSubmissionResult == KWinPendingSubmissionResult::SUPERSEDED ||
             (!requestClaimedNativeBoundary &&
              classifyUnsubmittedRequest(
                  requestIdentity,
                  PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION) ==
                  PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION))
      m_kwinPreSubmissionOutcome =
          PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION;
    else
      m_kwinPreSubmissionOutcome = PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
    const bool released = owner.ReleaseConfiguration();
    CLog::Log(LOGDEBUG,
              "KWOUTPUT-MODE-TXN state=REJECTED requestSequence={} transaction={} "
              "reason=SUBMIT_BOUNDARY executionResult={} callbackInvoked={} "
              "nativeModeValid={} permissionValid={} released={}",
              manualRequest.requestSequence, token, static_cast<int>(executionResult),
              callbackInvoked, nativeModeValid, submitPermissionValid, released);
    if (released)
    {
      (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
      (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
      publishRequestOutcome(m_kwinPreSubmissionOutcome, NativeConfigurationReleaseState::RELEASED,
                            true);
      m_kwinTransactionBaseline.reset();
      m_kwinTransactionIntent.reset();
      m_kwinTransactionSharedIntent.reset();
      m_kwinTransactionToken = 0;
      m_kwinTransactionRequestIdentity = {};
      m_kwinSharedTransactionIdentity.reset();
      m_kwinTransactionVerifiedObservation.reset();
      m_kwinTransactionResolutionEvidence.reset();
      m_kwinTransactionLastPublishedOutcome.reset();
      m_kwinTransactionLastPublishedReleaseState = NativeConfigurationReleaseState::NOT_CREATED;
      m_kwinTransactionWasSubmitted = false;
      m_kwinTransactionWasManual = false;
      m_kwinTransactionLastReportedPhase = Phase::IDLE;
    }
    else
      publishRequestOutcome(PhysicalDisplayTransactionOutcomeKind::PREPARED,
                            NativeConfigurationReleaseState::OWNED, true);
    return;
  }

  m_kwinTransactionWasSubmitted =
      owner.Phase() == Phase::SUBMITTED || owner.Phase() == Phase::ACKED;
  m_kwinTransactionStarted = std::chrono::steady_clock::now();
  m_kwinTransactionLastReportedPhase = owner.Phase();
  (void)m_kwinPhysicalDisplayAdaptation.FinishNativeSubmission(requestIdentity);
  publishRequestOutcome(submitResult == KWinNativeSubmitResult::SUBMITTED
                            ? PhysicalDisplayTransactionOutcomeKind::SUBMITTED
                            : PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION,
                        NativeConfigurationReleaseState::OWNED, true);
  (void)m_kwinPhysicalDisplayAdaptation.ClearPending(requestIdentity);
  CLog::Log(LOGDEBUG,
            "KWOUTPUT-MODE-TXN state={} transaction={} requestSequence={} owner={} "
            "surface={} outputGlobal={} catalogue={} deviceLifetime={} "
            "targetModeIdentity={} target={}x{}@{}mHz callbackInvoked={} nativeModeValid={} "
            "changeMode={} changeHdr={} hdr={} wcgMutation={} baselineHdr={} baselineWcg={}",
            submitResult == KWinNativeSubmitResult::SUBMITTED ? "SUBMITTED" : "ISSUE_UNCERTAIN",
            token, manualRequest.requestSequence, static_cast<int>(owner.Phase()),
            baseline.presentationSurfaceGeneration, baseline.waylandOutputGlobal,
            baseline.catalogueGeneration, baseline.identity.deviceLifetime,
            intent.targetNativeModeIdentity, intent.width, intent.height, intent.refreshMilliHz,
            callbackInvoked, nativeModeValid, intent.changeMode, intent.changeHdr, intent.hdr,
            intent.targetWcg ? static_cast<int>(*intent.targetWcg) : -1, baseline.hdr,
            baseline.wcgEnabled ? static_cast<int>(*baseline.wcgEnabled) : -1);
}

std::optional<CSizeInt> CWinSystemWayland::FullscreenOutputExtent()
{
  // The display output authority observes the one output the surface is on. Until the surface
  // has entered an output (enter follows the first commit), the output Kodi asked to be
  // fullscreen on is the intent; the authority update re-derives the geometry if they differ.
  if (m_displayOutputSnapshot && m_displayOutputSnapshot->currentMode)
    return m_displayOutputSnapshot->currentMode->pixelExtent;
  if (m_lastSetOutput)
  {
    if (const auto output = FindOutputByWaylandOutput(m_lastSetOutput))
    {
      try
      {
        return output->GetCurrentMode().size;
      }
      catch (const std::exception&)
      {
      }
    }
  }
  return std::nullopt;
}


/**
 * Calculate internal resolution from surface size and set variables
 *
 * \param next surface size
 * \param scale new buffer scale
 * \param state window state to determine whether decorations are enabled at all
 * \param sizeIncludesDecoration if true, given size includes potential window decorations
 * \return whether main buffer (not surface) size changed
 */
CWinSystemWayland::SizeUpdateInformation CWinSystemWayland::UpdateSizeVariables(
    CSizeInt size, double scale, IShellSurface::StateBitset state, bool sizeIncludesDecoration)
{
  CLog::LogF(LOGDEBUG, "Set size {}x{} scale {} {} decorations with state {}", size.Width(),
             size.Height(), scale, sizeIncludesDecoration ? "including" : "excluding",
             IShellSurface::StateToString(state));

  auto oldSurfaceSize = m_surfaceSize;
  auto oldBufferSize = m_bufferSize;
  auto oldConfiguredSize = m_configuredSize;
  auto oldBufferScale = m_scale;

  m_scale = scale;
  auto sizes = CalculateSizes(size, scale, state, sizeIncludesDecoration);
  m_surfaceSize = sizes.surfaceSize;
  m_bufferSize = sizes.bufferSize;
  m_configuredSize = sizes.configuredSize;

  PresentationGeometry nextGeometry{m_configuredSize, m_surfaceSize, m_bufferSize, m_scale,
                                    std::nullopt, std::nullopt};
  if (!nextGeometry.IsValid())
  {
    if (m_presentationGeometry.IsValid())
    {
      m_presentationGeometry = {};
      CLog::LogF(LOGDEBUG, "Presentation drawable became unavailable");
    }
  }
  else if (!m_presentationGeometry.IsValid() ||
           !KODI::WINDOWING::SamePresentationGeometryPayload(m_presentationGeometry, nextGeometry))
  {
    const bool drawableChanged =
        !m_presentationGeometry.IsValid() ||
        m_presentationGeometry.drawableExtent != nextGeometry.drawableExtent;

    if (m_nextPresentationGeneration == std::numeric_limits<std::uint64_t>::max() ||
        (drawableChanged && m_nextPresentationDrawableGeneration ==
                                 std::numeric_limits<std::uint64_t>::max()))
    {
      CLog::LogF(LOGERROR, "Presentation generation exhausted");
    }
    else
    {
      nextGeometry.generation = PresentationGeneration{++m_nextPresentationGeneration};
      if (drawableChanged)
      {
        nextGeometry.drawableGeneration =
            PresentationDrawableGeneration{++m_nextPresentationDrawableGeneration};
      }
      else
      {
        nextGeometry.drawableGeneration = m_presentationGeometry.drawableGeneration;
      }
      m_presentationGeometry = nextGeometry;
      CLog::LogF(LOGDEBUG,
                 "Presentation geometry generation {} configured={}x{} logical={}x{} "
                 "drawable={}x{} scale={} drawable-generation={}",
                 m_presentationGeometry.generation->value,
                 m_presentationGeometry.configuredExtent.Width(),
                 m_presentationGeometry.configuredExtent.Height(),
                 m_presentationGeometry.logicalSurfaceExtent.Width(),
                 m_presentationGeometry.logicalSurfaceExtent.Height(),
                 m_presentationGeometry.drawableExtent.Width(),
                 m_presentationGeometry.drawableExtent.Height(), m_presentationGeometry.scale,
                 m_presentationGeometry.drawableGeneration->value);
    }
  }

  SizeUpdateInformation changes{m_surfaceSize != oldSurfaceSize, m_bufferSize != oldBufferSize, m_configuredSize != oldConfiguredSize, m_scale != oldBufferScale};

  if (m_colorManager && m_presentationSurfaceIdentity)
  {
    m_colorManager->UpdateSurfacePresentationTarget(
        *m_presentationSurfaceIdentity,
        m_presentationGeometry.drawableGeneration.value_or(PresentationDrawableGeneration{}));
  }

  if (changes.surfaceSizeChanged)
  {
    CLog::LogF(LOGINFO, "Surface size changed: {}x{} -> {}x{}", oldSurfaceSize.Width(),
               oldSurfaceSize.Height(), m_surfaceSize.Width(), m_surfaceSize.Height());
  }
  if (changes.bufferSizeChanged)
  {
    CLog::LogF(LOGINFO, "Buffer size changed: {}x{} -> {}x{}", oldBufferSize.Width(),
               oldBufferSize.Height(), m_bufferSize.Width(), m_bufferSize.Height());
  }
  if (changes.configuredSizeChanged)
  {
    CLog::LogF(LOGINFO, "Configured size changed: {}x{} -> {}x{}", oldConfiguredSize.Width(),
               oldConfiguredSize.Height(), m_configuredSize.Width(), m_configuredSize.Height());
  }
  if (changes.bufferScaleChanged)
  {
    CLog::LogF(LOGINFO, "Buffer scale changed: {} -> {}", oldBufferScale, m_scale);
  }

  const auto publication = PublishGuiPresentationTarget(
      m_presentationSurfaceIdentity,
      m_presentationGeometry.IsValid() ? m_presentationGeometry.drawableGeneration : std::nullopt);
  if (publication != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED &&
      publication != KODI::VIDEO::PresentationTargetCoordinatorResult::CANDIDATE_UNAVAILABLE)
  {
    if (publication ==
        KODI::VIDEO::PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED)
    {
      const auto targetSnapshot = GetPresentationTargetAuthority().Snapshot();
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH GUI_SUCCESSOR_DEFERRED active={} preparing={} retiring={} "
          "retiringUseAdmission={}",
          targetSnapshot.active ? targetSnapshot.active->generation.value : 0,
          targetSnapshot.preparing ? targetSnapshot.preparing->generation.value : 0,
          targetSnapshot.retiring ? targetSnapshot.retiring->generation.value : 0,
          targetSnapshot.retiring ? static_cast<int>(targetSnapshot.retiring->useAdmission) : -1);
      CLog::Log(LOGINFO,
                "GUI presentation target successor deferred while the retiring target is in use");
    }
    else
    {
      // The coordinator declines while its existing targets are still being resolved; the next
      // geometry update publishes again.
      CLog::LogF(LOGDEBUG, "GUI presentation target not published yet: result={}",
                 static_cast<int>(publication));
    }
  }

  return changes;
}

std::string CWinSystemWayland::UserFriendlyOutputName(std::shared_ptr<COutput> const& output,
                                                      bool legacyName)
{
  std::vector<std::string> parts;

  if (!legacyName)
  {
    const auto name = output->GetName();
    const auto description = output->GetDescription();
    if (!description.empty())
    {
      parts.emplace_back(description);
      if (!name.empty())
        parts.emplace_back(StringUtils::Format("({})", name));
    }
    else if (!name.empty())
    {
      parts.emplace_back(name);
    }
  }

  if (parts.empty())
  {
    if (!output->GetMake().empty())
    {
      parts.emplace_back(output->GetMake());
    }
    if (!output->GetModel().empty())
    {
      parts.emplace_back(output->GetModel());
    }
  }

  if (parts.empty())
  {
    // Fallback to "unknown" if no name received from compositor
    parts.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13205));
  }

  // Add position
  auto pos = output->GetPosition();
  if (pos.x != 0 || pos.y != 0)
  {
    parts.emplace_back(StringUtils::Format("@{}x{}", pos.x, pos.y));
  }

  return StringUtils::Join(parts, " ");
}

bool CWinSystemWayland::Minimize()
{
  m_shellSurface->SetMinimized();
  return true;
}

bool CWinSystemWayland::HasCursor()
{
  std::unique_lock lock(m_seatsMutex);
  return std::ranges::any_of(m_seats, [](const auto& entry)
                             { return entry.second->HasPointerCapability(); });
}

void CWinSystemWayland::ShowOSMouse(bool show)
{
  m_osCursorVisible = show;
}

void CWinSystemWayland::LoadDefaultCursor()
{
  if (!m_cursorSurface)
  {
    // Load default cursor theme and default cursor
    // Size of 24px is what most themes seem to have
    m_cursorTheme = wayland::cursor_theme_t("", 24, m_shm);
    wayland::cursor_t cursor;
    try
    {
      cursor = CCursorUtil::LoadFromTheme(m_cursorTheme, "default");
    }
    catch (std::exception const& e)
    {
      CLog::Log(LOGWARNING, "Could not load default cursor from theme, continuing without OS cursor");
    }
    // Just use the first image, do not handle animation
    m_cursorImage = cursor.image(0);
    m_cursorBuffer = m_cursorImage.get_buffer();
    m_cursorSurface = m_compositor.create_surface();
  }
  // Attach buffer to a surface - it seems that the compositor may change
  // the cursor surface when the pointer leaves our surface, so we reattach the
  // buffer each time
  m_cursorSurface.attach(m_cursorBuffer, 0, 0);
  m_cursorSurface.damage(0, 0, m_cursorImage.width(), m_cursorImage.height());
  m_cursorSurface.commit();
}

void CWinSystemWayland::Register(IDispResource* resource)
{
  std::unique_lock lock(m_dispResourcesMutex);
  m_dispResources.emplace(resource);
}

void CWinSystemWayland::Unregister(IDispResource* resource)
{
  std::unique_lock lock(m_dispResourcesMutex);
  m_dispResources.erase(resource);
}

void CWinSystemWayland::OnSeatAdded(std::uint32_t name, wayland::proxy_t&& proxy)
{
  std::unique_lock lock(m_seatsMutex);

  wayland::seat_t seat(proxy);
  auto newSeatEmplace = m_seats.emplace(std::piecewise_construct, std::forward_as_tuple(name),
                                        std::forward_as_tuple(CreateSeat(name, seat)));

  auto& seatInst = newSeatEmplace.first->second;
  m_seatInputProcessing->AddSeat(seatInst.get());
  m_windowDecorator->AddSeat(seatInst.get());
  lock.unlock();
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
}

std::unique_ptr<CSeat> CWinSystemWayland::CreateSeat(std::uint32_t name, wayland::seat_t& seat)
{
  return std::make_unique<CSeat>(name, seat, *m_connection);
}

void CWinSystemWayland::OnSeatRemoved(std::uint32_t name)
{
  std::unique_lock lock(m_seatsMutex);

  auto seatI = m_seats.find(name);
  if (seatI != m_seats.end())
  {
    m_seatInputProcessing->RemoveSeat(seatI->second.get());
    m_windowDecorator->RemoveSeat(seatI->second.get());
    m_seats.erase(name);
    lock.unlock();
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}

void CWinSystemWayland::OnOutputAdded(std::uint32_t name, wayland::proxy_t&& proxy)
{
  {
    std::scoped_lock lock(m_gamescopeOutputMirrorMutex);
    m_gamescopeLiveOutputGlobals.insert(name);
    if (m_gamescopeRegistryGeneration == std::numeric_limits<uint64_t>::max())
      m_gamescopeRegistryGenerationExhausted = true;
    else
      ++m_gamescopeRegistryGeneration;
  }
  wayland::output_t output(proxy);
  // This is not accessed from multiple threads
  m_outputsInPreparation.emplace(
      name, std::make_shared<COutput>(name, output, [this, name](bool labelChanged)
                                      { OnOutputDone(name, labelChanged); }));
}

void CWinSystemWayland::OnOutputDone(std::uint32_t name, bool labelChanged)
{
  // A new mode/label publication must also revoke a fallback association,
  // even if the wl_output registry global itself did not change.
  {
    std::scoped_lock lock(m_gamescopeOutputMirrorMutex);
    if (m_gamescopeRegistryGeneration == std::numeric_limits<uint64_t>::max())
      m_gamescopeRegistryGenerationExhausted = true;
    else
      ++m_gamescopeRegistryGeneration;
  }
  auto it = m_outputsInPreparation.find(name);
  if (it != m_outputsInPreparation.end())
  {
    // This output was added for the first time - done is also sent when
    // output parameters change later

    {
      std::unique_lock lock(m_outputsMutex);
      // Move from m_outputsInPreparation to m_outputs
      m_outputs.emplace(std::move(*it));
      m_outputsInPreparation.erase(it);
    }

    m_protocol.SendOutMessage(WinSystemWaylandProtocol::OUTPUT_HOTPLUG);
  }
  else if (labelChanged)
    m_protocol.SendOutMessage(WinSystemWaylandProtocol::OUTPUT_HOTPLUG);

  UpdateDisplayOutputAuthority();
  UpdateBufferScale();
  OnOutputEnvironmentMayHaveChanged();
}

uint32_t CWinSystemWayland::GetSelectedSurfaceOutputGlobalName() const
{
  std::lock_guard lock(m_gamescopeOutputMirrorMutex);
  return m_gamescopeSelectedGlobal;
}

void CWinSystemWayland::UpdateDisplayOutputAuthority()
{
  DisplayOutputAuthoritySelection selection;
  std::size_t enteredOutputCount{0};
  {
    std::unique_lock lock(m_surfaceOutputsMutex);
    enteredOutputCount = m_surfaceOutputs.size();
    selection = SelectObservedDisplayOutput(m_surfaceOutputs);
  }

  if (selection.state != DisplayOutputAuthorityState::AUTHORITATIVE)
  {
    if (m_displayOutputAuthorityState != selection.state)
    {
      CLog::LogF(LOGDEBUG, "DisplayOutputAuthority: state={} enteredOutputs={}",
                 selection.state == DisplayOutputAuthorityState::AMBIGUOUS ? "ambiguous"
                                                                            : "unavailable",
                 enteredOutputCount);
    }
    m_displayOutputAuthorityState = selection.state;
    m_displayOutputSnapshot.reset();
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterObservation)
      m_mutterObservation->ObserveOutput(0, {}, std::nullopt, enteredOutputCount == 0);
#endif
    {
      std::scoped_lock mirrorLock(m_gamescopeOutputMirrorMutex);
      m_gamescopeSelectedGlobal = 0;
      m_gamescopeSelectedOutputGeneration = 0;
    }
    return;
  }

  auto nextSnapshot = BuildDisplayOutputSnapshot(*selection.output);
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  if (m_mutterObservation)
  {
    const auto global = selection.output->GetGlobalName();
    std::unique_lock lock(m_outputsMutex);
    const auto found = m_outputs.find(global);
    if (found != m_outputs.end() && found->second == selection.output)
      m_mutterObservation->ObserveOutput(global, selection.output->GetName(),
                                        nextSnapshot.currentMode);
    else
      m_mutterObservation->ObserveOutput(0, {}, std::nullopt);
  }
#endif
  if (!m_displayOutputSnapshot ||
      !SameDisplayOutputSnapshotPayload(*m_displayOutputSnapshot, nextSnapshot))
  {
    if (m_nextDisplayOutputGeneration == std::numeric_limits<std::uint64_t>::max())
    {
      CLog::Log(LOGERROR, "DisplayOutputAuthority: generation exhausted");
      return;
    }

    nextSnapshot.generation = DisplayOutputGeneration{++m_nextDisplayOutputGeneration};
    const auto& mode = nextSnapshot.currentMode;
    CLog::LogF(LOGDEBUG, "DisplayOutputAuthority: state=authoritative backendId={} mode={}x{}@{}mHz generation={}",
               nextSnapshot.identity.backendId.value_or(""), mode ? mode->pixelExtent.Width() : 0,
               mode ? mode->pixelExtent.Height() : 0, mode ? mode->refreshMilliHz : 0,
               nextSnapshot.generation->value);
    m_displayOutputSnapshot = std::move(nextSnapshot);
  }
  m_displayOutputAuthorityState = selection.state;
  {
    std::scoped_lock mirrorLock(m_gamescopeOutputMirrorMutex);
    m_gamescopeSelectedGlobal = selection.output->GetGlobalName();
    m_gamescopeSelectedOutputGeneration =
        m_displayOutputSnapshot && m_displayOutputSnapshot->generation
            ? m_displayOutputSnapshot->generation->value
            : 0;
  }
}

void CWinSystemWayland::OnOutputRemoved(std::uint32_t name)
{
  {
    std::scoped_lock lock(m_gamescopeOutputMirrorMutex);
    m_gamescopeLiveOutputGlobals.erase(name);
    if (m_gamescopeRegistryGeneration == std::numeric_limits<uint64_t>::max())
      m_gamescopeRegistryGenerationExhausted = true;
    else
      ++m_gamescopeRegistryGeneration;
  }
  m_outputsInPreparation.erase(name);

  bool removed{false};
  {
    std::unique_lock lock(m_outputsMutex);
    removed = m_outputs.erase(name) != 0;
  }

  if (removed)
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterObservation)
      m_mutterObservation->RemoveOutput(name);
#endif
    {
      std::scoped_lock mirrorLock(m_gamescopeOutputMirrorMutex);
      if (m_gamescopeSelectedGlobal == name)
      {
        m_gamescopeSelectedGlobal = 0;
        m_gamescopeSelectedOutputGeneration = 0;
      }
    }
    if (m_colorManager)
      static_cast<void>(m_colorManager->UnsetOutput(name));
    m_protocol.SendOutMessage(WinSystemWaylandProtocol::OUTPUT_HOTPLUG);
    OnOutputEnvironmentMayHaveChanged();
  }
}

void CWinSystemWayland::SendFocusChange(bool focus)
{
  g_application.m_AppFocused = focus;
  std::unique_lock lock(m_dispResourcesMutex);
  for (auto dispResource : m_dispResources)
  {
    dispResource->OnAppFocusChange(focus);
  }
}

void CWinSystemWayland::OnEnter(InputType type)
{
  // Couple to keyboard focus
  if (type == InputType::KEYBOARD)
  {
    SendFocusChange(true);
  }
  if (type == InputType::POINTER)
  {
    CServiceBroker::GetInputManager().SetMouseActive(true);
  }
}

void CWinSystemWayland::OnLeave(InputType type)
{
  // Couple to keyboard focus
  if (type == InputType::KEYBOARD)
  {
    SendFocusChange(false);
  }
  if (type == InputType::POINTER)
  {
    CServiceBroker::GetInputManager().SetMouseActive(false);
  }
}

void CWinSystemWayland::OnEvent(InputType type, XBMC_Event& event)
{
  // FIXME
  dynamic_cast<CWinEventsWayland&>(*m_winEvents).MessagePush(&event);
}

void CWinSystemWayland::OnSetCursor(std::uint32_t seatGlobalName, std::uint32_t serial)
{
  auto seatI = m_seats.find(seatGlobalName);
  if (seatI == m_seats.end())
  {
    return;
  }

  if (m_osCursorVisible)
  {
    LoadDefaultCursor();
    if (m_cursorSurface) // Cursor loading could have failed
    {
      seatI->second->SetCursor(serial, m_cursorSurface, m_cursorImage.hotspot_x(),
                               m_cursorImage.hotspot_y());
    }
  }
  else
  {
    seatI->second->SetCursor(serial, wayland::surface_t{}, 0, 0);
  }
}

void CWinSystemWayland::UpdateBufferScale()
{
  if (m_fractionalScaleManager)
  {
    return;
  }

  // Adjust our surface size to the output with the biggest scale in order
  // to get the best quality
  auto const maxBufferScaleIt = std::max_element(m_surfaceOutputs.cbegin(), m_surfaceOutputs.cend(), OutputScaleComparer());
  if (maxBufferScaleIt != m_surfaceOutputs.cend())
  {
    WinSystemWaylandProtocol::QueueBufferScale(
        m_protocol, static_cast<double>((*maxBufferScaleIt)->GetScale()));
  }
}

void CWinSystemWayland::ApplyBufferScale()
{
  CLog::LogF(LOGINFO, "Setting Wayland buffer scale to {}", m_scale);
  if (m_viewport)
  {
    ApplyViewportSizes();
  }
  else if (m_surface.can_set_buffer_scale())
  {
    m_surface.set_buffer_scale(std::round(m_scale));
  }
  m_windowDecorator->SetState(m_configuredSize, m_scale, m_shellSurfaceState);
  m_seatInputProcessing->SetCoordinateScale(m_scale);
}

void CWinSystemWayland::ApplyViewportSizes()
{
  m_viewport.set_destination(m_surfaceSize.Width(), m_surfaceSize.Height());
  m_viewport.set_source(0.0, 0.0, m_bufferSize.Width(), m_bufferSize.Height());
}

void CWinSystemWayland::UpdateTouchDpi()
{
  // If we have multiple outputs with wildly different DPI, this is really just
  // guesswork to get a halfway reasonable value. min/max would probably also be OK.
  float dpiSum = std::accumulate(m_surfaceOutputs.cbegin(), m_surfaceOutputs.cend(),  0.0f,
                                 [](float acc, std::shared_ptr<COutput> const& output)
                                 {
                                   return acc + output->GetCurrentDpi();
                                 });
  float dpi = dpiSum / m_surfaceOutputs.size();
  CLog::LogF(LOGDEBUG, "Computed average dpi of {:.3f} for touch handler", dpi);
  CGenericTouchInputHandler::GetInstance().SetScreenDPI(dpi);
}

CWinSystemWayland::SurfaceSubmission::SurfaceSubmission(
    uint64_t feedbackId,
    timespec const& submissionTime,
    wayland::presentation_feedback_t const& feedback,
    PresentationSurfaceIdentity surfaceIdentityAtSubmission)
: feedbackId{feedbackId},
  surfaceIdentityAtSubmission{surfaceIdentityAtSubmission},
  submissionTime{submissionTime},
  feedback{feedback}
{
}

timespec CWinSystemWayland::GetPresentationClockTime()
{
  timespec time;
  if (clock_gettime(m_presentationClock, &time) != 0)
  {
    throw std::system_error(errno, std::generic_category(), "Error getting time from Wayland presentation clock with clock_gettime");
  }
  return time;
}

std::optional<int64_t> CWinSystemWayland::MapPresentationTimestampToHostCounter(
    const timespec& timestamp) const
{
  if (!m_presentationClockKnown)
    return std::nullopt;

  timespec sampledPresentationClock{};
  const int64_t hostBeforeSample = CurrentHostCounter();
  if (clock_gettime(m_presentationClock, &sampledPresentationClock) != 0)
    return std::nullopt;
  const int64_t hostAfterSample = CurrentHostCounter();

  return KODI::WINDOWING::WAYLAND::MapPresentationTimestampToHostCounter(
      timestamp, sampledPresentationClock, hostBeforeSample, hostAfterSample);
}

uint64_t CWinSystemWayland::ReserveFramePresentationFeedbackIdentity() noexcept
{
  if (!m_presentation || m_nextPresentationFeedbackId == 0)
    return 0;
  return m_nextPresentationFeedbackId++;
}

uint64_t CWinSystemWayland::PrepareFramePresentation(bool requestPresentationFeedback,
                                                     bool waitForFrameCallback,
                                                     uint64_t reservedFeedbackId)
{
  uint64_t feedbackId{};
  // Continuously measure display latency (i.e. time between when the frame was rendered
  // and when it becomes visible to the user) to correct AV sync
  if (m_presentation && requestPresentationFeedback)
  {
    feedbackId = reservedFeedbackId != 0 ? reservedFeedbackId
                                         : ReserveFramePresentationFeedbackIdentity();
    if (feedbackId == 0 ||
        (m_nextPresentationFeedbackId != 0 && feedbackId >= m_nextPresentationFeedbackId))
      return 0;
    if (reservedFeedbackId != 0)
    {
      std::unique_lock lock(m_surfaceSubmissionsMutex);
      if (std::any_of(m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
                      [feedbackId](const SurfaceSubmission& submission) {
                        return submission.feedbackId == feedbackId;
                      }))
        return 0;
    }
    auto tStart = GetPresentationClockTime();
    // wp_presentation_feedback creation is coupled to the surface's next commit.
    // EGL swap or Vulkan WSI presentation follows this request and submits the
    // corresponding surface buffer.
    // This creates a new Wayland protocol object in the main thread, but this
    // will not result in a race since the corresponding events are never sent
    // before commit() on the surface, which only occurs afterwards.
    auto feedback = m_presentation.feedback(m_surface);
    // Save feedback objects in list so they don't get destroyed upon exit of this function
    // Hand iterator to lambdas so they do not hold a (then circular) reference
    // to the actual object
    decltype(m_surfaceSubmissions)::iterator iter;
    {
      std::unique_lock lock(m_surfaceSubmissionsMutex);
      const bool earlierFeedbackPending = std::any_of(
          m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
          [](const SurfaceSubmission& submission)
          { return !submission.nativePresentationFeedbackTerminal; });
      iter = m_surfaceSubmissions.emplace(
          m_surfaceSubmissions.end(), feedbackId, tStart, feedback,
          GetPresentationSurfaceIdentity().value_or(PresentationSurfaceIdentity{}));
      iter->earlierFeedbackPending = earlierFeedbackPending;
    }

    feedback.on_sync_output() = [this](const wayland::output_t& wloutput) {
      m_syncOutputID = wloutput.get_id();
      auto output = FindOutputByWaylandOutput(wloutput);
      if (output)
      {
        m_syncOutputRefreshRate = output->GetCurrentMode().GetRefreshInHz();
      }
      else
      {
        CLog::Log(LOGWARNING, "Could not find Wayland output that is supposedly the sync output");
      }
    };
    feedback.on_presented() = [this, iter](std::uint32_t tvSecHi, std::uint32_t tvSecLo,
                                           std::uint32_t tvNsec, std::uint32_t refresh,
                                           std::uint32_t seqHi, std::uint32_t seqLo,
                                           const wayland::presentation_feedback_kind& flags) {
      const uint64_t callbackArrivalMonotonicNs =
          KODI::UTILS::FlightRecorderIsEnabled()
              ? KODI::UTILS::FlightRecorderMonotonicNowNs()
              : 0;
      timespec tv = { .tv_sec = static_cast<std::time_t> ((static_cast<std::uint64_t>(tvSecHi) << 32) + tvSecLo), .tv_nsec = static_cast<long>(tvNsec) };
      std::int64_t latency{KODI::LINUX::TimespecDifference(iter->submissionTime, tv)};
      std::uint64_t msc{(static_cast<std::uint64_t>(seqHi) << 32) + seqLo};
      m_presentationFeedbackHandlers.Invoke(tv, refresh, m_syncOutputID, m_syncOutputRefreshRate, msc);

      uint64_t correlatedFeedbackId{};
      uint64_t authorityIdentity{};
      uint64_t diagnosticOpportunityIdentity{};
      uint64_t protocolFeedbackId{};
      bool nativeAuthorityBound{};
      PresentationSurfaceIdentity surfaceIdentityAtSubmission;
      std::optional<WaylandSdrPresentationBinding> sdrPresentationBinding;
      timespec submissionTime{};
      bool earlierFeedbackPending{};
      {
        std::unique_lock lock(m_surfaceSubmissionsMutex);
        protocolFeedbackId = iter->feedbackId;
        surfaceIdentityAtSubmission = iter->surfaceIdentityAtSubmission;
        sdrPresentationBinding = iter->sdrPresentationBinding;
        submissionTime = iter->submissionTime;
        earlierFeedbackPending = iter->earlierFeedbackPending;
        nativeAuthorityBound = iter->nativePresentationAuthorityBound;
        if (iter->nativePresentationAuthorityBound)
        {
          correlatedFeedbackId = iter->feedbackId;
          authorityIdentity = iter->nativePresentationAuthorityIdentity;
          diagnosticOpportunityIdentity = iter->diagnosticOpportunityIdentity;
        }
        iter->nativePresentationFeedbackTerminal = true;
      }
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          KODI::UTILS::FlightEvent::COMPLETE,
          static_cast<uint16_t>(NativePresentationFeedback::Result::PRESENTED),
          static_cast<uint16_t>(KODI::UTILS::FlightRendererComparisonReason::
                                    WAYLAND_FEEDBACK_PRESENTED),
          {protocolFeedbackId, nativeAuthorityBound, authorityIdentity,
           static_cast<uint64_t>(tv.tv_sec) * 1000000000ULL +
               static_cast<uint64_t>(tv.tv_nsec),
           refresh, msc, static_cast<uint32_t>(flags),
           static_cast<uint32_t>(m_presentationClock), m_presentationClockKnown,
           callbackArrivalMonotonicNs, surfaceIdentityAtSubmission.generation,
           diagnosticOpportunityIdentity});
      if (correlatedFeedbackId != 0)
      {
        const auto timestampNs = static_cast<uint64_t>(tv.tv_sec) * 1000000000ULL +
                                 static_cast<uint64_t>(tv.tv_nsec);
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                  "VULKAN-NATIVE-PRESENT phase=FEEDBACK presentationFeedbackId={} "
                                  "result=PRESENTED presentedTimestampNs={} refreshIntervalNs={} "
                                  "compositorSequence={} syncOutputId={} syncOutputRefreshHz={}",
                                  correlatedFeedbackId, timestampNs, refresh, msc, m_syncOutputID,
                                  m_syncOutputRefreshRate.load());
      }
      if (correlatedFeedbackId != 0)
      {
        NativePresentationFeedback presented{
            correlatedFeedbackId, authorityIdentity,
            NativePresentationFeedback::Result::PRESENTED, tv, refresh, msc,
            static_cast<uint32_t>(flags), static_cast<uint32_t>(m_presentationClock),
            m_presentationClockKnown, callbackArrivalMonotonicNs,
            diagnosticOpportunityIdentity, surfaceIdentityAtSubmission,
            sdrPresentationBinding};
        presented.submissionTime = submissionTime;
        presented.earlierFeedbackPending = earlierFeedbackPending;
        m_nativePresentationFeedbackHandlers.Invoke(presented);
      }

      const float sample = latency / 1e9f; // nanoseconds to seconds
      float adjust{};
      {
        std::unique_lock lock(m_surfaceSubmissionsMutex);
        iter->latency = sample;
        const auto terminal = [](const SurfaceSubmission& submission) {
          return submission.nativePresentationFeedbackTerminal;
        };
        if (std::count_if(m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(), terminal) >
            LATENCY_MOVING_AVERAGE_SIZE)
        {
          const auto oldest = std::find_if(m_surfaceSubmissions.begin(),
                                           m_surfaceSubmissions.end(),
                                           [&](const SurfaceSubmission& submission) {
                                             return &submission != &*iter && terminal(submission);
                                           });
          if (oldest != m_surfaceSubmissions.end())
          {
            adjust = -oldest->latency / LATENCY_MOVING_AVERAGE_SIZE;
            m_surfaceSubmissions.erase(oldest);
          }
        }
      }
      m_latencyMovingAverage = m_latencyMovingAverage + sample / LATENCY_MOVING_AVERAGE_SIZE + adjust;

      CLog::Log(LOGDEBUG, LOGAVTIMING, "Presentation feedback: {} ns -> moving average {:f} s",
                latency, static_cast<double>(m_latencyMovingAverage));
    };
    feedback.on_discarded() = [this,iter]()
    {
      const uint64_t callbackArrivalMonotonicNs =
          KODI::UTILS::FlightRecorderIsEnabled()
              ? KODI::UTILS::FlightRecorderMonotonicNowNs()
              : 0;
      uint64_t correlatedFeedbackId{};
      uint64_t authorityIdentity{};
      uint64_t diagnosticOpportunityIdentity{};
      uint64_t protocolFeedbackId{};
      bool nativeAuthorityBound{};
      PresentationSurfaceIdentity surfaceIdentityAtSubmission;
      std::optional<WaylandSdrPresentationBinding> sdrPresentationBinding;
      {
        std::unique_lock lock(m_surfaceSubmissionsMutex);
        protocolFeedbackId = iter->feedbackId;
        surfaceIdentityAtSubmission = iter->surfaceIdentityAtSubmission;
        sdrPresentationBinding = iter->sdrPresentationBinding;
        nativeAuthorityBound = iter->nativePresentationAuthorityBound;
        if (iter->nativePresentationAuthorityBound)
        {
          correlatedFeedbackId = iter->feedbackId;
          authorityIdentity = iter->nativePresentationAuthorityIdentity;
          diagnosticOpportunityIdentity = iter->diagnosticOpportunityIdentity;
          iter->nativePresentationFeedbackTerminal = true;
        }
        m_surfaceSubmissions.erase(iter);
      }
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(NativePresentationFeedback::Result::DISCARDED),
          static_cast<uint16_t>(KODI::UTILS::FlightRendererComparisonReason::
                                    WAYLAND_FEEDBACK_DISCARDED),
          {protocolFeedbackId, nativeAuthorityBound, authorityIdentity,
           callbackArrivalMonotonicNs, 0, 0, 0,
           static_cast<uint32_t>(m_presentationClock), m_presentationClockKnown,
           surfaceIdentityAtSubmission.generation,
           diagnosticOpportunityIdentity, 0});
      if (correlatedFeedbackId != 0)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                  "VULKAN-NATIVE-PRESENT phase=FEEDBACK presentationFeedbackId={} "
                                  "result=DISCARDED",
                                  correlatedFeedbackId);
      }
      if (correlatedFeedbackId != 0)
      {
        m_nativePresentationFeedbackHandlers.Invoke(NativePresentationFeedback{
            correlatedFeedbackId, authorityIdentity,
            NativePresentationFeedback::Result::DISCARDED, {}, 0, 0, 0,
            static_cast<uint32_t>(m_presentationClock), m_presentationClockKnown,
            callbackArrivalMonotonicNs, diagnosticOpportunityIdentity,
            surfaceIdentityAtSubmission, sdrPresentationBinding});
      }
      CLog::Log(LOGDEBUG, "Presentation: Frame was discarded by compositor");
    };
  }

  if (waitForFrameCallback)
  {
  // Now wait for the frame callback that tells us that it is a good time to start drawing
  //
  // To sum up, we:
  // 1. wait until a frame() drawing hint from the compositor arrives,
  // 2. request a new frame() hint for the next presentation
  // 2. then commit the backbuffer to the surface and immediately
  //    return, i.e. drawing can start again
  // This means that rendering is optimized for maximum time available for
  // our repaint and reliable timing rather than latency. With weston, latency
  // will usually be on the order of two frames plus a few milliseconds.
  // The frame timings become irregular though when nothing is rendered because
  // kodi then sleeps for a fixed time without swapping buffers. This makes us
  // immediately attach the next buffer because the frame callback has already arrived when
  // this function is called and step 1. above is skipped. As we render with full
  // FPS during video playback anyway and the timing is otherwise not relevant,
  // this should not be a problem.
  if (m_frameCallback)
  {
    // If the window is e.g. minimized, chances are that we will *never* get frame
    // callbacks from the compositor for optimization reasons.
    // Still, the app should remain functional, which means that we can't
    // just block forever here - if the render thread is blocked, Kodi will not
    // function normally. It would also be impossible to close the application
    // while it is minimized (since the wait needs to be interrupted for that).
    // -> Use Wait with timeout here so we can maintain a reasonable frame rate
    //    even when the window is not visible and we do not get any frame callbacks.
    const bool frameCallbackPresentBeforeWait = static_cast<bool>(m_frameCallback);
    const uint64_t frameCallbackTraceGeneration = FrameCallbackTraceGeneration();
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto surface = GetPresentationSurfaceIdentity();
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::ADMIT, 3,
          116, {frameCallbackTraceGeneration, surface ? surface->generation : 0, 3});
    }
    const uint64_t callbackWaitStartNs = KODI::UTILS::FlightRecorderIsEnabled()
                                             ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                                             : 0;
    const bool frameCallbackSignalled = m_frameCallbackEvent.Wait(50ms);
    if (callbackWaitStartNs != 0)
    {
      const uint64_t callbackWaitEndNs = KODI::UTILS::FlightRecorderMonotonicNowNs();
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          frameCallbackSignalled ? KODI::UTILS::FlightEvent::COMPLETE
                                 : KODI::UTILS::FlightEvent::DEFER,
          frameCallbackSignalled ? 1 : 0, 113,
          {frameCallbackTraceGeneration, frameCallbackPresentBeforeWait,
           frameCallbackSignalled, static_cast<bool>(m_frameCallback), callbackWaitEndNs -
                                                                           callbackWaitStartNs,
           50'000'000,
           GetPresentationSurfaceIdentity()
               ? GetPresentationSurfaceIdentity()->generation : 0,
           0, 0, 0, 0});
    }
    if (frameCallbackSignalled)
    {
      // Only reset frame callback object a callback was received so a
      // new one is not requested continuously
      if (KODI::UTILS::FlightRecorderIsEnabled())
      {
        const auto surface = GetPresentationSurfaceIdentity();
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::RETIRE,
            1, 116,
            {frameCallbackTraceGeneration, surface ? surface->generation : 0, 2});
      }
      m_frameCallback = {};
      m_frameCallbackEvent.Reset();
      m_frameCallbackOutstandingSinceNs.store(0, std::memory_order_release);
    }
  }

  RequestFrameCallback();
  }
  return feedbackId;
}

bool CWinSystemWayland::IsFrameCallbackWakeImminent() const noexcept
{
  constexpr int64_t CALLBACK_WAKE_HORIZON_NS = 50'000'000;
  const int64_t since = m_frameCallbackOutstandingSinceNs.load(std::memory_order_acquire);
  if (since == 0)
    return false;
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  return now - since < CALLBACK_WAKE_HORIZON_NS;
}

void CWinSystemWayland::RequestFrameCallback()
{
  if (m_frameCallback)
    return;

  // This generation identifies the exact callback request even when flight recording is off.
  const uint64_t frameCallbackTraceGeneration =
      m_frameCallbackGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
  m_frameCallbackEvent.Reset();
  m_frameCallback = m_surface.frame();
  m_frameCallbackOutstandingSinceNs.store(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count(),
      std::memory_order_release);
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto surface = GetPresentationSurfaceIdentity();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::ADMIT, 0,
        115, {frameCallbackTraceGeneration, surface ? surface->generation : 0,
              static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()))});
  }
  const auto callbackSurface = GetPresentationSurfaceIdentity();
  const uint64_t callbackSurfaceGeneration = callbackSurface ? callbackSurface->generation : 0;
  const std::weak_ptr<CAppInboundProtocol> appPort = CServiceBroker::GetAppPort();
  m_frameCallback.on_done() = [this, frameCallbackTraceGeneration,
                               callbackSurfaceGeneration, appPort](std::uint32_t callbackTimeMs)
  {
    m_frameCallbackOutstandingSinceNs.store(0, std::memory_order_release);
    const auto currentSurface = GetPresentationSurfaceIdentity();
    const bool requestStillCurrent = currentSurface &&
        IsWaylandFrameCallbackCompletionCurrent(
            frameCallbackTraceGeneration,
            m_frameCallbackGeneration.load(std::memory_order_relaxed),
            callbackSurfaceGeneration, currentSurface->generation);
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          requestStillCurrent ? KODI::UTILS::FlightEvent::COMPLETE
                              : KODI::UTILS::FlightEvent::REJECT,
          requestStillCurrent ? 0 : 1, 114,
          {frameCallbackTraceGeneration, callbackSurfaceGeneration, callbackTimeMs,
           requestStillCurrent, 0, 0, 0, 0, 0, 0, 0, 0});
    }
    if (requestStillCurrent)
    {
      m_frameCallbackEvent.Set();
      if (const auto port = appPort.lock())
        port->NotifyWorkAvailable(ApplicationWakeReason::FRAME_CALLBACK,
                                  frameCallbackTraceGeneration);
    }
  };
}

void CWinSystemWayland::InvalidateFrameCallback(uint64_t reason, bool wakeApplicationOwner)
{
  const uint64_t oldGeneration = FrameCallbackTraceGeneration();
  const uint64_t newGeneration =
      m_frameCallbackGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
  const bool hadCallback = static_cast<bool>(m_frameCallback);
  if (hadCallback && KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto surface = GetPresentationSurfaceIdentity();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::RETIRE,
        0, 116,
        {oldGeneration, surface ? surface->generation : 0, 3, newGeneration, reason});
  }
  m_frameCallback = {};
  m_frameCallbackEvent.Reset();
  m_frameCallbackOutstandingSinceNs.store(0, std::memory_order_release);
  // A render permit is scoped to the callback/surface lifetime that produced it. Shutdown and
  // surface replacement must not leave previously observed permission consumable.
  m_renderFrameCallbackGateEvaluated = false;
  m_renderFrameCallbackPermission = false;
  m_renderFrameCallbackGeneration = 0;
  // The application may be waiting for work after a nonblocking render defer.
  // Cancellation/replacement is a state change that must wake that owner too. The one
  // exception is the owner cancelling its own uncommitted hint inside a presentation pass.
  if (!wakeApplicationOwner)
    return;
  if (const auto appPort = CServiceBroker::GetAppPort())
    appPort->NotifyWorkAvailable(ApplicationWakeReason::CALLBACK_INVALIDATED, oldGeneration);
}

bool CWinSystemWayland::ReconcileCompletedOwnerFrameCallback()
{
  // The timestamp is only a cheap candidate observation. A stale callback or a
  // completion racing its event publication cannot satisfy the actual event gate.
  if (!m_frameCallback || m_frameCallbackOutstandingSinceNs.load(std::memory_order_acquire) != 0)
    return false;
  uint64_t generation{};
  return PrepareFrameCallbackNonBlocking(&generation) && generation != 0;
}

bool CWinSystemWayland::PrepareFrameCallbackNonBlocking(uint64_t* completedCallbackGeneration)
{
  if (completedCallbackGeneration)
    *completedCallbackGeneration = 0;
  if (m_frameCallback)
  {
    const uint64_t callbackGeneration = FrameCallbackTraceGeneration();
    if (!m_frameCallbackEvent.Wait(0ms))
    {
      if (KODI::UTILS::FlightRecorderIsEnabled())
      {
        const auto surface = GetPresentationSurfaceIdentity();
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::DEFER,
            0, 348,
            {callbackGeneration, surface ? surface->generation : 0, 0, 1, 1, 0, 0, 0,
             KODI::UTILS::CurrentFlightApplicationIteration(), 0, 0, 0});
      }
      return false;
    }
    if (completedCallbackGeneration)
      *completedCallbackGeneration = callbackGeneration;
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto surface = GetPresentationSurfaceIdentity();
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::COMPLETE,
          1, 348,
          {callbackGeneration, surface ? surface->generation : 0, 1, 0, 0, 0, 0, 0,
           KODI::UTILS::CurrentFlightApplicationIteration(), 0, 0, 0});
    }
    m_frameCallback = {};
    m_frameCallbackEvent.Reset();
    m_frameCallbackOutstandingSinceNs.store(0, std::memory_order_release);
  }

  // Render admission never requests the next callback: a deferred native frame might not
  // commit any wl_surface content, in which case such a callback could never complete.
  // The Vulkan presenter arms the callback immediately before a possible native commit;
  // EGL keeps its existing pre-swap request in PrepareFramePresentation().
  return true;
}

bool CWinSystemWayland::AssociateNativePresentationFeedback(uint64_t feedbackId)
{
  return AssociateNativePresentationFeedback(feedbackId, 0, 0);
}

bool CWinSystemWayland::AssociateNativePresentationFeedback(
    uint64_t feedbackId, uint64_t authorityIdentity, uint64_t diagnosticOpportunityIdentity)
{
  if (feedbackId == 0)
    return false;
  std::unique_lock lock(m_surfaceSubmissionsMutex);
  const auto submission = std::find_if(
      m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
      [feedbackId](const SurfaceSubmission& candidate) { return candidate.feedbackId == feedbackId; });
  if (submission == m_surfaceSubmissions.end() || submission->nativePresentationAuthorityBound ||
      submission->nativePresentationFeedbackTerminal)
    return false;
  submission->nativePresentationAuthorityBound = true;
  submission->nativePresentationAuthorityIdentity = authorityIdentity;
  submission->diagnosticOpportunityIdentity = diagnosticOpportunityIdentity;
  return true;
}

uint64_t CWinSystemWayland::OutstandingNativePresentationFeedbackCount() const noexcept
{
  std::unique_lock lock(m_surfaceSubmissionsMutex);
  return static_cast<uint64_t>(std::count_if(
      m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
      [](const SurfaceSubmission& submission) {
        return !submission.nativePresentationFeedbackTerminal;
      }));
}

bool CWinSystemWayland::HasOnlyOutstandingOrdinaryPresentationFeedback(
    uint64_t feedbackId, PresentationSurfaceIdentity surface) const noexcept
{
  if (feedbackId == 0 || !surface.IsValid())
    return false;
  std::unique_lock lock(m_surfaceSubmissionsMutex);
  bool found = false;
  for (const auto& submission : m_surfaceSubmissions)
  {
    if (submission.nativePresentationFeedbackTerminal)
      continue;
    if (found || submission.feedbackId != feedbackId ||
        submission.surfaceIdentityAtSubmission != surface ||
        !submission.nativePresentationAuthorityBound ||
        submission.nativePresentationAuthorityIdentity != 0 || submission.sdrPresentationBinding)
      return false;
    found = true;
  }
  return found;
}

bool CWinSystemWayland::AssociateNativePresentationFeedback(uint64_t feedbackId,
                                                            uint64_t authorityIdentity)
{
  if (feedbackId == 0 || authorityIdentity == 0)
    return false;
  return AssociateNativePresentationFeedback(feedbackId, authorityIdentity, 0);
}

bool CWinSystemWayland::AssociateVulkanSdrPresentationFeedback(
    uint64_t feedbackId, const WaylandSdrPresentationBinding& binding)
{
  if (feedbackId == 0 || !binding.IsValid() || binding.feedbackId != feedbackId)
    return false;
  std::unique_lock lock(m_surfaceSubmissionsMutex);
  const auto submission = std::find_if(
      m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
      [feedbackId](const SurfaceSubmission& candidate) { return candidate.feedbackId == feedbackId; });
  if (submission == m_surfaceSubmissions.end() || submission->nativePresentationFeedbackTerminal ||
      submission->surfaceIdentityAtSubmission != binding.surface ||
      submission->sdrPresentationBinding)
    return false;
  submission->sdrPresentationBinding = binding;
  return true;
}

bool CWinSystemWayland::CancelVulkanSdrPresentationFeedback(
    uint64_t feedbackId, const WaylandSdrPresentationBinding& binding) noexcept
{
  std::unique_lock lock(m_surfaceSubmissionsMutex);
  const auto submission = std::find_if(
      m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
      [feedbackId](const SurfaceSubmission& candidate) { return candidate.feedbackId == feedbackId; });
  if (submission == m_surfaceSubmissions.end() || !submission->sdrPresentationBinding ||
      *submission->sdrPresentationBinding != binding || submission->nativePresentationFeedbackTerminal)
    return false;
  submission->sdrPresentationBinding.reset();
  return true;
}

bool CWinSystemWayland::CancelNativePresentationFeedback(uint64_t feedbackId,
                                                         uint64_t authorityIdentity) noexcept
{
  if (feedbackId == 0)
    return false;
  std::unique_lock lock(m_surfaceSubmissionsMutex);
  const auto submission = std::find_if(
      m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
      [feedbackId](const SurfaceSubmission& candidate) { return candidate.feedbackId == feedbackId; });
  if (submission == m_surfaceSubmissions.end() || !submission->nativePresentationAuthorityBound ||
      submission->nativePresentationAuthorityIdentity != authorityIdentity ||
      submission->nativePresentationFeedbackTerminal)
    return false;
  submission->nativePresentationAuthorityBound = false;
  submission->nativePresentationAuthorityIdentity = 0;
  submission->diagnosticOpportunityIdentity = 0;
  return true;
}

bool CWinSystemWayland::CancelUncommittedPresentationFeedback(uint64_t feedbackId) noexcept
{
  if (feedbackId == 0)
    return false;
  std::unique_lock lock(m_surfaceSubmissionsMutex);
  const auto submission = std::find_if(
      m_surfaceSubmissions.begin(), m_surfaceSubmissions.end(),
      [feedbackId](const SurfaceSubmission& candidate) { return candidate.feedbackId == feedbackId; });
  if (submission == m_surfaceSubmissions.end() || submission->nativePresentationAuthorityBound ||
      submission->nativePresentationFeedbackTerminal)
    return false;

  // The caller holds the exact feedback ID returned in this same PresentRender opportunity and
  // calls before any surface commit. Erasing the wrapper destroys the protocol request, so the
  // following callback-only commit cannot consume presentation feedback intended for a buffer.
  m_surfaceSubmissions.erase(submission);
  return true;
}

void CWinSystemWayland::FinishFramePresentation()
{
  ProcessRuntimeWaylandState();

  m_frameStartTime = std::chrono::steady_clock::now();
}

void CWinSystemWayland::ProcessRuntimeWaylandState()
{
  ProcessMessages();
  // Message delivery may be deferred while a configure is awaiting application. Do not submit a
  // successor against surface facts until the queued invalidations/configure work has unwound.
  if (!m_waitingForApply)
    static_cast<void>(ServiceCanonicalIdleSdrSuccessor());
}

float CWinSystemWayland::GetFrameLatencyAdjustment()
{
  const auto now = std::chrono::steady_clock::now();
  const std::chrono::duration<float, std::milli> duration = now - m_frameStartTime;
  return duration.count();
}

float CWinSystemWayland::GetDisplayLatency()
{
  if (m_presentation)
  {
    return m_latencyMovingAverage * 1000.0f;
  }
  else
  {
    return CWinSystemBase::GetDisplayLatency();
  }
}

float CWinSystemWayland::GetSyncOutputRefreshRate()
{
  return m_syncOutputRefreshRate;
}

KODI::CSignalRegistration CWinSystemWayland::RegisterOnPresentationFeedback(
    const PresentationFeedbackHandler& handler)
{
  return m_presentationFeedbackHandlers.Register(handler);
}

KODI::CSignalRegistration CWinSystemWayland::RegisterOnNativePresentationFeedback(
    const NativePresentationFeedbackHandler& handler)
{
  return m_nativePresentationFeedbackHandlers.Register(handler);
}

KODI::CSignalRegistration CWinSystemWayland::RegisterOnOutputAuthorityInvalidation(
    const OutputAuthorityInvalidationHandler& handler)
{
  return m_outputAuthorityInvalidationHandlers.Register(handler);
}

std::vector<uint64_t> CWinSystemWayland::GetOutputAuthorityInvalidationIdsForCommand(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const
{
  const auto key = std::pair{command.mailboxGeneration, command.qualificationGeneration};
  std::scoped_lock lock(m_outputInvalidationCorrelationMutex);
  const auto it = m_outputInvalidationIdsByCommand.find(key);
  if (it == m_outputInvalidationIdsByCommand.end())
    return {};
  auto ids = std::move(it->second);
  m_outputInvalidationIdsByCommand.erase(it);
  return ids;
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CWinSystemWayland::GetPreparingResourceAuthorityTarget()
{
  return m_colorManager ? m_colorManager->GetPreparingResourceAuthorityTarget() : nullptr;
}

std::optional<WaylandAuthoritativeActiveOutputSnapshot>
CWinSystemWayland::GetActiveOutputSnapshot() const
{
  return m_colorManager ? m_colorManager->GetActiveOutputSnapshot() : std::nullopt;
}

bool CWinSystemWayland::IsImageDescriptionResourceTerminal(
    uint64_t preparedResourceGeneration) const
{
  return m_colorManager &&
         m_colorManager->IsImageDescriptionResourceTerminal(preparedResourceGeneration);
}

bool CWinSystemWayland::IsGuiCompositeResourceTerminal(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource) const
{
  return m_colorManager && m_colorManager->IsGuiCompositeResourceTerminal(resource);
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CWinSystemWayland::GetSurfaceActivationMailboxAuthorityTarget()
{
  return m_colorManager ? m_colorManager->GetSurfaceActivationMailboxAuthorityTarget() : nullptr;
}

void CWinSystemWayland::SubmitSurfaceActivationAuthorization(
    const KODI::VIDEO::OutputPresentationAuthorization& authorization)
{
  if (m_colorManager)
    static_cast<void>(m_colorManager->SubmitSurfaceActivationMailbox(authorization));
}

KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
CWinSystemWayland::SubmitCurrentOutputAuthorizationCommandWithStatus(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  if (command.authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
      !m_systemNeutralOutputCompletionLedger)
    return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::UNAVAILABLE;
  return SubmitCurrentOutputAuthorizationCommandWithGuiParticipant(command, false);
}

bool CWinSystemWayland::RetainCanonicalIdleSdrSuccessor(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  if (!m_colorManager || !command.IsTransportValid() ||
      command.authorization.owner != KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL ||
      command.policy.desiredOutput.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709 ||
      command.policy.desiredOutput.mode != KODI::VIDEO::VideoOutputMode::SDR)
  {
    return false;
  }
  const bool retained =
      m_colorManager->RetainIdleSdrRecovery(command, command.qualificationGeneration);
  if (retained)
  {
    if (const auto appPort = CServiceBroker::GetAppPort())
      appPort->NotifyWorkAvailable(ApplicationWakeReason::OUTPUT_ENVIRONMENT,
                                   command.qualificationGeneration);
  }
  return retained;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
CWinSystemWayland::ServiceCanonicalIdleSdrSuccessor()
{
  using Delivery = KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;

  if (m_waitingForApply)
    return std::nullopt;
  if (!m_colorManager)
    return Delivery::UNAVAILABLE;

  bool expected{false};
  if (!m_servicingCanonicalIdleSdrSuccessor.compare_exchange_strong(
          expected, true, std::memory_order_acq_rel))
  {
    // A reentrant owner-service call cannot dispatch while the prior handoff is on stack.
    return std::nullopt;
  }
  struct ServiceGuard
  {
    std::atomic_bool& active;
    ~ServiceGuard() { active.store(false, std::memory_order_release); }
  } guard{m_servicingCanonicalIdleSdrSuccessor};

  // ColorManager validates currentness, keeps the exact command resident through handoff, and
  // reconciles its delivery result after the callback. Neither recovery nor command locks are
  // held across physical dispatch.
  return m_colorManager->ServiceIdleSdrRecovery(
      [this](const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
      { return DeliverCurrentOutputAuthorizationCommandWithStatus(command); });
}

void CWinSystemWayland::SetSystemNeutralOutputCompletionLedger(
    std::shared_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger> ledger)
{
  CWinSystemBase::SetSystemNeutralOutputCompletionLedger(ledger);
  if (m_colorManager)
  {
    if (!ledger)
    {
      m_colorManager->SetCanonicalIdleSdrSuccessorCompletionHandler({});
      return;
    }
    m_colorManager->NotifyIdleSdrRecoveryOwnerAvailable();
    const std::weak_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger> weakLedger = ledger;
    m_colorManager->SetCanonicalIdleSdrSuccessorCompletionHandler(
        [weakLedger](const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
                     bool physicalSuccess)
        {
          if (const auto locked = weakLedger.lock())
            static_cast<void>(locked->Complete(command, physicalSuccess));
        });
  }
  OnOutputEnvironmentMayHaveChanged();
}

KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
CWinSystemWayland::SubmitCurrentOutputAuthorizationCommandWithGuiParticipant(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    bool requireGuiParticipant)
{
  if (m_colorManager)
  {
    const auto key = std::pair{command.mailboxGeneration, command.qualificationGeneration};
    std::optional<std::pair<uint64_t, uint64_t>> previousDispatch;
    std::thread::id previousDispatchThread;
    {
      std::scoped_lock lock(m_outputInvalidationCorrelationMutex);
      previousDispatch = m_dispatchingOutputCommandIdentity;
      previousDispatchThread = m_dispatchingOutputCommandThread;
      m_dispatchingOutputCommandIdentity = key;
      m_dispatchingOutputCommandThread = std::this_thread::get_id();
    }
    const auto status = m_colorManager->SubmitCurrentOutputAuthorizationCommand(
        command, requireGuiParticipant);
    {
      std::scoped_lock lock(m_outputInvalidationCorrelationMutex);
      if (m_dispatchingOutputCommandIdentity == key)
      {
        m_dispatchingOutputCommandIdentity = previousDispatch;
        m_dispatchingOutputCommandThread = previousDispatchThread;
      }
      if (status != KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING)
        m_outputInvalidationIdsByCommand.erase(key);
    }
    if (status != KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED &&
        status != KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::DUPLICATE &&
        status != KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING)
    {
      CLog::LogF(LOGWARNING,
                 "WAYLAND-OUTPUT-COMMAND exact handoff rejected status={} mailbox={} qualification={}",
                 static_cast<int>(status), command.mailboxGeneration,
                 command.qualificationGeneration);
    }
    return status;
  }
  CLog::LogF(LOGWARNING,
             "WAYLAND-OUTPUT-COMMAND exact handoff unavailable mailbox={} qualification={}",
             command.mailboxGeneration, command.qualificationGeneration);
  return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::UNAVAILABLE;
}

void CWinSystemWayland::SetQualifiedOutputSurfaceTransitionHandler(
    QualifiedOutputSurfaceTransitionHandler handler)
{
  if (m_colorManager)
    m_colorManager->SetQualifiedOutputSurfaceTransitionHandler(std::move(handler));
}

void CWinSystemWayland::SetActiveOutputCommitHandler(
    CColorManager::ActiveOutputCommitHandler handler)
{
  if (m_colorManager)
    m_colorManager->SetActiveOutputCommitHandler(std::move(handler));
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CWinSystemWayland::GetImageDescriptionActivationMailboxAuthorityTarget()
{
  return m_colorManager ? m_colorManager->GetImageDescriptionActivationMailboxAuthorityTarget()
                        : nullptr;
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CWinSystemWayland::GetActiveOutputResourceAuthorityTarget()
{
  return m_colorManager ? m_colorManager->GetActiveOutputResourceAuthorityTarget() : nullptr;
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CWinSystemWayland::GetCleanupObligationReporterTarget()
{
  return m_colorManager ? m_colorManager->GetCleanupObligationReporterTarget() : nullptr;
}

std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
CWinSystemWayland::GetOutputImageDescriptionPreparationPlatform()
{
  return m_colorManager ? m_colorManager->GetOutputImageDescriptionPreparationPlatform() : nullptr;
}

uint64_t CWinSystemWayland::QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation event)
{
  const uint64_t identity =
      m_nextOutputAuthorityInvalidationId.fetch_add(1, std::memory_order_relaxed);
  const WinSystemWaylandMessagePayload::MsgOutputAuthorityInvalidation message{event, identity};
  {
    std::scoped_lock lock(m_outputInvalidationCorrelationMutex);
    if (event == OutputAuthorityInvalidation::SURFACE_REPLACEMENT &&
        m_dispatchingOutputCommandIdentity &&
        m_dispatchingOutputCommandThread == std::this_thread::get_id())
    {
      m_outputInvalidationIdsByCommand[*m_dispatchingOutputCommandIdentity].push_back(identity);
    }
  }
  m_protocol.SendOutMessage(WinSystemWaylandProtocol::OUTPUT_AUTHORITY_INVALIDATION, &message,
                            sizeof(message));
  // Queue before waking so the owner cannot consume the wake and return before this message is
  // visible. The wake is work notification only; it grants no frame-callback/presentation right.
  OnOutputEnvironmentMayHaveChanged();
  return identity;
}

std::optional<bool> CWinSystemWayland::GetObservedOutputHdrEnabled() const
{
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  if (m_mutterObservation)
  {
    std::lock_guard lock{m_mutterRouting.mutex};
    if (m_mutterRouting.observedOutputHdr)
      return m_mutterRouting.observedOutputHdr;
  }
#endif
  return m_kwinPhysicalDisplayAdaptation.ObservedHdrEnabled();
}

void CWinSystemWayland::NotifyIfObservedOutputHdrChanged()
{
  // Owner-thread only. The witness feeds the colour policy environment, so a change
  // (e.g. a completed automatic HDR switch) must republish it exactly once.
  const auto observed = GetObservedOutputHdrEnabled();
  if (observed == m_lastObservedOutputHdr)
    return;
  CLog::Log(LOGINFO, "OUTPUT-HDR-WITNESS previous={} current={}",
            m_lastObservedOutputHdr ? (*m_lastObservedOutputHdr ? "HDR" : "SDR") : "UNKNOWN",
            observed ? (*observed ? "HDR" : "SDR") : "UNKNOWN");
  m_lastObservedOutputHdr = observed;
  OnOutputEnvironmentMayHaveChanged();
}

void CWinSystemWayland::OnOutputEnvironmentMayHaveChanged()
{
  if (const auto appPort = CServiceBroker::GetAppPort())
    appPort->NotifyWorkAvailable(ApplicationWakeReason::OUTPUT_ENVIRONMENT);
}

std::unique_ptr<CVideoSync> CWinSystemWayland::GetVideoSync(CVideoReferenceClock* clock)
{
  if (m_surface && m_presentation)
  {
    CLog::LogF(LOGINFO, "Using presentation protocol for video sync");
    return std::unique_ptr<CVideoSync>(new CVideoSyncWpPresentation(clock, *this));
  }
  else
  {
    CLog::LogF(LOGINFO, "No supported method for video sync found");
    return nullptr;
  }
}

std::unique_ptr<IOSScreenSaver> CWinSystemWayland::GetOSScreenSaverImpl()
{
  if (m_surface)
  {
    std::unique_ptr<IOSScreenSaver> ptr;
    ptr.reset(COSScreenSaverIdleInhibitUnstableV1::TryCreate(*m_connection, m_surface));
    if (ptr)
    {
      CLog::LogF(LOGINFO, "Using idle-inhibit-unstable-v1 protocol for screen saver inhibition");
      return ptr;
    }
  }

#if defined(HAS_DBUS)
  if (KODI::WINDOWING::LINUX::COSScreenSaverFreedesktop::IsAvailable())
  {
    CLog::LogF(LOGINFO, "Using freedesktop.org DBus interface for screen saver inhibition");
    return std::unique_ptr<IOSScreenSaver>(new KODI::WINDOWING::LINUX::COSScreenSaverFreedesktop);
  }
#endif

  CLog::LogF(LOGINFO, "No supported method for screen saver inhibition found");
  return std::unique_ptr<IOSScreenSaver>(new CDummyOSScreenSaver);
}

std::string CWinSystemWayland::GetClipboardText()
{
  std::unique_lock lock(m_seatsMutex);
  // Get text of first seat with non-empty selection
  // Actually, the value of the seat that received the Ctrl+V keypress should be used,
  // but this would need a workaround or proper multi-seat support in Kodi - it's
  // probably just not that relevant in practice
  for (auto const& seat : m_seats)
  {
    auto text = seat.second->GetSelectionText();
    if (!text.empty())
    {
      return text;
    }
  }
  return "";
}

bool CWinSystemWayland::SetHDR(const VideoPicture* videoPicture)
{
  m_hdrActive = m_colorManager->SetHDR(videoPicture);
  return m_hdrActive;
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus CWinSystemWayland::SetColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output)
{
  if (!KODI::VIDEO::IsVideoColorOutputStateValid(output))
    return KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  m_hdrActive = m_colorManager->SetColorOutputSignal(output);
  return m_hdrActive || output.encoding == KODI::VIDEO::OutputEncoding::SDR_BT709
             ? KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED
             : KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
}

HDR_STATUS CWinSystemWayland::GetOSHDRStatus()
{
  return m_hdrActive ? HDR_STATUS::HDR_ON : HDR_STATUS::HDR_OFF;
}

bool CWinSystemWayland::IsHDRDisplay()
{
  if (m_displayCapabilityQueryForTesting)
  {
    const auto& query = *m_displayCapabilityQueryForTesting;
    return query.status == DisplayCapabilityQueryStatus::AVAILABLE &&
           (query.capabilities.SupportsHDR10() || query.capabilities.SupportsHLG());
  }
  return m_colorManager->IsHDRDisplay();
}

DisplayCapabilityQuery CWinSystemWayland::QueryDisplayCapabilities() const
{
  if (m_displayCapabilityQueryForTesting)
    return *m_displayCapabilityQueryForTesting;
  return m_colorManager->QueryDisplayCapabilities();
}

void CWinSystemWayland::OnWindowMove(const wayland::seat_t& seat, std::uint32_t serial)
{
  m_shellSurface->StartMove(seat, serial);
}

void CWinSystemWayland::OnWindowResize(const wayland::seat_t& seat, std::uint32_t serial, wayland::shell_surface_resize edge)
{
  m_shellSurface->StartResize(seat, serial, edge);
}

void CWinSystemWayland::OnWindowShowContextMenu(const wayland::seat_t& seat, std::uint32_t serial, CPointInt position)
{
  m_shellSurface->ShowShellContextMenu(seat, serial, position);
}

void CWinSystemWayland::OnWindowClose()
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_QUIT);
}

void CWinSystemWayland::OnWindowMinimize()
{
  m_shellSurface->SetMinimized();
}

void CWinSystemWayland::OnWindowMaximize()
{
  if (m_shellSurfaceState.test(IShellSurface::STATE_MAXIMIZED))
  {
    m_shellSurface->UnsetMaximized();
  }
  else
  {
    m_shellSurface->SetMaximized();
  }
}

void CWinSystemWayland::OnClose()
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_QUIT);
}

bool CWinSystemWayland::MutterNativeMutationInProgress() const
{
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  if (m_mutterRouting.requested.load(std::memory_order_acquire))
  {
    std::lock_guard lock{m_mutterRouting.mutex};
    return m_mutterRouting.BlocksRuntimeActivation();
  }
#endif
  return false;
}

bool CWinSystemWayland::MessagePump()
{
  const bool result = m_winEvents ? m_winEvents->MessagePump() : true;
  // This is the application-owner service boundary. Process queued Wayland invalidations first;
  // ProcessRuntimeWaylandState then services recovery only after that delivery has unwound.
  ProcessRuntimeWaylandState();

  // A retained EGL GUI target can need retirement progress after video detaches.
  if (PreservesPresentationTargetOnVideoDetach())
    ProgressDetachedPresentationTargetRetirement();

  // A dynamically advertised compatible KWin protocol can make the native route supported later
  // in the connection lifetime. Create only its owner bookkeeping here, on the same owner sequence
  // that advances native transactions.
  if (!m_kwinNativeConfigurationOwner && m_kwinOutputObserver && m_kwinManagementObserver &&
      HasNativePhysicalDisplayAdaptationCapability(
          m_kwinOutputObserver->HasCompatibleProtocol(),
          m_kwinManagementObserver->HasCompatibleProtocol()))
  {
    const auto wakeApplicationOwner = []
    {
      if (const auto appPort = CServiceBroker::GetAppPort())
        appPort->NotifyWorkAvailable(ApplicationWakeReason::OUTPUT_ENVIRONMENT);
    };
    m_kwinNativeConfigurationOwner =
        std::make_unique<KODI::WINDOWING::WAYLAND::KWinNativeConfigurationOwner>(
            wakeApplicationOwner);
    m_kwinNativeOwnerLifetime = m_kwinDisplayAdapterLifetime;
    CLog::Log(LOGINFO, "KWOUTPUT-NATIVE-OWNER lifecycle=CREATED configuration=false submitted=false");
  }

#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  if (m_mutterObservation)
    m_mutterObservation->Pump(
        m_connection ? reinterpret_cast<wl_display*>(m_connection->GetDisplay().c_ptr()) : nullptr,
        m_kwinNativeConfigurationOwner != nullptr,
        RuntimePresentationTransitionInFlight());
#endif
  NotifyIfObservedOutputHdrChanged();

  // Consume completed KWin evidence against the exact current surface/output
  // association. This is read-only and does not affect the existing resolution
  // whitelist or physical mode configuration path.
  if (m_kwinOutputObserver)
  {
    const std::string diagnostic = m_kwinOutputObserver->DiagnosticSnapshot();
    if (diagnostic != m_lastKWinBoundaryDiagnostic)
    {
      m_lastKWinBoundaryDiagnostic = diagnostic;
      CLog::Log(LOGDEBUG, "KWOUTPUT-BOUNDARY {}", diagnostic);
    }
    KWinSelectedOutputEvidence selected;
    std::shared_ptr<COutput> selectedWaylandOutput;
    if (m_displayOutputAuthorityState == DisplayOutputAuthorityState::AUTHORITATIVE &&
        m_displayOutputSnapshot && m_displayOutputSnapshot->generation &&
        m_displayOutputSnapshot->generation->IsValid() &&
        m_displayOutputSnapshot->currentMode &&
        m_displayOutputSnapshot->identity.backendId && m_presentationSurfaceIdentity &&
        m_presentationSurfaceIdentity->IsValid())
    {
      std::shared_ptr<COutput> output;
      {
        std::unique_lock lock(m_surfaceOutputsMutex);
        const auto authority = SelectObservedDisplayOutput(m_surfaceOutputs);
        if (authority.state == DisplayOutputAuthorityState::AUTHORITATIVE)
          output = authority.output;
      }
      if (output &&
          *m_displayOutputSnapshot->identity.backendId ==
              std::to_string(output->GetGlobalName()))
      {
        bool registeredOutputMatches = false;
        {
          std::unique_lock lock(m_outputsMutex);
          const auto found = m_outputs.find(output->GetGlobalName());
          registeredOutputMatches = found != m_outputs.end() && found->second == output;
        }
        if (registeredOutputMatches)
        {
          const auto& mode = *m_displayOutputSnapshot->currentMode;
          const auto global = output->GetGlobalName();
          selected = {output->GetName(), mode.pixelExtent.Width(), mode.pixelExtent.Height(),
                      mode.refreshMilliHz, m_displayOutputSnapshot->generation->value, true,
                      m_presentationSurfaceIdentity->generation, global};
          selectedWaylandOutput = std::move(output);
        }
      }
    }
    const auto completedKWinDevices = m_kwinOutputObserver->CompletedSnapshot();
    static const std::vector<KWinOutputDeviceEvidence> noCompletedDevices;
    const auto& observed = m_kwinObservationResolver.Resolve(
        selected, completedKWinDevices ? *completedKWinDevices : noCompletedDevices);

    const auto catalogueUpdate = m_kwinPhysicalModeCataloguePublisher.Update(observed);
    if (catalogueUpdate == KWinPhysicalModeCatalogueUpdate::PUBLISHED ||
        catalogueUpdate == KWinPhysicalModeCatalogueUpdate::REPLACED)
    {
      m_kwinModeResolutionCatalogue.clear();
      const auto& catalogue = *m_kwinPhysicalModeCataloguePublisher.Get();
      const auto currentMode = std::find_if(
          catalogue.modes.begin(), catalogue.modes.end(),
          [](const auto& mode) { return mode.current; });
      m_kwinModeResolutionCatalogue.reserve(catalogue.modes.size());
      for (const auto& mode : catalogue.modes)
      {
        // This is a compatibility projection only. The exact mHz and native
        // mode identity remain alongside RESOLUTION_INFO, and these entries
        // are never inserted into CDisplaySettings or used for native selection.
        const auto projection = ProjectPhysicalDisplayMode(
            PhysicalDisplayMode{{mode.width, mode.height}, mode.refreshMilliHz,
                                mode.current, false});
        RESOLUTION_INFO resolution;
        UpdateDesktopResolution(resolution, catalogue.connectorName,
                                projection.pixelExtent.Width(),
                                projection.pixelExtent.Height(),
                                projection.refreshRate, 0);
        m_kwinModeResolutionCatalogue.push_back(
            {catalogue.deviceLifetime, mode.nativeModeIdentity,
             mode.refreshMilliHz, mode.current, std::move(resolution)});
        CLog::Log(LOGDEBUG,
                  "KWOUTPUT-CATALOGUE-MODE generation={} deviceLifetime={} nativeMode={} "
                  "physical={}x{}@{}mHz current={}",
                  catalogue.catalogueGeneration, catalogue.deviceLifetime,
                  mode.nativeModeIdentity, mode.width, mode.height,
                  mode.refreshMilliHz, mode.current);
      }
      m_lastKWinModeCatalogueDiagnostic =
          std::to_string(catalogue.catalogueGeneration) + ":PUBLISHED:" +
          std::to_string(catalogue.deviceLifetime) + ":" +
          std::to_string(catalogue.waylandOutputGlobal);
      CLog::Log(LOGDEBUG,
                "KWOUTPUT-CATALOGUE state=PUBLISHED generation={} surface={} outputGlobal={} "
                "connector={} deviceLifetime={} deviceGeneration={} modes={} currentMode={} "
                "physicalMode={}x{}@{}mHz surfaceLogical={}x{} bufferExtent={}x{}",
                catalogue.catalogueGeneration, catalogue.presentationSurfaceGeneration,
                catalogue.waylandOutputGlobal, catalogue.connectorName,
                catalogue.deviceLifetime, catalogue.deviceCompletedGeneration,
                catalogue.modes.size(), catalogue.currentModeIdentity,
                currentMode == catalogue.modes.end() ? 0 : currentMode->width,
                currentMode == catalogue.modes.end() ? 0 : currentMode->height,
                currentMode == catalogue.modes.end() ? 0 : currentMode->refreshMilliHz,
                selectedWaylandOutput ? m_surfaceSize.Width() : 0,
                selectedWaylandOutput ? m_surfaceSize.Height() : 0,
                selectedWaylandOutput ? m_bufferSize.Width() : 0,
                selectedWaylandOutput ? m_bufferSize.Height() : 0);
    }
    else if (catalogueUpdate == KWinPhysicalModeCatalogueUpdate::INVALIDATED ||
             catalogueUpdate == KWinPhysicalModeCatalogueUpdate::GENERATION_EXHAUSTED)
    {
      m_kwinModeResolutionCatalogue.clear();
      const auto reason = catalogueUpdate ==
                                  KWinPhysicalModeCatalogueUpdate::GENERATION_EXHAUSTED
                              ? "GENERATION_EXHAUSTED"
                              : "AUTHORITY_OR_MODE_EVIDENCE_LOST";
      const auto diagnostic = std::string(reason) + ":" +
                              std::to_string(observed.selectedOutputGeneration) + ":" +
                              std::to_string(observed.waylandOutputGlobal);
      if (diagnostic != m_lastKWinModeCatalogueDiagnostic)
      {
        m_lastKWinModeCatalogueDiagnostic = diagnostic;
        CLog::Log(LOGDEBUG, "KWOUTPUT-CATALOGUE state=INVALIDATED reason={} outputGlobal={}",
                  reason, observed.waylandOutputGlobal);
      }
    }

    const auto& qualifiedCatalogue = m_kwinPhysicalModeCataloguePublisher.Get();
    KODI::WINDOWING::PhysicalDisplayBackendCapabilities sharedCapabilities;
    sharedCapabilities.qualifiedOutputAssociation =
        observed.status == KWinOutputObservationStatus::CURRENT && observed.device &&
        observed.presentationSurfaceGeneration != 0 && observed.waylandOutputGlobal != 0;
    sharedCapabilities.qualifiedModeInventory =
        qualifiedCatalogue && !qualifiedCatalogue->modes.empty();
    sharedCapabilities.nativeModeSubmission = m_kwinManagementObserver &&
                                              m_kwinNativeConfigurationOwner &&
                                              m_kwinManagementObserver->CanCreateConfiguration();
    sharedCapabilities.physicalModeObservation =
        observed.device && observed.device->complete &&
        observed.device->completedAt != std::chrono::steady_clock::time_point{};
    sharedCapabilities.physicalModeVerification =
        m_kwinOutputObserver && m_kwinNativeConfigurationOwner;
    // Physical observation is independent of permission. Playback requires native
    // capability; experimental manual ingress retains its explicit permission tokens.
    sharedCapabilities.physicalHdrObservation = sharedCapabilities.physicalModeObservation;
    sharedCapabilities.physicalWcgObservation =
        sharedCapabilities.physicalModeObservation && observed.device->wcgEnabled.has_value();

    const bool manualColourPermission = KWinManualColourPermissionEnabled(
        KWinNativeTransactionGateEnabled(getenv("KODI_W3_KWIN_TRANSACTION_ENABLE")),
        sharedCapabilities.nativeModeSubmission && m_kwinManagementObserver->CanCreateConfiguration(4),
        getenv("KODI_W3_KWIN_COLOUR_TRANSACTION_ENABLE"));
    const bool internalColourPermission = KWinPlaybackColourRequestPermissionEnabled(
        KWinPlaybackModeRequestPermissionEnabled(sharedCapabilities.CanRequestAndVerifyModes()),
        sharedCapabilities.nativeModeSubmission && m_kwinManagementObserver->CanCreateConfiguration(4));
    sharedCapabilities.nativeHdrSubmission = manualColourPermission || internalColourPermission;
    sharedCapabilities.nativeWcgSubmission = sharedCapabilities.nativeHdrSubmission;
    sharedCapabilities.physicalHdrVerification = sharedCapabilities.nativeHdrSubmission &&
                                                 sharedCapabilities.physicalModeVerification;
    sharedCapabilities.physicalWcgVerification = sharedCapabilities.physicalHdrVerification;

    const char* manualGate = getenv("KODI_W3_KWIN_TRANSACTION_ENABLE");
    const bool manualPermission = KWinNativeTransactionGateEnabled(manualGate) &&
                                  m_kwinNativeConfigurationOwner && m_kwinOutputObserver &&
                                  m_kwinManagementObserver;
    const bool internalPermission = KWinPlaybackModeRequestPermissionEnabled(
        sharedCapabilities.CanRequestAndVerifyModes());
    KWinDisplayAdaptationAvailability sharedAvailability;
    sharedAvailability.capabilities = sharedCapabilities;
    sharedAvailability.manualRequestPermitted = manualPermission;
    sharedAvailability.manualColourRequestPermitted = manualColourPermission;
    sharedAvailability.internalRequestPermitted = internalPermission;
    sharedAvailability.internalColourRequestPermitted = internalColourPermission;
    sharedAvailability.nativeTransactionOutstanding =
        m_kwinTransactionBaseline.has_value() ||
        (m_kwinNativeConfigurationOwner && m_kwinNativeConfigurationOwner->HasConfiguration());
    (void)m_kwinPhysicalDisplayAdaptation.PublishObservedSnapshot(
        m_kwinPhysicalModeCataloguePublisher, m_kwinObservationResolver, sharedAvailability,
        m_kwinDisplayAdapterLifetime);
    NotifyIfObservedOutputHdrChanged();
    // Only the settings revision is published here. Policy validity/revision are
    // independent of whitelist projection onto a physical catalogue; actual mode
    // selection continues to build policy against the exact qualified snapshot.
    const auto playbackPolicy =
        CDisplaySettings::GetInstance().GetDisplayAdaptationPolicy(nullptr);
    m_kwinPhysicalDisplayAdaptation.PublishPlaybackPolicyRevision(
        playbackPolicy ? std::optional{playbackPolicy->revision} : std::nullopt);

    ProgressKWinNativeModeTransactions(observed);

    if (!m_kwinInitialSelectionDiagnosticLogged)
    {
      m_kwinInitialSelectionDiagnosticLogged = true;
      CLog::Log(LOGINFO,
                "KWOUTPUT-SELECTED initial authoritative={} connector={} "
                "selectedGeneration={} publicationGeneration={} status={}",
                selected.authoritative, selected.connectorName,
                selected.selectedOutputGeneration,
                observed.publicationGeneration,
                static_cast<int>(observed.status));
    }
    if (observed.publicationGeneration != 0 &&
        observed.publicationGeneration != m_lastKWinObservationLoggedGeneration)
    {
      m_lastKWinObservationLoggedGeneration = observed.publicationGeneration;
      const auto status = [](KWinOutputObservationStatus value) {
        switch (value)
        {
          case KWinOutputObservationStatus::CURRENT: return "CURRENT";
          case KWinOutputObservationStatus::AMBIGUOUS: return "AMBIGUOUS";
          case KWinOutputObservationStatus::INCOMPLETE: return "INCOMPLETE";
          case KWinOutputObservationStatus::MODE_MISMATCH: return "MODE_MISMATCH";
          case KWinOutputObservationStatus::UNAVAILABLE: return "UNAVAILABLE";
        }
        return "UNKNOWN";
      };
      CLog::Log(LOGINFO,
                "KWOUTPUT-OBSERVED status={} connector={} uuid={} edidSha256={} "
                "mode={}x{}@{}mHz hdr={} deviceLifetime={} deviceGeneration={} "
                "selectedGeneration={} publicationGeneration={}",
                status(observed.status),
                observed.device ? observed.device->connectorName : selected.connectorName,
                observed.device ? observed.device->uuid : "",
                observed.device ? observed.device->edidDigest : "",
                observed.device ? observed.device->width : 0,
                observed.device ? observed.device->height : 0,
                observed.device ? observed.device->refreshMilliHz : 0,
                observed.device ? observed.device->hdrEnabled : false,
                observed.device ? observed.device->deviceLifetime : 0,
                observed.device ? observed.device->completedGeneration : 0,
                observed.selectedOutputGeneration, observed.publicationGeneration);
    }
  }

  // W3-C3-B2-H2: value-only management availability diagnostics.
  if (m_kwinManagementObserver)
  {
    const std::string diagnostic =
        m_kwinManagementObserver->DiagnosticSnapshot();
    if (diagnostic != m_lastKWinManagementDiagnostic)
    {
      m_lastKWinManagementDiagnostic = diagnostic;
      CLog::Log(LOGINFO, "KWOUTPUT-MANAGEMENT {}", diagnostic);
    }
  }

  // W3-B1-P2: shared owner-thread observation consumption.
  // No policy refresh, output invalidation or presentation mutation.
  if (m_colorManager)
  {
    // W3-B2-C2: acquire one coherent owner-thread query/observation pair for B1 and C2.
    const auto colourQuery = m_colorManager->GetCurrentOutputCapabilityQuerySnapshot();
    const auto colourObservation = m_colorManager->GetCurrentOutputImageDescriptionObservation();
    const auto consumed = m_outputObservationConsumer.Consume(colourQuery, colourObservation);

    // W3-B2-C2: diagnostic publication only. Do not infer a qualified profile
    // from KWin-like values or KDE build/runtime assumptions. A separately
    // verified compositor-profile selector belongs to subsequent qualification.
    const auto& beforeColour = m_outputColourPublication.GetSnapshot();
    const auto beforeGeneration = beforeColour.semanticGeneration;
    const auto beforeFreshness = beforeColour.freshness;
    const auto beforeClassification = beforeColour.result.classification;
    // W3-B2-D3: explicit diagnostic test opt-in only.
    // Never infer compositor identity or grant output authority.
    constexpr bool useReferenceProfile = false;
    const auto evidenceProfile =
        useReferenceProfile
            ? CurrentOutputColourEvidenceProfile::KWIN_REFERENCE_20261118
            : CurrentOutputColourEvidenceProfile::UNQUALIFIED;
    const auto publishedColour = m_outputColourPublication.Update(
        colourQuery, colourObservation, consumed, evidenceProfile);

    if (publishedColour.semanticGeneration != beforeGeneration ||
        publishedColour.freshness != beforeFreshness ||
        publishedColour.result.classification != beforeClassification)
    {
      using Classification = CurrentOutputColourClassification;
      using Freshness = CurrentOutputColourFreshness;
      const auto classificationName = [](Classification value) -> const char* {
        switch (value)
        {
          case Classification::SDR_CLASSIFIED: return "SDR_CLASSIFIED";
          case Classification::HDR_CLASSIFIED: return "HDR_CLASSIFIED";
          case Classification::NOT_DETERMINED: return "NOT_DETERMINED";
          case Classification::NO_OBSERVATION: return "NO_OBSERVATION";
        }
        return "UNKNOWN";
      };
      const auto freshnessName = [](Freshness value) -> const char* {
        switch (value)
        {
          case Freshness::NO_OBSERVATION: return "NO_OBSERVATION";
          case Freshness::CURRENT: return "CURRENT";
          case Freshness::REFRESHING: return "REFRESHING";
          case Freshness::PREVIOUS_OUTPUT: return "PREVIOUS_OUTPUT";
        }
        return "UNKNOWN";
      };
      CLog::Log(LOGDEBUG,
                "WAYLAND-OUTPUT-COLOUR-PUBLISHED classification={} freshness={} "
                "reason={} profile={} semanticGeneration={} "
                "outputGlobal={} outputGeneration={} queryGeneration={} "
                "observationPresent={} queryStatus={}",
                classificationName(publishedColour.result.classification),
                freshnessName(publishedColour.freshness),
                static_cast<int>(publishedColour.result.reason),
                useReferenceProfile ? "KWIN_REFERENCE_20261118" : "UNQUALIFIED",
                publishedColour.semanticGeneration,
                colourQuery.outputGlobalName,
                colourQuery.outputLifetimeGeneration,
                colourQuery.queryGeneration,
                publishedColour.observation.has_value(),
                static_cast<int>(colourQuery.status));
    }
    // No policy refresh, HDR activation, output switching or presentation mutation.

    using Change = CurrentOutputObservationChange;

    if (consumed.change == Change::REVOKED)
    {
      CLog::Log(LOGDEBUG,
                "WAYLAND-OUTPUT-OBSERVATION-CONSUMED kind=REVOKED");
    }
    else if (consumed.observation &&
             (consumed.change == Change::AVAILABLE ||
              consumed.change == Change::CHANGED))
    {
      const auto& observation = *consumed.observation;
      const auto& facts = observation.facts;

      CLog::Log(LOGDEBUG,
                "WAYLAND-OUTPUT-OBSERVATION-CONSUMED kind={} "
                "outputGlobal={} outputGeneration={} queryGeneration={} "
                "transferNamed={} transfer={} primariesNamed={} primaries={} "
                "maxNits={} referenceNits={}",
                consumed.change == Change::AVAILABLE ? "AVAILABLE" : "CHANGED",
                observation.outputGlobalName,
                observation.outputLifetimeGeneration,
                observation.queryGeneration,
                facts.namedTransfer,
                facts.transfer,
                facts.namedPrimaries,
                facts.primaries,
                facts.maxLuminance,
                facts.referenceLuminance);
    }
  }

  return result;
}
