/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoDecodeOverride.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VaapiSettingsPolicy.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "rendering/GraphicsSessionAuthority.h"
#include "rendering/vulkan/decode/VulkanDecodeCapability.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include <libavcodec/defs.h>
}

namespace
{
using namespace KODI::VIDEO::SELECTION;
using namespace KODI::VIDEO::DECODE;
using KODI::RENDERING::CGraphicsSessionAuthority;
using KODI::RENDERING::GraphicsSessionCommitStatus;
using ::RenderBackend;

class CTestRouteWindowSystem final : public CWinSystemBase
{
public:
  explicit CTestRouteWindowSystem(std::string name) : m_name(std::move(name)) {}

  const std::string GetName() override { return m_name; }
  bool CreateNewWindow(const std::string&, bool, RESOLUTION_INFO&) override { return false; }
  bool ResizeWindow(int, int, int, int) override { return false; }
  bool SetFullScreen(bool, RESOLUTION_INFO&, bool) override { return false; }
  void Register(IDispResource*) override {}
  void Unregister(IDispResource*) override {}
  DisplayCapabilityQuery QueryDisplayCapabilities() const override
  {
    return {DisplayCapabilityQueryStatus::UNSUPPORTED};
  }

private:
  std::string m_name;
};

void Commit(CGraphicsSessionAuthority& authority, RenderBackend backend)
{
  ASSERT_EQ(authority.Commit(backend, backend == RenderBackend::VULKAN ? "wayland-vulkan"
                                                                       : "wayland"),
            GraphicsSessionCommitStatus::COMMITTED);
}

FfmpegBackendFormatEvidence Qualified(StartupDecodeOverride backend)
{
  return {backend, CapabilityState::QUALIFIED, CapabilityState::QUALIFIED,
          CapabilityState::QUALIFIED,
          {{FfmpegProcessingRequirement::NONE,
            FfmpegProcessingEvidenceState::NOT_REQUIRED}}};
}

struct HardwareOwnerState
{
  bool openSucceeds{true};
  int createCalls{0};
  int openCalls{0};
  int releaseCalls{0};
  int destroyed{0};
};

class CTestHardwareDecoder final : public IHardwareDecoder
{
public:
  explicit CTestHardwareDecoder(std::shared_ptr<HardwareOwnerState> state)
    : m_state(std::move(state))
  {
  }

  ~CTestHardwareDecoder() override { ++m_state->destroyed; }

  bool Open(AVCodecContext*, AVCodecContext*, AVPixelFormat format) override
  {
    ++m_state->openCalls;
    EXPECT_EQ(format, AV_PIX_FMT_VAAPI);
    return m_state->openSucceeds;
  }
  CDVDVideoCodec::VCReturn Decode(AVCodecContext*, AVFrame*) override
  {
    return CDVDVideoCodec::VC_ERROR;
  }
  bool GetPicture(AVCodecContext*, VideoPicture*) override { return false; }
  CDVDVideoCodec::VCReturn Check(AVCodecContext*) override { return CDVDVideoCodec::VC_NONE; }
  const std::string Name() override { return "c4sr-test-vaapi"; }
  long Release() override
  {
    ++m_state->releaseCalls;
    return IHardwareDecoder::Release();
  }

private:
  std::shared_ptr<HardwareOwnerState> m_state;
};

class CTestNegotiationCodec final : public CDVDVideoCodecFFmpeg
{
public:
  CTestNegotiationCodec(CProcessInfo& processInfo,
                        std::shared_ptr<HardwareOwnerState> hardwareState,
                        bool vaapiRegistered)
    : CDVDVideoCodecFFmpeg(processInfo),
      m_hardwareState(std::move(hardwareState)),
      m_vaapiRegistered(vaapiRegistered)
  {
  }

  [[nodiscard]] std::vector<std::string> GetHardwareAccelIdsForFormat() const override
  {
    return m_vaapiRegistered ? std::vector<std::string>{"vaapi-integrated"}
                             : std::vector<std::string>{};
  }
  [[nodiscard]] IHardwareDecoder* CreateHardwareAccelForFormat(const std::string& id,
                                                               AVPixelFormat) override
  {
    EXPECT_EQ(id, "vaapi-integrated");
    ++m_hardwareState->createCalls;
    return new CTestHardwareDecoder(m_hardwareState);
  }

private:
  std::shared_ptr<HardwareOwnerState> m_hardwareState;
  bool m_vaapiRegistered;
};

class CTestFfmpegFormatCallback
{
public:
  CTestFfmpegFormatCallback(RenderBackend renderer,
                            StartupDecodeOverride preference = StartupDecodeOverride::AUTO,
                            bool vaapiRegistered = true,
                            AVCodecID codecId = AV_CODEC_ID_H264)
    : processInfo(CProcessInfo::CreateInstance()),
      m_hardwareState(std::make_shared<HardwareOwnerState>()),
      codec(*processInfo, m_hardwareState, vaapiRegistered),
      m_renderer(renderer),
      m_preference(preference),
      m_codecId(codecId)
  {
    m_initialized = Initialize();
  }

  bool Initialize()
  {
    const char* const windowSystem = m_renderer == RenderBackend::VULKAN ? "wayland-vulkan"
                                                                          : "wayland";
    if (authority->Commit(m_renderer, windowSystem) != GraphicsSessionCommitStatus::COMMITTED)
    {
      ADD_FAILURE() << "Failed to commit test graphics session";
      return false;
    }
    const auto session = authority->Snapshot();
    if (!session)
    {
      ADD_FAILURE() << "Committed graphics session did not produce an identity";
      return false;
    }
    const auto order = ResolveDecoderBackendAttemptOrder(m_renderer, m_preference);
    if (!order.requestValid || !order.requestCompatible)
    {
      ADD_FAILURE() << "Test decoder preference is invalid or incompatible";
      return false;
    }
    if (!codec.SetPlaybackDecoderSelection(
            authority, *session, m_preference, m_preference,
            m_preference == StartupDecodeOverride::AUTO ? PreferenceSource::DEFAULT
                                                        : PreferenceSource::COMMAND_LINE,
            order.orderedBackends))
    {
      ADD_FAILURE() << "Failed to install test playback decoder selection";
      return false;
    }

    CDVDStreamInfo hints;
    hints.codec = m_codecId;
    CDVDVideoCodecFFmpegTestAccess::SetHints(codec, hints);
    const AVCodec* decoder = avcodec_find_decoder(m_codecId);
    if (!decoder)
    {
      ADD_FAILURE() << "FFmpeg has no decoder for callback test codec " << m_codecId;
      return false;
    }
    context = avcodec_alloc_context3(decoder);
    if (!context)
    {
      ADD_FAILURE() << "Could not allocate test AVCodecContext";
      return false;
    }
    context->codec_id = m_codecId;
    context->coded_width = 1920;
    context->coded_height = 1080;
    context->profile = m_codecId == AV_CODEC_ID_H264 ? AV_PROFILE_H264_HIGH : AV_PROFILE_UNKNOWN;
    context->sw_pix_fmt = AV_PIX_FMT_YUV420P;
    context->bits_per_raw_sample = 8;
    // Use a software codec that can be opened without codec extradata for the
    // real GetPicture()/EAGAIN path below. VC-1's decoder needs its sequence
    // header; the separate outer context still exercises the real VC-1 format
    // callback and the decoder-state transition under test.
    const AVCodec* receiveDecoder = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!receiveDecoder ||
        !CDVDVideoCodecFFmpegTestAccess::AllocateOwnedCodecContext(codec, receiveDecoder))
    {
      ADD_FAILURE() << "Could not allocate codec-owned test AVCodecContext";
      return false;
    }
    CDVDVideoCodecFFmpegTestAccess::InstallCallback(context, codec);
    return true;
  }

