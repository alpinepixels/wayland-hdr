/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ColorManager.h"

#include "Connection.h"
#include "ImageDescriptionPreparationOwner.h"
#include "ImageDescriptionPreparationPlatform.h"
#include "ImageDescriptionPreparationWayland.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "Registry.h"
#include "ServiceBroker.h"
#include "WinEventsWayland.h"
#include "commons/ilog.h"
#include "utils/Map.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <optional>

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
        uint64_t bindingGeneration)
{
  WaylandColorManagerCallbackBundle callbacks;
  callbacks.supportedIntent =
      [callbackState, bindingGeneration](wayland::color_manager_v1_render_intent intent)
  {
    const auto state = callbackState.lock();
    if (!state)
      return WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED;
    return state->HandleIntent(bindingGeneration, static_cast<uint32_t>(intent));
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
    return WaylandCurrentOutputCapabilityLifetimeResult{m_snapshot.outputLifetimeGeneration, false};
  if (m_lastOutputLifetimeGeneration == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  const uint64_t generation = m_lastOutputLifetimeGeneration + 1;
  m_lastOutputLifetimeGeneration = generation;
  m_snapshot = {outputGlobalName, generation, 0,
                WaylandCurrentOutputCapabilityQueryStatus::QUERYING};
  return WaylandCurrentOutputCapabilityLifetimeResult{generation, true};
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
      m_snapshot.status == WaylandCurrentOutputCapabilityQueryStatus::ABSENT)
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
  m_snapshot.status = WaylandCurrentOutputCapabilityQueryStatus::FAILED;
  return true;
}

bool CWaylandCurrentOutputCapabilityQueryState::ClearOutput(uint32_t outputGlobalName)
{
  std::scoped_lock lock(m_mutex);
  if (m_snapshot.outputGlobalName == 0 ||
      (outputGlobalName != 0 && m_snapshot.outputGlobalName != outputGlobalName))
    return false;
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

CColorManager::CColorManager(CConnection& connection,
                             CapabilityLossHandler capabilityLossHandler,
                             OutputChangeHandler outputChangeHandler)
  : m_capabilityLossHandler(std::move(capabilityLossHandler)),
    m_outputChangeHandler(std::move(outputChangeHandler)),
    m_connection(connection)
{
  m_preparationOwner = std::make_shared<CWaylandImageDescriptionPreparationOwner>();
  m_preparationOwnerExecutor =
      std::make_shared<CWaylandImageDescriptionOwnerExecutorAdapter>();
  m_preparationPlatform =
      CWaylandImageDescriptionPreparationPlatform::Create(m_preparationOwner);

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
      });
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

  auto callbacks = CreateColorManagerCallbackBundle(m_callbackState, bindingGeneration);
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

  if (IsWaylandColorCapabilityLoss(previous, status) && m_capabilityLossHandler)
    m_capabilityLossHandler();
}

