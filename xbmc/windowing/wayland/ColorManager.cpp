/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ColorManager.h"
#include "application/AppInboundProtocol.h"
#include "application/ApplicationWakeSignal.h"

#include "Connection.h"
#include "ImageDescriptionPreparationOwner.h"
#include "ImageDescriptionPreparationPlatform.h"
#include "ImageDescriptionPreparationWayland.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "Registry.h"
#include "ServiceBroker.h"
#include "WinEventsWayland.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"
#include "commons/ilog.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/FlightRecorder.h"
#include "utils/Map.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <exception>
#include <mutex>
#include <optional>
#include <unistd.h> // close ICC-profile fd supplied by the Wayland protocol

// Output-transition diagnostic probes (added during the Nov 2026 HDR<->SDR live-switch
// investigation, review item 5e). Each logs the first failing predicate on a path that
// otherwise fails silently, so one flight identifies the blocker. Compiled out by default;
// configure with -DKODI_OUTPUT_TRANSITION_DIAGNOSTICS to enable them for a diagnostic flight.
// Probes in this file:
//   WAYLAND-SDR-RESERVATION-PROBE  outcome of ScheduleQualifiedSdrTransition: why a Vulkan-owned
//                                  SDR unset reservation was or was not created (missing executor,
//                                  same command, qualification mismatch, predecessor unknown,
//                                  reserve rejected, reserved). Diagnosed stop-to-menu colour and
//                                  SDR-after-HDR description unset.
#if defined(KODI_OUTPUT_TRANSITION_DIAGNOSTICS)
#define KODI_OUTPUT_TRANSITION_DIAG_LOG(...) CLog::Log(__VA_ARGS__)
#else
// Disabled form still type-checks the arguments (so the probes cannot rot) but never
// evaluates them.
#define KODI_OUTPUT_TRANSITION_DIAG_LOG(...) \
  do \
  { \
    if (false) \
      CLog::Log(__VA_ARGS__); \
  } while (false)
#endif


using namespace KODI::WINDOWING::WAYLAND;

namespace
{
// Diagnostic only: the clause that last made a Vulkan-owned SDR transition's current
// qualification invalid. It has no authority over any decision.
std::atomic<const char*> g_lastSdrCurrentQualificationMismatch{nullptr};
} // namespace

bool CWaylandIdleSdrRecoveryState::Retain(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    uint64_t qualification)
{
  if (!command.IsTransportValid() ||
      command.authorization.owner != KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL ||
      qualification == 0 || qualification != command.qualificationGeneration ||
      command.policy.desiredOutput.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709 ||
      command.policy.desiredOutput.mode != KODI::VIDEO::VideoOutputMode::SDR ||
      command.authorization.handle != RenderFrameHandle::ReservedPresentation())
  {
    return false;
  }

  std::scoped_lock lock(m_mutex);
  if (m_pending &&
      (qualification < m_pending->qualification ||
       (qualification == m_pending->qualification &&
        command.mailboxGeneration <= m_pending->command.mailboxGeneration)))
  {
    return false;
  }
  m_pending = Item{command, qualification, DeliveryState::READY};
  return true;
}

std::optional<CWaylandIdleSdrRecoveryState::Item> CWaylandIdleSdrRecoveryState::Peek() const
{
  std::scoped_lock lock(m_mutex);
  return m_pending;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CWaylandIdleSdrRecoveryState::Take(const Item& expected)
{
  std::scoped_lock lock(m_mutex);
  if (!m_pending || expected.qualification == 0 ||
      expected.qualification != m_pending->qualification ||
      expected.command.qualificationGeneration != m_pending->command.qualificationGeneration ||
      expected.command.mailboxGeneration != m_pending->command.mailboxGeneration)
  {
    return std::nullopt;
  }
  auto command = std::move(m_pending->command);
  m_pending.reset();
  return command;
}

bool CWaylandIdleSdrRecoveryState::Reconcile(
    const Item& expected,
    KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus result)
{
  using Delivery = KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;
  std::scoped_lock lock(m_mutex);
  if (!m_pending || expected.qualification != m_pending->qualification ||
      expected.command.qualificationGeneration != m_pending->command.qualificationGeneration ||
      expected.command.mailboxGeneration != m_pending->command.mailboxGeneration)
    return false;

  switch (result)
  {
    case Delivery::ACCEPTED:
    case Delivery::DUPLICATE:
    case Delivery::STALE:
    case Delivery::REJECTED:
    case Delivery::INVALID:
      // These results terminalize this exact command: it was admitted, already admitted,
      // superseded, rejected, or malformed. A later command must carry new exact identity.
      m_pending.reset();
      return true;
    case Delivery::PENDING:
      // Physical replacement began, so this command itself must never be resubmitted. Keep its
      // generation as an explicit marker until a newly qualified successor replaces it.
      m_pending->deliveryState = DeliveryState::WAITING_FOR_EXACT_SUCCESSOR;
      return true;
    case Delivery::UNAVAILABLE:
      // No ownership transfer occurred. Preserve the exact command, but wait for an explicit
      // owner-availability notification instead of retrying it on every MessagePump pass.
      m_pending->deliveryState = DeliveryState::WAITING_FOR_OWNER_AVAILABILITY;
      return true;
  }
  return false;
}

void CWaylandIdleSdrRecoveryState::OwnerAvailabilityChanged()
{
  std::scoped_lock lock(m_mutex);
  if (m_pending && m_pending->deliveryState == DeliveryState::WAITING_FOR_OWNER_AVAILABILITY)
    m_pending->deliveryState = DeliveryState::READY;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
KODI::WINDOWING::WAYLAND::ServiceWaylandIdleSdrRecoveryState(
    CWaylandIdleSdrRecoveryState& state,
    const std::function<WaylandPendingOutputSuccessorStatus(
        const KODI::VIDEO::CurrentOutputAuthorizationCommand&)>& validate,
    const std::function<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus(
        const KODI::VIDEO::CurrentOutputAuthorizationCommand&)>& submit)
{
  using Delivery = KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;
  using Status = WaylandPendingOutputSuccessorStatus;
  if (!validate || !submit)
    return Delivery::INVALID;

  const auto item = state.Peek();
  if (!item)
    return std::nullopt;
  if (item->deliveryState != CWaylandIdleSdrRecoveryState::DeliveryState::READY)
    return std::nullopt;
  const auto validity = validate(item->command);
  if (validity == Status::CLOSED)
  {
    static_cast<void>(state.Reconcile(*item, Delivery::UNAVAILABLE));
    return Delivery::UNAVAILABLE;
  }
  if (validity == Status::INVALID)
  {
    static_cast<void>(state.Reconcile(*item, Delivery::INVALID));
    return Delivery::INVALID;
  }
  if (validity == Status::STALE || validity == Status::DUPLICATE)
  {
    const auto result = validity == Status::STALE ? Delivery::STALE : Delivery::DUPLICATE;
    static_cast<void>(state.Reconcile(*item, result));
    return result;
  }

  // Keep the exact item resident while the callback runs. Reentrant retention can replace it;
  // reconciliation below is identity-checked and therefore cannot consume that newer command.
  const auto result = submit(item->command);
  static_cast<void>(state.Reconcile(*item, result));
  return result;
}

#ifdef HAS_WAYLAND_COLOR_MANAGEMENT

namespace
{
constexpr auto ffmpegToWaylandTFMap =
    make_map<AVColorTransferCharacteristic, wayland::color_manager_v1_transfer_function>(
        // clang-format off
        {
          //{AVCOL_TRC_BT709,        ???},
          //{AVCOL_TRC_UNSPECIFIED,  not needed},
          //{AVCOL_TRC_RESERVED,     not needed},
            {AVCOL_TRC_GAMMA22,      wayland::color_manager_v1_transfer_function::gamma22},
            {AVCOL_TRC_GAMMA28,      wayland::color_manager_v1_transfer_function::gamma28},
          //{AVCOL_TRC_SMPTE170M,    ???},
          //{AVCOL_TRC_SMPTE240M,    ???},
            {AVCOL_TRC_LINEAR,       wayland::color_manager_v1_transfer_function::ext_linear},
            {AVCOL_TRC_LOG,          wayland::color_manager_v1_transfer_function::log_100},
            {AVCOL_TRC_LOG_SQRT,     wayland::color_manager_v1_transfer_function::log_316},
            {AVCOL_TRC_IEC61966_2_4, wayland::color_manager_v1_transfer_function::xvycc},
          //{AVCOL_TRC_BT1361_ECG,   ???},
            {AVCOL_TRC_IEC61966_2_1, wayland::color_manager_v1_transfer_function::srgb},
            {AVCOL_TRC_BT2020_10,    wayland::color_manager_v1_transfer_function::bt1886},
            {AVCOL_TRC_BT2020_12,    wayland::color_manager_v1_transfer_function::bt1886},
            {AVCOL_TRC_SMPTE2084,    wayland::color_manager_v1_transfer_function::st2084_pq},
          //{AVCOL_TRC_SMPTEST2084,  alias of AVCOL_TRC_SMPTE2084},
            {AVCOL_TRC_SMPTE428,     wayland::color_manager_v1_transfer_function::st428},
          //{AVCOL_TRC_SMPTEST428_1, alias of AVCOL_TRC_SMPTE428},
            {AVCOL_TRC_ARIB_STD_B67, wayland::color_manager_v1_transfer_function::hlg},
          //{AVCOL_TRC_NB,           not needed}
        } // clang-format on
    );

constexpr auto ffmpegToWaylandPrimariesMap =
    make_map<AVColorPrimaries, wayland::color_manager_v1_primaries>({
        // clang-format off
        //{AVCOL_PRI_RESERVED0,    unused},
          {AVCOL_PRI_BT709,        wayland::color_manager_v1_primaries::srgb},
        //{AVCOL_PRI_UNSPECIFIED,  unused},
        //{AVCOL_PRI_RESERVED,     unused},
          {AVCOL_PRI_BT470M,       wayland::color_manager_v1_primaries::pal_m},
          {AVCOL_PRI_BT470BG,      wayland::color_manager_v1_primaries::pal},
          {AVCOL_PRI_SMPTE170M,    wayland::color_manager_v1_primaries::ntsc},
          {AVCOL_PRI_SMPTE240M,    wayland::color_manager_v1_primaries::ntsc},
          {AVCOL_PRI_FILM,         wayland::color_manager_v1_primaries::generic_film},
          {AVCOL_PRI_BT2020,       wayland::color_manager_v1_primaries::bt2020},
          {AVCOL_PRI_SMPTE428,     wayland::color_manager_v1_primaries::cie1931_xyz},
        //{AVCOL_PRI_SMPTEST428_1, alias of AVCOL_PRI_SMPTE428},
          {AVCOL_PRI_SMPTE431,     wayland::color_manager_v1_primaries::dci_p3},
          {AVCOL_PRI_SMPTE432,     wayland::color_manager_v1_primaries::display_p3},
        //{AVCOL_PRI_EBU3213,      ???},
        //{AVCOL_PRI_JEDEC_P22,    ???},
        //{AVCOL_PRI_NB,           unused},
        // clang-format on
    });

constexpr double COLOR_FACTOR = 1'000'000.0;
constexpr double MIN_LUM_FACTOR = 10'000.0;

} // namespace

class KODI::WINDOWING::WAYLAND::CColorManager::CWaylandColorManagementSurfaceRestorationTarget
{
public:
  void SetSurface(wayland::color_management_surface_v1_t surface,
                  PresentationSurfaceIdentity surfaceIdentity,
                  PresentationDrawableGeneration drawable)
  {
    std::scoped_lock lock(m_mutex);
    if (!m_closed)
    {
      m_surface = std::move(surface);
      m_surfaceIdentity = surfaceIdentity;
      m_drawable = drawable;
      m_writeGate.BindSurface(surfaceIdentity, drawable);
    }
  }

  void UpdatePresentationTarget(PresentationSurfaceIdentity surfaceIdentity,
                                PresentationDrawableGeneration drawable)
  {
    std::scoped_lock lock(m_mutex);
    if (!m_closed && m_surface)
    {
      m_surfaceIdentity = surfaceIdentity;
      m_drawable = drawable;
      m_writeGate.UpdatePresentationTarget(surfaceIdentity, drawable);
    }
  }

  [[nodiscard]] std::optional<std::pair<PresentationSurfaceIdentity,
                                         KODI::WINDOWING::PresentationDrawableGeneration>>
  GetPresentationTarget() const
  {
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_surface || !m_surfaceIdentity.IsValid() || !m_drawable.IsValid())
      return std::nullopt;
    return std::pair{m_surfaceIdentity, m_drawable};
  }

  [[nodiscard]] bool SetCandidateAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity)
  {
    std::scoped_lock lock(m_mutex);
    return !m_closed && m_surface && m_writeGate.SetCandidateAuthority(identity);
  }

  [[nodiscard]] bool ReplaceCandidateAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& previous,
      const WaylandCandidateImageDescriptionIdentity& successor)
  {
    std::scoped_lock lock(m_mutex);
    return !m_closed && m_surface && m_writeGate.ReplaceCandidateAuthority(previous, successor);
  }

  [[nodiscard]] bool ClearCandidateAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity)
  {
    std::scoped_lock lock(m_mutex);
    return !m_closed && m_surface && m_writeGate.ClearCandidateAuthority(identity);
  }

  void ClearSurface()
  {
    std::scoped_lock lock(m_mutex);
    m_surface = {};
    m_surfaceIdentity = {};
    m_drawable = {};
    m_writeGate.ClearSurface();
  }

  void Close()
  {
    std::scoped_lock lock(m_mutex);
    m_closed = true;
    m_surface = {};
    m_surfaceIdentity = {};
    m_drawable = {};
    m_writeGate.ClearSurface();
  }

  [[nodiscard]] bool Attach(WaylandImageDescriptionNativeAttachment nativeAttachment)
  {
    if (!nativeAttachment)
      return false;
    std::scoped_lock lock(m_mutex);
    // While a candidate PQ transition owns the next main-surface commit, no other image
    // description writer may replace its pending double-buffered surface state.
    if (m_closed || !m_surface || !m_writeGate.CanMutateUnscoped())
      return false;
    try
    {
      return nativeAttachment(m_surface, wayland::color_manager_v1_render_intent::perceptual);
    }
    catch (...)
    {
      return false;
    }
  }

  [[nodiscard]] WaylandCandidateImageDescriptionAttachmentExecutionResult AttachCandidate(
      const WaylandCandidateImageDescriptionIdentity& expectedIdentity,
      WaylandImageDescriptionNativeAttachment nativeAttachment) const
  {
    using Result = WaylandCandidateImageDescriptionAttachmentExecutionResult;
    if (!nativeAttachment || !expectedIdentity.IsValid())
      return Result::REJECTED_BEFORE_MARSHAL;
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_surface || !m_writeGate.CanMutateCandidate(expectedIdentity))
      return Result::REJECTED_BEFORE_MARSHAL;
    try
    {
      // Keep the exact surface and candidate qualification locked across the protocol call.
      return nativeAttachment(m_surface, wayland::color_manager_v1_render_intent::perceptual)
                 ? Result::MARSHALLED
                 : Result::REJECTED_BEFORE_MARSHAL;
    }
    catch (...)
    {
      return Result::MUTATION_UNCERTAIN;
    }
  }

  [[nodiscard]] bool Unset()
  {
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_surface || !m_writeGate.CanMutateUnscoped())
      return false;
    try
    {
      m_surface.unset_image_description();
      return true;
    }
    catch (...)
    {
      return false;
    }
  }

  [[nodiscard]] bool Unset(PresentationSurfaceIdentity expectedSurface,
                           KODI::WINDOWING::PresentationDrawableGeneration expectedDrawable)
  {
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_surface || m_surfaceIdentity != expectedSurface ||
        m_drawable != expectedDrawable || !m_writeGate.CanMutateUnscoped())
      return false;
    try
    {
      m_surface.unset_image_description();
      return true;
    }
    catch (...)
    {
      return false;
    }
  }

private:
  mutable std::mutex m_mutex;
  wayland::color_management_surface_v1_t m_surface;
  PresentationSurfaceIdentity m_surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration m_drawable;
  WaylandCandidateImageDescriptionSurfaceGate m_writeGate;
  bool m_closed{false};
};

KODI::WINDOWING::WAYLAND::WaylandColorCapabilityFeature KODI::WINDOWING::WAYLAND::
    NormalizeCapabilityFeature(wayland::color_manager_v1_feature feature)
{
  using KODI::WINDOWING::WAYLAND::WaylandColorCapabilityFeature;
  switch (feature)
  {
    case wayland::color_manager_v1_feature::parametric:
      return WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION;
    case wayland::color_manager_v1_feature::set_mastering_display_primaries:
      return WaylandColorCapabilityFeature::MASTERING_DISPLAY_METADATA;
    case wayland::color_manager_v1_feature::set_luminances:
      return WaylandColorCapabilityFeature::SET_LUMINANCES;
    case wayland::color_manager_v1_feature::extended_target_volume:
      return WaylandColorCapabilityFeature::EXTENDED_TARGET_VOLUME;
    default:
      return WaylandColorCapabilityFeature::OTHER;
  }
}

KODI::WINDOWING::WAYLAND::WaylandColorCapabilityTransfer KODI::WINDOWING::WAYLAND::
    NormalizeCapabilityTransfer(wayland::color_manager_v1_transfer_function transfer)
{
  using KODI::WINDOWING::WAYLAND::WaylandColorCapabilityTransfer;
  switch (transfer)
  {
    case wayland::color_manager_v1_transfer_function::bt1886:
    case wayland::color_manager_v1_transfer_function::srgb:
      return WaylandColorCapabilityTransfer::SDR;
    case wayland::color_manager_v1_transfer_function::st2084_pq:
      return WaylandColorCapabilityTransfer::PQ;
    case wayland::color_manager_v1_transfer_function::hlg:
      return WaylandColorCapabilityTransfer::HLG;
    case wayland::color_manager_v1_transfer_function::ext_linear:
      return WaylandColorCapabilityTransfer::LINEAR;
    default:
      return WaylandColorCapabilityTransfer::OTHER;
  }
}

KODI::WINDOWING::WAYLAND::WaylandColorCapabilityPrimaries KODI::WINDOWING::WAYLAND::
    NormalizeCapabilityPrimaries(wayland::color_manager_v1_primaries primaries)
{
  using KODI::WINDOWING::WAYLAND::WaylandColorCapabilityPrimaries;
  switch (primaries)
  {
    case wayland::color_manager_v1_primaries::srgb:
      return WaylandColorCapabilityPrimaries::BT709;
    case wayland::color_manager_v1_primaries::bt2020:
      return WaylandColorCapabilityPrimaries::BT2020;
    default:
      return WaylandColorCapabilityPrimaries::OTHER;
  }
}

KODI::WINDOWING::WAYLAND::WaylandColorManagerCallbackBundle KODI::WINDOWING::WAYLAND::
    CreateColorManagerCallbackBundle(
        std::weak_ptr<CWaylandColorCapabilityCallbackState> callbackState,
        uint64_t bindingGeneration,
        uint32_t perceptualIntentValue)
{
  WaylandColorManagerCallbackBundle callbacks;
  callbacks.supportedIntent =
      [callbackState, bindingGeneration, perceptualIntentValue](
          wayland::color_manager_v1_render_intent intent)
  {
    const auto state = callbackState.lock();
    if (!state)
      return WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED;
    return state->HandleIntent(bindingGeneration, static_cast<uint32_t>(intent),
                               perceptualIntentValue);
  };
  callbacks.supportedFeature =
      [callbackState, bindingGeneration](wayland::color_manager_v1_feature feature)
  {
    const auto state = callbackState.lock();
    if (!state)
      return WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED;
    return state->HandleFeature(bindingGeneration, NormalizeCapabilityFeature(feature),
                                static_cast<uint32_t>(feature));
  };
  callbacks.supportedTransfer =
      [callbackState, bindingGeneration](wayland::color_manager_v1_transfer_function transfer)
  {
    const auto state = callbackState.lock();
    if (!state)
      return WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED;
    return state->HandleTransfer(bindingGeneration, NormalizeCapabilityTransfer(transfer),
                                 static_cast<uint32_t>(transfer));
  };
  callbacks.supportedPrimaries =
      [callbackState, bindingGeneration](wayland::color_manager_v1_primaries primaries)
  {
    const auto state = callbackState.lock();
    if (!state)
      return WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED;
    return state->HandlePrimaries(bindingGeneration, NormalizeCapabilityPrimaries(primaries),
                                  static_cast<uint32_t>(primaries));
  };
  callbacks.done = [callbackState, bindingGeneration]()
  {
    const auto state = callbackState.lock();
    if (!state)
      return WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED;
    return state->HandleDone(bindingGeneration);
  };
  return callbacks;
}