  ~CTestFfmpegFormatCallback() { avcodec_free_context(&context); }

  AVPixelFormat Call(const std::vector<AVPixelFormat>& offered)
  {
    EXPECT_TRUE(m_initialized);
    if (!m_initialized || !context)
      return AV_PIX_FMT_NONE;
    return context->get_format(context, offered.data());
  }

  std::unique_ptr<CProcessInfo> processInfo;
  std::shared_ptr<CGraphicsSessionAuthority> authority{
      std::make_shared<CGraphicsSessionAuthority>()};
  std::shared_ptr<HardwareOwnerState> m_hardwareState;
  CTestNegotiationCodec codec;
  AVCodecContext* context{nullptr};

private:
  RenderBackend m_renderer;
  StartupDecodeOverride m_preference;
  AVCodecID m_codecId;
  bool m_initialized{false};
};

TEST(TestDecoderSelectionIntegration, FactoryRoutingUsesTheActualWindowSystemOwner)
{
  CTestRouteWindowSystem waylandGl{"wayland"};
  CTestRouteWindowSystem waylandVulkan{"wayland-vulkan"};
  CTestRouteWindowSystem x11{"x11"};
  CTestRouteWindowSystem gbm{"gbm"};
  CTestRouteWindowSystem other{"platform default"};

  EXPECT_EQ(ResolveVideoCodecFactoryRoute(VideoCodecCreationUse::PLAYBACK, &waylandGl),
            VideoCodecFactoryRoute::INTEGRATED_WAYLAND);
  EXPECT_EQ(ResolveVideoCodecFactoryRoute(VideoCodecCreationUse::PLAYBACK, &waylandVulkan),
            VideoCodecFactoryRoute::INTEGRATED_WAYLAND);
  EXPECT_EQ(ResolveVideoCodecFactoryRoute(VideoCodecCreationUse::PLAYBACK, &x11),
            VideoCodecFactoryRoute::EXISTING_PLATFORM_ROUTE);
  EXPECT_EQ(ResolveVideoCodecFactoryRoute(VideoCodecCreationUse::PLAYBACK, &gbm),
            VideoCodecFactoryRoute::EXISTING_PLATFORM_ROUTE);
  EXPECT_EQ(ResolveVideoCodecFactoryRoute(VideoCodecCreationUse::PLAYBACK, &other),
            VideoCodecFactoryRoute::EXISTING_PLATFORM_ROUTE);
  EXPECT_EQ(ResolveVideoCodecFactoryRoute(VideoCodecCreationUse::PLAYBACK, nullptr),
            VideoCodecFactoryRoute::ACTIVE_WINDOW_SYSTEM_UNAVAILABLE);
  EXPECT_EQ(ResolveVideoCodecFactoryRoute(VideoCodecCreationUse::INSPECTION, nullptr),
            VideoCodecFactoryRoute::EXISTING_PLATFORM_ROUTE);
}

TEST(TestDecoderSelectionIntegration, LegacyVaapiPreferencesApplyOnlyOutsideIntegratedPlayback)
{
  EXPECT_TRUE(VAAPI::UsesLegacyDecoderPreferences(VAAPI::DecoderSelectionPath::LEGACY_PLATFORM));
  EXPECT_TRUE(VAAPI::ShouldExposeLegacySettings(VAAPI::DecoderSelectionPath::LEGACY_PLATFORM));
  EXPECT_TRUE(VAAPI::UsesLegacyDecoderPreferences(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION));
  EXPECT_FALSE(VAAPI::ShouldExposeLegacySettings(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION));
  EXPECT_FALSE(VAAPI::UsesLegacyDecoderPreferences(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK));
  EXPECT_FALSE(VAAPI::ShouldExposeLegacySettings(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK));
  EXPECT_FALSE(VAAPI::IsAllowedByLegacyPreferences(
      VAAPI::DecoderSelectionPath::LEGACY_PLATFORM, false, true, true));
  EXPECT_FALSE(VAAPI::IsAllowedByLegacyPreferences(
      VAAPI::DecoderSelectionPath::LEGACY_PLATFORM, true, false, true));
  EXPECT_FALSE(VAAPI::IsAllowedByLegacyPreferences(
      VAAPI::DecoderSelectionPath::LEGACY_PLATFORM, true, true, false));
  EXPECT_TRUE(VAAPI::IsAllowedByLegacyPreferences(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION, true, true, false));
  EXPECT_FALSE(VAAPI::IsAllowedByLegacyPreferences(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION, true, false, true));
  EXPECT_TRUE(VAAPI::IsAllowedByLegacyPreferences(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK, false, false, false));
}

TEST(TestDecoderSelectionIntegration, LegacyAndIntegratedVaapiRegistrationsAreRouteSeparated)
{
  const std::vector<std::string> registered{"vaapi", "vaapi-integrated", "other"};
  EXPECT_EQ(VAAPI::FilterHardwareAccelIdsForSelectionPath(
                registered, VAAPI::DecoderSelectionPath::LEGACY_PLATFORM),
            (std::vector<std::string>{"vaapi", "other"}));
  EXPECT_EQ(VAAPI::FilterHardwareAccelIdsForSelectionPath(
                registered, VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION),
            (std::vector<std::string>{"vaapi", "other"}));
  EXPECT_EQ(VAAPI::FilterHardwareAccelIdsForSelectionPath(
                registered, VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK),
            (std::vector<std::string>{"vaapi-integrated", "other"}));
}