CColorManager::~CColorManager()
{
  if (!PrepareForOwnerAdmissionClose(std::chrono::seconds{2}))
    CLog::Log(LOGERROR, "WAYLAND-PREPARATION owner admission close has unresolved cleanup");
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


bool CColorManager::QueryCurrentOutputImageDescription(uint64_t outputLifetimeGeneration)
{
  if (!m_output ||
      !m_currentOutputCapabilityQueryState.IsCurrentOutputLifetime(outputLifetimeGeneration))
    return false;

  const auto queryGeneration =
      m_currentOutputCapabilityQueryState.BeginQuery(outputLifetimeGeneration);
  if (!queryGeneration)
    return false;

  m_outputImageDescription = m_output.get_image_description();
  if (!m_outputImageDescription)
  {
    static_cast<void>(m_currentOutputCapabilityQueryState.MarkFailed(
        outputLifetimeGeneration, *queryGeneration));
    if (m_capabilityLossHandler)
      m_capabilityLossHandler();
    return false;
  }

  m_outputImageDescription.on_ready() =
      [this, outputLifetimeGeneration, queryGeneration = *queryGeneration](uint32_t)
  {
    if (!m_currentOutputCapabilityQueryState.MarkReady(
            outputLifetimeGeneration, queryGeneration))
      return;
    CLog::Log(LOGDEBUG,
              "WAYLAND-OUTPUT-CAPABILITY query ready outputGeneration={} queryGeneration={}",
              outputLifetimeGeneration, queryGeneration);
  };

  m_outputImageDescription.on_failed() =
      [this, outputLifetimeGeneration, queryGeneration = *queryGeneration](
          wayland::image_description_v1_cause, const std::string& message)
  {
    if (!m_currentOutputCapabilityQueryState.MarkFailed(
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

  if (lifetime->changed && !actions.bindCurrentOutput(lifetime->generation))
    return false;

  return actions.queryCurrentOutput(lifetime->generation);
}

bool CColorManager::SetOutput(uint32_t outputGlobalName, const wayland::output_t& output)
{
  if (!m_colorManager || !output || outputGlobalName == 0)
    return false;

  WaylandCurrentOutputCapabilityProtocolActions actions;
  actions.bindCurrentOutput = [this, &output, outputGlobalName](
                                  uint64_t outputLifetimeGeneration)
  {
    m_outputImageDescription = {};
    m_output = m_colorManager.get_output(output);
    if (!m_output)
    {
      if (m_capabilityLossHandler)
        m_capabilityLossHandler();
      return false;
    }

    m_output.on_image_description_changed() = [this, outputLifetimeGeneration]
    {
      if (!m_currentOutputCapabilityQueryState.IsCurrentOutputLifetime(
              outputLifetimeGeneration))
        return;
      if (m_outputChangeHandler)
        m_outputChangeHandler();
      static_cast<void>(QueryCurrentOutputImageDescription(outputLifetimeGeneration));
    };

    if (m_outputChangeHandler)
      m_outputChangeHandler();

    CLog::Log(LOGDEBUG,
              "WAYLAND-OUTPUT-CAPABILITY current output changed global={} outputGeneration={}",
              outputGlobalName, outputLifetimeGeneration);
    return true;
  };
  actions.queryCurrentOutput = [this](uint64_t outputLifetimeGeneration)
  { return QueryCurrentOutputImageDescription(outputLifetimeGeneration); };

  return RouteWaylandCurrentOutputCapabilityQuery(
      m_currentOutputCapabilityQueryState, outputGlobalName, actions);
}

bool CColorManager::UnsetOutput(uint32_t outputGlobalName)
{
  const auto previous = m_currentOutputCapabilityQueryState.GetSnapshot();
  if (!m_currentOutputCapabilityQueryState.ClearOutput(outputGlobalName))
    return false;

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
  return m_currentOutputCapabilityQueryState.GetSnapshot();
}

void CColorManager::SetSurface(const wayland::surface_t& surface)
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
}

void CColorManager::UnsetSurface()
{
  if (m_preparationOwner && !m_preparationOwner->EndSurfaceLifetime())
    CLog::Log(LOGERROR, "WAYLAND-PREPARATION surface retirement remains unresolved");

  if (m_colorManagementSurface)
    m_colorManagementSurface.unset_image_description();

  m_colorManagementSurface = {};
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetPreparingResourceAuthorityTarget() const
{
  return m_preparationOwner;
}

std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
CColorManager::GetOutputImageDescriptionPreparationPlatform() const
{
  return m_preparationPlatform;
}

size_t CColorManager::ProcessOutputImageDescriptionPreparationEvents(size_t maximumEvents)
{
  return m_preparationPlatform ? m_preparationPlatform->ProcessEvents(maximumEvents) : 0;
}

bool CColorManager::PrepareForOwnerAdmissionClose(std::chrono::milliseconds timeout)
{
  return !m_preparationOwner || m_preparationOwner->PrepareForOwnerAdmissionClose(timeout);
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
    m_colorManagementSurface.unset_image_description();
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
  m_colorManagementSurface.set_image_description(imageDescription, renderIntent);

  return true;
}

bool CColorManager::SetColorOutputSignal(const KODI::VIDEO::VideoOutputColorState& output)
{
  if (output.encoding == KODI::VIDEO::OutputEncoding::SDR_BT709)
  {
    if (!m_colorManagementSurface)
      return false;
    m_colorManagementSurface.unset_image_description();
    return true;
  }

  VideoPicture signal;
  signal.color_primaries = AVCOL_PRI_BT2020;
  if (output.encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020)
    signal.color_transfer = AVCOL_TRC_SMPTE2084;
  else if (output.encoding == KODI::VIDEO::OutputEncoding::HLG_BT2020)
    signal.color_transfer = AVCOL_TRC_ARIB_STD_B67;
  else
    return false;

  const auto& metadata = output.outputSignal.staticMetadata;
  if (metadata.masteringDisplay)
  {
    signal.hasDisplayMetadata = true;
    const auto rational = [](const KODI::VIDEO::VideoColorRational& value)
    { return AVRational{value.numerator, value.denominator}; };
    if (metadata.masteringDisplay->primaries)
    {
      signal.displayMetadata.has_primaries = 1;
      const auto& source = *metadata.masteringDisplay->primaries;
      const KODI::VIDEO::VideoChromaticity colors[] = {source.red, source.green, source.blue};
      for (size_t color = 0; color < 3; ++color)
      {
        signal.displayMetadata.display_primaries[color][0] = rational(colors[color].x);
        signal.displayMetadata.display_primaries[color][1] = rational(colors[color].y);
      }
      signal.displayMetadata.white_point[0] = rational(source.whitePoint.x);
      signal.displayMetadata.white_point[1] = rational(source.whitePoint.y);
    }
    if (metadata.masteringDisplay->luminance)
    {
      signal.displayMetadata.has_luminance = 1;
      signal.displayMetadata.min_luminance =
          rational(metadata.masteringDisplay->luminance->minimum);
      signal.displayMetadata.max_luminance =
          rational(metadata.masteringDisplay->luminance->maximum);
    }
  }
  if (metadata.contentLight)
  {
    signal.hasLightMetadata = true;
    signal.lightMetadata.MaxCLL = metadata.contentLight->maxCll;
    signal.lightMetadata.MaxFALL = metadata.contentLight->maxFall;
  }
  // This local compatibility adapter contains output-signal facts only. Raw
  // decoded-picture metadata remains available to legacy renderer paths but
  // cannot override policy-owned Linux GL signaling.
  return SetHDR(&signal);
}

bool CColorManager::IsHDRDisplay() const
{
  const CHDRCapabilities caps = GetDisplayHDRCapabilities();
  return caps.SupportsHDR10() || caps.SupportsHLG();
}

CHDRCapabilities CColorManager::GetDisplayHDRCapabilities() const
{
  CHDRCapabilities caps;
  if (m_callbackState->IsFeatureSupported(
          static_cast<uint32_t>(wayland::color_manager_v1_feature::parametric)) &&
      m_callbackState->IsPrimariesSupported(
          static_cast<uint32_t>(wayland::color_manager_v1_primaries::bt2020)))
  {
    if (m_callbackState->IsTransferSupported(
            static_cast<uint32_t>(wayland::color_manager_v1_transfer_function::st2084_pq)))
      caps.SetHDR10();

    if (m_callbackState->IsTransferSupported(
            static_cast<uint32_t>(wayland::color_manager_v1_transfer_function::hlg)))
      caps.SetHLG();
  }
  return caps;
}

WaylandColorCapabilityPublication CColorManager::GetColorCapabilityPublication() const
{
  return m_callbackState->GetPublication();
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

void CColorManager::SetSurface(const wayland::surface_t& /*surface*/)
{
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

CHDRCapabilities CColorManager::GetDisplayHDRCapabilities() const
{
  return {};
}

WaylandColorCapabilityPublication CColorManager::GetColorCapabilityPublication() const
{
  return m_callbackState->GetPublication();
}

std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
CColorManager::GetPreparingResourceAuthorityTarget() const
{
  return {};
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

bool CColorManager::PrepareForOwnerAdmissionClose(std::chrono::milliseconds /*timeout*/)
{
  return true;
}

#endif