#define CASE(VAL) \
  case VAL: \
    return std::string_view(#VAL)

template<>
struct fmt::formatter<wayland::color_manager_v1_render_intent> : fmt::formatter<std::string_view>
{
public:
  template<typename FormatContext>
  constexpr auto format(const wayland::color_manager_v1_render_intent& intent,
                        FormatContext& ctx) const
  {
    using namespace std::literals;

    const std::string_view sv = [&]
    {
      using enum wayland::color_manager_v1_render_intent;

      switch (intent)
      {
        CASE(perceptual);
        CASE(relative);
        CASE(saturation);
        CASE(absolute);
        CASE(relative_bpc);
        default:
          return "Unknown"sv;
      }
    }();

    return fmt::formatter<string_view>::format(sv, ctx);
  }
};

template<>
struct fmt::formatter<wayland::color_manager_v1_feature> : fmt::formatter<std::string_view>
{
public:
  template<typename FormatContext>
  constexpr auto format(const wayland::color_manager_v1_feature& feature, FormatContext& ctx) const
  {
    using namespace std::literals;

    const std::string_view sv = [&]
    {
      using enum wayland::color_manager_v1_feature;

      switch (feature)
      {
        CASE(icc_v2_v4);
        CASE(parametric);
        CASE(set_primaries);
        CASE(set_tf_power);
        CASE(set_luminances);
        CASE(set_mastering_display_primaries);
        CASE(extended_target_volume);
        CASE(windows_scrgb);
        default:
          return "Unknown"sv;
      }
    }();

    return fmt::formatter<string_view>::format(sv, ctx);
  }
};

template<>
struct fmt::formatter<wayland::color_manager_v1_transfer_function>
  : fmt::formatter<std::string_view>
{
public:
  template<typename FormatContext>
  constexpr auto format(const wayland::color_manager_v1_transfer_function& tf,
                        FormatContext& ctx) const
  {
    using namespace std::literals;

    const std::string_view sv = [&]
    {
      using enum wayland::color_manager_v1_transfer_function;

      switch (tf)
      {
        CASE(bt1886);
        CASE(gamma22);
        CASE(gamma28);
        CASE(st240);
        CASE(ext_linear);
        CASE(log_100);
        CASE(log_316);
        CASE(xvycc);
        CASE(srgb);
        CASE(ext_srgb);
        CASE(st2084_pq);
        CASE(st428);
        CASE(hlg);
        default:
          return "Unknown"sv;
      }
    }();

    return fmt::formatter<string_view>::format(sv, ctx);
  }
};

template<>
struct fmt::formatter<wayland::color_manager_v1_primaries> : fmt::formatter<std::string_view>
{
public:
  template<typename FormatContext>
  constexpr auto format(const wayland::color_manager_v1_primaries& primaries,
                        FormatContext& ctx) const
  {
    using namespace std::literals;

    const std::string_view sv = [&]
    {
      using enum wayland::color_manager_v1_primaries;

      switch (primaries)
      {
        CASE(srgb);
        CASE(pal_m);
        CASE(pal);
        CASE(ntsc);
        CASE(generic_film);
        CASE(bt2020);
        CASE(cie1931_xyz);
        CASE(dci_p3);
        CASE(display_p3);
        CASE(adobe_rgb);
        default:
          return "Unknown"sv;
      }
    }();

    return fmt::formatter<string_view>::format(sv, ctx);
  }
};

#undef CASE

using namespace KODI::WINDOWING::WAYLAND;


std::optional<WaylandCurrentOutputCapabilityLifetimeResult>
CWaylandCurrentOutputCapabilityQueryState::BeginOutput(uint32_t outputGlobalName)
{
  if (outputGlobalName == 0)
    return std::nullopt;
  std::scoped_lock lock(m_mutex);
  if (m_snapshot.outputGlobalName == outputGlobalName &&
      m_snapshot.outputLifetimeGeneration != 0 &&
      m_snapshot.status != WaylandCurrentOutputCapabilityQueryStatus::ABSENT)
    return WaylandCurrentOutputCapabilityLifetimeResult{m_snapshot.outputLifetimeGeneration, false, false};
  if (m_lastOutputLifetimeGeneration == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  const bool replacesExistingOutput =
      m_snapshot.outputGlobalName != 0 &&
      m_snapshot.status != WaylandCurrentOutputCapabilityQueryStatus::ABSENT;
  const uint64_t generation = m_lastOutputLifetimeGeneration + 1;
  m_lastOutputLifetimeGeneration = generation;
  m_completedObservation.reset();
  m_snapshot = {outputGlobalName, generation, 0,
                WaylandCurrentOutputCapabilityQueryStatus::QUERYING};
  return WaylandCurrentOutputCapabilityLifetimeResult{generation, true, replacesExistingOutput};
}

std::optional<uint64_t> CWaylandCurrentOutputCapabilityQueryState::BeginQuery(
    uint64_t outputLifetimeGeneration)
{
  std::scoped_lock lock(m_mutex);
  if (outputLifetimeGeneration == 0 ||
      m_snapshot.outputLifetimeGeneration != outputLifetimeGeneration ||
      m_snapshot.outputGlobalName == 0 ||
      m_snapshot.status == WaylandCurrentOutputCapabilityQueryStatus::ABSENT ||
      m_lastQueryGeneration == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  const uint64_t generation = m_lastQueryGeneration + 1;
  m_lastQueryGeneration = generation;
  m_completedObservation.reset();
  m_snapshot.queryGeneration = generation;
  m_snapshot.status = WaylandCurrentOutputCapabilityQueryStatus::QUERYING;
  return generation;
}

bool CWaylandCurrentOutputCapabilityQueryState::MarkReady(
    uint64_t outputLifetimeGeneration, uint64_t queryGeneration)
{
  std::scoped_lock lock(m_mutex);
  if (outputLifetimeGeneration == 0 || queryGeneration == 0 ||
      m_snapshot.outputLifetimeGeneration != outputLifetimeGeneration ||
      m_snapshot.queryGeneration != queryGeneration ||
      m_snapshot.status != WaylandCurrentOutputCapabilityQueryStatus::QUERYING)
    return false;
  m_snapshot.status = WaylandCurrentOutputCapabilityQueryStatus::READY;
  return true;
}

bool CWaylandCurrentOutputCapabilityQueryState::MarkFailed(
    uint64_t outputLifetimeGeneration, uint64_t queryGeneration)
{
  std::scoped_lock lock(m_mutex);
  if (outputLifetimeGeneration == 0 || queryGeneration == 0 ||
      m_snapshot.outputLifetimeGeneration != outputLifetimeGeneration ||
      m_snapshot.queryGeneration != queryGeneration ||
      m_snapshot.status == WaylandCurrentOutputCapabilityQueryStatus::ABSENT)
    return false;
  m_completedObservation.reset();
  m_snapshot.status = WaylandCurrentOutputCapabilityQueryStatus::FAILED;
  return true;
}

bool CWaylandCurrentOutputCapabilityQueryState::ClearOutput(uint32_t outputGlobalName)
{
  std::scoped_lock lock(m_mutex);
  if (m_snapshot.outputGlobalName == 0 ||
      (outputGlobalName != 0 && m_snapshot.outputGlobalName != outputGlobalName))
    return false;
  m_completedObservation.reset();
  m_snapshot.outputGlobalName = 0;
  m_snapshot.queryGeneration = 0;
  m_snapshot.status = WaylandCurrentOutputCapabilityQueryStatus::ABSENT;
  return true;
}

bool CWaylandCurrentOutputCapabilityQueryState::IsCurrentOutputLifetime(
    uint64_t outputLifetimeGeneration) const
{
  std::scoped_lock lock(m_mutex);
  return outputLifetimeGeneration != 0 &&
         m_snapshot.outputLifetimeGeneration == outputLifetimeGeneration &&
         m_snapshot.outputGlobalName != 0 &&
         m_snapshot.status != WaylandCurrentOutputCapabilityQueryStatus::ABSENT;
}

WaylandCurrentOutputCapabilityQuerySnapshot
CWaylandCurrentOutputCapabilityQueryState::GetSnapshot() const
{
  std::scoped_lock lock(m_mutex);
  return m_snapshot;
}

std::optional<WaylandCurrentOutputImageDescriptionObservation>
CWaylandCurrentOutputCapabilityQueryState::PublishCompletedObservation(
    uint64_t outputLifetimeGeneration, uint64_t queryGeneration,
    const WaylandCurrentOutputImageDescriptionFacts& facts)
{
  std::scoped_lock lock(m_mutex);
  if (outputLifetimeGeneration == 0 || queryGeneration == 0 ||
      m_snapshot.outputGlobalName == 0 ||
      m_snapshot.outputLifetimeGeneration != outputLifetimeGeneration ||
      m_snapshot.queryGeneration != queryGeneration ||
      m_snapshot.status != WaylandCurrentOutputCapabilityQueryStatus::READY ||
      m_completedObservation.has_value())
    return std::nullopt;

  m_completedObservation = WaylandCurrentOutputImageDescriptionObservation{
      m_snapshot.outputGlobalName, outputLifetimeGeneration, queryGeneration, facts};
  return m_completedObservation;
}

std::optional<WaylandCurrentOutputImageDescriptionObservation>
CWaylandCurrentOutputCapabilityQueryState::GetCompletedObservation() const
{
  std::scoped_lock lock(m_mutex);
  if (!m_completedObservation || m_snapshot.status != WaylandCurrentOutputCapabilityQueryStatus::READY ||
      m_snapshot.outputGlobalName != m_completedObservation->outputGlobalName ||
      m_snapshot.outputLifetimeGeneration != m_completedObservation->outputLifetimeGeneration ||
      m_snapshot.queryGeneration != m_completedObservation->queryGeneration)
    return std::nullopt;
  return m_completedObservation;
}

WaylandActivationReceiverStatus KODI::WINDOWING::WAYLAND::QualifyWaylandImageDescriptionAttachment(
    const WaylandActivationMailboxSnapshot& surfaceMailbox,
    const WaylandActivationMailboxSnapshot& imageDescriptionMailbox,
    const WaylandImageDescriptionPreparationOwnerSnapshot& owner,
    const WaylandCurrentOutputCapabilityQuerySnapshot& output,
    const std::optional<KODI::VIDEO::OutputPresentationAuthorization>& currentAuthorization,
    const WaylandImageDescriptionPreparationSnapshot& preparation)
{
  if (!surfaceMailbox.currentRequest || !imageDescriptionMailbox.currentRequest ||
      !currentAuthorization || !currentAuthorization->IsValid() ||
      owner.bindingGeneration == 0 || owner.surfaceLifetimeToken == 0 ||
      owner.preparedResourceGeneration == 0 || owner.shutdownPending || owner.shutdownComplete ||
      output.outputLifetimeGeneration == 0 ||
      preparation.preparedResourceGeneration == 0)
  {
    return WaylandActivationReceiverStatus::INVALID;
  }

  if (preparation.preparedResourceGeneration != owner.preparedResourceGeneration ||
      preparation.request.bindingGeneration != owner.bindingGeneration ||
      preparation.request.surfaceLifetimeToken != owner.surfaceLifetimeToken)
  {
    return WaylandActivationReceiverStatus::STALE;
  }

  WaylandActivationReceiverQualification current{
      surfaceMailbox.lastMailboxRequestGeneration,
      imageDescriptionMailbox.lastMailboxRequestGeneration,
      owner.surfaceLifetimeToken,
      output.outputLifetimeGeneration,
      owner.bindingGeneration,
      *currentAuthorization,
      owner.preparedResourceGeneration,
      false};

  return ValidateActivationReceiver(*surfaceMailbox.currentRequest,
                                    *imageDescriptionMailbox.currentRequest, current);
}

namespace
{
struct WaylandActivationExecutionSnapshot
{
  WaylandActivationMailboxSnapshot surfaceMailbox;
  WaylandActivationMailboxSnapshot imageDescriptionMailbox;
  WaylandImageDescriptionPreparationOwnerSnapshot owner;
  WaylandCurrentOutputCapabilityQuerySnapshot output;
  std::optional<KODI::VIDEO::OutputPresentationAuthorization> currentAuthorization;
};

WaylandActivationExecutionSnapshot SnapshotActivationExecution(
    const WaylandActivationExecutionProviders& providers)
{
  return {providers.surfaceMailbox(), providers.imageDescriptionMailbox(), providers.owner(),
          providers.output(), providers.currentAuthorization()};
}

WaylandActivationReceiverQualification MakeActivationReceiverQualification(
    const WaylandActivationExecutionSnapshot& snapshot)
{
  if (!snapshot.currentAuthorization)
    return {};
  return {snapshot.surfaceMailbox.lastMailboxRequestGeneration,
          snapshot.imageDescriptionMailbox.lastMailboxRequestGeneration,
          snapshot.owner.surfaceLifetimeToken, snapshot.output.outputLifetimeGeneration,
          snapshot.owner.bindingGeneration, *snapshot.currentAuthorization,
          snapshot.owner.preparedResourceGeneration, false};
}

WaylandActivationReceiverLogicalQualification MakeActivationReceiverLogicalQualification(
    const WaylandActivationExecutionSnapshot& snapshot)
{
  if (!snapshot.currentAuthorization)
    return {};
  return {snapshot.surfaceMailbox.lastMailboxRequestGeneration,
          snapshot.imageDescriptionMailbox.lastMailboxRequestGeneration,
          snapshot.owner.surfaceLifetimeToken, snapshot.output.outputLifetimeGeneration,
          snapshot.owner.bindingGeneration, *snapshot.currentAuthorization, false};
}

bool SameActivationReceiverQualification(const WaylandActivationReceiverQualification& left,
                                         const WaylandActivationReceiverQualification& right)
{
  return left.surfaceMailboxRequestGeneration == right.surfaceMailboxRequestGeneration &&
         left.imageDescriptionMailboxRequestGeneration == right.imageDescriptionMailboxRequestGeneration &&
         left.surfaceLifetimeToken == right.surfaceLifetimeToken &&
         left.outputLifetimeGeneration == right.outputLifetimeGeneration &&
         left.bindingGeneration == right.bindingGeneration &&
         left.preparedResourceGeneration == right.preparedResourceGeneration &&
         left.revoked == right.revoked &&
         SameActivationAuthorization(left.authorization, right.authorization);
}

WaylandActivationReceiverStatus QualifyActivationExecutionSnapshot(
    const WaylandActivationExecutionSnapshot& snapshot,
    const WaylandImageDescriptionPreparationSnapshot& preparation)
{
  return QualifyWaylandImageDescriptionAttachment(snapshot.surfaceMailbox,
      snapshot.imageDescriptionMailbox, snapshot.owner, snapshot.output,
      snapshot.currentAuthorization, preparation);
}
} // namespace

WaylandActivationExecutionResult KODI::WINDOWING::WAYLAND::ExecuteWaylandImageDescriptionActivation(
    const WaylandActivationExecutionProviders& providers,
    const WaylandImageDescriptionPreparationSnapshot& preparation,
    CWaylandActivationMutationTicketTracker& ticketTracker,
    bool prerequisiteReady, const std::function<bool()>& nativeMutation,
    const WaylandActivationExecutionHooks& hooks)
{
  WaylandActivationExecutionResult result;
  if (!prerequisiteReady || !providers.IsValid() || !nativeMutation)
    return result;

  const auto first = SnapshotActivationExecution(providers);
  result.firstQualification = QualifyActivationExecutionSnapshot(first, preparation);
  if (result.firstQualification != WaylandActivationReceiverStatus::READY)
    return result;

  const auto firstQualification = MakeActivationReceiverQualification(first);
  const auto claim = ticketTracker.Claim(firstQualification);
  result.ticketId = claim.ticketId;
  result.outcome = claim.outcome;
  if (claim.outcome != WaylandActivationMutationOutcome::CLAIMED || claim.ticketId == 0)
    return result;

  if (hooks.claimed)
    hooks.claimed();

  const auto second = SnapshotActivationExecution(providers);
  result.secondQualification = QualifyActivationExecutionSnapshot(second, preparation);
  const auto secondQualification = MakeActivationReceiverQualification(second);
  if (result.secondQualification != WaylandActivationReceiverStatus::READY ||
      !SameActivationReceiverQualification(firstQualification, secondQualification))
  {
    ticketTracker.Revoke();
    result.outcome = ticketTracker.BeginMutation(result.ticketId).outcome;
    return result;
  }

  const auto begin = ticketTracker.BeginMutation(result.ticketId);
  result.outcome = begin.outcome;
  if (begin.outcome != WaylandActivationMutationOutcome::MUTATION_BEGUN)
    return result;

  if (hooks.mutationBegun)
    hooks.mutationBegun();

  if (hooks.nativeEdgeEligible)
  {
    const auto nativeEdge = SnapshotActivationExecution(providers);
    const auto nativeEdgeQualification = MakeActivationReceiverQualification(nativeEdge);
    if (QualifyActivationExecutionSnapshot(nativeEdge, preparation) !=
            WaylandActivationReceiverStatus::READY ||
        !SameActivationReceiverQualification(firstQualification, nativeEdgeQualification) ||
        !hooks.nativeEdgeEligible(nativeEdgeQualification))
    {
      ticketTracker.Revoke();
      // BeginMutation reserves the ticket immediately before the native edge,
      // but it does not itself perform a physical mutation. A supersession
      // that wins this final revalidation therefore remains an exact
      // pre-mutation abort for candidate activations as well as restoration
      // operations. Complete(false) is reserved for a native call that was
      // actually invoked and reported failure.
      result.outcome = ticketTracker.AbortBeforeNative(result.ticketId).outcome;
      return result;
    }
  }

  result.nativeInvoked = true;
  result.nativeSucceeded = nativeMutation();
  result.outcome = ticketTracker.Complete(result.ticketId, result.nativeSucceeded).outcome;
  return result;
}

std::string_view KODI::WINDOWING::WAYLAND::WaylandActivationMutationOutcomeName(
    WaylandActivationMutationOutcome outcome)
{
  using namespace std::literals;
  switch (outcome)
  {
    case WaylandActivationMutationOutcome::CLAIMED:
      return "CLAIMED"sv;
    case WaylandActivationMutationOutcome::MUTATION_BEGUN:
      return "MUTATION_BEGUN"sv;
    case WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION:
      return "ABORTED_BEFORE_MUTATION"sv;
    case WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE:
      return "PHYSICALLY_COMPLETED_NON_AUTHORITATIVE"sv;
    case WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS:
      return "AUTHORITATIVE_SUCCESS"sv;
    case WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED:
      return "RESTORATION_SUCCEEDED"sv;
    case WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS:
      return "SDR_TRANSITION_PHYSICAL_SUCCESS"sv;
    case WaylandActivationMutationOutcome::MUTATION_FAILED:
      return "MUTATION_FAILED"sv;
    case WaylandActivationMutationOutcome::DUPLICATE:
      return "DUPLICATE"sv;
    case WaylandActivationMutationOutcome::STALE:
      return "STALE"sv;
    case WaylandActivationMutationOutcome::INVALID:
    default:
      return "INVALID"sv;
  }
}

std::string KODI::WINDOWING::WAYLAND::FormatWaylandActivationTicketDiagnostic(
    const WaylandActivationExecutionResult& execution,
    const std::optional<WaylandActivationMutationTicketSnapshot>& ticket,
    std::optional<WaylandActivationMutationOutcome> observedOutcome)
{
  const auto outcome = observedOutcome.value_or(execution.outcome);
  WaylandActivationReceiverQualification qualification;
  std::optional<WaylandActivationMutationOutcome> firstTerminal;
  if (ticket)
  {
    qualification = ticket->qualification;
    firstTerminal = ticket->terminalOutcome;
  }

  return fmt::format(
      "WAYLAND-ACTIVATION-TICKET ticket={} outcome={} firstTerminal={} firstReceiver={} "
      "secondReceiver={} nativeInvoked={} nativeSucceeded={} surfaceRequest={} imageRequest={} "
      "surface={} output={} binding={} resource={} epoch={} sequence={} timeline={} "
      "frameIndex={} frameGeneration={} renderer={} display={} settings={}",
      execution.ticketId, WaylandActivationMutationOutcomeName(outcome),
      firstTerminal ? WaylandActivationMutationOutcomeName(*firstTerminal) : "NONE",
      static_cast<int>(execution.firstQualification), static_cast<int>(execution.secondQualification),
      execution.nativeInvoked, execution.nativeSucceeded,
      qualification.surfaceMailboxRequestGeneration,
      qualification.imageDescriptionMailboxRequestGeneration,
      qualification.surfaceLifetimeToken, qualification.outputLifetimeGeneration,
      qualification.bindingGeneration, qualification.preparedResourceGeneration,
      qualification.authorization.identity.epoch, qualification.authorization.identity.sequence,
      qualification.authorization.identity.timelineGeneration, qualification.authorization.handle.index,
      qualification.authorization.handle.generation, qualification.authorization.rendererGeneration,
      qualification.authorization.displayGeneration, qualification.authorization.settingsGeneration);
}

void KODI::WINDOWING::WAYLAND::RevokeWaylandActivationExecution(
    CWaylandCurrentActivationAuthorizationState& authorizationState,
    CWaylandActivationMutationTicketTracker& ticketTracker)
{
  authorizationState.Clear();
  ticketTracker.Revoke();
}

bool KODI::WINDOWING::WAYLAND::IsWaylandActivationAuthoritativeSuccess(
    const WaylandActivationExecutionResult& execution)
{
  return execution.outcome == WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS;
}

WaylandColorOutputSignalAction KODI::WINDOWING::WAYLAND::ClassifyWaylandColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output)
{
  switch (output.encoding)
  {
    case KODI::VIDEO::OutputEncoding::SDR_BT709:
      return WaylandColorOutputSignalAction::SDR_UNSET;
    case KODI::VIDEO::OutputEncoding::PQ_BT2020:
    case KODI::VIDEO::OutputEncoding::HLG_BT2020:
      return WaylandColorOutputSignalAction::POLICY_HDR_ACKNOWLEDGE;
    default:
      return WaylandColorOutputSignalAction::REJECT;
  }
}

bool CWaylandCurrentActivationAuthorizationState::Publish(
    const KODI::VIDEO::OutputPresentationAuthorization& authorization)
{
  if (!authorization.IsValid())
    return false;
  std::scoped_lock lock(m_mutex);
  m_current = authorization;
  return true;
}

void CWaylandCurrentActivationAuthorizationState::Clear()
{
  std::scoped_lock lock(m_mutex);
  m_current.reset();
}

std::optional<KODI::VIDEO::OutputPresentationAuthorization>
CWaylandCurrentActivationAuthorizationState::GetSnapshot() const
{
  std::scoped_lock lock(m_mutex);
  return m_current;
}

void KODI::WINDOWING::WAYLAND::InstallWaylandImageDescriptionActivationRouter(
    const std::shared_ptr<CWaylandImageDescriptionPreparationPlatform>& platform,
    const std::shared_ptr<CWaylandImageDescriptionPreparationOwner>& owner,
    const std::shared_ptr<CWaylandActivationMailboxAuthorityTarget>& surfaceMailbox,
    const std::shared_ptr<CWaylandActivationMailboxAuthorityTarget>& imageDescriptionMailbox,
    const std::shared_ptr<CWaylandCurrentActivationAuthorizationState>& authorizationState,
    std::function<WaylandCurrentOutputCapabilityQuerySnapshot()> outputSnapshotProvider,
    std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator)
{
  if (!platform)
    return;

  platform->SetReadyActivationRouter(
      [owner, surfaceMailbox, imageDescriptionMailbox, authorizationState, coordinator,
       outputSnapshotProvider](
          const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
          uint64_t preparedResourceGeneration,
          uint64_t eventBindingGeneration,
          uint64_t eventSurfaceLifetimeToken)
      {
        if (!owner || !surfaceMailbox || !imageDescriptionMailbox || !authorizationState ||
            !outputSnapshotProvider)
          return;

        const auto ownerSnapshot = owner->GetSnapshot();
        const auto output = outputSnapshotProvider();
        if (ownerSnapshot.bindingGeneration == 0 || ownerSnapshot.surfaceLifetimeToken == 0 ||
            ownerSnapshot.bindingGeneration != eventBindingGeneration ||
            ownerSnapshot.surfaceLifetimeToken != eventSurfaceLifetimeToken ||
            output.outputLifetimeGeneration == 0 || ownerSnapshot.shutdownPending ||
            ownerSnapshot.shutdownComplete)
        {
          return;
        }

        const auto result = CWaylandActivationMailboxAuthorityTarget::SubmitPair(
            *surfaceMailbox, *imageDescriptionMailbox, command.authorization,
            ownerSnapshot.surfaceLifetimeToken, output.outputLifetimeGeneration,
            ownerSnapshot.bindingGeneration, preparedResourceGeneration);
        if (result == WaylandActivationMailboxSubmissionStatus::ACCEPTED)
        {
          if (coordinator)
            static_cast<void>(coordinator->RecordReadyPhysicalPreparation(command,
                                                                            preparedResourceGeneration));
          static_cast<void>(authorizationState->Publish(command.authorization));
        }
        const auto surfaceSnapshot = surfaceMailbox->GetMailboxSnapshot();
        const auto imageDescriptionSnapshot = imageDescriptionMailbox->GetMailboxSnapshot();

        CLog::LogF(LOGDEBUG,
                   "WAYLAND-ACTIVATION-MAILBOX target=pair surfaceRequest={} imageRequest={} "
                   "resource={} surface={} output={} binding={} status={}",
                   surfaceSnapshot.lastMailboxRequestGeneration,
                   imageDescriptionSnapshot.lastMailboxRequestGeneration, preparedResourceGeneration,
                   ownerSnapshot.surfaceLifetimeToken, output.outputLifetimeGeneration,
                   ownerSnapshot.bindingGeneration, static_cast<int>(result));
      });

  platform->SetActiveEquivalentSuccessorRouter(
      [owner, surfaceMailbox, imageDescriptionMailbox, authorizationState, coordinator,
       outputSnapshotProvider = std::move(outputSnapshotProvider)](
          const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
          uint64_t preparedResourceGeneration)
      {
        if (!owner || !surfaceMailbox || !imageDescriptionMailbox || !authorizationState ||
            !coordinator || !outputSnapshotProvider || preparedResourceGeneration == 0)
        {
          return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
        }

        const auto ownerSnapshot = owner->GetSnapshot();
        const auto output = outputSnapshotProvider();
        if (ownerSnapshot.bindingGeneration == 0 || ownerSnapshot.surfaceLifetimeToken == 0 ||
            ownerSnapshot.shutdownPending || ownerSnapshot.shutdownComplete ||
            output.outputLifetimeGeneration == 0)
        {
          return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
        }

        const auto admission = coordinator->ValidateEquivalentActiveSuccessor(command);
        if (admission == WaylandActiveOutputEquivalentSuccessorStatus::NOT_EQUIVALENT)
          return WaylandActiveEquivalentSuccessorRoutingStatus::NOT_EQUIVALENT;
        if (admission != WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED)
          return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;

        // This changes only the exact logical mailbox pair. The resource is already attached and
        // remains coordinator-owned; no owner task or native image-description mutation occurs.
        if (CWaylandActivationMailboxAuthorityTarget::SubmitPair(
                *surfaceMailbox, *imageDescriptionMailbox, command.authorization,
                ownerSnapshot.surfaceLifetimeToken, output.outputLifetimeGeneration,
                ownerSnapshot.bindingGeneration,
                preparedResourceGeneration) != WaylandActivationMailboxSubmissionStatus::ACCEPTED ||
            !authorizationState->Publish(command.authorization))
        {
          return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
        }

        // Re-read the pair after publication. A logical-only successor may not advance a
        // coordinator-owned physical resource on the strength of the submit result alone:
        // either mailbox can have been superseded while the pair was being published.
        const auto surfaceSnapshot = surfaceMailbox->GetMailboxSnapshot();
        const auto imageDescriptionSnapshot = imageDescriptionMailbox->GetMailboxSnapshot();
        const auto currentAuthorization = authorizationState->GetSnapshot();
        if (!currentAuthorization || !surfaceSnapshot.currentRequest ||
            !imageDescriptionSnapshot.currentRequest)
        {
          return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
        }

        const auto qualification = WaylandActivationReceiverQualification{
            surfaceSnapshot.lastMailboxRequestGeneration,
            imageDescriptionSnapshot.lastMailboxRequestGeneration,
            ownerSnapshot.surfaceLifetimeToken,
            output.outputLifetimeGeneration,
            ownerSnapshot.bindingGeneration,
            *currentAuthorization,
            preparedResourceGeneration,
            false};
        if (ValidateActivationReceiver(*surfaceSnapshot.currentRequest,
                                       *imageDescriptionSnapshot.currentRequest,
                                       qualification) !=
            WaylandActivationReceiverStatus::READY)
        {
          return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
        }

        const auto logical = WaylandActivationReceiverLogicalQualification{
            qualification.surfaceMailboxRequestGeneration,
            qualification.imageDescriptionMailboxRequestGeneration,
            qualification.surfaceLifetimeToken, qualification.outputLifetimeGeneration,
            qualification.bindingGeneration, qualification.authorization, false};
        switch (coordinator->RequalifyEquivalentActiveSuccessor(command, logical))
        {
          case WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED:
            return WaylandActiveEquivalentSuccessorRoutingStatus::REQUALIFIED;
          case WaylandActiveOutputEquivalentSuccessorStatus::NOT_EQUIVALENT:
            return WaylandActiveEquivalentSuccessorRoutingStatus::NOT_EQUIVALENT;
          case WaylandActiveOutputEquivalentSuccessorStatus::STALE:
          case WaylandActiveOutputEquivalentSuccessorStatus::CLOSED:
          case WaylandActiveOutputEquivalentSuccessorStatus::INVALID:
            return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
        }
        return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
      });
}

WaylandActivationMailboxSubmissionStatus
KODI::WINDOWING::WAYLAND::SubmitWaylandSurfaceActivationMailbox(
    const std::shared_ptr<CWaylandImageDescriptionPreparationOwner>& owner,
    const std::shared_ptr<CWaylandActivationMailboxAuthorityTarget>& mailbox,
    const WaylandCurrentOutputCapabilityQuerySnapshot& output,
    const KODI::VIDEO::OutputPresentationAuthorization& authorization)
{
  if (!owner || !mailbox || !authorization.IsValid())
    return WaylandActivationMailboxSubmissionStatus::INVALID;

  const auto ownerSnapshot = owner->GetSnapshot();
  if (ownerSnapshot.bindingGeneration == 0 || ownerSnapshot.surfaceLifetimeToken == 0 ||
      ownerSnapshot.shutdownPending || ownerSnapshot.shutdownComplete)
  {
    return WaylandActivationMailboxSubmissionStatus::INVALID;
  }

  return mailbox->SubmitSurface(authorization, ownerSnapshot.surfaceLifetimeToken,
                                output.outputLifetimeGeneration, ownerSnapshot.bindingGeneration);
}

bool KODI::WINDOWING::WAYLAND::IsWaylandColorCapabilityLoss(
    const WaylandColorCapabilityPublication& previous,
    WaylandColorCapabilityUpdateStatus removalStatus)
{
  return removalStatus == WaylandColorCapabilityUpdateStatus::UPDATED &&
         previous.IsTrustworthy() &&
         previous.snapshot.status == WaylandColorCapabilityStatus::AVAILABLE &&
         previous.snapshot.supportsParametricImageDescription &&
         previous.snapshot.supportsPqTransfer &&
         previous.snapshot.supportsBt2020Primaries;
}

DisplayCapabilityQuery KODI::WINDOWING::WAYLAND::MakeWaylandDisplayCapabilityQuery(
    const WaylandColorCapabilityPublication& publication)
{
  if (!publication.IsTrustworthy())
  {
    if (publication.publicationStatus == WaylandColorCapabilityPublicationStatus::TERMINAL_FAULT)
      return {DisplayCapabilityQueryStatus::AUTHORITY_UNTRUSTWORTHY};
    if (publication.snapshot.status == WaylandColorCapabilityStatus::INCOMPLETE)
      return {DisplayCapabilityQueryStatus::DISCOVERY_INCOMPLETE};
    return {DisplayCapabilityQueryStatus::AUTHORITY_UNAVAILABLE};
  }

  switch (publication.snapshot.status)
  {
    case WaylandColorCapabilityStatus::UNAVAILABLE:
      // No colour-management-v1 binding exists, so this compositor cannot
      // provide the scoped modern output-capability contract.
      return {DisplayCapabilityQueryStatus::UNSUPPORTED};
    case WaylandColorCapabilityStatus::INCOMPLETE:
      return {DisplayCapabilityQueryStatus::DISCOVERY_INCOMPLETE};
    case WaylandColorCapabilityStatus::AVAILABLE:
      break;
  }

  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  if (publication.snapshot.supportsParametricImageDescription &&
      publication.snapshot.supportsBt2020Primaries)
  {
    if (publication.snapshot.supportsPqTransfer)
      query.capabilities.SetHDR10();

    if (publication.snapshot.advertisesHlgTransfer)
      query.capabilities.SetHLG();
  }
  return query;
}

CColorManager::CColorManager(CConnection& connection,
                             CapabilityLossHandler capabilityLossHandler,
                             OutputChangeHandler outputChangeHandler)
  : m_capabilityLossHandler(std::move(capabilityLossHandler)),
    m_outputChangeHandler(std::move(outputChangeHandler)),
    m_connection(connection)
{
  const auto revokeCurrentActivationExecution = [this]()
  {
    RevokeWaylandActivationExecution(*m_currentActivationAuthorizationState,
                                     *m_activationMutationTicketTracker);
  };

  std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
      m_surfaceActivationMailboxAuthorityTarget)
      ->SetRevocationObserver(revokeCurrentActivationExecution);
  std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
      m_imageDescriptionActivationMailboxAuthorityTarget)
      ->SetRevocationObserver(revokeCurrentActivationExecution);

  m_preparationOwner = std::make_shared<CWaylandImageDescriptionPreparationOwner>();
  m_activeOutputTransactionCoordinator->SetCleanupOwnerIdentity(
      m_preparationOwner->GetSnapshot().ownerIdentity);
  m_preparationOwnerExecutor =
      std::make_shared<CWaylandImageDescriptionOwnerExecutorAdapter>();
  m_restorationSurfaceTarget =
      std::make_shared<CWaylandColorManagementSurfaceRestorationTarget>();
  m_preparationPlatform =
      CWaylandImageDescriptionPreparationPlatform::Create(m_preparationOwner);
  m_preparationPlatform->SetReadyProgressionWake(
      []
      {
        if (const auto messenger = CServiceBroker::GetAppMessenger())
          messenger->PostMsg(TMSG_OUTPUT_PREPARATION_READY);
      });
  m_preparationPlatform->SetPhysicalCandidateAdmission(
      [coordinator = m_activeOutputTransactionCoordinator](
          const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command)
      { return coordinator && coordinator->CanStartPhysicalCandidate(command); });
  InstallWaylandImageDescriptionActivationRouter(
      m_preparationPlatform, m_preparationOwner,
      std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
          m_surfaceActivationMailboxAuthorityTarget),
      std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
          m_imageDescriptionActivationMailboxAuthorityTarget),
      m_currentActivationAuthorizationState,
      [this]() { return GetCurrentOutputCapabilityQuerySnapshot(); },
      m_activeOutputTransactionCoordinator);

  m_registry = std::make_unique<CRegistry>(connection);
  m_registry->Request<wayland::color_manager_v1_t>(
      1, 1, [this](uint32_t name, wayland::proxy_t&& proxy)
      { OnColorManagerAdded(name, std::move(proxy)); },
      [this](uint32_t name) { OnColorManagerRemoved(name); });
  m_registry->Bind();

  if (!m_colorManager)
  {
    CLog::Log(LOGINFO, "Color management protocol not supported");
    return;
  }
}