TEST(TestDecoderSelectionIntegration, WaylandRequiresCommittedConsistentAuthority)
{
  CTestRouteWindowSystem waylandGl{"wayland"};
  CTestRouteWindowSystem waylandVulkan{"wayland-vulkan"};
  CGraphicsSessionAuthority missing;
  EXPECT_FALSE(ResolvePlaybackDecoderFactoryPlan(&missing, StartupDecodeOverride::AUTO, false,
                                                 false)
                   .accepted);

  CGraphicsSessionAuthority glAuthority;
  ASSERT_EQ(glAuthority.Commit(RenderBackend::OPENGL, "wayland"),
            GraphicsSessionCommitStatus::COMMITTED);
  auto glSession = glAuthority.Snapshot();
  ASSERT_TRUE(glSession);
  EXPECT_TRUE(IsGraphicsSessionConsistentWithWindowSystem(waylandGl, *glSession));
  EXPECT_FALSE(IsGraphicsSessionConsistentWithWindowSystem(waylandVulkan, *glSession));

  CGraphicsSessionAuthority vulkanAuthority;
  ASSERT_EQ(vulkanAuthority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            GraphicsSessionCommitStatus::COMMITTED);
  auto vulkanSession = vulkanAuthority.Snapshot();
  ASSERT_TRUE(vulkanSession);
  EXPECT_TRUE(IsGraphicsSessionConsistentWithWindowSystem(waylandVulkan, *vulkanSession));
  EXPECT_FALSE(IsGraphicsSessionConsistentWithWindowSystem(waylandGl, *vulkanSession));
  vulkanAuthority.Retire();
  EXPECT_FALSE(ResolvePlaybackDecoderFactoryPlan(&vulkanAuthority,
                                                 StartupDecodeOverride::AUTO, false, false)
                   .accepted);
}

TEST(TestDecoderSelectionIntegration, CommittedRendererWinsOverPendingPreference)
{
  CGraphicsSessionAuthority authority;
  ASSERT_EQ(authority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            GraphicsSessionCommitStatus::COMMITTED);
  // The next-start saved renderer is deliberately not an input to this production factory plan.
  const StartupRendererOverride pendingSavedRenderer = StartupRendererOverride::GL;
  static_cast<void>(pendingSavedRenderer);
  const auto plan = ResolvePlaybackDecoderFactoryPlan(
      &authority, StartupDecodeOverride::AUTO, false, false);
  ASSERT_TRUE(plan.accepted);
  EXPECT_EQ(plan.renderer, RenderBackend::VULKAN);
  EXPECT_EQ(plan.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
}

TEST(TestDecoderSelectionIntegration, PlaybackFactoryPlanUsesCommittedVulkanAuthority)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);

  const auto plan = ResolvePlaybackDecoderFactoryPlan(
      &authority, StartupDecodeOverride::AUTO, false, false);
  ASSERT_TRUE(plan.accepted);
  EXPECT_TRUE(plan.sessionValid);
  EXPECT_EQ(plan.renderer, RenderBackend::VULKAN);
  EXPECT_EQ(plan.preferenceSource, PreferenceSource::DEFAULT);
  EXPECT_EQ(plan.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
}

TEST(TestDecoderSelectionIntegration, PlaybackFactoryPlanUsesCommittedOpenGlAndRejectsVulkan)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::OPENGL);

  const auto automatic = ResolvePlaybackDecoderFactoryPlan(
      &authority, StartupDecodeOverride::AUTO, false, false);
  ASSERT_TRUE(automatic.accepted);
  EXPECT_EQ(automatic.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));

  const auto incompatible = ResolvePlaybackDecoderFactoryPlan(
      &authority, StartupDecodeOverride::VULKAN, true, false);
  EXPECT_FALSE(incompatible.accepted);
  EXPECT_EQ(incompatible.rejection, RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestDecoderSelectionIntegration, SavedDecoderPreferenceIsExactAgainstCommittedRenderer)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);

  const auto savedVaapi = ResolveStartupDecoderPreference(std::nullopt,
                                                          std::string_view{"vaapi"});
  ASSERT_TRUE(savedVaapi.valid);
  const auto vaapiPlan = ResolvePlaybackDecoderFactoryPlan(
      &authority, savedVaapi.value, false, false, savedVaapi.source);
  ASSERT_TRUE(vaapiPlan.accepted);
  EXPECT_EQ(vaapiPlan.preferenceSource, PreferenceSource::SAVED);
  EXPECT_EQ(vaapiPlan.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI}));

  CGraphicsSessionAuthority openGlAuthority;
  Commit(openGlAuthority, RenderBackend::OPENGL);
  const auto savedVulkan = ResolveStartupDecoderPreference(std::nullopt,
                                                           std::string_view{"vulkan"});
  ASSERT_TRUE(savedVulkan.valid);
  const auto incompatible = ResolvePlaybackDecoderFactoryPlan(
      &openGlAuthority, savedVulkan.value, false, false, savedVulkan.source);
  EXPECT_FALSE(incompatible.accepted);
  EXPECT_EQ(incompatible.rejection, RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestDecoderSelectionIntegration, IntegratedPlaybackPlanIsWaylandSessionScoped)
{
  CGraphicsSessionAuthority waylandAuthority;
  Commit(waylandAuthority, RenderBackend::OPENGL);
  const auto wayland = waylandAuthority.Snapshot();
  ASSERT_TRUE(wayland);
  EXPECT_TRUE(IsIntegratedWaylandPlaybackSession(*wayland));

  CGraphicsSessionAuthority x11Authority;
  ASSERT_EQ(x11Authority.Commit(RenderBackend::OPENGL, "x11"),
            GraphicsSessionCommitStatus::COMMITTED);
  const auto x11 = x11Authority.Snapshot();
  ASSERT_TRUE(x11);
  EXPECT_FALSE(IsIntegratedWaylandPlaybackSession(*x11));
}

TEST(TestDecoderSelectionIntegration, ExplicitFactoryPreferenceIsExactAndTracksItsSource)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);

  for (const auto backend : {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
                             StartupDecodeOverride::SOFTWARE})
  {
    const auto plan = ResolvePlaybackDecoderFactoryPlan(&authority, backend, true, false);
    ASSERT_TRUE(plan.accepted);
    EXPECT_EQ(plan.preferenceSource, PreferenceSource::COMMAND_LINE);
    EXPECT_EQ(plan.orderedBackends, (std::vector<StartupDecodeOverride>{backend}));
  }

  const auto forceSoftware = ResolvePlaybackDecoderFactoryPlan(
      &authority, StartupDecodeOverride::AUTO, false, true);
  ASSERT_TRUE(forceSoftware.accepted);
  EXPECT_EQ(forceSoftware.preferenceSource, PreferenceSource::STREAM_CONSTRAINT);
  EXPECT_EQ(forceSoftware.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::SOFTWARE}));
}

TEST(TestDecoderSelectionIntegration, PackedProfile7DiagnosticConstraintRemainsSoftwareOnly)
{
  CDVDStreamInfo packedProfile7;
  packedProfile7.codec = AV_CODEC_ID_HEVC;
  packedProfile7.dovi.dv_profile = 7;
  EXPECT_TRUE(CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(packedProfile7, true));

  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);
  const auto plan = ResolvePlaybackDecoderFactoryPlan(
      &authority, StartupDecodeOverride::AUTO, false,
      CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(packedProfile7, true));
  ASSERT_TRUE(plan.accepted);
  EXPECT_EQ(plan.preferenceSource, PreferenceSource::STREAM_CONSTRAINT);
  EXPECT_EQ(plan.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::SOFTWARE}));

  packedProfile7.containerAssociation = ContainerVideoStreamAssociation{};
  EXPECT_FALSE(CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(packedProfile7, true));
}

TEST(TestDecoderSelectionIntegration, MissingOrRetiredGraphicsSessionCannotPlanPlayback)
{
  EXPECT_FALSE(ResolvePlaybackDecoderFactoryPlan(nullptr, StartupDecodeOverride::AUTO, false,
                                                 false)
                   .accepted);

  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);
  authority.Retire();
  const auto plan =
      ResolvePlaybackDecoderFactoryPlan(&authority, StartupDecodeOverride::AUTO, false, false);
  EXPECT_FALSE(plan.accepted);
  EXPECT_FALSE(plan.sessionValid);
  // Snapshot() intentionally hides both a never-committed and a retired session. The owner
  // reports the only fact available to this consumer: no committed session is currently
  // available.
  EXPECT_EQ(plan.rejection, RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED);
}

TEST(TestDecoderSelectionIntegration, GetFormatAdapterRanksVulkanBeforeOtherOfferedFormats)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);

  const std::vector<FfmpegBackendFormatEvidence> vaapiFirst{
      Qualified(StartupDecodeOverride::VAAPI), Qualified(StartupDecodeOverride::SOFTWARE),
      Qualified(StartupDecodeOverride::VULKAN)};
  const std::vector<FfmpegBackendFormatEvidence> vulkanFirst{
      Qualified(StartupDecodeOverride::VULKAN), Qualified(StartupDecodeOverride::SOFTWARE),
      Qualified(StartupDecodeOverride::VAAPI)};

  const auto first = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::AUTO, vaapiFirst);
  const auto second = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::AUTO, vulkanFirst);
  ASSERT_TRUE(first.requestCanBeSatisfied);
  ASSERT_TRUE(second.requestCanBeSatisfied);
  EXPECT_EQ(first.orderedProvisionalCandidates, second.orderedProvisionalCandidates);
  EXPECT_EQ(first.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
}

TEST(TestDecoderSelectionIntegration, GetFormatAdapterNeverOffersVulkanVideoUnderOpenGl)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::OPENGL);

  const auto result = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::AUTO,
      {Qualified(StartupDecodeOverride::VULKAN), Qualified(StartupDecodeOverride::SOFTWARE),
       Qualified(StartupDecodeOverride::VAAPI)});
  ASSERT_TRUE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.renderer, RenderBackend::OPENGL);
  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));

  const auto explicitVulkan = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::VULKAN, {Qualified(StartupDecodeOverride::VULKAN)});
  EXPECT_FALSE(explicitVulkan.requestCanBeSatisfied);
  EXPECT_EQ(explicitVulkan.requestRejection,
            RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestDecoderSelectionIntegration, StreamRequirementsFilterBeforeRendererPreferenceOrder)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);

  struct StreamCase
  {
    const char* name;
    FfmpegBackendFormatEvidence vulkan;
    FfmpegBackendFormatEvidence vaapi;
    FfmpegBackendFormatEvidence software;
    std::vector<StartupDecodeOverride> expected;
  };

  auto qualifiedVulkan = Qualified(StartupDecodeOverride::VULKAN);
  auto qualifiedVaapi = Qualified(StartupDecodeOverride::VAAPI);
  auto qualifiedSoftware = Qualified(StartupDecodeOverride::SOFTWARE);
  auto unsupportedVulkan = qualifiedVulkan;
  unsupportedVulkan.streamRequirements = CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED;
  auto unsupportedVaapi = qualifiedVaapi;
  unsupportedVaapi.streamRequirements = CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED;
  auto unknownProcessingVulkan = qualifiedVulkan;
  unknownProcessingVulkan.processingFacts = {{FfmpegProcessingRequirement::DOLBY_VISION_FEL,
                                              FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY}};
  auto unknownProcessingVaapi = qualifiedVaapi;
  unknownProcessingVaapi.processingFacts = {{FfmpegProcessingRequirement::DOLBY_VISION_FEL,
                                             FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY}};
  auto hdr10Vulkan = qualifiedVulkan;
  auto hdr10Vaapi = qualifiedVaapi;
  auto hdr10Software = qualifiedSoftware;
  const std::vector<FfmpegProcessingFact> hdr10Facts{{
      FfmpegProcessingRequirement::STATIC_COLOUR_METADATA,
      FfmpegProcessingEvidenceState::SHARED_AVFRAME_METADATA_PATH}};
  hdr10Vulkan.processingFacts = hdr10Facts;
  hdr10Vaapi.processingFacts = hdr10Facts;
  hdr10Software.processingFacts = hdr10Facts;
  auto hdr10PlusVulkan = qualifiedVulkan;
  auto hdr10PlusVaapi = qualifiedVaapi;
  auto hdr10PlusSoftware = qualifiedSoftware;
  const std::vector<FfmpegProcessingFact> hdr10PlusFacts{{
      FfmpegProcessingRequirement::DYNAMIC_HDR_METADATA,
      FfmpegProcessingEvidenceState::SHARED_AVFRAME_METADATA_PATH}};
  hdr10PlusVulkan.processingFacts = hdr10PlusFacts;
  hdr10PlusVaapi.processingFacts = hdr10PlusFacts;
  hdr10PlusSoftware.processingFacts = hdr10PlusFacts;
  auto dovi81Vulkan = qualifiedVulkan;
  auto dovi81Vaapi = qualifiedVaapi;
  auto dovi81Software = qualifiedSoftware;
  const std::vector<FfmpegProcessingFact> dovi81Facts{{
      FfmpegProcessingRequirement::DOLBY_VISION_RPU,
      FfmpegProcessingEvidenceState::SHARED_AVFRAME_METADATA_PATH}};
  dovi81Vulkan.processingFacts = dovi81Facts;
  dovi81Vaapi.processingFacts = dovi81Facts;
  dovi81Software.processingFacts = dovi81Facts;
  auto interlacedVulkan = qualifiedVulkan;
  auto interlacedVaapi = qualifiedVaapi;
  auto interlacedSoftware = qualifiedSoftware;
  const std::vector<FfmpegProcessingFact> interlacedFacts{{
      FfmpegProcessingRequirement::DEINTERLACING,
      FfmpegProcessingEvidenceState::SHARED_DEINTERLACING_PATH}};
  interlacedVulkan.processingFacts = interlacedFacts;
  interlacedVaapi.processingFacts = interlacedFacts;
  interlacedSoftware.processingFacts = interlacedFacts;

  const std::vector<StreamCase> cases{
      {"HEVC Main10", qualifiedVulkan, qualifiedVaapi, qualifiedSoftware,
       {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
        StartupDecodeOverride::SOFTWARE}},
      {"AV1 8K", qualifiedVulkan, unsupportedVaapi, qualifiedSoftware,
       {StartupDecodeOverride::VULKAN, StartupDecodeOverride::SOFTWARE}},
      {"Xvid", unsupportedVulkan, unsupportedVaapi, qualifiedSoftware,
       {StartupDecodeOverride::SOFTWARE}},
      {"HDR10", hdr10Vulkan, hdr10Vaapi, hdr10Software,
       {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
        StartupDecodeOverride::SOFTWARE}},
      {"HDR10+", hdr10PlusVulkan, hdr10PlusVaapi, hdr10PlusSoftware,
       {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
        StartupDecodeOverride::SOFTWARE}},
      {"Dolby Vision 8.1", dovi81Vulkan, dovi81Vaapi, dovi81Software,
       {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
        StartupDecodeOverride::SOFTWARE}},
      {"Dolby Vision Profile 7 FEL", unknownProcessingVulkan, unknownProcessingVaapi,
       unknownProcessingVulkan, {}},
      {"Interlaced H.264", interlacedVulkan, interlacedVaapi, interlacedSoftware,
       {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
        StartupDecodeOverride::SOFTWARE}},
  };

  for (const auto& stream : cases)
  {
    SCOPED_TRACE(stream.name);
    const auto selection = ResolveFfmpegDecoderAttemptOrder(
        authority, StartupDecodeOverride::AUTO, {stream.vaapi, stream.software, stream.vulkan});
    EXPECT_EQ(selection.requestCanBeSatisfied, !stream.expected.empty());
    EXPECT_EQ(selection.orderedProvisionalCandidates, stream.expected);
  }
}