CColorManager::CColorManager(CConnection& connection, TestHarnessTag) : m_connection(connection)
{
}

void CColorManager::OnColorManagerAdded(uint32_t name, wayland::proxy_t&& proxy)
{
  m_colorManager = wayland::color_manager_v1_t(proxy);

  const auto binding = m_callbackState->BeginDiscovery(name);
  const uint64_t bindingGeneration = binding.bindingGeneration;
  if (bindingGeneration != 0)
  {
    m_colorManagerGlobalName = name;
    m_colorManagerBindingGeneration = bindingGeneration;
    if (!m_preparationOwner->SetBindingGeneration(bindingGeneration))
    {
      CLog::Log(LOGERROR,
                "WAYLAND-PREPARATION binding generation {} has unresolved stale cleanup",
                bindingGeneration);
    }
  }

  m_preparationProtocolFactory = CreateWaylandImageDescriptionProtocolObjectFactory(
      m_colorManager, m_callbackState,
      [owner = std::weak_ptr<CWaylandImageDescriptionPreparationOwner>{m_preparationOwner}](
          const WaylandImageDescriptionPreparationRequest& request)
      {
        const auto locked = owner.lock();
        return locked && locked->ValidateRequest(request);
      },
      [this](const WaylandImageDescriptionPreparationSnapshot& preparation,
             WaylandImageDescriptionNativeAttachment nativeAttachment)
      {
        return AttachCurrentImageDescriptionOnOwnerThread(preparation, std::move(nativeAttachment));
      },
      [target = m_restorationSurfaceTarget](WaylandImageDescriptionNativeAttachment nativeAttachment)
      { return target && target->Attach(std::move(nativeAttachment)); });
  if (m_preparationProtocolFactory)
  {
    m_preparationBackend = std::make_unique<CWaylandImageDescriptionPreparationBackend>(
        m_preparationProtocolFactory);
    m_preparationFactory = std::make_unique<CWaylandImageDescriptionPreparationFactory>(
        *m_preparationBackend, m_preparationOwnerExecutor,
        m_preparationPlatform ? m_preparationPlatform->GetEventDispatcher() : nullptr);
    if (m_preparationPlatform)
      m_preparationPlatform->BindFactory(m_preparationFactory.get());
  }

  auto callbacks = CreateColorManagerCallbackBundle(
      m_callbackState, bindingGeneration,
      static_cast<uint32_t>(wayland::color_manager_v1_render_intent::perceptual));
  m_colorManager.on_supported_intent() = std::move(callbacks.supportedIntent);
  m_colorManager.on_supported_feature() = std::move(callbacks.supportedFeature);
  m_colorManager.on_supported_tf_named() = std::move(callbacks.supportedTransfer);
  m_colorManager.on_supported_primaries_named() = std::move(callbacks.supportedPrimaries);
  m_colorManager.on_done() = std::move(callbacks.done);
}

void CColorManager::OnColorManagerRemoved(uint32_t name)
{
  const uint64_t removedBindingGeneration = m_colorManagerBindingGeneration;
  const auto previous = m_callbackState->GetPublication();
  const auto status = m_callbackState->RemoveBinding(name, removedBindingGeneration);
  if (status == WaylandColorCapabilityUpdateStatus::UPDATED ||
      status == WaylandColorCapabilityUpdateStatus::UNCHANGED)
  {
    m_colorManagerGlobalName = 0;
    m_colorManagerBindingGeneration = 0;
  }

  if (m_preparationOwner &&
      !m_preparationOwner->ClearBindingGeneration(removedBindingGeneration))
  {
    CLog::Log(LOGERROR,
              "WAYLAND-PREPARATION binding removal has unresolved stale cleanup generation={}",
              removedBindingGeneration);
  }
  if (m_preparationPlatform)
    m_preparationPlatform->UnbindFactory(m_preparationFactory.get());
  m_preparationFactory.reset();
  m_preparationBackend.reset();
  m_preparationProtocolFactory.reset();
  // A shared queued restoration task may outlive this manager callback. Removing the binding
  // makes the native surface endpoint fail closed before the old color-manager proxy is released.
  if (m_restorationSurfaceTarget)
    m_restorationSurfaceTarget->ClearSurface();

  if (IsWaylandColorCapabilityLoss(previous, status) && m_capabilityLossHandler)
    m_capabilityLossHandler();
}

CColorManager::~CColorManager()
{
  if (m_preparationPlatform)
    m_preparationPlatform->SetReadyProgressionWake({});
  if (!PrepareForOwnerAdmissionClose())
  {
    // Destruction would invalidate the last owner able to reconcile accepted
    // Wayland owner-thread work. The public window-system teardown reports
    // this failure first; this terminal guard covers callers that incorrectly
    // ignore that result.
    CLog::Log(LOGFATAL,
              "WAYLAND-QUIESCENCE refusing color-manager destruction with unresolved output work");
    std::terminate();
  }
  // Owner work has quiesced: retire observational callbacks before releasing proxies.
  // Wayland dispatch and manager teardown must remain serialized on the owner thread.
  m_outputObservationLifetime.reset();
  m_outputImageDescriptionInfo = {};
  m_outputImageDescription = {};
  m_output = {};
  if (m_restorationSurfaceTarget)
    m_restorationSurfaceTarget->Close();
  UnsetSurface();
  if (m_preparationPlatform)
    m_preparationPlatform->UnbindFactory(m_preparationFactory.get());
  m_preparationFactory.reset();
  m_preparationBackend.reset();
  m_preparationProtocolFactory.reset();
  m_registry.reset();
  m_colorManager = {};
  if (m_colorManagerGlobalName != 0 && m_colorManagerBindingGeneration != 0)
    (void)m_callbackState->RemoveBinding(m_colorManagerGlobalName, m_colorManagerBindingGeneration);
  m_colorManagerGlobalName = 0;
  m_colorManagerBindingGeneration = 0;
  m_preparationPlatform.reset();
  m_preparationOwnerExecutor.reset();
  m_preparationOwner.reset();
  m_callbackState.reset();
}