TEST(TestDecoderSelectionIntegration, ProcessingEvidenceSeparatesAbsenceSharedPathAndUnknown)
{
  EXPECT_EQ(ResolveFfmpegProcessingCapability(
                {{FfmpegProcessingRequirement::NONE,
                  FfmpegProcessingEvidenceState::NOT_REQUIRED}}),
            CapabilityState::NOT_REQUIRED);
  EXPECT_EQ(ResolveFfmpegProcessingCapability(
                {{FfmpegProcessingRequirement::DYNAMIC_HDR_METADATA,
                  FfmpegProcessingEvidenceState::SHARED_AVFRAME_METADATA_PATH}}),
            CapabilityState::SHARED_PATH_AVAILABLE);
  EXPECT_EQ(ResolveFfmpegProcessingCapability(
                {{FfmpegProcessingRequirement::DOLBY_VISION_FEL,
                  FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY}}),
            CapabilityState::UNKNOWN);
  EXPECT_EQ(ResolveFfmpegProcessingCapability(
                {{FfmpegProcessingRequirement::DOLBY_VISION_FEL,
                  FfmpegProcessingEvidenceState::INCOMPATIBLE}}),
            CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED);
  const std::vector<FfmpegProcessingFact> mixedEvidence{
      {FfmpegProcessingRequirement::DOLBY_VISION_FEL,
       FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY},
      {FfmpegProcessingRequirement::DOLBY_VISION_FEL,
       FfmpegProcessingEvidenceState::INCOMPATIBLE}};
  auto reversedEvidence = mixedEvidence;
  std::reverse(reversedEvidence.begin(), reversedEvidence.end());
  EXPECT_EQ(ResolveFfmpegProcessingCapability(mixedEvidence),
            CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED);
  EXPECT_EQ(ResolveFfmpegProcessingCapability(reversedEvidence),
            CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestDecoderSelectionIntegration, KnownProcessingIncompatibilityRejectsProvisionalCandidate)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);
  auto vulkan = Qualified(StartupDecodeOverride::VULKAN);
  vulkan.processingFacts = {{FfmpegProcessingRequirement::DOLBY_VISION_FEL,
                             FfmpegProcessingEvidenceState::INCOMPATIBLE}};
  const auto result = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::AUTO,
      {vulkan, Qualified(StartupDecodeOverride::VAAPI),
       Qualified(StartupDecodeOverride::SOFTWARE)});
  ASSERT_TRUE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
  const auto decision = std::find_if(
      result.decisions.begin(), result.decisions.end(),
      [](const auto& item) { return item.backend == StartupDecodeOverride::VULKAN; });
  ASSERT_NE(decision, result.decisions.end());
  EXPECT_EQ(decision->reason, RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestDecoderSelectionIntegration, UnknownImporterEvidenceDoesNotBlockProvisionalDecoderOrder)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);
  const auto result = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::AUTO,
      {Qualified(StartupDecodeOverride::VULKAN), Qualified(StartupDecodeOverride::VAAPI),
       Qualified(StartupDecodeOverride::SOFTWARE)});
  ASSERT_TRUE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
  for (const auto& decision : result.decisions)
  {
    if (decision.eligibility == DecoderPreparationEligibility::PROVISIONAL_ELIGIBLE)
    {
      EXPECT_TRUE(decision.rendererResourceEvidencePending);
    }
  }
}

TEST(TestDecoderSelectionIntegration, ExplicitHardwareDoesNotSubstituteAroundUnknownFel)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);
  auto explicitVulkan = Qualified(StartupDecodeOverride::VULKAN);
  explicitVulkan.processingFacts = {{FfmpegProcessingRequirement::DOLBY_VISION_FEL,
                                    FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY}};
  const auto result = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::VULKAN,
      {explicitVulkan, Qualified(StartupDecodeOverride::SOFTWARE)});
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
  EXPECT_EQ(result.requestRejection, RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestDecoderSelectionIntegration, ExplicitFormatSelectionDoesNotSubstituteSoftware)
{
  CGraphicsSessionAuthority authority;
  Commit(authority, RenderBackend::VULKAN);

  const auto result = ResolveFfmpegDecoderAttemptOrder(
      authority, StartupDecodeOverride::VAAPI,
      {Qualified(StartupDecodeOverride::SOFTWARE), Qualified(StartupDecodeOverride::VULKAN)});
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
}

TEST(TestDecoderSelectionIntegration, AdmissionFallbackUsesPolicyOrderAndAttemptsEachOnce)
{
  const std::vector<StartupDecodeOverride> candidates{
      StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
      StartupDecodeOverride::SOFTWARE};
  std::vector<StartupDecodeOverride> attempted;
  const auto selected = TryDecoderCandidatesInPolicyOrder<int>(
      candidates, [&](StartupDecodeOverride candidate) -> std::optional<int>
      {
        attempted.push_back(candidate);
        return candidate == StartupDecodeOverride::SOFTWARE ? std::optional<int>{7}
                                                            : std::nullopt;
      });
  ASSERT_TRUE(selected);
  EXPECT_EQ(selected->backend, StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(selected->result, 7);
  EXPECT_EQ(attempted, candidates);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatPrefersVulkanWhenVaapiAndSoftwareAreOfferedFirst)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_YUV420P, AV_PIX_FMT_VAAPI, AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VULKAN);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VULKAN);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedPixelFormat(harness.codec), AV_PIX_FMT_VULKAN);
  EXPECT_TRUE(CDVDVideoCodecFFmpegTestAccess::VulkanDecodeSessionSelected(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, H264HighProfileUsesQualifiedVulkanVideo)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  EXPECT_EQ(
      harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_VAAPI, AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE}),
      AV_PIX_FMT_VULKAN);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VULKAN);
}

TEST(TestDecoderSelectionIntegration, H264Hi10PRejectsUnsupportedVulkanAndFallsBackToSoftware)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::HW_SINGLE);
  harness.context->profile = AV_PROFILE_H264_HIGH_10;
  harness.context->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;
  harness.context->bits_per_raw_sample = 10;
  harness.m_hardwareState->openSucceeds = false;

  const std::vector<AVPixelFormat> offered{AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI,
                                           AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE};
  EXPECT_EQ(harness.Call(offered), AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedPixelFormat(harness.codec),
            AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->openCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->releaseCalls, 1);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(harness.codec));

  // FFmpeg may repeat the format callback. The committed software format is returned only when
  // still offered; no alternate decoder is initialized and no renegotiation loop is introduced.
  EXPECT_EQ(harness.Call(offered), AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}), AV_PIX_FMT_NONE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
}

TEST(TestDecoderSelectionIntegration, H264Hi10P720pRejectsUnsupportedVulkanAndFallsBackToSoftware)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  harness.context->coded_width = 1280;
  harness.context->coded_height = 720;
  harness.context->profile = AV_PROFILE_H264_HIGH_10;
  harness.context->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;
  harness.context->bits_per_raw_sample = 10;
  harness.m_hardwareState->openSucceeds = false;

  EXPECT_EQ(
      harness.Call({AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE}),
      AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(harness.m_hardwareState->openCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->releaseCalls, 1);
}

TEST(TestDecoderSelectionIntegration, H264Hi10PUsesVaapiWhenItCanOpen)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  harness.context->profile = AV_PROFILE_H264_HIGH_10;
  harness.context->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;
  harness.context->bits_per_raw_sample = 10;
  harness.m_hardwareState->openSucceeds = true;

  EXPECT_EQ(
      harness.Call({AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE}),
      AV_PIX_FMT_VAAPI);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VAAPI);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->openCalls, 1);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(harness.codec));
}

TEST(TestDecoderSelectionIntegration, ExplicitVulkanHi10PRejectsWithoutVaapiSubstitution)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  harness.context->profile = AV_PROFILE_H264_HIGH_10;
  harness.context->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;
  harness.context->bits_per_raw_sample = 10;

  EXPECT_EQ(
      harness.Call({AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE}),
      AV_PIX_FMT_NONE);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, ExplicitSoftwareHi10PUsesOnlySoftwareFormat)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::SOFTWARE);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  harness.context->profile = AV_PROFILE_H264_HIGH_10;
  harness.context->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;
  harness.context->bits_per_raw_sample = 10;

  EXPECT_EQ(
      harness.Call({AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE}),
      AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, ExplicitVaapiHi10PFailureDoesNotSubstituteSoftware)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::VAAPI);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  harness.context->profile = AV_PROFILE_H264_HIGH_10;
  harness.context->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;
  harness.context->bits_per_raw_sample = 10;
  harness.m_hardwareState->openSucceeds = false;

  EXPECT_EQ(
      harness.Call({AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE}),
      AV_PIX_FMT_NONE);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->releaseCalls, 1);
}

TEST(TestDecoderSelectionIntegration, HevcMain10KeepsQualifiedVulkanPriority)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, true,
                                    AV_CODEC_ID_HEVC);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  harness.context->profile = AV_PROFILE_HEVC_MAIN_10;
  harness.context->sw_pix_fmt = AV_PIX_FMT_YUV420P10LE;
  harness.context->bits_per_raw_sample = 10;
  EXPECT_EQ(
      harness.Call({AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_VAAPI, AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE}),
      AV_PIX_FMT_VULKAN);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VULKAN);
}

TEST(TestDecoderSelectionIntegration, Mpeg2AndVc1UseSoftwareWithoutQualifiedHardware)
{
  for (const AVCodecID codecId : {AV_CODEC_ID_MPEG2VIDEO, AV_CODEC_ID_VC1})
  {
    CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, false,
                                      codecId);
    EXPECT_EQ(harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}), AV_PIX_FMT_YUV420P);
    EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
              StartupDecodeOverride::SOFTWARE);
  }
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatSelectsVaapiWhenVulkanIsUnavailable)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  const auto selected = harness.Call(
      {AV_PIX_FMT_YUV420P, AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VAAPI);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VAAPI);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->openCalls, 1);
  ASSERT_NE(harness.codec.GetHWAccel(), nullptr);
  EXPECT_TRUE(CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(harness.codec) == false);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatExplicitVulkanSucceedsOnlyThroughVulkan)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN,
                                    StartupDecodeOverride::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VULKAN);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VULKAN);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
  EXPECT_TRUE(CDVDVideoCodecFFmpegTestAccess::VulkanDecodeSessionSelected(harness.codec));
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatExplicitVaapiSucceedsOnlyThroughVaapi)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN,
                                    StartupDecodeOverride::VAAPI);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P, AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VAAPI);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VAAPI);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->openCalls, 1);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(harness.codec));
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatUsesSoftwareWhenItIsTheOnlyOfferedFormat)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  const auto selected = harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatRetiresUnselectedVulkanSessionBeforeVaapi)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VAAPI);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VAAPI);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatReleasesFailedVaapiBeforeSoftwareFallback)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  harness.m_hardwareState->openSucceeds = false;
  const auto selected = harness.Call(
      {AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->openCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->releaseCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->destroyed, 1);
  EXPECT_EQ(harness.codec.GetHWAccel(), nullptr);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatKeepsExplicitVulkanExact)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN,
                                    StartupDecodeOverride::VULKAN);
  const auto selected = harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_NONE);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatKeepsExplicitVaapiExactOnOpenFailure)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN,
                                    StartupDecodeOverride::VAAPI);
  harness.m_hardwareState->openSucceeds = false;
  const auto selected = harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_NONE);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->releaseCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->destroyed, 1);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatExplicitSoftwareDoesNotInitializeHardware)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN,
                                    StartupDecodeOverride::SOFTWARE);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(harness.codec));
}