// A single Wayland image-description information response. The compositor may
// provide either an ICC profile or parametric transfer/luminance facts; neither
// is by itself proof of the actual HDMI signal or permission to activate HDR.
bool CColorManager::QueryCurrentOutputImageDescription(uint64_t outputLifetimeGeneration)
{
  if (!m_output ||
      !m_currentOutputCapabilityQueryState->IsCurrentOutputLifetime(outputLifetimeGeneration))
    return false;

  const auto queryGeneration =
      m_currentOutputCapabilityQueryState->BeginQuery(outputLifetimeGeneration);
  if (!queryGeneration)
    return false;

  m_outputImageDescriptionInfo = {};
  m_outputImageDescription = m_output.get_image_description();
  if (!m_outputImageDescription)
  {
    static_cast<void>(m_currentOutputCapabilityQueryState->MarkFailed(
        outputLifetimeGeneration, *queryGeneration));
    if (m_capabilityLossHandler)
      m_capabilityLossHandler();
    return false;
  }

  const std::weak_ptr<int> observerLifetime = m_outputObservationLifetime;
  m_outputImageDescription.on_ready() =
      [this, observerLifetime, outputLifetimeGeneration, queryGeneration = *queryGeneration](uint32_t)
  {
    if (observerLifetime.expired())
      return;
    if (!m_currentOutputCapabilityQueryState->MarkReady(
            outputLifetimeGeneration, queryGeneration))
      return;
    CLog::Log(LOGDEBUG,
              "WAYLAND-OUTPUT-CAPABILITY query ready outputGeneration={} queryGeneration={}",
              outputLifetimeGeneration, queryGeneration);

    // READY says the image description is available, not which colour encoding
    // it describes. Read the standard Wayland information stream independently
    // of video colour policy, and publish the diagnostic only after DONE.
    m_outputImageDescriptionInfo = m_outputImageDescription.get_information();
    if (!m_outputImageDescriptionInfo)
    {
      CLog::Log(LOGWARNING,
                "WAYLAND-OUTPUT-ENCODING information unavailable outputGeneration={} queryGeneration={}",
                outputLifetimeGeneration, queryGeneration);
      return;
    }

    const auto facts = std::make_shared<WaylandCurrentOutputImageDescriptionFacts>();
    m_outputImageDescriptionInfo.on_primaries_named() =
        [facts](wayland::color_manager_v1_primaries value)
    {
      facts->namedPrimaries = true;
      facts->primaries = static_cast<uint32_t>(value);
    };
    m_outputImageDescriptionInfo.on_tf_named() =
        [facts](wayland::color_manager_v1_transfer_function value)
    {
      facts->namedTransfer = true;
      facts->transfer = static_cast<uint32_t>(value);
    };
    m_outputImageDescriptionInfo.on_tf_power() = [facts](uint32_t value)
    {
      facts->powerTransfer = true;
      facts->powerTimes10000 = value;
    };
    m_outputImageDescriptionInfo.on_luminances() =
        [facts](uint32_t minimum, uint32_t maximum, uint32_t reference)
    {
      facts->hasLuminances = true;
      facts->minLuminanceTimes10000 = minimum;
      facts->maxLuminance = maximum;
      facts->referenceLuminance = reference;
    };
    m_outputImageDescriptionInfo.on_target_luminance() =
        [facts](uint32_t minimum, uint32_t maximum)
    {
      facts->hasTargetLuminance = true;
      facts->targetMinimumLuminanceTimes10000 = minimum;
      facts->targetMaximumLuminance = maximum;
    };
    m_outputImageDescriptionInfo.on_icc_file() = [facts](int fd, uint32_t)
    {
      facts->icc = true;
      if (fd >= 0)
        close(fd);
    };
    const std::weak_ptr<CWaylandCurrentOutputCapabilityQueryState> queryState =
        m_currentOutputCapabilityQueryState;
    m_outputImageDescriptionInfo.on_done() =
        [queryState, facts, outputLifetimeGeneration, queryGeneration]
    {
      const auto state = queryState.lock();
      if (!state)
        return;
      const auto current = state->PublishCompletedObservation(
          outputLifetimeGeneration, queryGeneration, *facts);
      if (!current)
        return; // Superseded, retired or owner-released: no observation.

      // W3-B1-P2: observation notification only.
      // Does not grant output or policy authority.
      if (const auto port = CServiceBroker::GetAppPort())
        port->NotifyWorkAvailable(
            ApplicationWakeReason::OUTPUT_ENVIRONMENT,
            queryGeneration);

      CLog::Log(LOGDEBUG,
                "WAYLAND-OUTPUT-TARGET-LUMINANCE "
                "outputGlobal={} outputGeneration={} queryGeneration={} "
                "present={} minTimes10000={} maxNits={} "
                "primaryMaxNits={} referenceNits={}",
                current->outputGlobalName,
                current->outputLifetimeGeneration,
                current->queryGeneration,
                current->facts.hasTargetLuminance,
                current->facts.targetMinimumLuminanceTimes10000,
                current->facts.targetMaximumLuminance,
                current->facts.maxLuminance,
                current->facts.referenceLuminance);

      // W3-B1-P1 native qualification: verify stored observation
      // retrieval independently of the callback-local information.
      const auto stored = state->GetCompletedObservation();
      if (stored &&
          stored->outputGlobalName == current->outputGlobalName &&
          stored->outputLifetimeGeneration == outputLifetimeGeneration &&
          stored->queryGeneration == queryGeneration)
      {
        CLog::Log(LOGDEBUG,
                  "WAYLAND-OUTPUT-OBSERVATION-STORED outputGlobal={} "
                  "outputGeneration={} queryGeneration={} "
                  "transferNamed={} transfer={} primariesNamed={} primaries={} "
                  "maxNits={} referenceNits={}",
                  stored->outputGlobalName,
                  stored->outputLifetimeGeneration,
                  stored->queryGeneration,
                  stored->facts.namedTransfer,
                  stored->facts.transfer,
                  stored->facts.namedPrimaries,
                  stored->facts.primaries,
                  stored->facts.maxLuminance,
                  stored->facts.referenceLuminance);
      }
      else
      {
        CLog::Log(LOGWARNING,
                  "WAYLAND-OUTPUT-OBSERVATION-STORAGE-MISMATCH "
                  "outputGeneration={} queryGeneration={}",
                  outputLifetimeGeneration, queryGeneration);
      }

      CLog::Log(LOGDEBUG,
                "WAYLAND-OUTPUT-ENCODING observed outputGlobal={} outputGeneration={} "
                "queryGeneration={} icc={} transferNamed={} transfer={} transferPower={} "
                "powerTimes10000={} primariesNamed={} primaries={} luminances={} "
                "minTimes10000={} maxNits={} referenceNits={}",
                current->outputGlobalName, outputLifetimeGeneration, queryGeneration,
                facts->icc, facts->namedTransfer, facts->transfer, facts->powerTransfer,
                facts->powerTimes10000, facts->namedPrimaries, facts->primaries,
                facts->hasLuminances, facts->minLuminanceTimes10000,
                facts->maxLuminance, facts->referenceLuminance);
    };
  };

  m_outputImageDescription.on_failed() =
      [this, observerLifetime, outputLifetimeGeneration, queryGeneration = *queryGeneration](
          wayland::image_description_v1_cause, const std::string& message)
  {
    if (observerLifetime.expired())
      return;
    if (!m_currentOutputCapabilityQueryState->MarkFailed(
            outputLifetimeGeneration, queryGeneration))
      return;
    CLog::Log(LOGWARNING,
              "WAYLAND-OUTPUT-CAPABILITY query failed outputGeneration={} queryGeneration={} message={}",
              outputLifetimeGeneration, queryGeneration, message);
    if (m_capabilityLossHandler)
      m_capabilityLossHandler();
  };

  CLog::Log(LOGDEBUG,
            "WAYLAND-OUTPUT-CAPABILITY query issued outputGeneration={} queryGeneration={}",
            outputLifetimeGeneration, *queryGeneration);
  return true;
}

bool KODI::WINDOWING::WAYLAND::RouteWaylandCurrentOutputCapabilityQuery(
    CWaylandCurrentOutputCapabilityQueryState& state,
    uint32_t outputGlobalName,
    const WaylandCurrentOutputCapabilityProtocolActions& actions)
{
  if (outputGlobalName == 0 || !actions.bindCurrentOutput || !actions.queryCurrentOutput)
    return false;

  const auto lifetime = state.BeginOutput(outputGlobalName);
  if (!lifetime)
    return false;

  if (lifetime->changed && !actions.bindCurrentOutput(*lifetime))
    return false;

  return actions.queryCurrentOutput(lifetime->generation);
}

bool CColorManager::SetOutput(uint32_t outputGlobalName, const wayland::output_t& output)
{
  if (!m_colorManager || !output || outputGlobalName == 0)
    return false;

  WaylandCurrentOutputCapabilityProtocolActions actions;
  actions.bindCurrentOutput = [this, &output, outputGlobalName](
                                  const WaylandCurrentOutputCapabilityLifetimeResult& outputLifetime)
  {
    const uint64_t outputLifetimeGeneration = outputLifetime.generation;
    m_outputImageDescriptionInfo = {};
    m_outputImageDescription = {};
    m_output = m_colorManager.get_output(output);
    if (!m_output)
    {
      if (m_capabilityLossHandler)
        m_capabilityLossHandler();
      return false;
    }

    const std::weak_ptr<int> observerLifetime = m_outputObservationLifetime;
    m_output.on_image_description_changed() = [this, observerLifetime, outputLifetimeGeneration]
    {
      if (observerLifetime.expired())
        return;
      if (!m_currentOutputCapabilityQueryState->IsCurrentOutputLifetime(
              outputLifetimeGeneration))
        return;
      // The protocol notification means only that the compositor asks us to
      // re-query current output state. It is not itself proof that Kodi's
      // adapter/output environment changed: it can be caused by Kodi attaching
      // an equivalent image description for a newer frame. Output-adapter
      // revocation remains reserved for SetOutput/UnsetOutput lifetime changes.
      static_cast<void>(QueryCurrentOutputImageDescription(outputLifetimeGeneration));
    };

    // Binding the first wl_output establishes the output-capability lifetime;
    // it does not replace an already active physical output. Reporting it as
    // OUTPUT_ADAPTER_CHANGE can revoke the first prepared HDR activation
    // before its native mutation edge. A later output replacement, or
    // UnsetOutput, remains a real adapter/output invalidation.
    if (outputLifetime.replacesExistingOutput && m_outputChangeHandler)
      m_outputChangeHandler();

    CLog::Log(LOGDEBUG,
              "WAYLAND-OUTPUT-CAPABILITY current output changed global={} outputGeneration={}",
              outputGlobalName, outputLifetimeGeneration);
    return true;
  };
  actions.queryCurrentOutput = [this](uint64_t outputLifetimeGeneration)
  { return QueryCurrentOutputImageDescription(outputLifetimeGeneration); };

  return RouteWaylandCurrentOutputCapabilityQuery(
      *m_currentOutputCapabilityQueryState, outputGlobalName, actions);
}

bool CColorManager::UnsetOutput(uint32_t outputGlobalName)
{
  const auto previous = m_currentOutputCapabilityQueryState->GetSnapshot();
  // An output lifetime boundary ends every SDR reservation qualified against that exact output,
  // as a surface lifetime boundary does. Mutter replaces the output during a refresh change; the
  // output-change invalidation below requalifies the transition against its successor.
  if (previous.outputLifetimeGeneration != 0 &&
      (outputGlobalName == 0 || previous.outputGlobalName == outputGlobalName))
    TerminateVulkanOwnedSdrReservationForOutput(previous.outputLifetimeGeneration);
  m_currentActivationAuthorizationState->Clear();
  if (!m_currentOutputCapabilityQueryState->ClearOutput(outputGlobalName))
    return false;

  m_outputImageDescriptionInfo = {};
  m_outputImageDescription = {};
  m_output = {};
  CLog::Log(LOGDEBUG,
            "WAYLAND-OUTPUT-CAPABILITY current output retired global={} outputGeneration={}",
            previous.outputGlobalName, previous.outputLifetimeGeneration);
  if (m_outputChangeHandler)
    m_outputChangeHandler();
  return true;
}

WaylandCurrentOutputCapabilityQuerySnapshot
CColorManager::GetCurrentOutputCapabilityQuerySnapshot() const
{
  return m_currentOutputCapabilityQueryState->GetSnapshot();
}

std::optional<WaylandCurrentOutputImageDescriptionObservation>
CColorManager::GetCurrentOutputImageDescriptionObservation() const
{
  return m_currentOutputCapabilityQueryState->GetCompletedObservation();
}

void CColorManager::SetSurface(const wayland::surface_t& surface,
                               PresentationSurfaceIdentity surfaceIdentity,
                               PresentationDrawableGeneration drawable)
{
  UnsetSurface();
  if (!m_colorManager)
    return;

  m_colorManagementSurface = m_colorManager.get_surface(surface);
  if (!m_colorManagementSurface ||
      !m_preparationOwner->ResumeAfterOwnerAdmissionOpen() ||
      !m_preparationOwner->BeginSurfaceLifetime())
  {
    CLog::Log(LOGERROR, "WAYLAND-PREPARATION failed to establish surface lifetime");
    m_colorManagementSurface = {};
  }
  else if (m_restorationSurfaceTarget)
  {
    m_restorationSurfaceTarget->SetSurface(m_colorManagementSurface, surfaceIdentity, drawable);
  }
}

void CColorManager::UpdateSurfacePresentationTarget(
    PresentationSurfaceIdentity surfaceIdentity,
    PresentationDrawableGeneration drawable)
{
  if (m_restorationSurfaceTarget)
    m_restorationSurfaceTarget->UpdatePresentationTarget(surfaceIdentity, drawable);
}

bool CColorManager::SetCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& identity)
{
  return m_restorationSurfaceTarget &&
         m_restorationSurfaceTarget->SetCandidateAttachmentAuthority(identity);
}

bool CColorManager::ReplaceCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& previous,
    const WaylandCandidateImageDescriptionIdentity& successor)
{
  return m_restorationSurfaceTarget &&
         m_restorationSurfaceTarget->ReplaceCandidateAttachmentAuthority(previous, successor);
}

bool CColorManager::ClearCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& identity)
{
  return m_restorationSurfaceTarget &&
         m_restorationSurfaceTarget->ClearCandidateAttachmentAuthority(identity);
}

bool CColorManager::UnsetRuntimeSurfaceImageDescription(
    PresentationSurfaceIdentity surface,
    KODI::WINDOWING::PresentationDrawableGeneration drawable)
{
  return m_restorationSurfaceTarget && m_restorationSurfaceTarget->Unset(surface, drawable);
}

std::optional<std::pair<KODI::WINDOWING::PresentationSurfaceIdentity,
                        KODI::WINDOWING::PresentationDrawableGeneration>>
CColorManager::GetSurfacePresentationTarget() const
{
  return m_restorationSurfaceTarget ? m_restorationSurfaceTarget->GetPresentationTarget()
                                    : std::nullopt;
}

void CColorManager::UnsetSurface()
{
  const auto surface = GetSurfacePresentationTarget();
  UnsetSurfaceForIdentity(surface ? surface->first : PresentationSurfaceIdentity{});
}

void CColorManager::UnsetSurfaceForIdentity(PresentationSurfaceIdentity surface)
{
  // A Vulkan-owned SDR unset is settled only by PRESENTED feedback while its exact surface is
  // alive. Surface teardown is the other terminal boundary: once this surface lifetime is
  // removed, its buffered state and any feedback request for it can no longer authorize a
  // transition. Retire that exact reservation before clearing the endpoint. A reservation for a
  // different surface generation is deliberately left untouched.
  TerminateVulkanOwnedSdrReservationForSurface(surface);

  m_currentActivationAuthorizationState->Clear();
  if (m_restorationSurfaceTarget)
    m_restorationSurfaceTarget->ClearSurface();
  if (m_preparationOwner && !m_preparationOwner->EndSurfaceLifetime())
    CLog::Log(LOGERROR, "WAYLAND-PREPARATION surface retirement remains unresolved");

  if (m_colorManagementSurface)
    m_colorManagementSurface.unset_image_description();

  m_colorManagementSurface = {};
}

void CColorManager::TerminateVulkanOwnedSdrReservationForSurface(
    PresentationSurfaceIdentity surface)
{
  if (!surface.IsValid())
    return;
  TerminateVulkanOwnedSdrReservation(
      [surface](const WaylandSdrUnsetOutputQualification& desired)
      { return desired.surfaceIdentity == surface; },
      "surface", surface.generation);
}

void CColorManager::TerminateVulkanOwnedSdrReservationForOutput(uint64_t outputLifetimeGeneration)
{
  if (outputLifetimeGeneration == 0)
    return;
  TerminateVulkanOwnedSdrReservation(
      [outputLifetimeGeneration](const WaylandSdrUnsetOutputQualification& desired)
      { return desired.outputLifetimeGeneration == outputLifetimeGeneration; },
      "output", outputLifetimeGeneration);
}

void CColorManager::TerminateVulkanOwnedSdrReservation(
    const std::function<bool(const WaylandSdrUnsetOutputQualification&)>& boundaryOwns,
    const char* boundary, uint64_t boundaryGeneration)
{
  std::unique_lock lock(m_vulkanSdrTransitionMutex);
  if (!m_vulkanOwnedSdrTransition ||
      !boundaryOwns(m_vulkanOwnedSdrTransition->lease.qualification.desired))
    return;

  const auto lease = m_vulkanOwnedSdrTransition->lease;
  const auto command = lease.qualification.command;
  const uint64_t ticketId = m_vulkanOwnedSdrTransition->ticketId;

  // If the native unset was issued, or was in its synchronous native call when the boundary was
  // reached, close the already-begun mutation as failed. Neither surface destruction nor output
  // replacement is evidence that the output transition committed. For an unissued reservation
  // there is no ticket to complete.
  if (ticketId != 0)
  {
    const auto completion = m_activationMutationTicketTracker->Complete(ticketId, false);
    if (completion.outcome != WaylandActivationMutationOutcome::MUTATION_FAILED)
    {
      CLog::LogF(LOGERROR,
                 "WAYLAND-SDR-TRANSITION {} termination could not complete exact mutation "
                 "ticket={} {}={} outcome={}",
                 boundary, ticketId, boundary, boundaryGeneration,
                 static_cast<int>(completion.outcome));
      return;
    }
  }

  if (!m_activeOutputTransactionCoordinator->ReleaseSdrTransitionLease(lease))
  {
    CLog::LogF(LOGERROR,
               "WAYLAND-SDR-TRANSITION {} termination could not release exact lease "
               "{}={} mailbox={} qualification={}",
               boundary, boundary, boundaryGeneration, command.mailboxGeneration,
               command.qualificationGeneration);
    return;
  }

  m_vulkanOwnedSdrTransition.reset();
  CLog::Log(LOGINFO,
            "WAYLAND-SDR-TRANSITION result=RETIRED_AT_LIFETIME_BOUNDARY boundary={} "
            "generation={} mailbox={} qualification={} mutationBegun={}",
            boundary, boundaryGeneration, command.mailboxGeneration,
            command.qualificationGeneration, ticketId != 0);
  std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)> idleCompletion;
  {
    std::scoped_lock callbackLock(m_idleSdrCompletionMutex);
    idleCompletion = m_idleSdrCompletionHandler;
  }
  lock.unlock();

  if (command.authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
      idleCompletion)
    idleCompletion(command, false);
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetPreparingResourceAuthorityTarget() const
{
  return m_preparationOwner;
}

WaylandActivationMailboxSubmissionStatus CColorManager::SubmitSurfaceActivationMailbox(
    const KODI::VIDEO::OutputPresentationAuthorization& authorization)
{
  const auto mailbox = std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
      m_surfaceActivationMailboxAuthorityTarget);
  const auto output = GetCurrentOutputCapabilityQuerySnapshot();
  const auto result =
      SubmitWaylandSurfaceActivationMailbox(m_preparationOwner, mailbox, output, authorization);
  if (result == WaylandActivationMailboxSubmissionStatus::ACCEPTED)
    static_cast<void>(m_currentActivationAuthorizationState->Publish(authorization));
  const auto snapshot = mailbox ? mailbox->GetMailboxSnapshot() : WaylandActivationMailboxSnapshot{};

  CLog::LogF(LOGDEBUG,
             "WAYLAND-ACTIVATION-MAILBOX target=surface request={} surface={} output={} status={}",
             snapshot.lastMailboxRequestGeneration,
             snapshot.currentRequest ? snapshot.currentRequest->surfaceLifetimeToken : 0,
             snapshot.currentRequest ? snapshot.currentRequest->outputLifetimeGeneration : 0,
             static_cast<int>(result));
  return result;
}

KODI::WINDOWING::WAYLAND::WaylandQualifiedSurfaceTransitionHandoffResult
KODI::WINDOWING::WAYLAND::ExecuteWaylandQualifiedSurfaceTransitionHandoff(
    std::mutex& commandMutex,
    const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator>& coordinator,
    QualifiedOutputSurfaceTransitionHandler& registeredHandler,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  using Status = KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;
  const auto statusFromEligibility = [](WaylandPendingOutputSuccessorStatus status)
  {
    switch (status)
    {
      case WaylandPendingOutputSuccessorStatus::ACCEPTED:
        return Status::ACCEPTED;
      case WaylandPendingOutputSuccessorStatus::DUPLICATE:
        return Status::DUPLICATE;
      case WaylandPendingOutputSuccessorStatus::STALE:
        return Status::STALE;
      case WaylandPendingOutputSuccessorStatus::CLOSED:
        return Status::UNAVAILABLE;
      case WaylandPendingOutputSuccessorStatus::INVALID:
        return Status::INVALID;
    }
    return Status::INVALID;
  };
  if (!command.IsTransportValid() || !coordinator)
    return {Status::INVALID, false};

  std::unique_lock lock(commandMutex);
  const auto eligibility = coordinator->ValidatePendingOutputSuccessor(command);
  if (eligibility != WaylandPendingOutputSuccessorStatus::ACCEPTED)
    return {statusFromEligibility(eligibility), false};

  const auto physicalTransitionHandler = registeredHandler;
  lock.unlock();
  if (!physicalTransitionHandler)
    return {Status::ACCEPTED, true};

  const auto physicalResult = physicalTransitionHandler(command);
  switch (physicalResult)
  {
    case QualifiedOutputSurfaceTransitionStatus::PENDING:
      return {Status::PENDING, false};
    case QualifiedOutputSurfaceTransitionStatus::REJECTED:
      return {Status::REJECTED, false};
    case QualifiedOutputSurfaceTransitionStatus::STALE:
      return {Status::STALE, false};
    case QualifiedOutputSurfaceTransitionStatus::ACCEPTED:
      break;
  }

  lock.lock();
  const auto reconciledEligibility = coordinator->ValidatePendingOutputSuccessor(command);
  return reconciledEligibility == WaylandPendingOutputSuccessorStatus::ACCEPTED
             ? WaylandQualifiedSurfaceTransitionHandoffResult{Status::ACCEPTED, true}
             : WaylandQualifiedSurfaceTransitionHandoffResult{statusFromEligibility(reconciledEligibility),
                                                              false};
}

KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
CColorManager::SubmitCurrentOutputAuthorizationCommand(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    bool requireGuiParticipant)
{
  using KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;

  const auto logReturn = [&command](CurrentOutputAuthorizationCommandDeliveryStatus status,
                                    const char* reason)
  {
    CLog::Log(LOGINFO,
              "OUTPUT-SURFACE-SUCCESSOR state=HANDOFF_COLORMANAGER_RETURN status={} reason={} "
              "mailbox={} qualification={}",
              static_cast<int>(status), reason, command.mailboxGeneration,
              command.qualificationGeneration);
    return status;
  };

  // The exact command is delivered only after RenderManager made its presentation current and
  // the output-authority mailbox assigned its existing identity. The authorization-only API remains
  // for legacy consumers, but this modern path never reconstructs policy from a side channel.
  if (!command.IsTransportValid())
    return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::INVALID, "INVALID_COMMAND");

  const auto physical = ExecuteWaylandQualifiedSurfaceTransitionHandoff(
      m_currentOutputCommandMutex, m_activeOutputTransactionCoordinator,
      m_qualifiedOutputSurfaceTransitionHandler, command);
  if (!physical.continueCoordinatorAdmission)
    return logReturn(physical.status, "PHYSICAL_TRANSITION");

  // Re-acquire only for the coordinator mutation. SubmitPendingOutputSuccessor
  // independently validates currentness, so a command that won between the
  // external callback and this point becomes typed STALE rather than restoring
  // the old authority.
  std::unique_lock commandLock(m_currentOutputCommandMutex);
  const auto reconciledEligibility =
      m_activeOutputTransactionCoordinator->ValidatePendingOutputSuccessor(command);
  if (reconciledEligibility != WaylandPendingOutputSuccessorStatus::ACCEPTED)
  {
    const auto status =
        reconciledEligibility == WaylandPendingOutputSuccessorStatus::DUPLICATE
            ? CurrentOutputAuthorizationCommandDeliveryStatus::DUPLICATE
        : reconciledEligibility == WaylandPendingOutputSuccessorStatus::STALE
            ? CurrentOutputAuthorizationCommandDeliveryStatus::STALE
        : reconciledEligibility == WaylandPendingOutputSuccessorStatus::CLOSED
            ? CurrentOutputAuthorizationCommandDeliveryStatus::UNAVAILABLE
            : CurrentOutputAuthorizationCommandDeliveryStatus::INVALID;
    return logReturn(status, "COORDINATOR_RECONCILE");
  }

  const auto successorKind = ClassifyWaylandPendingOutputSuccessor(command);
  // HDR_IMAGE_DESCRIPTION activation remains unarmed until the authoritative READY router can
  // install both exact activation requests together. SDR_UNSET remains surface-only.
  if (successorKind == WaylandPendingOutputSuccessorKind::SDR_UNSET)
  {
    const auto activation = SubmitSurfaceActivationMailbox(command.authorization);
    if (activation != WaylandActivationMailboxSubmissionStatus::ACCEPTED)
      return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::REJECTED,
                       "SDR_SURFACE_ACTIVATION");
  }

  const auto status = m_activeOutputTransactionCoordinator->SubmitPendingOutputSuccessor(
      command, requireGuiParticipant);
  switch (status)
  {
    case WaylandPendingOutputSuccessorStatus::ACCEPTED:
      // The coordinator owns exact command currentness. Schedule only after the handoff mutex is
      // released so the owner-task path cannot participate in command-delivery lock ordering.
      commandLock.unlock();
      if (successorKind == WaylandPendingOutputSuccessorKind::SDR_UNSET)
      {
        ScheduleQualifiedSdrTransition(command);
      }
      return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED,
                       "COORDINATOR_SUBMIT");
    case WaylandPendingOutputSuccessorStatus::DUPLICATE:
      return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::DUPLICATE,
                       "COORDINATOR_SUBMIT");
    case WaylandPendingOutputSuccessorStatus::STALE:
      return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::STALE,
                       "COORDINATOR_SUBMIT");
    case WaylandPendingOutputSuccessorStatus::CLOSED:
      return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::UNAVAILABLE,
                       "COORDINATOR_SUBMIT");
    case WaylandPendingOutputSuccessorStatus::INVALID:
      return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::INVALID,
                       "COORDINATOR_SUBMIT");
  }
  return logReturn(CurrentOutputAuthorizationCommandDeliveryStatus::INVALID, "UNREACHABLE");
}