TEST(TestDecoderSelectionIntegration, ExplicitSoftwareHevcPreservesMultithreadedDecoderState)
{
  // An explicit HEVC software open configures SW_MULTI before avcodec_open2().
  // C4's integrated format callback must then retain that state instead of
  // implicitly lowering it to SW_SINGLE or attempting VAAPI.
  CTestFfmpegFormatCallback harness(RenderBackend::OPENGL,
                                    StartupDecodeOverride::SOFTWARE, true, AV_CODEC_ID_HEVC);
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_MULTI);

  EXPECT_EQ(harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE}),
            AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::GetDecoderState(harness.codec),
            CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_MULTI);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatOpenGlExcludesVulkanEvenWhenOffered)
{
  CTestFfmpegFormatCallback harness(RenderBackend::OPENGL);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P, AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VAAPI);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VAAPI);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(harness.codec));
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatOpenGlVaapiFailureFallsBackToSoftware)
{
  CTestFfmpegFormatCallback harness(RenderBackend::OPENGL);
  harness.m_hardwareState->openSucceeds = false;
  const auto selected = harness.Call(
      {AV_PIX_FMT_VAAPI, AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->releaseCalls, 1);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatRenegotiationPreservesSelectedBackend)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  const auto first = harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  ASSERT_EQ(first, AV_PIX_FMT_VAAPI);
  ASSERT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VAAPI);
  const auto repeated = harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE});
  EXPECT_EQ(repeated, AV_PIX_FMT_VAAPI);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);

  const auto changed = harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(changed, AV_PIX_FMT_NONE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VAAPI);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatRejectsRetiredSessionBeforeOwnerCreation)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  harness.authority->Retire();
  const auto selected = harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_NONE);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatAllowsPrimaryAttemptWhilePackedFelIsPending)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_HEVC;
  hints.dovi.dv_profile = 7;
  hints.dovi.el_present_flag = 1;
  hints.dovi.rpu_present_flag = 1;
  CDVDVideoCodecFFmpegTestAccess::SetHints(harness.codec, hints);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  CDVDVideoCodecFFmpegTestAccess::SetPackedFelContributorReady(harness.codec, false);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VULKAN);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::VULKAN);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);

  const auto felFacts = ClassifyFfmpegDolbyVisionFelFacts(true, true, true, false, false);
  EXPECT_EQ(felFacts.topology, FfmpegFelContributorTopology::PACKED_ACCESS_UNIT);
  EXPECT_EQ(felFacts.residual, FfmpegFelResidualEvidence::UNRESOLVED_UNTIL_PICTURE_METADATA);
  const auto processing = ResolveFfmpegProcessingCapability(MakeFfmpegProcessingFacts(
      false, false, true, felFacts, false, true, true));
  EXPECT_EQ(processing, CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING);
  EXPECT_NE(processing, CapabilityState::QUALIFIED);

  auto vulkan = Qualified(StartupDecodeOverride::VULKAN);
  vulkan.processingFacts = MakeFfmpegProcessingFacts(false, false, true, felFacts, false, true,
                                                      true);
  const auto order = ResolveFfmpegDecoderAttemptOrder(
      *harness.authority, StartupDecodeOverride::AUTO,
      {vulkan, Qualified(StartupDecodeOverride::VAAPI),
       Qualified(StartupDecodeOverride::SOFTWARE)});
  EXPECT_EQ(order.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
  ASSERT_FALSE(order.decisions.empty());
  EXPECT_TRUE(order.decisions.front().mandatoryProcessingEvidencePending);

  KODI::VIDEO::VideoSourceColorState felSource;
  felSource.classification = KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  felSource.dolbyVision.emplace();
  felSource.dolbyVision->residualRequirement =
      KODI::VIDEO::DolbyVisionResidualRequirement::REQUIRED;
  EXPECT_EQ(CDVDVideoCodecFFmpeg::ResolvePackedP7SecondaryProductionDecision(felSource),
            CDVDVideoCodecFFmpeg::PackedP7SecondaryProductionDecision::ENABLED);
  felSource.dolbyVision->residualRequirement = KODI::VIDEO::DolbyVisionResidualRequirement::NONE;
  EXPECT_EQ(CDVDVideoCodecFFmpeg::ResolvePackedP7SecondaryProductionDecision(felSource),
            CDVDVideoCodecFFmpeg::PackedP7SecondaryProductionDecision::DISABLED);
}

TEST(TestDecoderSelectionIntegration,
     ActualGetFormatDoesNotTreatPackedContributorProductionAsCapabilityEvidence)
{
  for (const bool contributorProductionEnabled : {false, true})
  {
    CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
    CDVDStreamInfo hints;
    hints.codec = AV_CODEC_ID_HEVC;
    hints.dovi.dv_profile = 7;
    hints.dovi.el_present_flag = 1;
    hints.dovi.rpu_present_flag = 1;
    CDVDVideoCodecFFmpegTestAccess::SetHints(harness.codec, hints);
    CDVDVideoCodecFFmpegTestAccess::SetPackedFelContributorReady(
        harness.codec, contributorProductionEnabled);
    CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
    const auto selected = harness.Call(
        {AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE});
    EXPECT_EQ(selected, AV_PIX_FMT_VULKAN);
    EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
              StartupDecodeOverride::VULKAN);
    EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
  }
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatKeepsContainerAssociatedFelDistinct)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_HEVC;
  hints.dovi.dv_profile = 7;
  hints.dovi.el_present_flag = 1;
  hints.dovi.rpu_present_flag = 1;
  ContainerVideoStreamAssociation association;
  association.role = ContainerVideoContributorRole::PRIMARY;
  association.streamPid = 0x1011;
  association.relatedContributorStreamPid = 0x1012;
  hints.containerAssociation = association;
  CDVDVideoCodecFFmpegTestAccess::SetHints(harness.codec, hints);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VULKAN);

  const auto felFacts = ClassifyFfmpegDolbyVisionFelFacts(true, true, true, true, false);
  EXPECT_EQ(felFacts.topology, FfmpegFelContributorTopology::CONTAINER_ASSOCIATED);
  EXPECT_EQ(ResolveFfmpegProcessingCapability(MakeFfmpegProcessingFacts(
                false, false, true, felFacts, false, true, true)),
            CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatExplicitVulkanFelPendingNeverSubstitutes)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::VULKAN);
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_HEVC;
  hints.dovi.dv_profile = 7;
  hints.dovi.el_present_flag = 1;
  hints.dovi.rpu_present_flag = 1;
  CDVDVideoCodecFFmpegTestAccess::SetHints(harness.codec, hints);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);

  const auto selected = harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_NONE);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatPrimaryOnlyP7DoesNotRequireFelResidual)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_HEVC;
  hints.codecOptions |= CODEC_PRIMARY_ONLY;
  hints.dovi.dv_profile = 7;
  hints.dovi.el_present_flag = 1;
  hints.dovi.rpu_present_flag = 1;
  CDVDVideoCodecFFmpegTestAccess::SetHints(harness.codec, hints);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VULKAN);
  EXPECT_TRUE(CDVDVideoCodecFFmpeg::AllowsPrimaryOnlyPicturePublication(hints));

  const auto felFacts = ClassifyFfmpegDolbyVisionFelFacts(true, true, true, false, true);
  EXPECT_TRUE(felFacts.primaryOnly);
  EXPECT_EQ(felFacts.residual,
            FfmpegFelResidualEvidence::NOT_REQUIRED_FROM_STREAM_CONFIGURATION);
  EXPECT_EQ(ResolveFfmpegProcessingCapability(MakeFfmpegProcessingFacts(
                false, false, true, felFacts, false, true, true)),
            CapabilityState::SHARED_PATH_AVAILABLE);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatP7WithoutEnhancementResidualUsesHardware)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_HEVC;
  hints.dovi.dv_profile = 7;
  hints.dovi.bl_present_flag = 1;
  hints.dovi.rpu_present_flag = 1;
  CDVDVideoCodecFFmpegTestAccess::SetHints(harness.codec, hints);
  CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(harness.codec, true);
  const auto selected = harness.Call(
      {AV_PIX_FMT_VULKAN, AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_VULKAN);

  const auto felFacts = ClassifyFfmpegDolbyVisionFelFacts(true, false, true, false, false);
  EXPECT_EQ(felFacts.residual,
            FfmpegFelResidualEvidence::NOT_REQUIRED_FROM_STREAM_CONFIGURATION);
  const auto processing = ResolveFfmpegProcessingCapability(MakeFfmpegProcessingFacts(
      false, false, true, felFacts, false, true, true));
  EXPECT_EQ(processing, CapabilityState::SHARED_PATH_AVAILABLE);
  EXPECT_NE(processing, CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING);
  EXPECT_NE(processing, CapabilityState::QUALIFIED);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatNoCompatibleFormatReturnsNone)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  const auto selected = harness.Call({AV_PIX_FMT_NONE});
  EXPECT_EQ(selected, AV_PIX_FMT_NONE);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
}