bool CColorManager::RetainIdleSdrRecovery(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    uint64_t replacementQualification)
{
  return m_idleSdrRecovery.Retain(command, replacementQualification);
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CColorManager::PeekIdleSdrRecovery(uint64_t& qualification)
{
  const auto item = m_idleSdrRecovery.Peek();
  qualification = item ? item->qualification : 0;
  return item ? std::optional{item->command} : std::nullopt;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CColorManager::TakeIdleSdrRecovery(uint64_t currentQualification)
{
  const auto item = m_idleSdrRecovery.Peek();
  if (!item || currentQualification == 0 || item->qualification != currentQualification)
    return std::nullopt;
  return m_idleSdrRecovery.Take(*item);
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CColorManager::TakeIdleSdrRecovery(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& expected,
    uint64_t currentQualification)
{
  return m_idleSdrRecovery.Take({expected, currentQualification});
}

WaylandPendingOutputSuccessorStatus CColorManager::ValidateIdleSdrRecovery(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  return m_activeOutputTransactionCoordinator
             ? m_activeOutputTransactionCoordinator->ValidatePendingOutputSuccessor(command)
             : WaylandPendingOutputSuccessorStatus::CLOSED;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
CColorManager::ServiceIdleSdrRecovery(const IdleSdrRecoverySubmitter& submitter)
{
  return ServiceWaylandIdleSdrRecoveryState(
      m_idleSdrRecovery,
      [this](const auto& command) { return ValidateIdleSdrRecovery(command); }, submitter);
}

void CColorManager::SetQualifiedOutputSurfaceTransitionHandler(
    QualifiedOutputSurfaceTransitionHandler handler)
{
  std::scoped_lock lock(m_currentOutputCommandMutex);
  m_qualifiedOutputSurfaceTransitionHandler = std::move(handler);
}

void CColorManager::SetActiveOutputCommitHandler(ActiveOutputCommitHandler handler)
{
  std::scoped_lock lock(m_activeOutputCommitMutex);
  m_activeOutputCommitHandler = std::move(handler);
}

void CColorManager::SetCanonicalIdleSdrSuccessorCompletionHandler(
    std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)> handler)
{
  std::scoped_lock lock(m_idleSdrCompletionMutex);
  m_idleSdrCompletionHandler = std::move(handler);
}

KODI::VIDEO::GuiCompositeParticipantStatus CColorManager::SubmitGuiCompositePreparationRequest(
    const KODI::VIDEO::GuiCompositePreparationRequest& request)
{
  // The coordinator already owns the exact pending output authorization. This
  // is a logical request only: no Wayland or GL mutation, READY publication,
  // promotion lease, or physical resource identity is created here.
  return m_activeOutputTransactionCoordinator->RequestGuiCandidate(request);
}

KODI::VIDEO::GuiCompositeParticipantStatus CColorManager::ReportGuiCompositePreparation(
    const KODI::VIDEO::GuiCompositePreparationRequest& request,
    KODI::VIDEO::GuiCompositeBackendPreparationResult result,
    std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> resource)
{
  return m_activeOutputTransactionCoordinator->ReportGuiCandidatePreparation(request, result,
                                                                              std::move(resource));
}

std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
CColorManager::GetGuiCompositeParticipantSnapshot() const
{
  return m_activeOutputTransactionCoordinator->GetGuiParticipantSnapshot();
}

KODI::VIDEO::GuiCompositeParticipantStatus CColorManager::BeginGuiConsumerUse(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
    const KODI::VIDEO::PresentationTargetUseCorrelation& target)
{
  return m_activeOutputTransactionCoordinator->BeginGuiConsumerUse(resource, target);
}

KODI::VIDEO::GuiCompositeParticipantStatus CColorManager::EndGuiConsumerUse(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
    const KODI::VIDEO::PresentationTargetUseCorrelation& target)
{
  return m_activeOutputTransactionCoordinator->EndGuiConsumerUse(resource, target);
}

KODI::VIDEO::GuiCompositeParticipantStatus CColorManager::CompleteGuiCompositeRetirement(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
    KODI::VIDEO::GuiCompositeRetirementCompletion completion)
{
  return m_activeOutputTransactionCoordinator->CompleteGuiRetirement(resource, completion);
}

KODI::VIDEO::GuiCompositeParticipantStatus
CColorManager::MarkActiveGuiCompositePhysicalUnavailable(
    const KODI::VIDEO::GuiCompositeResourceIdentity& resource)
{
  return m_activeOutputTransactionCoordinator->MarkActiveGuiPhysicalUnavailable(resource);
}

KODI::VIDEO::GuiCompositeParticipantStatus CColorManager::RevokeGuiCompositeCandidate(
    const KODI::VIDEO::GuiCompositeParticipantCandidate& candidate)
{
  return m_activeOutputTransactionCoordinator->RevokeGuiCandidate(candidate);
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetSurfaceActivationMailboxAuthorityTarget() const
{
  return m_surfaceActivationMailboxAuthorityTarget;
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetImageDescriptionActivationMailboxAuthorityTarget() const
{
  return m_imageDescriptionActivationMailboxAuthorityTarget;
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetActiveOutputResourceAuthorityTarget() const
{
  return m_activeOutputResourceAuthorityTarget;
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetCleanupObligationReporterTarget() const
{
  return m_cleanupObligationReporterTarget;
}

std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
CColorManager::GetOutputImageDescriptionPreparationPlatform() const
{
  return m_preparationPlatform;
}

void CColorManager::ScheduleQualifiedLkgRestoration(
    const WaylandAuthoritativeActiveOutputIdentity& rejectedCandidate)
{
  const auto active = m_activeOutputTransactionCoordinator->GetSnapshot();
  const auto obligation = m_activeOutputTransactionCoordinator->GetRestorationObligation();
  if (!active || !active->IsValid() || !obligation ||
      !SameWaylandAuthoritativeActiveOutputIdentity(obligation->physicalCandidate,
                                                     rejectedCandidate) ||
      !SameWaylandAuthoritativeActiveOutputIdentity(obligation->priorActive, active->identity) ||
      !m_preparationOwnerExecutor || !m_restorationTaskBarrier)
  {
    return;
  }

  const auto operation = active->state == WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE
                             ? WaylandActivationMutationOperation::HDR_LKG_RESTORATION
                             : WaylandActivationMutationOperation::SDR_UNSET_RESTORATION;
  // A committed SDR authority realized by a Vulkan runtime's attached linear SDR description
  // cannot be restored by unset_image_description(): that would present the runtime's linear
  // pixels as nonlinear SDR. Its description belongs to the runtime candidate owner, not to
  // this restoration path. Leave the obligation unclaimed (fail closed, no native mutation).
  if (operation == WaylandActivationMutationOperation::SDR_UNSET_RESTORATION &&
      active->sdrPhysicalCompletion &&
      active->sdrPhysicalCompletion->surfaceRepresentation ==
          WaylandSdrSurfaceRepresentation::ATTACHED_LINEAR_SDR_DESCRIPTION)
  {
    CLog::Log(LOGERROR,
              "WAYLAND-SDR-RESTORATION result=UNSUPPORTED_LINEAR_SDR_PREDECESSOR surface={} "
              "drawable={}; restoration not attempted",
              active->sdrPhysicalCompletion->surface.generation,
              active->sdrPhysicalCompletion->drawable.value);
    return;
  }
  const WaylandOutputMutationQualification qualification{operation, active->identity};
  WaylandActiveOutputRestorationLease lease;
  if (m_activeOutputTransactionCoordinator->ClaimRestoration(qualification, lease) !=
      WaylandActiveOutputRestorationClaimStatus::CLAIMED)
  {
    return;
  }

  CWaylandImageDescriptionRestorationReference hdrReference;
  if (operation == WaylandActivationMutationOperation::HDR_LKG_RESTORATION)
  {
    const auto reference =
        m_activeOutputTransactionCoordinator->AcquireHdrRestorationReference(lease, qualification);
    if (!reference)
    {
      static_cast<void>(m_activeOutputTransactionCoordinator->ReleaseRestorationLease(lease));
      return;
    }
    hdrReference = *reference;
  }

  // The owner-thread task captures only shared coordinator/ticket/native-target state and the
  // immutable lease. It never captures CColorManager.
  const auto nativeMutation =
      operation == WaylandActivationMutationOperation::HDR_LKG_RESTORATION
          ? CWaylandActiveOutputPreNativeRestorationTaskBarrier::NativeMutationHook{
                [reference = std::move(hdrReference)]() mutable
                { return reference.IsValid() && reference.RestoreOnOwnerThread(); }}
          : CWaylandActiveOutputPreNativeRestorationTaskBarrier::NativeMutationHook{
                [target = m_restorationSurfaceTarget]() { return target && target->Unset(); }};
  const auto candidateGeneration = rejectedCandidate.GetPreparedResourceGeneration();
  const auto surfaceMailbox = std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
      m_surfaceActivationMailboxAuthorityTarget);
  const auto currentQualification =
      [qualification, surfaceMailbox, owner = m_preparationOwner,
       outputState = m_currentOutputCapabilityQueryState,
       authorizationState = m_currentActivationAuthorizationState]()
      {
        if (!surfaceMailbox || !owner || !outputState || !authorizationState)
          return WaylandOutputMutationQualification{};
        const auto surface = surfaceMailbox->GetMailboxSnapshot();
        const auto ownerSnapshot = owner->GetSnapshot();
        const auto output = outputState->GetSnapshot();
        const auto authorization = authorizationState->GetSnapshot();
        const auto& identity = qualification.activeIdentity;
        if (!surface.currentRequest || !authorization ||
            surface.lastMailboxRequestGeneration != identity.surfaceMailboxRequestGeneration ||
            ownerSnapshot.surfaceLifetimeToken != identity.surfaceLifetimeToken ||
            ownerSnapshot.bindingGeneration != identity.bindingGeneration ||
            output.outputLifetimeGeneration != identity.outputLifetimeGeneration ||
            !SameActivationAuthorization(*authorization, identity.authorization))
        {
          return WaylandOutputMutationQualification{};
        }
        return qualification;
      };
  const auto terminal =
      CWaylandActiveOutputPreNativeRestorationTaskBarrier::RestorationTerminalHook{
          [owner = std::weak_ptr<CWaylandImageDescriptionPreparationOwner>{m_preparationOwner},
           candidateGeneration](WaylandActivationMutationOutcome outcome)
          {
            if (outcome != WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED)
              return;
            if (const auto locked = owner.lock())
              static_cast<void>(locked->RetireExactPreparation(candidateGeneration));
          }};
  const auto status = m_restorationTaskBarrier->EnqueueNative(
      m_preparationOwnerExecutor, m_activeOutputTransactionCoordinator,
      m_activationMutationTicketTracker, lease, std::move(currentQualification),
      std::move(nativeMutation), terminal);
  if (status != WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED)
  {
    CLog::LogF(LOGWARNING, "WAYLAND-RESTORATION owner-task admission failed status={}",
               static_cast<int>(status));
  }
}

void CColorManager::ScheduleQualifiedSdrTransition(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  if (ClassifyWaylandPendingOutputSuccessor(command) !=
          WaylandPendingOutputSuccessorKind::SDR_UNSET ||
      !m_preparationOwnerExecutor || !m_restorationTaskBarrier || !m_restorationSurfaceTarget)
  {
    if (ClassifyWaylandPendingOutputSuccessor(command) ==
        WaylandPendingOutputSuccessorKind::SDR_UNSET)
      KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=EXECUTOR_MISSING owner={} mailbox={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration);
    return;
  }

  {
    std::scoped_lock lock(m_vulkanSdrTransitionMutex);
    if (m_vulkanRuntimeOwnsSurfaceTransaction && m_vulkanOwnedSdrTransition)
    {
      const auto& prior = m_vulkanOwnedSdrTransition->lease.qualification.command;
      const bool sameCommand =
          prior.mailboxGeneration == command.mailboxGeneration &&
          prior.qualificationGeneration == command.qualificationGeneration &&
          SameActivationAuthorization(prior.authorization, command.authorization);
      if (sameCommand)
      {
        KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=SAME_COMMAND owner={} mailbox={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration);
        return;
      }
      // A not-yet-issued reservation has no native side effect and can be retired exactly.
      // Once unset is marshalled, retain the obligation until its associated SDR present is
      // reconciled; replacing it here would orphan double-buffered Wayland state.
      if (m_vulkanOwnedSdrTransition->unsetInProgress ||
          m_vulkanOwnedSdrTransition->unsetIssued)
      {
        KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=ISSUED_RESERVATION_RETAINED owner={} mailbox={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration);
        return;
      }
      static_cast<void>(m_activeOutputTransactionCoordinator->ReleaseSdrTransitionLease(
          m_vulkanOwnedSdrTransition->lease));
      m_vulkanOwnedSdrTransition.reset();
    }
  }

  const auto surfaceMailbox = std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
      m_surfaceActivationMailboxAuthorityTarget);
  if (!surfaceMailbox || !m_preparationOwner || !m_currentOutputCapabilityQueryState ||
      !m_currentActivationAuthorizationState)
  {
    KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=DEPENDENCY_MISSING owner={} mailbox={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration);
    return;
  }

  const auto surface = surfaceMailbox->GetMailboxSnapshot();
  const auto owner = m_preparationOwner->GetSnapshot();
  const auto output = m_currentOutputCapabilityQueryState->GetSnapshot();
  const auto authorization = m_currentActivationAuthorizationState->GetSnapshot();
  const auto presentationTarget = GetSurfacePresentationTarget();
  if (!surface.currentRequest || !authorization ||
      !presentationTarget ||
      !SameActivationAuthorization(*authorization, command.authorization) ||
      !SameActivationAuthorization(surface.currentRequest->authorization, command.authorization) ||
      surface.currentRequest->mailboxRequestGeneration != surface.lastMailboxRequestGeneration ||
      owner.surfaceLifetimeToken != surface.currentRequest->surfaceLifetimeToken ||
      owner.bindingGeneration != surface.currentRequest->bindingGeneration ||
      output.outputLifetimeGeneration != surface.currentRequest->outputLifetimeGeneration)
  {
    KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=QUALIFICATION_MISMATCH owner={} mailbox={} surfaceRequest={} authorization={} target={} authMatch={} mailboxAuthMatch={} mailboxCurrent={} lifetime={} binding={} outputLifetime={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration,
              surface.currentRequest.has_value(), authorization.has_value(),
              presentationTarget.has_value(),
              authorization && SameActivationAuthorization(*authorization, command.authorization),
              surface.currentRequest &&
                  SameActivationAuthorization(surface.currentRequest->authorization,
                                              command.authorization),
              surface.currentRequest &&
                  surface.currentRequest->mailboxRequestGeneration ==
                      surface.lastMailboxRequestGeneration,
              surface.currentRequest &&
                  owner.surfaceLifetimeToken == surface.currentRequest->surfaceLifetimeToken,
              surface.currentRequest &&
                  owner.bindingGeneration == surface.currentRequest->bindingGeneration,
              surface.currentRequest &&
                  output.outputLifetimeGeneration ==
                      surface.currentRequest->outputLifetimeGeneration);
    return;
  }

  const WaylandSdrUnsetOutputQualification desired{
      surface.currentRequest->mailboxRequestGeneration, owner.surfaceLifetimeToken,
      output.outputLifetimeGeneration, owner.bindingGeneration, presentationTarget->first,
      presentationTarget->second, command.authorization, false};
  const auto active = m_activeOutputTransactionCoordinator->GetSnapshot();
  WaylandSdrTransitionPredecessor predecessor;
  if (!active)
  {
    predecessor.kind = WaylandSdrTransitionPredecessorKind::ABSENT;
  }
  else if (active->identity.IsImageDescription())
  {
    predecessor = {WaylandSdrTransitionPredecessorKind::HDR_ACTIVE, active->identity};
  }
  else if (active->identity.IsSdrUnset())
  {
    predecessor = {WaylandSdrTransitionPredecessorKind::SDR_ACTIVE, active->identity};
  }
  else
  {
    KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=PREDECESSOR_UNKNOWN owner={} mailbox={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration);
    return;
  }

  const WaylandSdrTransitionQualification qualification{command, desired, predecessor};
  WaylandSdrTransitionLease lease;
  const auto reserveStatus =
      m_activeOutputTransactionCoordinator->ReserveSdrTransition(qualification, lease);
  if (reserveStatus != WaylandSdrTransitionReservationStatus::RESERVED)
  {
    KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=RESERVE_REJECTED owner={} mailbox={} status={} predecessor={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration,
              static_cast<int>(reserveStatus), static_cast<int>(predecessor.kind));
    return;
  }

  // All delayed dependencies are shared state. The endpoint keeps the private Wayland proxy
  // encapsulated and becomes inert before teardown drains this barrier.
  const auto currentQualification =
      [qualification, surfaceMailbox, ownerState = m_preparationOwner,
       outputState = m_currentOutputCapabilityQueryState,
       authorizationState = m_currentActivationAuthorizationState,
       restorationTarget = m_restorationSurfaceTarget]()
      {
        if (!surfaceMailbox || !ownerState || !outputState || !authorizationState ||
            !restorationTarget)
          return WaylandSdrTransitionQualification{};
        const auto surfaceSnapshot = surfaceMailbox->GetMailboxSnapshot();
        const auto ownerSnapshot = ownerState->GetSnapshot();
        const auto outputSnapshot = outputState->GetSnapshot();
        const auto currentAuthorization = authorizationState->GetSnapshot();
        const auto currentPresentationTarget = restorationTarget->GetPresentationTarget();
        const auto& desiredIdentity = qualification.desired;
        const char* mismatch =
            !surfaceSnapshot.currentRequest ? "SURFACE_REQUEST_ABSENT"
            : !currentAuthorization ? "AUTHORIZATION_ABSENT"
            : !currentPresentationTarget ? "PRESENTATION_TARGET_ABSENT"
            : surfaceSnapshot.lastMailboxRequestGeneration !=
                      desiredIdentity.surfaceMailboxRequestGeneration
                ? "SURFACE_MAILBOX_GENERATION"
            : ownerSnapshot.surfaceLifetimeToken != desiredIdentity.surfaceLifetimeToken
                ? "SURFACE_LIFETIME"
            : ownerSnapshot.bindingGeneration != desiredIdentity.bindingGeneration
                ? "BINDING_GENERATION"
            : outputSnapshot.outputLifetimeGeneration != desiredIdentity.outputLifetimeGeneration
                ? "OUTPUT_LIFETIME"
            : currentPresentationTarget->first != desiredIdentity.surfaceIdentity
                ? "PRESENTATION_SURFACE"
            : currentPresentationTarget->second != desiredIdentity.drawable
                ? "PRESENTATION_DRAWABLE"
            : !SameActivationAuthorization(*currentAuthorization, desiredIdentity.authorization)
                ? "CURRENT_AUTHORIZATION"
            : !SameActivationAuthorization(surfaceSnapshot.currentRequest->authorization,
                                           desiredIdentity.authorization)
                ? "REQUEST_AUTHORIZATION"
                : nullptr;
        if (mismatch)
        {
          g_lastSdrCurrentQualificationMismatch.store(mismatch);
          return WaylandSdrTransitionQualification{};
        }
        return qualification;
      };
  {
    std::scoped_lock lock(m_vulkanSdrTransitionMutex);
    if (m_vulkanRuntimeOwnsSurfaceTransaction)
    {
      m_vulkanOwnedSdrTransition = VulkanOwnedSdrTransition{
          lease, currentQualification, 0, false, false, std::nullopt};
      KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO, "WAYLAND-SDR-RESERVATION-PROBE result=RESERVED_VULKAN_OWNED owner={} mailbox={} surface={} predecessor={}", static_cast<int>(command.authorization.owner), command.mailboxGeneration,
                desired.surfaceIdentity.generation, static_cast<int>(predecessor.kind));
      return;
    }
  }
  std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)>
      idleCompletionHandler;
  ActiveOutputCommitHandler activeOutputCommitHandler;
  {
    std::scoped_lock lock(m_idleSdrCompletionMutex);
    idleCompletionHandler = m_idleSdrCompletionHandler;
  }
  {
    std::scoped_lock lock(m_activeOutputCommitMutex);
    activeOutputCommitHandler = m_activeOutputCommitHandler;
  }
  const bool isCanonicalIdleSuccessor =
      command.authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL;
  const auto terminal = CWaylandActiveOutputPreNativeRestorationTaskBarrier::SdrTransitionTerminalHook{
      [coordinator = m_activeOutputTransactionCoordinator, command, idleCompletionHandler,
       activeOutputCommitHandler,
       isCanonicalIdleSuccessor](
          uint64_t ticketId, WaylandActivationMutationOutcome outcome,
          WaylandSdrTransitionCommitResult commit)
      {
        CLog::LogF(LOGDEBUG,
                   "WAYLAND-SDR-TRANSITION ticket={} outcome={} commit={} mailbox={} qualification={}",
                   ticketId, WaylandActivationMutationOutcomeName(outcome),
                   static_cast<int>(commit.status), command.mailboxGeneration,
                   command.qualificationGeneration);
        if (coordinator && commit.status == WaylandSdrTransitionCommitStatus::COMMITTED &&
            commit.retirementAttemptRequired)
        {
          static_cast<void>(coordinator->RetryPendingRetirements());
        }
        if (commit.status == WaylandSdrTransitionCommitStatus::COMMITTED &&
            activeOutputCommitHandler)
        {
          activeOutputCommitHandler(command.authorization);
        }
        if (isCanonicalIdleSuccessor && idleCompletionHandler)
        {
          const bool physicalCommitted =
              outcome == WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS &&
              commit.status == WaylandSdrTransitionCommitStatus::COMMITTED;
          CLog::LogF(LOGINFO,
                     "OUTPUT-IDLE-SDR-SUCCESSOR state={} mailbox={} qualification={} ticket={}",
                     physicalCommitted ? "PHYSICAL_COMPLETE" : "FAILED", command.mailboxGeneration,
                     command.qualificationGeneration, ticketId);
          idleCompletionHandler(command, physicalCommitted);
        }
      }};
  const auto status = m_restorationTaskBarrier->EnqueueNativeSdrTransition(
      m_preparationOwnerExecutor, m_activeOutputTransactionCoordinator,
      m_activationMutationTicketTracker, lease, std::move(currentQualification),
      [target = m_restorationSurfaceTarget]() { return target && target->Unset(); }, std::move(terminal));
  if (status != WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED)
  {
    static_cast<void>(m_activeOutputTransactionCoordinator->ReleaseSdrTransitionLease(lease));
    CLog::LogF(LOGWARNING, "WAYLAND-SDR-TRANSITION owner-task admission failed status={}",
               static_cast<int>(status));
  }
}

bool CColorManager::AttachCurrentImageDescriptionOnOwnerThread(
    const WaylandImageDescriptionPreparationSnapshot& preparation,
    WaylandImageDescriptionNativeAttachment nativeAttachment)
{
  if (!nativeAttachment || !m_preparationOwner || !m_colorManagementSurface)
    return false;

  const auto surfaceMailbox = std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
      m_surfaceActivationMailboxAuthorityTarget);
  const auto imageMailbox = std::static_pointer_cast<CWaylandActivationMailboxAuthorityTarget>(
      m_imageDescriptionActivationMailboxAuthorityTarget);
  if (!surfaceMailbox || !imageMailbox)
    return false;

  constexpr auto renderIntent = wayland::color_manager_v1_render_intent::perceptual;
  if (!m_callbackState ||
      !m_callbackState->IsIntentSupported(static_cast<uint32_t>(renderIntent)))
  {
    return false;
  }

  WaylandActivationExecutionProviders providers{
      [surfaceMailbox]() { return surfaceMailbox->GetMailboxSnapshot(); },
      [imageMailbox]() { return imageMailbox->GetMailboxSnapshot(); },
      [owner = m_preparationOwner]() { return owner->GetSnapshot(); },
      [this]() { return GetCurrentOutputCapabilityQuerySnapshot(); },
      [authorizationState = m_currentActivationAuthorizationState]()
      { return authorizationState->GetSnapshot(); },
  };

  const auto candidateExecution = SnapshotActivationExecution(providers);
  const auto candidateQualification = MakeActivationReceiverQualification(candidateExecution);
  const auto candidateIdentity =
      MakeWaylandAuthoritativeActiveOutputIdentity(candidateQualification);
  if (!m_activeOutputResourceAuthorityTarget->QualifyCandidate(
          candidateQualification,
          QualifyActivationExecutionSnapshot(candidateExecution, preparation),
          preparation.request.transitionGeneration,
          preparation.request.outputCommandMailboxGeneration))
  {
    // A late C READY callback after D won cannot be requalified through matching presentation
    // authorization. It never reaches the native edge; retire its still-owner-held candidate
    // through the ordinary path while the immutable B/A divergence remains for D.
    if (m_activeOutputTransactionCoordinator->GetSupersessionDivergence())
    {
      static_cast<void>(m_preparationOwner->RetireExactPreparation(
          preparation.preparedResourceGeneration));
    }
    return false;
  }

  WaylandActivationExecutionHooks hooks;
  hooks.nativeEdgeEligible = [coordinator = m_activeOutputTransactionCoordinator,
                              candidateIdentity](
                                 const WaylandActivationReceiverQualification& qualification)
  {
    return coordinator &&
           SameWaylandAuthoritativeActiveOutputIdentity(
               candidateIdentity, MakeWaylandAuthoritativeActiveOutputIdentity(qualification)) &&
           coordinator->ValidateCandidateAdmission(candidateIdentity) &&
           coordinator->CanBeginImagePromotionWithGui(candidateIdentity.authorization);
  };

  const auto execution = ExecuteWaylandImageDescriptionActivation(
      providers, preparation, *m_activationMutationTicketTracker, true,
      [target = m_restorationSurfaceTarget,
       nativeAttachment = std::move(nativeAttachment)]() mutable
      { return target && target->Attach(std::move(nativeAttachment)); },
      hooks);

  const auto ticket = execution.ticketId != 0
                          ? m_activationMutationTicketTracker->GetSnapshot(execution.ticketId)
                          : std::nullopt;
  // An activation ticket is a bounded physical transition, not a per-frame
  // rendering event. Keep its exact terminal evidence visible at normal
  // runtime log level so cold-start output authority can be diagnosed without
  // relying on a debug-only capture.
  CLog::Log(LOGINFO, "{}", FormatWaylandActivationTicketDiagnostic(execution, ticket));

  if (ticket)
  {
    const auto currentQualification =
        MakeActivationReceiverQualification(SnapshotActivationExecution(providers));
    const WaylandAuthoritativeActiveOutputSnapshot candidate{
        MakeWaylandAuthoritativeActiveOutputIdentity(ticket->qualification),
        WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};

    // The native mutation has already completed outside all transaction locks. Only an exact
    // authoritative completion may transfer the prepared physical lifetime and install it as LKG.
    if (execution.outcome == WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
    {
      WaylandActiveOutputPromotionLease lease;
      const auto reserved = m_activeOutputTransactionCoordinator->ReservePromotion(
          candidate, currentQualification, lease);
      if (reserved == WaylandActiveOutputPromotionStatus::RESERVED)
      {
        std::optional<KODI::VIDEO::GuiCompositePromotionLease> guiLease;
        bool guiQualificationFailed{false};
        if (const auto gui = m_activeOutputTransactionCoordinator->GetGuiParticipantSnapshot();
            gui && gui->ready)
        {
          KODI::VIDEO::GuiCompositePromotionLease qualifiedGuiLease;
          const auto guiStatus =
              m_activeOutputTransactionCoordinator->QualifyReadyGuiPromotion(lease, qualifiedGuiLease);
          if (guiStatus == KODI::VIDEO::GuiCompositeParticipantStatus::QUALIFIED ||
              guiStatus == KODI::VIDEO::GuiCompositeParticipantStatus::DUPLICATE)
          {
            guiLease = std::move(qualifiedGuiLease);
          }
          else
          {
            // Native mutation already succeeded. Continue through transfer and
            // provisional ownership, then fail closed through AbortPromotion
            // so the exact image-description lifetime remains reconciled.
            guiQualificationFailed = true;
          }
        }
        auto transferred = m_preparationOwner->TransferReadyForPromotion(preparation);
        if (transferred.IsTransferred())
        {
          if (!m_preparationPlatform->RecordPromotedPhysicalOwnershipTransfer(
                  preparation))
          {
            // TransferReadyForPromotion has already removed the only
            // preparation-owner reference. A missing exact liveness handoff
            // is an ownership-accounting invariant failure: returning would
            // destroy the detached physical handle before the coordinator
            // could retain it for exact retirement.
            CLog::Log(LOGFATAL,
                      "WAYLAND-PREPARATION promoted physical ownership handoff is unaccounted "
                      "resource={}",
                      preparation.preparedResourceGeneration);
            std::terminate();
          }
          auto handle = std::move(*transferred.handle);
          const auto published = m_activeOutputTransactionCoordinator->PublishProvisional(
              lease, handle);
          if (published == WaylandActiveOutputPromotionStatus::PUBLISHED)
          {
            const auto finalLogicalQualification = MakeActivationReceiverLogicalQualification(
                SnapshotActivationExecution(providers));
            const auto finalQualification =
                m_activeOutputTransactionCoordinator->QualifyProvisionalPromotion(
                    lease, finalLogicalQualification);
            if (!finalQualification.IsQualified() || guiQualificationFailed)
            {
              static_cast<void>(m_activeOutputTransactionCoordinator->AbortPromotion(lease));
              static_cast<void>(m_activeOutputTransactionCoordinator->RetryPendingRetirements());
            }
            else
            {
              auto committed = m_activeOutputTransactionCoordinator->CommitPromotion(
                  candidate, *finalQualification.qualification, execution.outcome,
                  guiLease ? &*guiLease : nullptr);
              if (committed.status == WaylandActiveOutputPromotionStatus::COMMITTED)
              {
                static_cast<void>(m_activeOutputTransactionCoordinator->RetryPendingRetirements());
                ActiveOutputCommitHandler activeOutputCommitHandler;
                {
                  std::scoped_lock lock(m_activeOutputCommitMutex);
                  activeOutputCommitHandler = m_activeOutputCommitHandler;
                }
                if (activeOutputCommitHandler)
                  activeOutputCommitHandler(candidate.identity.authorization);
              }
              else
              {
                static_cast<void>(m_activeOutputTransactionCoordinator->AbortPromotion(lease));
                static_cast<void>(m_activeOutputTransactionCoordinator->RetryPendingRetirements());
              }
            }
          }
          else
          {
            // Publish consumes only on success. Retain the detached handle in the coordinator
            // before any retryable owner-task retirement attempt.
            const bool detachedRetired =
                m_activeOutputTransactionCoordinator->RetireDetachedPromotion(lease, handle);
            if (detachedRetired)
              static_cast<void>(m_activeOutputTransactionCoordinator->RetryPendingRetirements());
          }
        }
        else
        {
          static_cast<void>(m_activeOutputTransactionCoordinator->AbortPromotion(lease));
        }
      }
      else if (m_activeOutputTransactionCoordinator->GetSupersessionDivergence())
      {
        // A stale designated HDR successor is not a restoration. Its owner-held candidate is
        // retired through the ordinary rejected-candidate path while immutable B/A divergence
        // evidence remains for the newest successor.
        static_cast<void>(m_preparationOwner->RetireExactPreparation(
            preparation.preparedResourceGeneration));
      }
    }
    else
    {
      // Record the exact obligation before scheduling owner-thread restoration so a physically
      // changed but non-authoritative candidate cannot open a third physical lifetime.
      if (m_activeOutputTransactionCoordinator->RecordNonAuthoritativePhysicalCompletion(
              candidate.identity, execution.outcome))
      {
        ScheduleQualifiedLkgRestoration(candidate.identity);
      }
      else if (m_activeOutputTransactionCoordinator->GetSupersessionDivergence())
      {
        // Forward convergence never restores A. A failed/stale C remains only an owner-held
        // rejected candidate and cannot alter the bounded divergence record.
        static_cast<void>(m_preparationOwner->RetireExactPreparation(
            preparation.preparedResourceGeneration));
      }
      // Preserve the Phase 8-A logical model for non-authoritative outcomes without promoting
      // candidate physical ownership.
      static_cast<void>(m_activeOutputResourceAuthorityTarget->Commit(
          candidate, currentQualification, execution.outcome));
    }
  }

  return IsWaylandActivationAuthoritativeSuccess(execution);
}

size_t CColorManager::ProcessOutputImageDescriptionPreparationEvents(size_t maximumEvents)
{
  // Revisit only rejected or reconciled retirement submissions. The coordinator retains the
  // promoted handle until exact completion; already queued cleanup is never submitted twice.
  static_cast<void>(m_activeOutputTransactionCoordinator->RetryPendingRetirements());

  const size_t processed =
      m_preparationPlatform ? m_preparationPlatform->ProcessEvents(maximumEvents) : 0;

  // This method is drained by the established Wayland message-pump cadence. A READY resource may
  // become jointly eligible before or after the current surface mailbox; requesting by the exact
  // current physical generation makes repeated attempts safe and leaves duplicate suppression to
  // the retained lifetime.
  if (m_preparationOwner)
  {
    const auto owner = m_preparationOwner->GetSnapshot();
    if (owner.preparedResourceGeneration != 0 &&
        !m_preparationOwner->HasCandidateScopedPreparation())
      static_cast<void>(m_preparationOwner->RequestAttachment(owner.preparedResourceGeneration));
  }

  return processed;
}

void CColorManager::BeginOwnerAdmissionClose()
{
  // Serialize closure with complete-command delivery. A delivery either reaches both the surface
  // mailbox and successor slot before closure extracts them, or sees CLOSED before it can publish
  // authorization; teardown cannot leave an authorization-only handoff behind.
  WaylandActiveOutputRevocationWork work;
  {
    std::scoped_lock commandLock(m_currentOutputCommandMutex);
    work = m_activeOutputTransactionCoordinator->CloseAndExtract();
  }
  static_cast<void>(work);
  // Coordinator closure invalidates every shared restoration lease. Close the independent native
  // endpoint before draining owner tasks as well, so a task that had just passed qualification
  // cannot enter a restoration mutation after teardown has started.
  if (m_restorationSurfaceTarget)
    m_restorationSurfaceTarget->Close();
}

bool CColorManager::WaitForOwnerAdmissionQuiescence()
{
  // These durations only control diagnostic liveness classification; all shutdown
  // completion below is driven by the exact owner-task/completion condition events.
  constexpr auto livenessThreshold = std::chrono::seconds{2};
  LogPreparationQuiescenceLiveness("before-drain", livenessThreshold);
  const bool restorationTasksDrained =
      !m_restorationTaskBarrier || m_restorationTaskBarrier->CloseAndDrain();
  const auto retirementAttempts = m_activeOutputTransactionCoordinator->RetryPendingRetirements();
  const bool retirementSubmitted = std::none_of(
      retirementAttempts.cbegin(), retirementAttempts.cend(),
      [](WaylandImageDescriptionRetirementResult result)
      {
        return result == WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED ||
               result == WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE ||
               result == WaylandImageDescriptionRetirementResult::INVALID_OWNER_TASK;
      });
  const bool transactionCleanupComplete =
      retirementSubmitted && m_activeOutputTransactionCoordinator->WaitForPendingRetirements();
  const bool preparationOwnerClosed =
      !m_preparationOwner || m_preparationOwner->PrepareForOwnerAdmissionClose();
  // GUI bundles are physically retired by the current EGL/GL owner after the
  // coordinator has revoked their exact authority. A closed coordinator is
  // not itself GUI physical completion.
  const bool guiCompositeQuiescent =
      m_activeOutputTransactionCoordinator->IsGuiCompositeQuiescent();
  const bool quiescent = restorationTasksDrained && transactionCleanupComplete &&
                         preparationOwnerClosed && guiCompositeQuiescent;
  if (!quiescent)
  {
    const auto barrier = m_restorationTaskBarrier
                             ? m_restorationTaskBarrier->GetSnapshot()
                             : WaylandPreNativeRestorationBarrierSnapshot{};
    const auto waylandOwner = CWinEventsWayland::GetOwnerAdmissionSnapshot();
    const auto active = m_activeOutputTransactionCoordinator->GetSnapshot();
    const auto gui = m_activeOutputTransactionCoordinator->GetGuiParticipantSnapshot();
    const auto preparationOwner = m_preparationOwner ? m_preparationOwner->GetSnapshot()
                                                     : WaylandImageDescriptionPreparationOwnerSnapshot{};
    const uint16_t blockers = static_cast<uint16_t>((!restorationTasksDrained ? 1 : 0) |
                                                     (!retirementSubmitted ? 2 : 0) |
                                                     (!transactionCleanupComplete ? 4 : 0) |
                                                     (!preparationOwnerClosed ? 8 : 0) |
                                                     (!guiCompositeQuiescent ? 16 : 0));
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
        KODI::UTILS::FlightEvent::REJECT, blockers,
        static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::QUIESCENCE_RESULT),
        {restorationTasksDrained, retirementSubmitted, transactionCleanupComplete,
         preparationOwnerClosed, guiCompositeQuiescent, barrier.outstandingOperations,
         barrier.closed, static_cast<uint64_t>(waylandOwner.state),
         waylandOwner.outstandingRequests, waylandOwner.queuedRequests,
         waylandOwner.activeRequest, waylandOwner.omittedQueuedIdentities});
    CLog::LogF(LOGERROR,
               "WAYLAND-QUIESCENCE owner-admission snapshot blockers={} restorationDrained={} "
               "restorationOutstanding={} restorationClosed={} retirementSubmitted={} "
               "retirementComplete={} preparationOwnerComplete={} guiCompositeQuiescent={} "
               "waylandExecutorState={} waylandOutstanding={} waylandQueued={} "
               "waylandActiveRequest={} omittedRequestIds={}",
               blockers, restorationTasksDrained, barrier.outstandingOperations, barrier.closed,
               retirementSubmitted, transactionCleanupComplete, preparationOwnerClosed,
               guiCompositeQuiescent, static_cast<uint64_t>(waylandOwner.state),
               waylandOwner.outstandingRequests, waylandOwner.queuedRequests,
               waylandOwner.activeRequest, waylandOwner.omittedQueuedIdentities);
    if (active)
    {
      const auto& identity = active->identity;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
          KODI::UTILS::FlightEvent::STATE, static_cast<uint16_t>(active->state),
          static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::ACTIVE_OUTPUT),
          {static_cast<uint64_t>(identity.kind), identity.surfaceMailboxRequestGeneration,
           identity.surfaceLifetimeToken, identity.outputLifetimeGeneration,
           identity.bindingGeneration, static_cast<uint64_t>(identity.authorization.owner),
           identity.authorization.identity.epoch, identity.authorization.identity.sequence,
           identity.authorization.identity.timelineGeneration,
           static_cast<uint64_t>(identity.authorization.handle.index),
           identity.authorization.handle.generation,
           identity.GetPreparedResourceGeneration()});
    }
    if (gui)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
          KODI::UTILS::FlightEvent::STATE, static_cast<uint16_t>(gui->state),
          static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::GUI_PARTICIPANT),
          {gui->preparing ? 1ULL : 0ULL,
           gui->preparing ? static_cast<uint64_t>(gui->preparing->authorization.owner) : 0,
           gui->preparing ? gui->preparing->authorization.identity.epoch : 0,
           gui->preparing ? gui->preparing->authorization.identity.sequence : 0,
           gui->preparing ? gui->preparing->authorization.identity.timelineGeneration : 0,
           gui->ready ? gui->ready->resource.generation : 0,
           gui->active ? gui->active->resource.generation : 0, gui->retiring.size(),
           gui->activePhysicalResourceAvailable, gui->consumerUse ? 1ULL : 0ULL,
           gui->consumerUse ? gui->consumerUse->resource.generation : 0,
           gui->consumerUse ? gui->consumerUse->target.targetGeneration.value : 0});
      for (size_t index = 0; index < gui->retiring.size(); ++index)
      {
        const auto& retiring = gui->retiring[index];
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
            KODI::UTILS::FlightEvent::STATE, retiring.backendCompletionPending ? 0 : 1,
            static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::GUI_CONSUMER),
            {index, retiring.candidate.resource.generation,
             static_cast<uint64_t>(retiring.candidate.request.authorization.owner),
             retiring.candidate.request.authorization.identity.epoch,
             retiring.candidate.request.authorization.identity.sequence,
             retiring.candidate.request.authorization.identity.timelineGeneration,
             retiring.backendCompletionPending,
             retiring.candidate.resource.ownerInstanceIdentity.value});
      }
      if (gui->consumerUse)
      {
        const auto& use = *gui->consumerUse;
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
            KODI::UTILS::FlightEvent::STATE, 0,
            static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::GUI_CONSUMER),
            {use.resource.generation, use.target.targetGeneration.value,
             use.target.targetIdentity.surface.generation,
             use.target.targetIdentity.drawable.value,
             static_cast<uint64_t>(use.target.targetIdentity.output.surfaceEncoding),
             static_cast<uint64_t>(use.target.targetIdentity.output.targetEncoding)});
      }
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
        KODI::UTILS::FlightEvent::STATE, preparationOwner.shutdownComplete ? 1 : 0,
        static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::PREPARATION_OWNER),
        {preparationOwner.ownerIdentity, preparationOwner.bindingGeneration,
         preparationOwner.surfaceLifetimeToken, preparationOwner.lastSurfaceLifetimeToken,
         preparationOwner.revocationGeneration, preparationOwner.preparedResourceGeneration,
         preparationOwner.shutdownPending, preparationOwner.shutdownComplete});
    for (const auto& request : waylandOwner.queuedRequestsDetails)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
          KODI::UTILS::FlightEvent::STATE, 0,
          static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::WAYLAND_OWNER_REQUEST),
          {waylandOwner.ownerIdentity, static_cast<uint64_t>(waylandOwner.state),
           request.identity, 0, waylandOwner.queuedRequests, waylandOwner.outstandingRequests,
           static_cast<uint64_t>(request.purpose)});
    }
    if (waylandOwner.activeRequest)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
          KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::WAYLAND_OWNER_REQUEST),
          {waylandOwner.ownerIdentity, static_cast<uint64_t>(waylandOwner.state),
           waylandOwner.activeRequest, 1, waylandOwner.queuedRequests,
           waylandOwner.outstandingRequests, static_cast<uint64_t>(waylandOwner.activePurpose)});
    }
    for (size_t index = 0; index < 2; ++index)
    {
      const auto retirement = m_activeOutputTransactionCoordinator->GetCleanupObservation(index);
      if (!retirement || !retirement->completion)
        continue;
      const auto completion = retirement->completion->GetSnapshot();
      const auto& identity = retirement->identity;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
          KODI::UTILS::FlightEvent::STATE, completion.complete ? 1 : 0,
          static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::RETIREMENT),
          {index, static_cast<uint64_t>(retirement->role),
           retirement->preparedResourceGeneration, completion.preparedResourceGeneration,
           completion.retirementRequested, completion.complete, completion.completionCount,
           static_cast<uint64_t>(completion.cleanupState),
           static_cast<uint64_t>(completion.ownerTaskSubmission),
           identity.surfaceMailboxRequestGeneration, identity.surfaceLifetimeToken,
           identity.GetPreparedResourceGeneration()});
    }
    LogPreparationQuiescenceLiveness("unresolved", livenessThreshold);
  }
  return quiescent;
}

bool CColorManager::PrepareForOwnerAdmissionClose()
{
  BeginOwnerAdmissionClose();
  return WaitForOwnerAdmissionQuiescence();
}

void CColorManager::LogPreparationQuiescenceLiveness(std::string_view stage,
                                                      std::chrono::milliseconds timeout) const
{
  if (!m_preparationPlatform)
    return;

  // This snapshot is deliberately read after the command/coordinator locks are
  // released. A close failure remains determined solely by exact task and
  // physical-completion accounting; liveness supplies the immutable diagnostic
  // answer to whether that work was waiting externally or had stopped making
  // observable progress.
  const auto stalled = std::max(std::chrono::milliseconds{1}, timeout);
  const KODI::VIDEO::OutputImageDescriptionPreparationLivenessThresholds thresholds{
      std::max(std::chrono::milliseconds{1}, stalled / 2), stalled};
  const auto snapshot = m_preparationPlatform->GetLivenessSnapshot(std::chrono::steady_clock::now(),
                                                                     thresholds);
  for (const auto& record : snapshot.operations)
  {
    // A promoted record is terminal for preparation-side liveness and clears
    // outstandingPhysicalWork. Its exact retained lifetime is diagnosed and
    // awaited only through the active-output coordinator.
    if (!record.outstandingPhysicalWork)
      continue;

    CLog::LogF(LOGWARNING,
               "WAYLAND-QUIESCENCE preparation stage={} request={} resource={} state={} "
               "progress={} cause={} escalation={} canProgress={} physicalPending={} "
               "ageMs={} sinceProgressMs={} callbacksPending={}",
               stage, record.command.requestGeneration, record.preparedResourceGeneration,
               static_cast<int>(record.state), record.progressSequence,
               static_cast<int>(record.lastProgressCause), static_cast<int>(record.escalation),
               record.canStillProgress, record.outstandingPhysicalWork, record.age.count(),
               record.sinceLastProgress.count(), snapshot.pendingCallbackCount);
  }
}

bool CColorManager::SetHDR(const VideoPicture* videoPicture)
{
  if (!m_colorManager)
    return false;

  if (!m_colorManagementSurface)
  {
    CLog::Log(LOGERROR, "No surface set");
    return false;
  }

  if (!videoPicture)
  {
    const auto output = GetCurrentOutputCapabilityQuerySnapshot();
    const auto active = m_activeOutputTransactionCoordinator->GetSnapshot();
    const auto pending = m_activeOutputTransactionCoordinator->GetPendingOutputSuccessor();
    const auto gui = m_activeOutputTransactionCoordinator->GetGuiParticipantSnapshot();
    CLog::LogF(
        LOGINFO,
        "WAYLAND-SDR-TEARDOWN native-unset begin surface={} output={}/{} status={} "
        "activeState={} activeKind={} activeResource={} pendingKind={} pendingOutput={} "
        "guiState={} guiActive={} guiCandidate={}",
        static_cast<bool>(m_colorManagementSurface), output.outputGlobalName,
        output.outputLifetimeGeneration, static_cast<int>(output.status),
        active ? static_cast<int>(active->state) : -1,
        active ? static_cast<int>(active->identity.kind) : -1,
        active ? active->identity.GetPreparedResourceGeneration() : 0,
        pending ? static_cast<int>(pending->kind) : -1,
        pending ? static_cast<int>(pending->command.policy.desiredOutput.encoding) : -1,
        gui ? static_cast<int>(gui->state) : -1,
        gui && gui->active ? gui->active->resource.generation : 0,
        gui && gui->ready ? gui->ready->resource.generation : 0);
    const bool unsetIssued = m_restorationSurfaceTarget && m_restorationSurfaceTarget->Unset();
    const auto activeAfter = m_activeOutputTransactionCoordinator->GetSnapshot();
    CLog::LogF(LOGINFO,
               "WAYLAND-SDR-TEARDOWN native-unset {} activeState={} activeKind={} "
               "activeResource={}",
               unsetIssued ? "issued" : "rejected",
               activeAfter ? static_cast<int>(activeAfter->state) : -1,
               activeAfter ? static_cast<int>(activeAfter->identity.kind) : -1,
               activeAfter ? activeAfter->identity.GetPreparedResourceGeneration() : 0);
    return false;
  }

  if (!CServiceBroker::GetWinSystem()->IsHDRDisplaySettingEnabled())
  {
    CLog::Log(LOGINFO, "HDR is disabled in the settings");
    return false;
  }

  if (!m_callbackState->IsFeatureSupported(
          static_cast<uint32_t>(wayland::color_manager_v1_feature::parametric)))
    return false;

  constexpr auto renderIntent = wayland::color_manager_v1_render_intent::perceptual;
  if (!m_callbackState->IsIntentSupported(static_cast<uint32_t>(renderIntent)))
  {
    CLog::Log(LOGINFO, "Compositor doesn't support perceptual rendering intent, HDR disabled");
    return false;
  }

  // Keep creation events off the default queue until their handlers are
  // installed. Runtime Wayland dispatch otherwise races object construction.
  auto descriptionQueue = m_connection.GetDisplay().create_queue();
  auto colorManagerProxy = m_colorManager.proxy_create_wrapper();
  colorManagerProxy.set_queue(descriptionQueue);

  wayland::image_description_creator_params_v1_t descriptionCreator =
      colorManagerProxy.create_parametric_creator();

  const auto transferFunction = ffmpegToWaylandTFMap.get(videoPicture->color_transfer);
  if (transferFunction)
  {
    if (m_callbackState->IsTransferSupported(static_cast<uint32_t>(*transferFunction)))
    {
      CLog::Log(LOGDEBUG, "Set transfer function {}", *transferFunction);
      descriptionCreator.set_tf_named(*transferFunction);
    }
    else
    {
      CLog::Log(LOGINFO, "Compositor doesn't support transfer function {}, HDR disabled",
                *transferFunction);
      return false;
    }
  }
  else
  {
    CLog::Log(LOGWARNING, "Unknown transfer function {}", videoPicture->color_transfer);
    return false;
  }

  const auto primaries = ffmpegToWaylandPrimariesMap.get(videoPicture->color_primaries);
  if (primaries)
  {
    if (m_callbackState->IsPrimariesSupported(static_cast<uint32_t>(*primaries)))
    {
      CLog::Log(LOGDEBUG, "Set primaries {}", *primaries);
      descriptionCreator.set_primaries_named(*primaries);
    }
    else
    {
      CLog::Log(LOGINFO, "Compositor doesn't support primaries {}, HDR disabled", *primaries);
      return false;
    }
  }
  else
  {
    CLog::Log(LOGWARNING, "Unknown primaries {}", videoPicture->color_primaries);
    return false;
  }

  SetDisplayMetadata(descriptionCreator, videoPicture);
  SetLightMetadata(descriptionCreator, videoPicture);

  wayland::image_description_v1_t imageDescription = descriptionCreator.create();

  bool ready = false;
  bool failed = false;

  imageDescription.on_ready() = [&](uint32_t) { ready = true; };
  imageDescription.on_failed() =
      [&](wayland::image_description_v1_cause cause, const std::string& message)
  {
    failed = true;
    CLog::Log(LOGERROR, "Failed to create Wayland image description: cause={} message={}",
              static_cast<uint32_t>(cause), message);
  };

  // The protocol forbids attaching an image description before its ready
  // event. Dispatch the private queue on the established Wayland event thread.
  CWinEventsWayland::RoundtripQueue(descriptionQueue);

  if (!ready || failed)
  {
    if (!failed)
      CLog::Log(LOGERROR, "Wayland image description did not become ready");
    return false;
  }

  // set_image_description replaces the pending surface state and has copy
  // semantics, so the ready description may be released after this request.
  return m_restorationSurfaceTarget &&
         m_restorationSurfaceTarget->Attach(
             [&imageDescription](wayland::color_management_surface_v1_t surface,
                                wayland::color_manager_v1_render_intent intent)
             {
               if (!surface || !imageDescription)
                 return false;
               surface.set_image_description(imageDescription, intent);
               return true;
             });
}

bool CColorManager::SetColorOutputSignal(const KODI::VIDEO::VideoOutputColorState& output)
{
  switch (ClassifyWaylandColorOutputSignal(output))
  {
    case WaylandColorOutputSignalAction::SDR_UNSET:
      if (!m_colorManagementSurface)
        return false;
      // RenderManager still submits this compatibility acknowledgement while it also publishes
      // the exact current-output command. Once Slice B schedules a qualified SDR transition from
      // that command, issuing the old direct unset here would create two native writers for the
      // same presentation. The command-owned owner task is now the sole normal Wayland SDR
      // writer; teardown and explicit SDR restoration retain their separate native paths.
      return true;

    case WaylandColorOutputSignalAction::POLICY_HDR_ACKNOWLEDGE:
      // Modern Linux GL HDR signaling is owned by the qualified preparation/mailbox receiver.
      // Acknowledge the policy output here without invoking legacy SetHDR(), which would create
      // and attach a second image description through RoundtripQueue on the same Wayland surface.
      return true;

    case WaylandColorOutputSignalAction::REJECT:
      return false;
  }

  return false;
}

bool CColorManager::IsHDRDisplay() const
{
  const DisplayCapabilityQuery query = QueryDisplayCapabilities();
  return query.status == DisplayCapabilityQueryStatus::AVAILABLE &&
         (query.capabilities.SupportsHDR10() || query.capabilities.SupportsHLG());
}

DisplayCapabilityQuery CColorManager::QueryDisplayCapabilities() const
{
  const WaylandColorCapabilityPublication publication = m_callbackState->GetPublication();
  return MakeWaylandDisplayCapabilityQuery(publication);
}

WaylandColorCapabilityPublication CColorManager::GetColorCapabilityPublication() const
{
  return m_callbackState->GetPublication();
}

WaylandCandidateImageDescriptionAuthoritySnapshot
CColorManager::GetCandidateImageDescriptionAuthoritySnapshot() const
{
  const auto owner = m_preparationOwner ? m_preparationOwner->GetSnapshot().ownerIdentity : 0;
  return {m_callbackState->GetPublication(), owner};
}

std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
CColorManager::PrepareCandidateImageDescription(
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeCandidate,
    uint64_t runtimeGeneration,
    KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy,
    KODI::VIDEO::OutputImageDescriptionContract parameters,
    KODI::WINDOWING::PresentationSurfaceIdentity surface,
    KODI::WINDOWING::PresentationDrawableGeneration drawable)
{
  const auto authority = GetCandidateImageDescriptionAuthoritySnapshot();
  if (!authority.IsValid())
    return {};

  WaylandCandidateImageDescriptionIdentity identity{
      runtimeCandidate, runtimeGeneration, outputPolicy, authority.colorManagerOwnerIdentity,
      authority.publication.activeGlobalName, authority.publication.activeBindingGeneration,
      authority.publication.snapshot.generation, surface, drawable};
  if (!identity.IsValid())
    return {};

  const auto kind = CandidateImageDescriptionKind(parameters);
  if (!SupportsCandidateImageDescriptionKind(authority.publication, kind))
    return CWaylandCandidateImageDescriptionOwner::NotPrepared(std::move(identity), kind);

  if (!SupportsWaylandImageDescriptionContract(authority.publication, parameters))
    return CWaylandCandidateImageDescriptionOwner::Failed(
        std::move(identity), WaylandImageDescriptionPreparationCreateStatus::INVALID_REQUEST, kind);

  if (!m_colorManager || !m_preparationOwnerExecutor)
  {
    return CWaylandCandidateImageDescriptionOwner::Failed(
        std::move(identity), WaylandImageDescriptionPreparationCreateStatus::OWNER_UNAVAILABLE, kind);
  }

  const auto expectedIdentity = identity;
  const auto callbackState = m_callbackState;
  auto protocolFactory = CreateWaylandImageDescriptionProtocolObjectFactory(
      m_colorManager, callbackState,
      [callbackState, expectedIdentity](const WaylandImageDescriptionPreparationRequest& request)
      {
        if (!request.IsValid() || !request.candidateIdentity ||
            *request.candidateIdentity != expectedIdentity)
          return false;
        const auto publication = callbackState->GetPublication();
        return SupportsWaylandImageDescriptionContract(publication, request.parameters) &&
               publication.activeGlobalName == expectedIdentity.capabilityGlobalName &&
               publication.activeBindingGeneration == expectedIdentity.capabilityBindingGeneration &&
               publication.snapshot.generation == expectedIdentity.capabilityGeneration;
      },
      {}, {},
      [target = m_restorationSurfaceTarget, callbackState, expectedIdentity](
          const WaylandImageDescriptionPreparationSnapshot& preparation,
          WaylandImageDescriptionNativeAttachment nativeAttachment)
      {
        using Result = WaylandCandidateImageDescriptionAttachmentExecutionResult;
        if (!target || !preparation.request.candidateIdentity ||
            *preparation.request.candidateIdentity != expectedIdentity)
          return Result::REJECTED_BEFORE_MARSHAL;
        const auto publication = callbackState->GetPublication();
        if (!SupportsWaylandImageDescriptionContract(publication, preparation.request.parameters) ||
            publication.activeGlobalName != expectedIdentity.capabilityGlobalName ||
            publication.activeBindingGeneration != expectedIdentity.capabilityBindingGeneration ||
            publication.snapshot.generation != expectedIdentity.capabilityGeneration)
          return Result::REJECTED_BEFORE_MARSHAL;
        return target->AttachCandidate(expectedIdentity, std::move(nativeAttachment));
      });
  if (!protocolFactory)
    return CWaylandCandidateImageDescriptionOwner::Failed(
        std::move(identity), WaylandImageDescriptionPreparationCreateStatus::OWNER_UNAVAILABLE, kind);

  CWaylandImageDescriptionPreparationBackend backend{std::move(protocolFactory)};
  CWaylandImageDescriptionPreparationFactory factory{backend, m_preparationOwnerExecutor};
  return CWaylandCandidateImageDescriptionOwner::Prepare(
      std::move(identity), std::move(parameters), factory);
}

void CColorManager::SetDisplayMetadata(
    wayland::image_description_creator_params_v1_t& descriptionCreator,
    const VideoPicture* videoPicture)
{
  if (videoPicture->hasDisplayMetadata &&
      m_callbackState->IsFeatureSupported(static_cast<uint32_t>(
          wayland::color_manager_v1_feature::set_mastering_display_primaries)))
  {
    if (videoPicture->displayMetadata.has_primaries)
    {
      // convert colors

      auto convertColor = [](AVRational r) { return std::round(av_q2d(r) * COLOR_FACTOR); };
      const auto& primaries = videoPicture->displayMetadata.display_primaries;

      uint32_t c[3][2] = {};
      for (int i = 0; i < 3; ++i)
      {
        c[i][0] = convertColor(primaries[i][0]);
        c[i][1] = convertColor(primaries[i][1]);
      }

      // convert white point

      const auto& whitePoint = videoPicture->displayMetadata.white_point;

      int32_t wp[2] = {};
      wp[0] = convertColor(whitePoint[0]);
      wp[1] = convertColor(whitePoint[1]);

      CLog::Log(LOGDEBUG,
                "Set mastering display primaries: red: ({}, {}), green: ({}, {}), blue: ({}, {}), "
                "white point: ({}, {})",
                c[0][0], c[0][1], c[1][0], c[1][1], c[2][0], c[2][1], wp[0], wp[1]);

      descriptionCreator.set_mastering_display_primaries(c[0][0], c[0][1], c[1][0], c[1][1],
                                                         c[2][0], c[2][1], wp[0], wp[1]);
    }

    if (videoPicture->displayMetadata.has_luminance)
    {
      const auto& metadata = videoPicture->displayMetadata;

      const uint32_t min = std::round(av_q2d(metadata.min_luminance) * MIN_LUM_FACTOR);
      const uint32_t max = std::round(av_q2d(metadata.max_luminance));

      CLog::Log(LOGDEBUG, "Set mastering luminance: min: {}, max: {})", min, max);

      descriptionCreator.set_mastering_luminance(min, max);
    }
  }
}

void CColorManager::SetLightMetadata(
    wayland::image_description_creator_params_v1_t& descriptionCreator,
    const VideoPicture* videoPicture)
{
  if (videoPicture->hasLightMetadata)
  {
    const auto& metadata = videoPicture->lightMetadata;

    CLog::Log(LOGDEBUG, "max_cll: {}, max_fall: {}", metadata.MaxCLL, metadata.MaxFALL);

    descriptionCreator.set_max_cll(metadata.MaxCLL);
    descriptionCreator.set_max_fall(metadata.MaxFALL);
  }
}

#else

using namespace KODI::WINDOWING::WAYLAND;