TEST(TestDecoderSelectionIntegration,
     ActualGetFormatAndReceiveKeepExplicitSoftwareVc1Operational)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN,
                                    StartupDecodeOverride::SOFTWARE, true, AV_CODEC_ID_VC1);
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_SINGLE);

  ASSERT_EQ(harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}), AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::GetDecoderState(harness.codec),
            CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_SINGLE);
  ASSERT_EQ(CDVDVideoCodecFFmpegTestAccess::PrepareReceive(harness.codec, AV_CODEC_ID_H264), 0);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::Receive(harness.codec), CDVDVideoCodec::VC_BUFFER);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatAndReceiveFallbackVc1RemainsOperational)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, true,
                                    AV_CODEC_ID_VC1);
  harness.m_hardwareState->openSucceeds = false;
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::HW_SINGLE);

  ASSERT_EQ(harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}),
            AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::GetDecoderState(harness.codec),
            CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_SINGLE);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->openCalls, 1);
  EXPECT_EQ(harness.m_hardwareState->releaseCalls, 1);
  ASSERT_EQ(CDVDVideoCodecFFmpegTestAccess::PrepareReceive(harness.codec, AV_CODEC_ID_H264), 0);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::Receive(harness.codec), CDVDVideoCodec::VC_BUFFER);
}

TEST(TestDecoderSelectionIntegration, ActualGetFormatSoftwareOnlyUnderVulkanDoesNotRequestReopen)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::HW_SINGLE);

  ASSERT_EQ(harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}), AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::GetDecoderState(harness.codec),
            CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_SINGLE);
  ASSERT_EQ(CDVDVideoCodecFFmpegTestAccess::PrepareReceive(harness.codec, AV_CODEC_ID_H264), 0);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::Receive(harness.codec), CDVDVideoCodec::VC_BUFFER);
}

TEST(TestDecoderSelectionIntegration, ExistingMultithreadedSoftwareStateSurvivesFormatSelection)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN);
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_MULTI);

  ASSERT_EQ(harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}), AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::GetDecoderState(harness.codec),
            CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::SW_MULTI);
  ASSERT_EQ(CDVDVideoCodecFFmpegTestAccess::PrepareReceive(harness.codec, AV_CODEC_ID_H264), 0);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::Receive(harness.codec), CDVDVideoCodec::VC_BUFFER);
}

TEST(TestDecoderSelectionIntegration, GenuineHardwareNegotiationFailureStillRequestsRecovery)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, false);
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::HW_SINGLE);

  EXPECT_EQ(harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE}), AV_PIX_FMT_NONE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::GetDecoderState(harness.codec),
            CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::HW_FAILED);
  EXPECT_FALSE(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec));
  ASSERT_EQ(CDVDVideoCodecFFmpegTestAccess::PrepareReceive(harness.codec, AV_CODEC_ID_H264), 0);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::Receive(harness.codec), CDVDVideoCodec::VC_REOPEN);
}

TEST(TestDecoderSelectionIntegration, UnknownProfileVc1SecondCallbackKeepsSelectedSoftwareRoute)
{
  CTestFfmpegFormatCallback harness(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, true,
                                    AV_CODEC_ID_VC1);
  CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
      harness.codec, CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting::HW_SINGLE);
  harness.context->profile = AV_PROFILE_UNKNOWN;

  ASSERT_EQ(harness.Call({AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}), AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  harness.context->profile = AV_PROFILE_VC1_ADVANCED;
  EXPECT_EQ(harness.Call({AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE}),
            AV_PIX_FMT_YUV420P);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedBackend(harness.codec),
            StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::SelectedPixelFormat(harness.codec),
            AV_PIX_FMT_YUV420P);
  EXPECT_EQ(harness.m_hardwareState->createCalls, 0);
  ASSERT_EQ(CDVDVideoCodecFFmpegTestAccess::PrepareReceive(harness.codec, AV_CODEC_ID_H264), 0);
  EXPECT_EQ(CDVDVideoCodecFFmpegTestAccess::Receive(harness.codec), CDVDVideoCodec::VC_BUFFER);
}

TEST(TestDecoderSelectionIntegration, ExplicitAttemptFailureIsTerminalWithoutSubstitution)
{
  const std::vector<StartupDecodeOverride> candidates{StartupDecodeOverride::VAAPI};
  std::vector<StartupDecodeOverride> attempted;
  const auto selected = TryDecoderCandidatesInPolicyOrder<int>(
      candidates, [&](StartupDecodeOverride candidate) -> std::optional<int>
      {
        attempted.push_back(candidate);
        return std::nullopt;
      });
  EXPECT_FALSE(selected);
  EXPECT_EQ(attempted, candidates);
}
} // namespace