CColorManager::CColorManager(CConnection& /*connection*/,
                             CapabilityLossHandler /*capabilityLossHandler*/,
                             OutputChangeHandler /*outputChangeHandler*/)
{
}

CColorManager::~CColorManager() = default;


bool CColorManager::SetOutput(uint32_t /*outputGlobalName*/, const wayland::output_t& /*output*/)
{
  return false;
}

bool CColorManager::UnsetOutput(uint32_t /*outputGlobalName*/)
{
  return false;
}

WaylandCurrentOutputCapabilityQuerySnapshot
CColorManager::GetCurrentOutputCapabilityQuerySnapshot() const
{
  return {};
}

void CColorManager::SetSurface(const wayland::surface_t& /*surface*/,
                               PresentationSurfaceIdentity /*surfaceIdentity*/,
                               PresentationDrawableGeneration /*drawable*/)
{
}

void CColorManager::UpdateSurfacePresentationTarget(
    PresentationSurfaceIdentity /*surfaceIdentity*/,
    PresentationDrawableGeneration /*drawable*/)
{
}

bool CColorManager::SetCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& /*identity*/)
{
  return false;
}

bool CColorManager::ReplaceCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity&,
    const WaylandCandidateImageDescriptionIdentity&)
{
  return false;
}

bool CColorManager::ClearCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& /*identity*/)
{
  return false;
}

bool CColorManager::UnsetRuntimeSurfaceImageDescription(
    PresentationSurfaceIdentity,
    KODI::WINDOWING::PresentationDrawableGeneration)
{
  return false;
}

std::optional<std::pair<KODI::WINDOWING::PresentationSurfaceIdentity,
                        KODI::WINDOWING::PresentationDrawableGeneration>>
CColorManager::GetSurfacePresentationTarget() const
{
  return std::nullopt;
}

void CColorManager::UnsetSurface()
{
}

bool CColorManager::SetHDR(const VideoPicture* /*videoPicture*/)
{
  return false;
}

bool CColorManager::SetColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& /*output*/)
{
  return false;
}

bool CColorManager::IsHDRDisplay() const
{
  return false;
}

DisplayCapabilityQuery CColorManager::QueryDisplayCapabilities() const
{
  return {DisplayCapabilityQueryStatus::UNSUPPORTED};
}

WaylandColorCapabilityPublication CColorManager::GetColorCapabilityPublication() const
{
  return m_callbackState->GetPublication();
}

WaylandCandidateImageDescriptionAuthoritySnapshot
CColorManager::GetCandidateImageDescriptionAuthoritySnapshot() const
{
  return {};
}

std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
CColorManager::PrepareCandidateImageDescription(
    KODI::VIDEO::OutputOwnerInstanceIdentity /*runtimeCandidate*/,
    uint64_t /*runtimeGeneration*/,
    KODI::VIDEO::OutputPolicyGenerationIdentity /*outputPolicy*/,
    KODI::VIDEO::OutputImageDescriptionContract /*parameters*/,
    KODI::WINDOWING::PresentationSurfaceIdentity /*surface*/,
    KODI::WINDOWING::PresentationDrawableGeneration /*drawable*/)
{
  return {};
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetPreparingResourceAuthorityTarget() const
{
  return {};
}

WaylandActivationMailboxSubmissionStatus CColorManager::SubmitSurfaceActivationMailbox(
    const KODI::VIDEO::OutputPresentationAuthorization& /*authorization*/)
{
  return WaylandActivationMailboxSubmissionStatus::INVALID;
}

KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
CColorManager::SubmitCurrentOutputAuthorizationCommand(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& /*command*/,
    bool /*requireGuiParticipant*/)
{
  return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::UNAVAILABLE;
}

bool CColorManager::RetainIdleSdrRecovery(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    uint64_t replacementQualification)
{
  return m_idleSdrRecovery.Retain(command, replacementQualification);
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CColorManager::PeekIdleSdrRecovery(uint64_t& qualification)
{
  const auto item = m_idleSdrRecovery.Peek();
  qualification = item ? item->qualification : 0;
  return item ? std::optional{item->command} : std::nullopt;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CColorManager::TakeIdleSdrRecovery(uint64_t currentQualification)
{
  const auto item = m_idleSdrRecovery.Peek();
  if (!item || currentQualification == 0 || item->qualification != currentQualification)
    return std::nullopt;
  return m_idleSdrRecovery.Take(*item);
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CColorManager::TakeIdleSdrRecovery(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& expected,
    uint64_t currentQualification)
{
  return m_idleSdrRecovery.Take({expected, currentQualification});
}

WaylandPendingOutputSuccessorStatus CColorManager::ValidateIdleSdrRecovery(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& /*command*/)
{
  return WaylandPendingOutputSuccessorStatus::CLOSED;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
CColorManager::ServiceIdleSdrRecovery(const IdleSdrRecoverySubmitter& /*submitter*/)
{
  return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::UNAVAILABLE;
}

void CColorManager::SetQualifiedOutputSurfaceTransitionHandler(
    QualifiedOutputSurfaceTransitionHandler /*handler*/)
{
}

void CColorManager::SetActiveOutputCommitHandler(ActiveOutputCommitHandler /*handler*/)
{
}

void CColorManager::SetCanonicalIdleSdrSuccessorCompletionHandler(
    std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)> /*handler*/)
{
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetSurfaceActivationMailboxAuthorityTarget() const
{
  return {};
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetImageDescriptionActivationMailboxAuthorityTarget() const
{
  return {};
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetActiveOutputResourceAuthorityTarget() const
{
  return m_activeOutputResourceAuthorityTarget;
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetCleanupObligationReporterTarget() const
{
  return m_cleanupObligationReporterTarget;
}

std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
CColorManager::GetOutputImageDescriptionPreparationPlatform() const
{
  return {};
}

size_t CColorManager::ProcessOutputImageDescriptionPreparationEvents(size_t /*maximumEvents*/)
{
  return 0;
}

void CColorManager::BeginOwnerAdmissionClose()
{
}

bool CColorManager::WaitForOwnerAdmissionQuiescence()
{
  return true;
}

bool CColorManager::PrepareForOwnerAdmissionClose()
{
  return true;
}

#endif

void CColorManager::SetVulkanRuntimeOwnsSurfaceTransaction(bool ownsSurface)
{
  std::scoped_lock lock(m_vulkanSdrTransitionMutex);
  m_vulkanRuntimeOwnsSurfaceTransaction = ownsSurface;
}

bool CColorManager::IssueVulkanOwnedSdrUnset(const WaylandSdrPresentationBinding& binding)
{
  if (binding.surfaceRepresentation != WaylandSdrSurfaceRepresentation::UNSET ||
      binding.settlementOwner !=
          WaylandSdrPresentationSettlementOwner::OUTPUT_AUTHORITY_TRANSITION)
    return false;
  return IssueVulkanOwnedSdrSettlement(binding, true);
}

bool CColorManager::BindVulkanOwnedSdrDescriptionPresentation(
    const WaylandSdrPresentationBinding& binding)
{
  if (binding.surfaceRepresentation !=
          WaylandSdrSurfaceRepresentation::ATTACHED_LINEAR_SDR_DESCRIPTION ||
      binding.settlementOwner !=
          WaylandSdrPresentationSettlementOwner::OUTPUT_AUTHORITY_TRANSITION)
    return false;
  return IssueVulkanOwnedSdrSettlement(binding, false);
}

namespace
{
// Diagnostic only: names the first qualification field that no longer matches the lease.
const char* DescribeSdrLeaseRejection(const WaylandSdrTransitionQualification& lease,
                                      const WaylandSdrTransitionQualification& current) noexcept
{
  if (!current.IsValid())
  {
    const char* const mismatch = g_lastSdrCurrentQualificationMismatch.load();
    return mismatch ? mismatch : "LEASE_CURRENT_QUALIFICATION_INVALID";
  }
  if (lease.command.mailboxGeneration != current.command.mailboxGeneration)
    return "LEASE_STALE_MAILBOX_GENERATION";
  if (lease.command.qualificationGeneration != current.command.qualificationGeneration)
    return "LEASE_STALE_QUALIFICATION_GENERATION";
  if (lease.command.policy.displayGeneration != current.command.policy.displayGeneration)
    return "LEASE_STALE_DISPLAY_GENERATION";
  if (lease.command.policy.settingsGeneration != current.command.policy.settingsGeneration)
    return "LEASE_STALE_SETTINGS_GENERATION";
  if (lease.command.policy.rendererGeneration != current.command.policy.rendererGeneration)
    return "LEASE_STALE_RENDERER_GENERATION";
  if (lease.desired.outputLifetimeGeneration != current.desired.outputLifetimeGeneration)
    return "LEASE_STALE_OUTPUT_LIFETIME";
  if (lease.desired.bindingGeneration != current.desired.bindingGeneration)
    return "LEASE_STALE_BINDING_GENERATION";
  if (lease.desired.surfaceMailboxRequestGeneration !=
          current.desired.surfaceMailboxRequestGeneration ||
      lease.desired.surfaceLifetimeToken != current.desired.surfaceLifetimeToken ||
      lease.desired.surfaceIdentity != current.desired.surfaceIdentity ||
      lease.desired.drawable != current.desired.drawable)
    return "LEASE_STALE_SURFACE";
  if (!SameWaylandSdrTransitionQualification(lease, current))
    return "LEASE_STALE_AUTHORIZATION_OR_PREDECESSOR";
  return "LEASE_COORDINATOR_STATE";
}

bool RejectVulkanSdrSettlement(std::atomic<const char*>& slot, const char* reason) noexcept
{
  slot.store(reason);
  return false;
}
} // namespace

bool CColorManager::IssueVulkanOwnedSdrSettlement(const WaylandSdrPresentationBinding& binding,
                                                  bool marshalUnset)
{
  m_lastVulkanSdrSettlementRejection.store(nullptr);
  std::unique_lock lock(m_vulkanSdrTransitionMutex);
  if (!m_vulkanRuntimeOwnsSurfaceTransaction || !binding.IsValid() ||
      !m_vulkanOwnedSdrTransition)
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "TRANSACTION_OR_TRANSITION_ABSENT");
  auto& pending = *m_vulkanOwnedSdrTransition;
  const auto& desired = pending.lease.qualification.desired;
  if (binding.surface != desired.surfaceIdentity ||
      binding.targetIdentity.drawable != desired.drawable ||
      binding.targetIdentity.surface != desired.surfaceIdentity)
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "BINDING_TARGET_MISMATCH");
  const auto current = pending.currentQualification ? pending.currentQualification()
                                                   : WaylandSdrTransitionQualification{};
  if (!pending.unsetIssued &&
      !m_activeOutputTransactionCoordinator->ValidateSdrTransitionLease(pending.lease, current))
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection,
                                     DescribeSdrLeaseRejection(pending.lease.qualification,
                                                               current));

  // Once the unset has been issued, its first associated presentation remains the sole
  // settlement witness until PRESENTED or DISCARDED feedback arrives. Do not move that authority
  // to every newer SDR frame while the compositor is still resolving the original submission.
  if (pending.unsetIssued && pending.binding && *pending.binding != binding)
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "ISSUED_WITNESS_HELD");

  if (pending.binding && *pending.binding != binding)
  {
    if (!pending.unsetIssued ||
        !m_activeOutputTransactionCoordinator->ClearSdrTransitionPresentationBinding(
            pending.lease, *pending.binding))
      return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "BINDING_REPLACEMENT_REFUSED");
    pending.binding.reset();
  }
  if (!m_activeOutputTransactionCoordinator->BindSdrTransitionPresentation(
          pending.lease, pending.lease.qualification, binding))
  {
    // Only an already-issued mutation may use the physical settlement
    // path after command supersession. Never issue another unset or
    // restore logical authority to its obsolete command.
    if (!pending.unsetIssued || pending.unsetInProgress)
      return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "COORDINATOR_BIND_REFUSED");

    const auto ticket =
        m_activationMutationTicketTracker->GetSnapshot(pending.ticketId);
    if (!ticket ||
        ticket->state != WaylandActivationMutationTicketState::MUTATION_BEGUN ||
        ticket->operation != WaylandActivationMutationOperation::SDR_UNSET_TRANSITION ||
        !m_activeOutputTransactionCoordinator->BindSupersededSdrSettlementPresentation(
            pending.lease, pending.ticketId, binding))
      return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "SUPERSEDED_SETTLEMENT_REFUSED");

  }

  if (pending.unsetIssued)
  {
    // A DISCARDED witness was released and a later exact SDR presentation now carries the
    // issued mutation. If that presentation needs an untagged surface but this transition last
    // placed an attached linear description, the unset must be marshalled for this commit;
    // reusing the earlier mutation would present nonlinear pixels as linear.
    if (marshalUnset &&
        pending.issuedRepresentation != WaylandSdrSurfaceRepresentation::UNSET)
    {
      const auto ticketId = pending.ticketId;
      const auto lease = pending.lease;
      lock.unlock();
      const bool unset = UnsetRuntimeSurfaceImageDescription(binding.surface,
                                                             binding.targetIdentity.drawable);
      lock.lock();
      if (!m_vulkanOwnedSdrTransition || m_vulkanOwnedSdrTransition->ticketId != ticketId)
        return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "TRANSITION_REPLACED_DURING_UNSET");
      if (!unset)
      {
        static_cast<void>(
            m_activeOutputTransactionCoordinator->ClearSdrTransitionPresentationBinding(lease,
                                                                                         binding));
        return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "UNSET_REMARSHAL_FAILED");
      }
      m_vulkanOwnedSdrTransition->issuedRepresentation = WaylandSdrSurfaceRepresentation::UNSET;
      m_vulkanOwnedSdrTransition->binding = binding;
      return true;
    }
    pending.issuedRepresentation = binding.surfaceRepresentation;
    pending.binding = binding;
    return true;
  }

  const auto claim = m_activationMutationTicketTracker->ClaimOutputMutation(
      WaylandActivationMutationOperation::SDR_UNSET_TRANSITION);
  if (claim.outcome != WaylandActivationMutationOutcome::CLAIMED || claim.ticketId == 0 ||
      !m_activeOutputTransactionCoordinator->BindSdrTransitionTicket(pending.lease,
                                                                      claim.ticketId))
  {
    static_cast<void>(m_activeOutputTransactionCoordinator->ClearSdrTransitionPresentationBinding(
        pending.lease, binding));
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "MUTATION_CLAIM_REFUSED");
  }
  const auto begin = m_activationMutationTicketTracker->BeginMutation(claim.ticketId);
  if (begin.outcome != WaylandActivationMutationOutcome::MUTATION_BEGUN)
  {
    static_cast<void>(m_activeOutputTransactionCoordinator->ClearSdrTransitionPresentationBinding(
        pending.lease, binding));
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "MUTATION_BEGIN_REFUSED");
  }
  pending.ticketId = claim.ticketId;
  pending.binding = binding;
  if (!marshalUnset)
  {
    // The exact linear SDR description was marshalled by its candidate owner for this commit
    // (the caller proved DESCRIPTION_MARSHALLED or an already-committed equivalent). That is the
    // reservation's physical mutation; an unset here would replace it with an untagged surface.
    pending.unsetIssued = true;
    pending.issuedRepresentation = binding.surfaceRepresentation;
    return true;
  }
  pending.unsetInProgress = true;
  const auto lease = pending.lease;

  // This is called by the exact Vulkan present hook after rendering submission and with the
  // present queue held, immediately before vkQueuePresentKHR. It is the only ColorManager native
  // unset performed for a Vulkan-owned surface transition.
  lock.unlock();
  const bool unsetIssued = UnsetRuntimeSurfaceImageDescription(binding.surface,
                                                                binding.targetIdentity.drawable);
  lock.lock();
  if (!m_vulkanOwnedSdrTransition ||
      m_vulkanOwnedSdrTransition->ticketId != claim.ticketId)
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "TRANSITION_REPLACED_AFTER_UNSET");
  auto& currentPending = *m_vulkanOwnedSdrTransition;
  if (!unsetIssued)
  {
    currentPending.unsetInProgress = false;
    static_cast<void>(m_activationMutationTicketTracker->Complete(claim.ticketId, false));
    static_cast<void>(m_activeOutputTransactionCoordinator->ReleaseSdrTransitionLease(
        lease));
    m_vulkanOwnedSdrTransition.reset();
    return RejectVulkanSdrSettlement(m_lastVulkanSdrSettlementRejection, "UNSET_FAILED");
  }
  currentPending.unsetInProgress = false;
  currentPending.unsetIssued = true;
  currentPending.issuedRepresentation = WaylandSdrSurfaceRepresentation::UNSET;
  return true;
}

bool CColorManager::ReconcileVulkanOwnedSdrPresentation(
    const WaylandSdrPresentationBinding& binding, bool presented)
{
  std::unique_lock lock(m_vulkanSdrTransitionMutex);
  if (!m_vulkanRuntimeOwnsSurfaceTransaction || !binding.IsValid() ||
      !m_vulkanOwnedSdrTransition || !m_vulkanOwnedSdrTransition->unsetIssued ||
      !m_vulkanOwnedSdrTransition->binding ||
      *m_vulkanOwnedSdrTransition->binding != binding)
    return false;

  auto& pending = *m_vulkanOwnedSdrTransition;
  if (!presented)
  {
    if (!m_activeOutputTransactionCoordinator->ClearSdrTransitionPresentationBinding(
            pending.lease, binding))
      return false;
    pending.binding.reset();
    return true;
  }

  const uint64_t ticketId = pending.ticketId;
  const auto lease = pending.lease;
  const auto outcome = m_activationMutationTicketTracker->Complete(ticketId, true).outcome;
  WaylandSdrTransitionCommitResult commit;
  if (outcome == WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS)
  {
    commit = m_activeOutputTransactionCoordinator->CommitSdrTransition(
        lease, lease.qualification, {ticketId, outcome}, &binding);
  }
  else if (outcome == WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE)
  {
    commit.status = m_activeOutputTransactionCoordinator->RecordSdrTransitionSupersession(
                        lease, {ticketId, outcome})
                        ? WaylandSdrTransitionCommitStatus::DIVERGED
                        : WaylandSdrTransitionCommitStatus::STALE;
  }
  else
  {
    return false;
  }
  const auto command = lease.qualification.command;
  std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)>
      idleCompletionHandler;
  ActiveOutputCommitHandler activeOutputCommitHandler;
  {
    std::scoped_lock callbackLock(m_idleSdrCompletionMutex);
    idleCompletionHandler = m_idleSdrCompletionHandler;
  }
  {
    std::scoped_lock callbackLock(m_activeOutputCommitMutex);
    activeOutputCommitHandler = m_activeOutputCommitHandler;
  }
  m_vulkanOwnedSdrTransition.reset();
  lock.unlock();

  if (commit.status == WaylandSdrTransitionCommitStatus::COMMITTED &&
      commit.retirementAttemptRequired)
    static_cast<void>(m_activeOutputTransactionCoordinator->RetryPendingRetirements());
  if (commit.status == WaylandSdrTransitionCommitStatus::COMMITTED &&
      activeOutputCommitHandler)
    activeOutputCommitHandler(command.authorization);
  if (command.authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
      idleCompletionHandler)
    idleCompletionHandler(command,
                         outcome == WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS &&
                             commit.status == WaylandSdrTransitionCommitStatus::COMMITTED);
  return commit.status == WaylandSdrTransitionCommitStatus::COMMITTED ||
         commit.status == WaylandSdrTransitionCommitStatus::DIVERGED;
}

bool CColorManager::HasOpenVulkanSdrReservation(PresentationSurfaceIdentity surface) const
{
  std::scoped_lock lock(m_vulkanSdrTransitionMutex);
  return m_vulkanRuntimeOwnsSurfaceTransaction && m_vulkanOwnedSdrTransition &&
         m_vulkanOwnedSdrTransition->lease.qualification.desired.surfaceIdentity == surface;
}

bool CColorManager::HasPendingVulkanOwnedSdrPresentation(
    PresentationSurfaceIdentity surface) const
{
  std::scoped_lock lock(m_vulkanSdrTransitionMutex);
  return m_vulkanRuntimeOwnsSurfaceTransaction && m_vulkanOwnedSdrTransition &&
         m_vulkanOwnedSdrTransition->lease.qualification.desired.surfaceIdentity == surface &&
         m_vulkanOwnedSdrTransition->unsetIssued && m_vulkanOwnedSdrTransition->binding.has_value();
}

bool CColorManager::FailVulkanOwnedSdrReservation(PresentationSurfaceIdentity surface)
{
  std::unique_lock lock(m_vulkanSdrTransitionMutex);
  if (!m_vulkanRuntimeOwnsSurfaceTransaction || !surface.IsValid() ||
      !m_vulkanOwnedSdrTransition ||
      m_vulkanOwnedSdrTransition->lease.qualification.desired.surfaceIdentity != surface ||
      m_vulkanOwnedSdrTransition->unsetInProgress ||
      m_vulkanOwnedSdrTransition->unsetIssued)
    return false;
  const auto lease = m_vulkanOwnedSdrTransition->lease;
  const auto command = lease.qualification.command;
  static_cast<void>(m_activeOutputTransactionCoordinator->ReleaseSdrTransitionLease(lease));
  m_vulkanOwnedSdrTransition.reset();
  std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)> idleCompletion;
  {
    std::scoped_lock callbackLock(m_idleSdrCompletionMutex);
    idleCompletion = m_idleSdrCompletionHandler;
  }
  lock.unlock();
  if (command.authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
      idleCompletion)
    idleCompletion(command, false);
  return true;
}
