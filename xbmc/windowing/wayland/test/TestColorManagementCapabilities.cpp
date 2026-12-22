/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ColorManagementCapabilities.h"
#include "windowing/wayland/GamescopeHdrControlState.h"
#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/ImageDescriptionPreparationWayland.h"
#include "windowing/Signals.h"
#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "ServiceBroker.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "windowing/GuiSdrPeakLuminance.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <limits>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
uint64_t Begin(CWaylandColorCapabilityState& state, uint32_t globalName = 1)
{
  const auto result = state.BeginDiscovery(globalName);
  EXPECT_EQ(result.status, WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_NE(result.bindingGeneration, 0U);
  return result.bindingGeneration;
}
} // namespace

TEST(TestWaylandColorManagementCapabilities, CapabilityLossRequiresAvailableRemovalEdge)
{
  CWaylandColorCapabilityState state;
  EXPECT_FALSE(IsWaylandColorCapabilityLoss(
      state.GetPublication(), WaylandColorCapabilityUpdateStatus::UPDATED));

  const auto binding = state.BeginDiscovery(91);
  ASSERT_NE(binding.bindingGeneration, 0U);
  ASSERT_EQ(state.AdvertiseFeature(
                binding.bindingGeneration,
                WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.AdvertiseTransfer(binding.bindingGeneration,
                                    WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.AdvertisePrimaries(binding.bindingGeneration,
                                     WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.CompleteDiscovery(binding.bindingGeneration),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto available = state.GetPublication();

  EXPECT_TRUE(IsWaylandColorCapabilityLoss(
      available, WaylandColorCapabilityUpdateStatus::UPDATED));
  EXPECT_FALSE(IsWaylandColorCapabilityLoss(
      available, WaylandColorCapabilityUpdateStatus::UNCHANGED));
  EXPECT_FALSE(IsWaylandColorCapabilityLoss(
      available, WaylandColorCapabilityUpdateStatus::STALE_BINDING));
}

TEST(TestWaylandOutputAuthorityInvalidationSignal, RegistrationDestructionPreventsDelivery)
{
  using Handler = std::function<void(int)>;
  CSignalHandlerList<Handler> handlers;
  int deliveries{0};
  {
    auto registration = handlers.Register([&](int) { ++deliveries; });
    handlers.Invoke(1);
  }
  handlers.Invoke(2);

  EXPECT_EQ(deliveries, 1);
}

TEST(TestWaylandOutputAuthorityInvalidationSignal, ListDestructionMakesRegistrationHarmless)
{
  CSignalRegistration registration;
  {
    CSignalHandlerList<std::function<void()>> handlers;
    registration = handlers.Register([] {});
  }

  registration.Unregister();
}

TEST(TestWaylandColorManagementCapabilities, InitialUnavailableAndDiscoveryIncompleteAreExplicit)
{
  CWaylandColorCapabilityState state;
  const auto unavailable = state.GetSnapshot();
  EXPECT_TRUE(unavailable.IsStructurallyValid());
  EXPECT_EQ(unavailable.status, WaylandColorCapabilityStatus::UNAVAILABLE);
  EXPECT_EQ(unavailable.generation, 1U);

  Begin(state);
  const auto incomplete = state.GetSnapshot();
  EXPECT_EQ(incomplete.status, WaylandColorCapabilityStatus::INCOMPLETE);
  EXPECT_EQ(incomplete.generation, 2U);
}

TEST(TestWaylandColorManagementCapabilities, CanonicalQueryPreservesPublicationAuthority)
{
  CWaylandColorCapabilityState state;
  const auto unsupported = MakeWaylandDisplayCapabilityQuery(state.GetPublication());
  EXPECT_EQ(unsupported.status, DisplayCapabilityQueryStatus::UNSUPPORTED);
  EXPECT_FALSE(unsupported.capabilities.SupportsHDR10());

  const auto binding = Begin(state);
  const auto unknown = MakeWaylandDisplayCapabilityQuery(state.GetPublication());
  EXPECT_EQ(unknown.status, DisplayCapabilityQueryStatus::DISCOVERY_INCOMPLETE);

  ASSERT_EQ(state.AdvertiseFeature(
                binding, WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.CompleteDiscovery(binding), WaylandColorCapabilityUpdateStatus::UPDATED);

  const auto available = MakeWaylandDisplayCapabilityQuery(state.GetPublication());
  EXPECT_EQ(available.status, DisplayCapabilityQueryStatus::AVAILABLE);
  EXPECT_TRUE(available.capabilities.SupportsHDR10());
}

TEST(TestWaylandColorManagementCapabilities,
     EventThreadPublicationIsCoherentForOwnerThreadEnvironmentRefresh)
{
  using namespace KODI::VIDEO;

  auto callbackState = std::make_shared<CWaylandColorCapabilityCallbackState>();
  const auto binding = callbackState->BeginDiscovery(700).bindingGeneration;
  ASSERT_NE(binding, 0U);
  auto callbacks = CreateColorManagerCallbackBundle(
      callbackState, binding,
      static_cast<uint32_t>(wayland::color_manager_v1_render_intent::perceptual));

  const auto ownerThread = std::this_thread::get_id();
  std::thread::id eventThread;
  WaylandColorCapabilityUpdateStatus featureStatus{WaylandColorCapabilityUpdateStatus::INVALID_STATE};
  WaylandColorCapabilityUpdateStatus intentStatus{WaylandColorCapabilityUpdateStatus::INVALID_STATE};
  WaylandColorCapabilityUpdateStatus transferStatus{WaylandColorCapabilityUpdateStatus::INVALID_STATE};
  WaylandColorCapabilityUpdateStatus primariesStatus{WaylandColorCapabilityUpdateStatus::INVALID_STATE};
  WaylandColorCapabilityUpdateStatus doneStatus{WaylandColorCapabilityUpdateStatus::INVALID_STATE};
  std::thread eventThreadWriter([&]
  {
    eventThread = std::this_thread::get_id();
    intentStatus = callbacks.supportedIntent(wayland::color_manager_v1_render_intent::perceptual);
    featureStatus = callbacks.supportedFeature(
        wayland::color_manager_v1_feature::parametric);
    transferStatus = callbacks.supportedTransfer(
        wayland::color_manager_v1_transfer_function::st2084_pq);
    primariesStatus = callbacks.supportedPrimaries(
        wayland::color_manager_v1_primaries::bt2020);
    doneStatus = callbacks.done();
  });
  eventThreadWriter.join();

  ASSERT_NE(eventThread, ownerThread);
  ASSERT_EQ(featureStatus, WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(intentStatus, WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(transferStatus, WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(primariesStatus, WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(doneStatus, WaylandColorCapabilityUpdateStatus::UPDATED);

  // This is the owner-thread read performed before environment resolution: one
  // mutex-protected value copy contains the completed generation and all its
  // capability facts, rather than independently sampled callback fields.
  const auto publication = callbackState->GetPublication();
  ASSERT_TRUE(publication.IsTrustworthy());
  const auto query = MakeWaylandDisplayCapabilityQuery(publication);
  ASSERT_EQ(query.status, DisplayCapabilityQueryStatus::AVAILABLE);
  ASSERT_TRUE(query.capabilities.SupportsHDR10());
  EXPECT_TRUE(publication.snapshot.supportsParametricImageDescription);
  EXPECT_TRUE(publication.snapshot.supportsPqTransfer);
  EXPECT_TRUE(publication.snapshot.supportsBt2020Primaries);
  EXPECT_TRUE(publication.snapshot.supportsPerceptualRenderingIntent);
  EXPECT_TRUE(publication.SupportsPqImageDescription());

  // Feed that exact owner-thread query into the canonical authority that
  // publishes OutputEnvironmentSnapshot, then verify its generation pair and
  // environment facts were captured together.
  VideoColorPolicySnapshots candidate;
  candidate.display.capabilityQueryStatus = query.status;
  candidate.display.pqBt2020 = query.capabilities.SupportsHDR10();
  candidate.hasOutputEnvironment = true;
  candidate.outputEnvironment.displayQuery = query;
  candidate.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.range = OutputColorRange::FULL;
  candidate.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.guiReferenceWhiteNits = 250.0F;
  candidate.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;

  VideoColorPolicyAuthority authority;
  const auto refreshed = authority.Publish(std::move(candidate));
  ASSERT_TRUE(refreshed.hasOutputEnvironment);
  ASSERT_TRUE(refreshed.outputEnvironment.HasAuthoritativeGuiFacts());
  EXPECT_EQ(refreshed.display.capabilityQueryStatus,
            refreshed.outputEnvironment.displayQuery.status);
  EXPECT_TRUE(refreshed.outputEnvironment.displayQuery.capabilities.SupportsHDR10());
  EXPECT_EQ(refreshed.outputEnvironment.Identity(),
            (OutputEnvironmentIdentity{refreshed.display.generation,
                                       refreshed.settings.generation}));
  EXPECT_FLOAT_EQ(*refreshed.outputEnvironment.guiReferenceWhiteNits, 250.0F);
  EXPECT_EQ(refreshed.outputEnvironment.guiReferenceWhiteProvenance,
            GuiReferenceWhiteProvenance::USER_POLICY);
}

TEST(TestWaylandVulkanOutputEnvironmentRefresh,
     GuiOnlySettingCallbackPublishesAndPropagatesOnOwnerThread)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::ResolveGuiSdrPeakLuminance;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  ASSERT_NE(settingsComponent, nullptr);
  const auto settings = settingsComponent->GetSettings();
  ASSERT_NE(settings, nullptr);
  const auto systemPeakSetting = std::dynamic_pointer_cast<CSettingBool>(
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE));
  const auto guiPeakSetting = std::dynamic_pointer_cast<CSettingInt>(
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE));
  ASSERT_NE(systemPeakSetting, nullptr);
  ASSERT_NE(guiPeakSetting, nullptr);

  struct SettingRestore
  {
    std::shared_ptr<CSettings> settings;
    bool useSystem{};
    int guiPercentage{};
    ~SettingRestore()
    {
      settings->SetBool(CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE, useSystem);
      settings->SetInt(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE, guiPercentage);
    }
  } restore{settings, systemPeakSetting->GetValue(), guiPeakSetting->GetValue()};

  ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE,
                                false));
  ASSERT_TRUE(settings->SetInt(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE, 37));

  CWinSystemWaylandVulkan system;
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(
      system, DisplayCapabilityQuery{DisplayCapabilityQueryStatus::UNSUPPORTED});
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));

  const auto initial = system.PublishInitialVideoColorPolicySnapshot();
  ASSERT_TRUE(initial.hasOutputEnvironment);
  ASSERT_TRUE(initial.outputEnvironment.Identity().IsValid());
  const auto expectedInitial = ResolveGuiSdrPeakLuminance(false, std::nullopt, 37);
  ASSERT_EQ(expectedInitial.source, KODI::WINDOWING::GuiSdrPeakSource::USER_SETTING);
  ASSERT_EQ(initial.outputEnvironment.guiReferenceWhiteStatus,
            OutputEnvironmentFactStatus::AVAILABLE);
  ASSERT_EQ(initial.outputEnvironment.guiReferenceWhiteProvenance,
            GuiReferenceWhiteProvenance::USER_POLICY);
  ASSERT_FLOAT_EQ(*initial.outputEnvironment.guiReferenceWhiteNits, expectedInitial.nits);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallEnvironmentRecipe(
      system, initial.outputEnvironment));

  const OutputEnvironmentIdentity initialIdentity = initial.outputEnvironment.Identity();
  const auto setting = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE);
  ASSERT_NE(setting, nullptr);
  ASSERT_TRUE(settings->SetInt(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE, 45));

  std::thread::id callbackThread;
  const std::shared_ptr<const CSetting> callbackSetting = setting;
  std::thread settingsNotification([&]
  {
    callbackThread = std::this_thread::get_id();
    system.OnSettingChanged(callbackSetting);
  });
  settingsNotification.join();

  ASSERT_NE(callbackThread, std::this_thread::get_id());
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::RefreshRequested(system));
  const auto afterCallback = system.GetVideoColorPolicyAuthority().GetPublished();
  ASSERT_TRUE(afterCallback.has_value());
  EXPECT_EQ(afterCallback->outputEnvironment.Identity(), initialIdentity);
  EXPECT_FLOAT_EQ(*afterCallback->outputEnvironment.guiReferenceWhiteNits,
                  expectedInitial.nits);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                .outputEnvironment.Identity(),
            initialIdentity);

  system.ProgressRuntimeStateBeforeRender();

  const auto expectedChanged = ResolveGuiSdrPeakLuminance(false, std::nullopt, 45);
  const auto refreshed = system.GetVideoColorPolicyAuthority().GetPublished();
  ASSERT_TRUE(refreshed.has_value());
  ASSERT_TRUE(refreshed->hasOutputEnvironment);
  ASSERT_TRUE(refreshed->outputEnvironment.HasAuthoritativeGuiFacts());
  EXPECT_FLOAT_EQ(*refreshed->outputEnvironment.guiReferenceWhiteNits,
                  expectedChanged.nits);
  EXPECT_EQ(refreshed->outputEnvironment.guiReferenceWhiteStatus,
            OutputEnvironmentFactStatus::AVAILABLE);
  EXPECT_EQ(refreshed->outputEnvironment.guiReferenceWhiteProvenance,
            GuiReferenceWhiteProvenance::USER_POLICY);
  EXPECT_EQ(refreshed->outputEnvironment.Identity().displayGeneration,
            initialIdentity.displayGeneration);
  EXPECT_EQ(refreshed->outputEnvironment.Identity().settingsGeneration,
            initialIdentity.settingsGeneration + 1);
  EXPECT_EQ(refreshed->display.generation, initial.display.generation);
  EXPECT_EQ(refreshed->outputEnvironment.displayQuery.status,
            DisplayCapabilityQueryStatus::UNSUPPORTED);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::RefreshRequested(system));

  const auto& desired = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
  EXPECT_EQ(desired.outputEnvironment.Identity(), refreshed->outputEnvironment.Identity());
  ASSERT_TRUE(desired.outputEnvironment.guiReferenceWhiteNits.has_value());
  EXPECT_FLOAT_EQ(*desired.outputEnvironment.guiReferenceWhiteNits, expectedChanged.nits);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::RecipeUpdatePending(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasVideoRequest(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasRenderManager(system));

  // A duplicate notification with no effective setting change may refresh, but must not
  // advance the environment generation or replace the resolved recipe facts.
  system.OnSettingChanged(callbackSetting);
  system.ProgressRuntimeStateBeforeRender();
  const auto unchanged = system.GetVideoColorPolicyAuthority().GetPublished();
  ASSERT_TRUE(unchanged.has_value());
  EXPECT_EQ(unchanged->outputEnvironment.Identity(), refreshed->outputEnvironment.Identity());
  EXPECT_FLOAT_EQ(*unchanged->outputEnvironment.guiReferenceWhiteNits, expectedChanged.nits);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                .outputEnvironment.Identity(),
            refreshed->outputEnvironment.Identity());
}

TEST(TestWaylandColorManagementCapabilities, FaultedAuthorityRemainsDistinctFromUnsupported)
{
  WaylandColorCapabilityPublication publication;
  publication.publicationStatus = WaylandColorCapabilityPublicationStatus::TERMINAL_FAULT;
  publication.snapshot.status = WaylandColorCapabilityStatus::AVAILABLE;
  publication.snapshot.generation = 7;

  const auto query = MakeWaylandDisplayCapabilityQuery(publication);
  EXPECT_EQ(query.status, DisplayCapabilityQueryStatus::AUTHORITY_UNTRUSTWORTHY);
  EXPECT_NE(query.status, DisplayCapabilityQueryStatus::UNSUPPORTED);
}

TEST(TestWaylandColorManagementCapabilities,
     RendererShutdownRemovesVideoOnlyIntentAndPreservesGuiOutputPolicy)
{
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(
      WaylandVulkanOutputRealizationTestAccess::EstablishActiveSdrPresentationTarget(system));
  const auto activeBefore = system.GetPresentationTargetAuthority().Snapshot().active;
  ASSERT_TRUE(activeBefore);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::SelectSystemNeutralPolicyForTesting(
      system, KODI::VIDEO::OutputSurfaceEncoding::PQ,
      KODI::VIDEO::OutputColorPrimaries::BT2020));
  WaylandVulkanOutputRealizationTestAccess::SetVideoRuntimeIntent(system);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::HasVideoRequest(system));
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::HasVideoOutputPreparationIntent(system));
  ASSERT_EQ(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system).outputPolicy.encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                  .outputTransitionCorrelation.has_value());
  const auto ptaBefore = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(ptaBefore.preparing);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                  .videoOutputPreparationIntent->IsValid());
  EXPECT_EQ(ptaBefore.preparing->generation,
            WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                .videoOutputPreparationIntent->presentationTargetGeneration);
  EXPECT_EQ(ptaBefore.preparing->identity,
            WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                .videoOutputPreparationIntent->presentationTargetIdentity);

  WaylandVulkanOutputRealizationTestAccess::ClearVideoRuntimeIntentAfterRendererShutdown(system);

  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasVideoRequest(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasVideoOutputPreparationIntent(system));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system).outputPolicy.encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system).outputPolicy.outputPrimaries,
            KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system).encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                   .outputTransitionCorrelation.has_value());
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::RecipeUpdatePending(system));
  const auto ptaAfter = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(ptaAfter.active);
  EXPECT_EQ(ptaAfter.active->generation, activeBefore->generation);
  EXPECT_EQ(ptaAfter.active->identity, activeBefore->identity);
  ASSERT_TRUE(ptaAfter.preparing);
  EXPECT_EQ(ptaAfter.preparing->generation, ptaBefore.preparing->generation);
  EXPECT_EQ(ptaAfter.preparing->identity, ptaBefore.preparing->identity);
  EXPECT_FALSE(ptaAfter.terminal);
}

TEST(TestWaylandColorManagementCapabilities,
     RendererShutdownDoesNotCancelNewerPreparingPresentationTarget)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishActiveSdrPresentationTarget(system));
  const auto active = system.GetPresentationTargetAuthority().Snapshot().active;
  ASSERT_TRUE(active);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::SelectSystemNeutralPolicyForTesting(
      system, OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020));
  WaylandVulkanOutputRealizationTestAccess::SetVideoRuntimeIntent(system);
  const auto abandoned = system.GetPresentationTargetAuthority().Snapshot().preparing;
  ASSERT_TRUE(abandoned);

  const PresentationTargetOutputProjection output{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
  const auto alpha = BuildPresentationTargetFormatAlphaRequirements(output);
  ASSERT_TRUE(alpha);
  const auto newerIdentity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{3},
      KODI::WINDOWING::PresentationDrawableGeneration{3}, output, *alpha);
  ASSERT_TRUE(newerIdentity);
  ASSERT_EQ(system.GetPresentationTargetAuthority().ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, newerIdentity}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto newer = system.GetPresentationTargetAuthority().Snapshot().preparing;
  ASSERT_TRUE(newer);
  ASSERT_NE(newer->generation, abandoned->generation);

  WaylandVulkanOutputRealizationTestAccess::ClearVideoRuntimeIntentAfterRendererShutdown(system);

  const auto after = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(after.active);
  EXPECT_EQ(after.active->generation, active->generation);
  EXPECT_EQ(after.active->identity, active->identity);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasVideoOutputPreparationIntent(system));
  ASSERT_TRUE(after.preparing);
  EXPECT_EQ(after.preparing->generation, newer->generation);
  EXPECT_EQ(after.preparing->identity, newer->identity);
  EXPECT_EQ(after.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
}

TEST(TestWaylandVideoOutputPreparation, RequestMailboxKeepsOnlyNewestExactIntent)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  VideoOutputPreparationRequest first;
  first.sourceIdentity = {3, 10, 7};
  first.intentGeneration = 4;
  first.rendererLifecycleGeneration = 5;
  first.rendererExecutionGeneration = 6;
  first.rendererPolicyGeneration = 7;
  first.displayPolicyGeneration = 8;
  first.settingsPolicyGeneration = 9;
  first.desiredOutputState.encoding = OutputEncoding::PQ_BT2020;
  first.desiredOutputState.mode = VideoOutputMode::HDR_PQ;
  first.desiredOutputState.renderTarget.peakLuminanceNits = 1000.0F;
  first.desiredOutputState.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  first.desiredOutputState.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  first.desiredEncoding = OutputEncoding::PQ_BT2020;
  first.desiredMode = VideoOutputMode::HDR_PQ;
  first.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, {}};
  ASSERT_TRUE(first.IsValid());

  EXPECT_TRUE(system.OnVideoOutputPreparationRequested(first));
  EXPECT_TRUE(system.OnVideoOutputPreparationRequested(first));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system),
            first);

  // A later decoded frame on the same qualified stream shares the intent generation, but its
  // exact source identity must advance through the owner-thread mailbox.
  auto consecutive = first;
  consecutive.sourceIdentity.sequence = 11;
  EXPECT_TRUE(system.OnVideoOutputPreparationRequested(consecutive));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system),
            consecutive);
  EXPECT_FALSE(system.OnVideoOutputPreparationRequested(first));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system),
            consecutive);

  auto latest = first;
  latest.intentGeneration = 5;
  latest.sourceIdentity.sequence = 12;
  EXPECT_TRUE(system.OnVideoOutputPreparationRequested(latest));
  EXPECT_FALSE(system.OnVideoOutputPreparationRequested(first));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system),
            latest);

  auto newest = latest;
  newest.sourceIdentity.sequence = 13;
  EXPECT_TRUE(system.OnVideoOutputPreparationRequested(newest));
  EXPECT_FALSE(system.OnVideoOutputPreparationRequested(latest));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system),
            newest);

  auto malformed = newest;
  malformed.intentGeneration = 6;
  malformed.desiredMode = VideoOutputMode::SDR;
  EXPECT_FALSE(system.OnVideoOutputPreparationRequested(malformed));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system),
            newest);
}

TEST(TestWaylandVideoOutputPreparation,
     ArmedCandidateDefersOnlyRoutineSuccessorsAndLeavesLatestForTerminalProgression)
{
  using namespace KODI::VIDEO;
  using namespace KODI::RENDERING::VULKAN;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  WaylandVulkanOutputRealizationTestAccess::SetVideoRuntimeIntent(system);
  auto armedIntent = *WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                          .videoOutputPreparationIntent;
  ASSERT_TRUE(armedIntent.IsValid());
  armedIntent.sourceIdentity = {2, 22, 3};

  VideoOutputPreparationRequest request;
  request.sourceIdentity = armedIntent.sourceIdentity;
  request.intentGeneration = armedIntent.intentGeneration;
  request.rendererLifecycleGeneration = armedIntent.rendererLifecycleGeneration;
  request.rendererExecutionGeneration = armedIntent.rendererExecutionGeneration;
  request.rendererPolicyGeneration = armedIntent.rendererPolicyGeneration;
  request.displayPolicyGeneration = armedIntent.displayPolicyGeneration;
  request.settingsPolicyGeneration = armedIntent.settingsPolicyGeneration;
  request.desiredOutputState = armedIntent.desiredOutputState;
  request.desiredEncoding = armedIntent.desiredEncoding;
  request.desiredMode = armedIntent.desiredMode;
  request.outputImageDescription = armedIntent.outputImageDescription;
  request.outputProcessingIntent = armedIntent.outputProcessingIntent;
  ASSERT_TRUE(request.IsValid());

  const OutputTransitionCorrelation correlation{{7}, 9};
  auto successor = request;
  successor.sourceIdentity.sequence = 23;
  auto latest = successor;
  latest.sourceIdentity.sequence = 24;
  const auto defer = [&](const auto& candidate, auto arm, auto candidateCorrelation,
                         auto currentCorrelation, bool pending) {
    return WaylandVulkanOutputRealizationTestAccess::IsRoutineSuccessorOfArmedVideoCandidate(
        candidate, armedIntent, arm, candidateCorrelation, currentCorrelation, pending);
  };

  // The flight's 2:22:3 -> 2:23:3 source advance is routine: preserve the armed immutable
  // transition and retain only the latest successor in the existing bounded mailbox.
  EXPECT_TRUE(defer(successor, VulkanRuntimePresentationArmState::ARMED, correlation,
                    correlation, true));
  EXPECT_TRUE(defer(latest, VulkanRuntimePresentationArmState::ARMED, correlation,
                    correlation, true));
  system.OnVideoOutputPreparationRequested(successor);
  system.OnVideoOutputPreparationRequested(latest);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system),
            latest);

  auto changedTimeline = latest;
  ++changedTimeline.sourceIdentity.timelineGeneration;
  EXPECT_FALSE(defer(changedTimeline, VulkanRuntimePresentationArmState::ARMED, correlation,
                     correlation, true));
  auto changedIntent = latest;
  ++changedIntent.intentGeneration;
  EXPECT_TRUE(defer(changedIntent, VulkanRuntimePresentationArmState::ARMED, correlation,
                    correlation, true));
  auto nextPreparation = latest;
  ++nextPreparation.intentGeneration;
  if (nextPreparation.outputProcessingIntent)
    nextPreparation.outputProcessingIntent->preparationIntentGeneration =
        nextPreparation.intentGeneration;
  ASSERT_TRUE(nextPreparation.IsValid());
  EXPECT_TRUE(defer(nextPreparation, VulkanRuntimePresentationArmState::ARMED, correlation,
                    correlation, true));
  EXPECT_FALSE(defer(latest, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION,
                     correlation, correlation, true));
  EXPECT_FALSE(defer(latest, VulkanRuntimePresentationArmState::ARMED,
                     OutputTransitionCorrelation{{7}, 10}, correlation, true));

  // Once the exact physical transaction has completed, the request is no longer deferred and
  // can flow through normal validation and SetRecipe from this owner pass.
  EXPECT_FALSE(defer(latest, VulkanRuntimePresentationArmState::ARMED, correlation,
                     correlation, false));
}

TEST(TestWaylandRuntimeContentRequirement, MailboxKeepsNewestQualifiedSourcePublication)
{
  using KODI::WINDOWING::RuntimeContentRequirement;
  using KODI::WINDOWING::RuntimeContentRequirementPublication;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  RuntimeContentRequirementPublication sdr{
      RuntimeContentRequirement::SDR, 10, 4, 101, 8, 3, 7, 11, 12, 13};
  ASSERT_TRUE(sdr.IsValid());
  system.OnRuntimeContentRequirementChanged(sdr);

  auto hdr = sdr;
  hdr.requirement = RuntimeContentRequirement::HDR;
  hdr.publicationGeneration = 11;
  hdr.sourceSequence = 102;
  system.OnRuntimeContentRequirementChanged(hdr);
  system.OnRuntimeContentRequirementChanged(sdr);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeContentRequirement(system),
            hdr);

  auto malformed = hdr;
  malformed.timelineGeneration = 0;
  malformed.publicationGeneration = 12;
  system.OnRuntimeContentRequirementChanged(malformed);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeContentRequirement(system),
            hdr);
}

TEST(TestWaylandColorManagementCapabilities, NormalizesNamedTransfersAndPrimaries)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::SDR),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::HLG),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT709),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.CompleteDiscovery(binding), WaylandColorCapabilityUpdateStatus::UPDATED);

  const auto snapshot = state.GetSnapshot();
  EXPECT_EQ(snapshot.status, WaylandColorCapabilityStatus::AVAILABLE);
  EXPECT_TRUE(snapshot.supportsSdrTransfer);
  EXPECT_TRUE(snapshot.supportsPqTransfer);
  EXPECT_TRUE(snapshot.advertisesHlgTransfer);
  EXPECT_TRUE(snapshot.supportsBt709Primaries);
  EXPECT_TRUE(snapshot.supportsBt2020Primaries);
  EXPECT_FALSE(snapshot.SupportsNativeHlg());
  EXPECT_FALSE(snapshot.HasOutputRange());
}

TEST(TestWaylandColorManagementCapabilities, StaticMetadataFeaturesRemainIndependentFacts)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  EXPECT_EQ(
      state.AdvertiseFeature(binding, WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION),
      WaylandColorCapabilityUpdateStatus::UPDATED);
  auto snapshot = state.GetSnapshot();
  EXPECT_TRUE(snapshot.supportsParametricImageDescription);
  EXPECT_TRUE(snapshot.supportsMaxCll);
  EXPECT_TRUE(snapshot.supportsMaxFall);
  EXPECT_FALSE(snapshot.supportsMasteringDisplayPrimaries);
  EXPECT_FALSE(snapshot.supportsMasteringLuminance);

  EXPECT_EQ(
      state.AdvertiseFeature(binding, WaylandColorCapabilityFeature::MASTERING_DISPLAY_METADATA),
      WaylandColorCapabilityUpdateStatus::UPDATED);
  snapshot = state.GetSnapshot();
  EXPECT_TRUE(snapshot.supportsMasteringDisplayPrimaries);
  EXPECT_TRUE(snapshot.supportsMasteringLuminance);
}

TEST(TestWaylandColorManagementCapabilities, MissingAdvertisementsRemainUnsupportedAfterDone)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.CompleteDiscovery(binding), WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto snapshot = state.GetSnapshot();
  EXPECT_FALSE(snapshot.supportsSdrTransfer);
  EXPECT_TRUE(snapshot.supportsPqTransfer);
  EXPECT_FALSE(snapshot.advertisesHlgTransfer);
  EXPECT_FALSE(snapshot.supportsBt709Primaries);
  EXPECT_TRUE(snapshot.supportsBt2020Primaries);
  EXPECT_FALSE(snapshot.supportsParametricImageDescription);
}

TEST(TestWaylandColorManagementCapabilities, IdenticalEventsDoNotAdvanceGeneration)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto generation = state.GetSnapshot().generation;
  EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UNCHANGED);
  EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::OTHER),
            WaylandColorCapabilityUpdateStatus::UNCHANGED);
  EXPECT_EQ(state.GetSnapshot().generation, generation);
}

TEST(TestWaylandColorManagementCapabilities, IndependentSemanticChangesAdvanceOnce)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  const auto initial = state.GetSnapshot().generation;
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.GetSnapshot().generation, initial + 1);
  ASSERT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.GetSnapshot().generation, initial + 2);
  ASSERT_EQ(
      state.AdvertiseFeature(binding, WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION),
      WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.GetSnapshot().generation, initial + 3);
}

TEST(TestWaylandColorManagementCapabilities, CapabilityLossClearsEverySupportFact)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(
      state.AdvertiseFeature(binding, WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION),
      WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto before = state.GetSnapshot().generation;
  ASSERT_EQ(state.ResetUnavailable(1, binding), WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto reset = state.GetSnapshot();
  EXPECT_EQ(reset.status, WaylandColorCapabilityStatus::UNAVAILABLE);
  EXPECT_EQ(reset.generation, before + 1);
  EXPECT_FALSE(reset.supportsPqTransfer);
  EXPECT_FALSE(reset.supportsBt2020Primaries);
  EXPECT_FALSE(reset.supportsParametricImageDescription);
  EXPECT_FALSE(reset.supportsMaxCll);
  EXPECT_FALSE(reset.supportsMaxFall);
}

TEST(TestWaylandColorManagementCapabilities, GenerationZeroIsStructurallyInvalid)
{
  WaylandColorCapabilitySnapshot snapshot;
  EXPECT_FALSE(snapshot.IsStructurallyValid());
}

TEST(TestWaylandColorManagementCapabilities, GenerationExhaustionIsFailureAtomic)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  state.SetGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = state.GetSnapshot();
  EXPECT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);
  const auto after = state.GetSnapshot();
  EXPECT_EQ(after.generation, before.generation);
  EXPECT_EQ(after.status, before.status);
  EXPECT_EQ(after.supportsPqTransfer, before.supportsPqTransfer);
  EXPECT_EQ(after.supportsBt2020Primaries, before.supportsBt2020Primaries);
}

TEST(TestWaylandColorManagementCapabilities, CopiedSnapshotOutlivesProducer)
{
  WaylandColorCapabilitySnapshot copied;
  {
    auto state = std::make_unique<CWaylandColorCapabilityState>();
    const auto binding = Begin(*state);
    ASSERT_EQ(state->AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
              WaylandColorCapabilityUpdateStatus::UPDATED);
    copied = state->GetSnapshot();
  }
  EXPECT_TRUE(copied.IsStructurallyValid());
  EXPECT_TRUE(copied.supportsPqTransfer);
}

TEST(TestWaylandColorManagementCapabilities, PurePublicationHasNoCallbacksOrNativeClaims)
{
  unsigned int externalCallbackCount = 0;
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::HLG),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.CompleteDiscovery(binding), WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(externalCallbackCount, 0U);
  EXPECT_FALSE(state.GetSnapshot().SupportsNativeHlg());
  EXPECT_FALSE(state.GetSnapshot().HasOutputRange());
}

TEST(TestWaylandColorManagementCapabilities, ExactRemovalAndUnrelatedRemovalAreQualified)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state, 41);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto before = state.GetPublication();

  EXPECT_EQ(state.ResetUnavailable(99, binding),
            WaylandColorCapabilityUpdateStatus::UNRELATED_GLOBAL);
  const auto unrelated = state.GetPublication();
  EXPECT_EQ(unrelated.snapshot.generation, before.snapshot.generation);
  EXPECT_TRUE(unrelated.snapshot.supportsPqTransfer);
  EXPECT_EQ(unrelated.activeGlobalName, 41U);
  EXPECT_EQ(unrelated.activeBindingGeneration, binding);

  EXPECT_EQ(state.ResetUnavailable(41, binding), WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto removed = state.GetPublication();
  EXPECT_TRUE(removed.IsTrustworthy());
  EXPECT_EQ(removed.snapshot.status, WaylandColorCapabilityStatus::UNAVAILABLE);
  EXPECT_FALSE(removed.snapshot.supportsPqTransfer);
  EXPECT_EQ(removed.activeGlobalName, 0U);
  EXPECT_EQ(removed.activeBindingGeneration, 0U);
}

TEST(TestWaylandColorManagementCapabilities, RebindingStartsFreshIncompleteDiscovery)
{
  CWaylandColorCapabilityState state;
  const auto first = Begin(state, 12);
  ASSERT_EQ(state.AdvertiseTransfer(first, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.CompleteDiscovery(first), WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.ResetUnavailable(12, first), WaylandColorCapabilityUpdateStatus::UPDATED);

  const auto second = Begin(state, 13);
  ASSERT_NE(second, first);
  const auto publication = state.GetPublication();
  EXPECT_TRUE(publication.IsTrustworthy());
  EXPECT_EQ(publication.snapshot.status, WaylandColorCapabilityStatus::INCOMPLETE);
  EXPECT_FALSE(publication.snapshot.supportsPqTransfer);
  EXPECT_EQ(publication.activeGlobalName, 13U);
  EXPECT_EQ(publication.activeBindingGeneration, second);
}

TEST(TestWaylandColorManagementCapabilities, EveryOldBindingCallbackIsAStaleNoOp)
{
  CWaylandColorCapabilityState state;
  const auto first = Begin(state, 21);
  ASSERT_EQ(state.ResetUnavailable(21, first), WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto second = Begin(state, 22);
  const auto before = state.GetSnapshot();

  EXPECT_EQ(
      state.AdvertiseFeature(first, WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION),
      WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(state.AdvertiseTransfer(first, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(state.AdvertisePrimaries(first, WaylandColorCapabilityPrimaries::BT2020),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(state.CompleteDiscovery(first), WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(state.GetPublication().lastUpdateStatus,
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  const auto after = state.GetSnapshot();
  EXPECT_EQ(after.generation, before.generation);
  EXPECT_EQ(after.status, before.status);
  EXPECT_FALSE(after.supportsParametricImageDescription);
  EXPECT_FALSE(after.supportsPqTransfer);
  EXPECT_FALSE(after.supportsBt2020Primaries);

  EXPECT_EQ(state.AdvertiseTransfer(second, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_TRUE(state.GetSnapshot().supportsPqTransfer);
}

TEST(TestWaylandColorManagementCapabilities, InvalidPublicationResultIsCopiedAndExposed)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state, 23);
  ASSERT_EQ(state.CompleteDiscovery(binding), WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::INVALID_STATE);

  const auto publication = state.GetPublication();
  EXPECT_EQ(publication.lastUpdateStatus, WaylandColorCapabilityUpdateStatus::INVALID_STATE);
  EXPECT_TRUE(publication.IsTrustworthy());
  EXPECT_EQ(publication.snapshot.status, WaylandColorCapabilityStatus::AVAILABLE);
  EXPECT_FALSE(publication.snapshot.supportsPqTransfer);
}

TEST(TestWaylandColorManagementCapabilities, BindingGenerationExhaustionIsFailureAtomic)
{
  CWaylandColorCapabilityState state;
  state.SetBindingGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = state.GetPublication();
  const auto result = state.BeginDiscovery(30);
  EXPECT_EQ(result.status, WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);
  EXPECT_EQ(result.bindingGeneration, 0U);

  const auto after = state.GetPublication();
  EXPECT_EQ(after.snapshot.generation, before.snapshot.generation);
  EXPECT_EQ(after.snapshot.status, before.snapshot.status);
  EXPECT_EQ(after.activeGlobalName, before.activeGlobalName);
  EXPECT_EQ(after.activeBindingGeneration, before.activeBindingGeneration);
  EXPECT_EQ(after.publicationStatus, WaylandColorCapabilityPublicationStatus::TERMINAL_FAULT);
  EXPECT_EQ(after.terminalFaultStatus, WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);
  EXPECT_FALSE(after.IsTrustworthy());
}

TEST(TestWaylandColorManagementCapabilities, SemanticExhaustionDuringRemovalIsExposed)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state, 31);
  ASSERT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  state.SetGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = state.GetPublication();
  EXPECT_EQ(state.ResetUnavailable(31, binding),
            WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);

  const auto after = state.GetPublication();
  EXPECT_EQ(after.snapshot.generation, before.snapshot.generation);
  EXPECT_EQ(after.snapshot.status, before.snapshot.status);
  EXPECT_TRUE(after.snapshot.supportsPqTransfer);
  EXPECT_EQ(after.activeGlobalName, before.activeGlobalName);
  EXPECT_EQ(after.activeBindingGeneration, before.activeBindingGeneration);
  EXPECT_FALSE(after.IsTrustworthy());
  EXPECT_EQ(after.terminalFaultStatus, WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);
}

TEST(TestWaylandColorManagementCapabilities, SemanticExhaustionDuringRebindingIsExposed)
{
  CWaylandColorCapabilityState state;
  const auto first = Begin(state, 51);
  ASSERT_EQ(state.CompleteDiscovery(first), WaylandColorCapabilityUpdateStatus::UPDATED);
  state.SetGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = state.GetPublication();
  const auto result = state.BeginDiscovery(52);
  EXPECT_EQ(result.status, WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);
  EXPECT_EQ(result.bindingGeneration, 0U);

  const auto after = state.GetPublication();
  EXPECT_EQ(after.snapshot.generation, before.snapshot.generation);
  EXPECT_EQ(after.snapshot.status, before.snapshot.status);
  EXPECT_EQ(after.activeGlobalName, before.activeGlobalName);
  EXPECT_EQ(after.activeBindingGeneration, before.activeBindingGeneration);
  EXPECT_FALSE(after.IsTrustworthy());
}

TEST(TestWaylandColorManagementCapabilities, SemanticExhaustionDuringEventIsExposed)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state, 61);
  state.SetGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = state.GetPublication();
  EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
            WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);
  const auto after = state.GetPublication();
  EXPECT_EQ(after.snapshot.generation, before.snapshot.generation);
  EXPECT_FALSE(after.snapshot.supportsPqTransfer);
  EXPECT_EQ(after.activeBindingGeneration, binding);
  EXPECT_FALSE(after.IsTrustworthy());
}

TEST(TestWaylandColorManagementCapabilities, UnrelatedProtocolFeaturesAuthorizeNoMetadata)
{
  CWaylandColorCapabilityState state;
  const auto binding = Begin(state);
  EXPECT_EQ(state.AdvertiseFeature(binding, WaylandColorCapabilityFeature::SET_LUMINANCES),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_TRUE(state.GetSnapshot().supportsSetLuminances);
  EXPECT_EQ(state.AdvertiseFeature(binding, WaylandColorCapabilityFeature::EXTENDED_TARGET_VOLUME),
            WaylandColorCapabilityUpdateStatus::UNCHANGED);
  const auto snapshot = state.GetSnapshot();
  EXPECT_FALSE(snapshot.supportsParametricImageDescription);
  EXPECT_FALSE(snapshot.supportsMasteringDisplayPrimaries);
  EXPECT_FALSE(snapshot.supportsMasteringLuminance);
  EXPECT_FALSE(snapshot.supportsMaxCll);
  EXPECT_FALSE(snapshot.supportsMaxFall);
}

TEST(TestWaylandColorManagementCapabilities,
     CandidateImageDescriptionRequiresExactStaticMetadataCapabilities)
{
  using namespace KODI::VIDEO;

  const auto makePublication = [](bool masteringSupported)
  {
    CWaylandColorCapabilityState state;
    const auto binding = Begin(state);
    EXPECT_EQ(state.AdvertiseFeature(
                  binding, WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION),
              WaylandColorCapabilityUpdateStatus::UPDATED);
    if (masteringSupported)
    {
      EXPECT_EQ(state.AdvertiseFeature(
                    binding, WaylandColorCapabilityFeature::MASTERING_DISPLAY_METADATA),
                WaylandColorCapabilityUpdateStatus::UPDATED);
    }
    EXPECT_EQ(state.AdvertiseTransfer(binding, WaylandColorCapabilityTransfer::PQ),
              WaylandColorCapabilityUpdateStatus::UPDATED);
    EXPECT_EQ(state.AdvertisePrimaries(binding, WaylandColorCapabilityPrimaries::BT2020),
              WaylandColorCapabilityUpdateStatus::UPDATED);
    EXPECT_EQ(state.AdvertisePerceptualRenderingIntent(binding),
              WaylandColorCapabilityUpdateStatus::UPDATED);
    EXPECT_EQ(state.CompleteDiscovery(binding),
              WaylandColorCapabilityUpdateStatus::UPDATED);
    return state.GetPublication();
  };

  const auto withoutMastering = makePublication(false);
  ASSERT_TRUE(withoutMastering.SupportsPqImageDescription());
  OutputImageDescriptionContract contract{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, {{}, VideoContentLightMetadata{1000, 400}}};
  EXPECT_TRUE(SupportsWaylandImageDescriptionContract(withoutMastering, contract));

  VideoMasteringDisplayMetadata mastering;
  mastering.luminance = VideoMasteringDisplayLuminance{{0, 1}, {1000, 1}};
  contract.staticMetadata.masteringDisplay = mastering;
  EXPECT_FALSE(SupportsWaylandImageDescriptionContract(withoutMastering, contract));

  const auto withMastering = makePublication(true);
  EXPECT_TRUE(SupportsWaylandImageDescriptionContract(withMastering, contract));
}

TEST(TestWaylandColorManagementCapabilities, ProtocolFeatureNormalizationIsExact)
{
  EXPECT_EQ(NormalizeCapabilityFeature(wayland::color_manager_v1_feature::parametric),
            WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION);
  EXPECT_EQ(NormalizeCapabilityFeature(
                wayland::color_manager_v1_feature::set_mastering_display_primaries),
            WaylandColorCapabilityFeature::MASTERING_DISPLAY_METADATA);
  EXPECT_EQ(NormalizeCapabilityFeature(wayland::color_manager_v1_feature::set_luminances),
            WaylandColorCapabilityFeature::SET_LUMINANCES);
  EXPECT_EQ(NormalizeCapabilityFeature(wayland::color_manager_v1_feature::extended_target_volume),
            WaylandColorCapabilityFeature::EXTENDED_TARGET_VOLUME);
}

TEST(TestWaylandColorManagementCapabilities, ProductionCallbacksQualifyAllLegacyAndCopiedState)
{
  auto state = std::make_shared<CWaylandColorCapabilityCallbackState>();
  const auto firstBinding = state->BeginDiscovery(71).bindingGeneration;
  auto oldCallbacks = CreateColorManagerCallbackBundle(state, firstBinding);

  ASSERT_EQ(oldCallbacks.supportedIntent(wayland::color_manager_v1_render_intent::perceptual),
            WaylandColorCapabilityUpdateStatus::UNCHANGED);
  ASSERT_EQ(oldCallbacks.supportedFeature(wayland::color_manager_v1_feature::parametric),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(oldCallbacks.supportedTransfer(wayland::color_manager_v1_transfer_function::st2084_pq),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(oldCallbacks.supportedPrimaries(wayland::color_manager_v1_primaries::bt2020),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(oldCallbacks.done(), WaylandColorCapabilityUpdateStatus::UPDATED);

  ASSERT_EQ(state->RemoveBinding(71, firstBinding), WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto secondBinding = state->BeginDiscovery(72).bindingGeneration;
  auto newCallbacks = CreateColorManagerCallbackBundle(state, secondBinding);
  const auto before = state->GetPublication();

  EXPECT_EQ(oldCallbacks.supportedIntent(wayland::color_manager_v1_render_intent::relative),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(oldCallbacks.supportedFeature(
                wayland::color_manager_v1_feature::set_mastering_display_primaries),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(oldCallbacks.supportedTransfer(wayland::color_manager_v1_transfer_function::hlg),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(oldCallbacks.supportedPrimaries(wayland::color_manager_v1_primaries::srgb),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_EQ(oldCallbacks.done(), WaylandColorCapabilityUpdateStatus::STALE_BINDING);

  const auto after = state->GetPublication();
  EXPECT_EQ(after.snapshot.generation, before.snapshot.generation);
  EXPECT_EQ(after.snapshot.status, before.snapshot.status);
  EXPECT_FALSE(state->IsIntentSupported(
      static_cast<uint32_t>(wayland::color_manager_v1_render_intent::relative)));
  EXPECT_FALSE(state->IsFeatureSupported(
      static_cast<uint32_t>(wayland::color_manager_v1_feature::set_mastering_display_primaries)));
  EXPECT_FALSE(state->IsTransferSupported(
      static_cast<uint32_t>(wayland::color_manager_v1_transfer_function::hlg)));
  EXPECT_FALSE(state->IsPrimariesSupported(
      static_cast<uint32_t>(wayland::color_manager_v1_primaries::srgb)));

  EXPECT_EQ(newCallbacks.supportedIntent(wayland::color_manager_v1_render_intent::relative),
            WaylandColorCapabilityUpdateStatus::UNCHANGED);
  EXPECT_TRUE(state->IsIntentSupported(
      static_cast<uint32_t>(wayland::color_manager_v1_render_intent::relative)));
}

TEST(TestWaylandColorManagementCapabilities, RemovalRequiresExactGlobalAndBindingPair)
{
  CWaylandColorCapabilityCallbackState state;
  const auto binding = state.BeginDiscovery(81).bindingGeneration;
  ASSERT_NE(binding, 0U);
  const auto before = state.GetPublication();

  EXPECT_EQ(state.RemoveBinding(82, binding), WaylandColorCapabilityUpdateStatus::UNRELATED_GLOBAL);
  EXPECT_EQ(state.RemoveBinding(81, binding + 1),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  const auto rejected = state.GetPublication();
  EXPECT_EQ(rejected.snapshot.generation, before.snapshot.generation);
  EXPECT_EQ(rejected.activeGlobalName, before.activeGlobalName);
  EXPECT_EQ(rejected.activeBindingGeneration, before.activeBindingGeneration);

  EXPECT_EQ(state.RemoveBinding(81, binding), WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto removed = state.GetPublication();
  EXPECT_EQ(removed.snapshot.status, WaylandColorCapabilityStatus::UNAVAILABLE);
  EXPECT_EQ(removed.activeGlobalName, 0U);
  EXPECT_EQ(removed.activeBindingGeneration, 0U);
}

TEST(TestWaylandColorManagementCapabilities, CopiedProductionCallbacksAreSafeAfterOwnerRelease)
{
  WaylandColorManagerCallbackBundle callbacks;
  {
    auto state = std::make_shared<CWaylandColorCapabilityCallbackState>();
    const auto binding = state->BeginDiscovery(91).bindingGeneration;
    callbacks = CreateColorManagerCallbackBundle(state, binding);
  }

  EXPECT_EQ(callbacks.supportedIntent(wayland::color_manager_v1_render_intent::perceptual),
            WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED);
  EXPECT_EQ(callbacks.supportedFeature(wayland::color_manager_v1_feature::parametric),
            WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED);
  EXPECT_EQ(callbacks.supportedTransfer(wayland::color_manager_v1_transfer_function::st2084_pq),
            WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED);
  EXPECT_EQ(callbacks.supportedPrimaries(wayland::color_manager_v1_primaries::bt2020),
            WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED);
  EXPECT_EQ(callbacks.done(), WaylandColorCapabilityUpdateStatus::OWNER_EXPIRED);
}

TEST(TestWaylandPresentationShutdown, SurfaceDestructionEndsPresentedAndPreparingTargets)
{
  using namespace KODI::VIDEO;

  CWinSystemWaylandVulkan system;
  auto& authority = system.GetPresentationTargetAuthority();
  const PresentationTargetOutputProjection output{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto requirements = BuildPresentationTargetFormatAlphaRequirements(output);
  ASSERT_TRUE(requirements);
  const auto activeIdentity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{31},
      KODI::WINDOWING::PresentationDrawableGeneration{4}, output, *requirements);
  ASSERT_TRUE(activeIdentity);
  const auto activeGeneration = authority.BeginPreparing(*activeIdentity);
  ASSERT_TRUE(activeGeneration);
  const PresentationTargetActivationEvidence activeEvidence{
      *activeGeneration, *activeIdentity, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto activeTicket = authority.PrepareActivation(activeEvidence, std::nullopt);
  ASSERT_TRUE(activeTicket);
  ASSERT_EQ(authority.CommitActivation(*activeTicket),
            PresentationTargetCoordinatorResult::ACCEPTED);

  const auto preparingIdentity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{31},
      KODI::WINDOWING::PresentationDrawableGeneration{5}, output, *requirements);
  ASSERT_TRUE(preparingIdentity);
  const auto preparingGeneration = authority.BeginPreparing(*preparingIdentity);
  ASSERT_TRUE(preparingGeneration);

  // Exercise actual final window-system preparation and the derived/base DestroyWindow path.
  // This fixture has no initialized native surface or runtime, but it does have an active
  // application target whose authority must become terminal at successful window teardown.
  ASSERT_TRUE(TEST::WaylandVulkanOutputRealizationTestAccess::
                  PrepareAndDestroyWindowForTesting(system));

  // Both roles end. The presented target retires as soon as nothing references it, before the
  // surface is destroyed; the never-presented PREPARING target is then cancelled. The terminal
  // record names the last target to end, which is how cancellation of a PREPARING target is
  // observed.
  const auto terminal = authority.Snapshot();
  EXPECT_FALSE(terminal.active);
  EXPECT_FALSE(terminal.preparing);
  EXPECT_FALSE(terminal.retiring);
  ASSERT_TRUE(terminal.terminal);
  EXPECT_EQ(terminal.terminal->generation, *preparingGeneration);
  EXPECT_EQ(terminal.terminal->identity, *preparingIdentity);
  EXPECT_EQ(terminal.terminal->lifecycle, PresentationTargetLifecycle::TERMINAL);
  // The presented target has ended and cannot be retired again.
  EXPECT_NE(authority.BeginRetirement(*activeGeneration),
            PresentationTargetCoordinatorResult::ACCEPTED);
}


// Gamescope control reports are *not* Vulkan output authorizations. These tests qualify
// only source provenance, event invalidation and selected-output evidence.
TEST(GamescopeHdrControlTest, MissingProtocolNeverReportsHdr)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  EXPECT_FALSE(state.Snapshot().IsCurrentReport());
  EXPECT_FALSE(state.Snapshot().hdrSupported);
}

TEST(GamescopeHdrControlTest, VersionOneCannotBind)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  EXPECT_FALSE(state.Bind(11, 1));
  EXPECT_FALSE(state.Snapshot().bound);
}

TEST(GamescopeHdrControlTest, HdrReportAndWithdrawalAreDistinctGenerations)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  const auto binding = state.Snapshot().bindingGeneration;
  ASSERT_TRUE(state.DisplayInfo(binding, 0x2, "HDMI-A-1"));
  const auto hdr = state.Snapshot();
  ASSERT_TRUE(hdr.IsCurrentReport());
  ASSERT_TRUE(hdr.hdrSupported);
  ASSERT_TRUE(state.DisplayInfo(binding, 0, "HDMI-A-1"));
  const auto disabled = state.Snapshot();
  EXPECT_TRUE(disabled.IsCurrentReport());
  EXPECT_FALSE(disabled.hdrSupported);
  EXPECT_GT(disabled.displayInfoGeneration, hdr.displayInfoGeneration);
}

TEST(GamescopeHdrControlTest, RegistryRemovalRevokesReport)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0x2, ""));
  EXPECT_FALSE(state.Remove(12));
  EXPECT_TRUE(state.Snapshot().hdrSupported);
  EXPECT_TRUE(state.Remove(11));
  EXPECT_FALSE(state.Snapshot().IsCurrentReport());
  EXPECT_FALSE(state.Snapshot().hdrSupported);
}

TEST(GamescopeHdrControlTest, OldBindingCannotPublishAfterRebind)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  const auto oldBinding = state.Snapshot().bindingGeneration;
  ASSERT_TRUE(state.Remove(11));
  ASSERT_TRUE(state.Bind(12, 2));
  EXPECT_NE(oldBinding, state.Snapshot().bindingGeneration);
  EXPECT_FALSE(state.DisplayInfo(oldBinding, 0x2, ""));
  EXPECT_FALSE(state.Snapshot().IsCurrentReport());
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0, ""));
  EXPECT_FALSE(state.Snapshot().hdrSupported);
}

TEST(GamescopeHdrControlTest, ConnectionRecreationInvalidatesPreviousReport)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  const auto oldConnection = state.Snapshot().connectionGeneration;
  ASSERT_TRUE(state.Bind(11, 2));
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0x2, ""));
  state.Disconnect();
  EXPECT_FALSE(state.Snapshot().IsCurrentReport());
  ASSERT_TRUE(state.Connect());
  EXPECT_GT(state.Snapshot().connectionGeneration, oldConnection);
  EXPECT_FALSE(state.Snapshot().hdrSupported);
}

TEST(GamescopeHdrControlTest, NoReportIsNotEquivalentToHdrDisabledReport)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  EXPECT_FALSE(state.Snapshot().displayInfoReceived);
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0, ""));
  EXPECT_TRUE(state.Snapshot().IsCurrentReport());
  EXPECT_FALSE(state.Snapshot().hdrSupported);
}

TEST(GamescopeHdrControlTest, SelectedOutputMustBeAuthoritative)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0x2, ""));
  GamescopeHdrOutputObservation selected;
  selected.control = state.Snapshot();
  selected.waylandColorAuthorityKnown = true;
  EXPECT_FALSE(selected.CanQualify());
  selected.outputGeneration = 27;
  EXPECT_FALSE(selected.CanQualify());
  selected.outputAuthoritative = true;
  EXPECT_TRUE(selected.CanQualify());
}

TEST(GamescopeHdrControlTest, UnknownOrCompetingWaylandAuthorityFailsClosed)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0x2, ""));
  GamescopeHdrOutputObservation observed;
  observed.control = state.Snapshot();
  observed.outputGeneration = 7;
  observed.outputAuthoritative = true;
  EXPECT_FALSE(observed.CanQualify());
  observed.waylandColorAuthorityKnown = true;
  observed.waylandColorAuthorityAvailable = true;
  EXPECT_FALSE(observed.CanQualify());
  observed.waylandColorAuthorityAvailable = false;
  EXPECT_TRUE(observed.CanQualify());
}

TEST(GamescopeHdrControlTest, OutputChangeRequiresFreshAuthorityAssociation)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0x2, ""));
  GamescopeHdrOutputObservation old;
  old.control = state.Snapshot();
  old.outputAuthoritative = true;
  old.outputGeneration = 3;
  old.waylandColorAuthorityKnown = true;
  ASSERT_TRUE(old.CanQualify());
  auto changed = old;
  changed.outputGeneration = 4;
  EXPECT_FALSE(changed == old);
  changed.outputAuthoritative = false;
  EXPECT_FALSE(changed.CanQualify());
}

TEST(GamescopeHdrControlTest, ConnectorStringIsNotOutputIdentity)
{
  GamescopeHdrControlState state;
  ASSERT_TRUE(state.Connect());
  ASSERT_TRUE(state.Bind(11, 2));
  ASSERT_TRUE(state.DisplayInfo(state.Snapshot().bindingGeneration, 0x2, "HDMI-A-1"));
  GamescopeHdrOutputObservation observed;
  observed.control = state.Snapshot();
  observed.waylandColorAuthorityKnown = true;
  EXPECT_FALSE(observed.CanQualify()); // A connector label alone has no wl_output identity.
}

TEST(GamescopeVirtualOutputAssociationTest, NoPresentationCannotAssociate)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 1, 1, 22, true, true, true, true, true, false};
  EXPECT_EQ(state.Observe(evidence), 0U);
  evidence.exactSurfacePresented = true;
  EXPECT_NE(state.Observe(evidence), 0U);
}

TEST(GamescopeVirtualOutputAssociationTest, StableExactEvidencePreservesIdentity)
{
  GamescopeVirtualOutputAssociation state;
  const GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, true, true, true, true, true};
  const auto generation = state.Observe(evidence);
  EXPECT_NE(generation, 0U);
  EXPECT_EQ(state.Observe(evidence), generation);
  EXPECT_NE(generation & (uint64_t{1} << 63), 0U);
}

TEST(GamescopeVirtualOutputAssociationTest, RequiresUniqueLiveAndConfiguredOutput)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, false, true, true, true, true};
  EXPECT_EQ(state.Observe(evidence), 0U);
  evidence.oneLiveRegistryOutput = true;
  evidence.oneConfiguredOutput = false;
  EXPECT_EQ(state.Observe(evidence), 0U);
  evidence.oneConfiguredOutput = true;
  EXPECT_NE(state.Observe(evidence), 0U);
}

TEST(GamescopeVirtualOutputAssociationTest, ExplicitSurfaceLeaveRevokesFallback)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, true, true, true, true, true};
  const auto first = state.Observe(evidence);
  ASSERT_NE(first, 0U);
  evidence.noExplicitSurfaceLeave = false;
  EXPECT_EQ(state.Observe(evidence), 0U);
  evidence.noExplicitSurfaceLeave = true;
  EXPECT_NE(state.Observe(evidence), first);
}

TEST(GamescopeVirtualOutputAssociationTest, EnteredSurfaceAlwaysUsesCanonicalRoute)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, true, true, false, true, true};
  EXPECT_EQ(state.Observe(evidence), 0U);
}

TEST(GamescopeVirtualOutputAssociationTest, MissingOrDisabledControlCannotAssociate)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, false, true, true, true, true, true};
  EXPECT_EQ(state.Observe(evidence), 0U);
  evidence.currentHdrReport = true;
  evidence.connectionGeneration = 0;
  EXPECT_EQ(state.Observe(evidence), 0U);
  evidence.connectionGeneration = 1;
  EXPECT_NE(state.Observe(evidence), 0U);
}

TEST(GamescopeVirtualOutputAssociationTest, RegistryReplacementChangesIdentity)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, true, true, true, true, true};
  const auto first = state.Observe(evidence);
  evidence.registryGeneration = 3;
  EXPECT_NE(state.Observe(evidence), first);
  evidence.outputGlobalName = 23;
  EXPECT_NE(state.Observe(evidence), first);
}

TEST(GamescopeVirtualOutputAssociationTest, SurfaceRecreationChangesIdentity)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, true, true, true, true, true};
  const auto first = state.Observe(evidence);
  evidence.surfaceGeneration = 4;
  EXPECT_NE(state.Observe(evidence), first);
}

TEST(GamescopeVirtualOutputAssociationTest, ControlRebindOrNewReportChangesIdentity)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, true, true, true, true, true};
  const auto first = state.Observe(evidence);
  ++evidence.bindingGeneration;
  const auto rebound = state.Observe(evidence);
  EXPECT_NE(rebound, first);
  ++evidence.displayInfoGeneration;
  EXPECT_NE(state.Observe(evidence), rebound);
}

TEST(GamescopeVirtualOutputAssociationTest, InvalidFactsRevokeWithoutReusingGeneration)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence{1, 1, 1, 2, 3, 22, true, true, true, true, true, true};
  const auto first = state.Observe(evidence);
  evidence.oneConfiguredOutput = false;
  EXPECT_EQ(state.Observe(evidence), 0U);
  evidence.oneConfiguredOutput = true;
  const auto second = state.Observe(evidence);
  EXPECT_NE(second, 0U);
  EXPECT_NE(second, first);
}

TEST(GamescopeVirtualOutputAssociationTest, RegistryGlobalAloneIsInsufficient)
{
  GamescopeVirtualOutputAssociation state;
  GamescopeVirtualOutputEvidence evidence;
  evidence.outputGlobalName = 22;
  evidence.oneLiveRegistryOutput = true;
  EXPECT_EQ(state.Observe(evidence), 0U);
}

} // namespace KODI::WINDOWING::WAYLAND

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate GamescopeHdrPolicyFixture()
{
  using namespace KODI::RENDERING;
  using namespace KODI::RENDERING::VULKAN;
  VulkanGamescopePqAuthorityCandidate value;
  value.target = {1, 22, 3, 4, 5, 6,
                  {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{11}, 23}};
  value.control.connectionGeneration = 1;
  value.control.globalName = 11;
  value.control.bindingGeneration = 2;
  value.control.displayInfoGeneration = 3;
  value.control.outputGeneration = 22;
  value.control.bound = true;
  value.control.displayInfoReceived = true;
  value.control.hdrSupported = true;
  value.control.waylandColorAuthorityKnown = true;
  value.control.waylandColorAuthorityAvailable = false;
  value.transport.status = VulkanWaylandNamedPqTransportStatus::VALID;
  value.transport.surfaceGeneration = 7;
  value.transport.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  value.transport.colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
  return value;
}
} // namespace

TEST(TestWaylandVulkanGamescopeHdrPolicyBridge,
     QualifiedHdrCapabilityPublishesWithoutClaimingActiveOsHdr)
{
  using namespace KODI::WINDOWING::WAYLAND::TEST;
  CWinSystemWaylandVulkan system;
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(
      system, DisplayCapabilityQuery{DisplayCapabilityQueryStatus::UNSUPPORTED});
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  const auto original = system.PublishInitialVideoColorPolicySnapshot();
  EXPECT_FALSE(original.display.pqBt2020);
  EXPECT_FALSE(original.display.hdrOutputRouteEnabled);

  const auto authority = GamescopeHdrPolicyFixture();
  ASSERT_TRUE(authority.IsValid());
  WaylandVulkanOutputRealizationTestAccess::PublishGamescopeHdrPolicyForTesting(system, authority);
  const auto published = system.RefreshVideoColorPolicyEnvironment();
  ASSERT_TRUE(published.has_value());
  EXPECT_TRUE(published->display.pqBt2020);
  EXPECT_TRUE(published->display.hdrOutputRouteEnabled);
  ASSERT_TRUE(published->display.peakLuminanceNits.has_value());
  EXPECT_GT(*published->display.peakLuminanceNits, 0.0F);
  EXPECT_EQ(published->display.luminanceSource,
            KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK);
  EXPECT_EQ(published->outputEnvironment.displayQuery.status,
            DisplayCapabilityQueryStatus::AVAILABLE);
  EXPECT_TRUE(published->outputEnvironment.displayQuery.capabilities.SupportsHDR10());
  EXPECT_EQ(system.GetHDRGuiOutputCapability(), HDRGuiOutputCapability::SUPPORTED);
  EXPECT_EQ(system.GetOSHDRStatus(), HDR_STATUS::HDR_OFF);
  EXPECT_NE(published->display.generation, original.display.generation);

  // Withdrawal revokes only the policy advertisement; active OS-HDR state
  // remains truthful and future WSI commits must be requalified separately.
  WaylandVulkanOutputRealizationTestAccess::PublishGamescopeHdrPolicyForTesting(system,
                                                                               std::nullopt);
  const auto revoked = system.RefreshVideoColorPolicyEnvironment();
  ASSERT_TRUE(revoked.has_value());
  EXPECT_FALSE(revoked->display.pqBt2020);
  EXPECT_FALSE(revoked->display.hdrOutputRouteEnabled);
  EXPECT_EQ(revoked->outputEnvironment.displayQuery.status,
            DisplayCapabilityQueryStatus::UNSUPPORTED);
  EXPECT_EQ(system.GetOSHDRStatus(), HDR_STATUS::HDR_OFF);
  EXPECT_NE(revoked->display.generation, published->display.generation);
}

TEST(TestWaylandVulkanGamescopeHdrPolicyBridge, InvalidNativeCandidateCannotPublishPqPolicy)
{
  using namespace KODI::WINDOWING::WAYLAND::TEST;
  CWinSystemWaylandVulkan system;
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(
      system, DisplayCapabilityQuery{DisplayCapabilityQueryStatus::UNSUPPORTED});
  auto authority = GamescopeHdrPolicyFixture();
  ASSERT_TRUE(authority.IsValid());
  authority.control.hdrSupported = false;
  WaylandVulkanOutputRealizationTestAccess::PublishGamescopeHdrPolicyForTesting(system, authority);
  const auto environment = system.ResolveVideoColorPolicyEnvironment();
  EXPECT_FALSE(environment.display.pqBt2020);
  EXPECT_FALSE(environment.display.hdrOutputRouteEnabled);
  EXPECT_EQ(system.GetHDRGuiOutputCapability(), HDRGuiOutputCapability::UNKNOWN);
}

TEST(TestWaylandVulkanHdrPolicy, PqSurfacePolicyIgnoresPhysicalSwitchPreferences)
{
  using namespace KODI::WINDOWING::WAYLAND::TEST;
  CWinSystemWaylandVulkan system;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  ASSERT_NE(settings, nullptr);
  const auto legacy = settings->GetSetting(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY);
  const auto automaticHdr = settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR);
  const auto automaticSdr = settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR);
  ASSERT_NE(legacy, nullptr);
  ASSERT_NE(automaticHdr, nullptr);
  ASSERT_NE(automaticSdr, nullptr);
  struct SettingsRestore
  {
    std::shared_ptr<CSettings> settings;
    bool legacy;
    bool hdr;
    bool sdr;
    bool limited;
    ~SettingsRestore()
    {
      settings->SetBool(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY, legacy);
      settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR, hdr);
      settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR, sdr);
      settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, limited);
    }
  } restore{settings,
            settings->GetBool(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY),
            settings->GetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR),
            settings->GetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR),
            settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE)};

  ASSERT_TRUE(system.UsesCompositorManagedHdrOutput());
  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  query.capabilities.SetHDR10();
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(system, query);
  ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, true));
  const auto initial = system.PublishInitialVideoColorPolicySnapshot();
  EXPECT_FALSE(system.UseLimitedColor());
  EXPECT_EQ(initial.outputEnvironment.range, KODI::VIDEO::OutputColorRange::FULL);

  for (const bool limited : {false, true})
  {
    ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, limited));
    EXPECT_EQ(settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE), limited);
    EXPECT_FALSE(system.UseLimitedColor());
    const auto environment = system.ResolveVideoColorPolicyEnvironment();
    EXPECT_EQ(environment.outputEnvironment.range, KODI::VIDEO::OutputColorRange::FULL);
    const auto refreshed = system.RefreshVideoColorPolicyEnvironment();
    ASSERT_TRUE(refreshed);
    EXPECT_EQ(refreshed->outputEnvironment.range, KODI::VIDEO::OutputColorRange::FULL);
    EXPECT_EQ(refreshed->outputEnvironment.Identity(), initial.outputEnvironment.Identity());
  }
  ASSERT_TRUE(initial.display.hdrOutputRouteEnabled);
  ASSERT_TRUE(initial.HasValidGenerations());
  for (const bool legacyEnabled : {false, true})
  {
    ASSERT_TRUE(settings->SetBool(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY,
                                  legacyEnabled));
    for (const bool hdrEnabled : {false, true})
    {
      ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR, hdrEnabled));
      for (const bool sdrEnabled : {false, true})
      {
        ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR, sdrEnabled));
        EXPECT_EQ(system.IsHDRDisplaySettingEnabled(), hdrEnabled);
        const auto environment = system.ResolveVideoColorPolicyEnvironment();
        EXPECT_TRUE(environment.display.hdrOutputRouteEnabled);
        EXPECT_TRUE(environment.display.pqBt2020);
        EXPECT_TRUE(environment.display.peakLuminanceNits.has_value());
        const auto published = system.RefreshVideoColorPolicyEnvironment();
        ASSERT_TRUE(published);
        EXPECT_EQ(published->display.generation, initial.display.generation);
        EXPECT_EQ(published->outputEnvironment.Identity(), initial.outputEnvironment.Identity());
        EXPECT_EQ(system.GetOSHDRStatus(), HDR_STATUS::HDR_OFF);
      }
    }
  }

  // No preference may fabricate an available capability or PQ support.
  query.status = DisplayCapabilityQueryStatus::AUTHORITY_UNAVAILABLE;
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(system, query);
  EXPECT_FALSE(system.ResolveVideoColorPolicyEnvironment().display.hdrOutputRouteEnabled);
  query = DisplayCapabilityQuery{DisplayCapabilityQueryStatus::AVAILABLE};
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(system, query);
  EXPECT_FALSE(system.ResolveVideoColorPolicyEnvironment().display.hdrOutputRouteEnabled);
  EXPECT_EQ(system.GetOSHDRStatus(), HDR_STATUS::HDR_OFF);
}

TEST(TestWaylandColorManagementCapabilities, LinearSdrRequiresExactCurrentProtocolCapabilities)
{
  auto state = std::make_shared<CWaylandColorCapabilityCallbackState>();
  const auto binding = state->BeginDiscovery(81).bindingGeneration;
  ASSERT_NE(binding, 0U);
  auto callbacks = CreateColorManagerCallbackBundle(
      state, binding,
      static_cast<uint32_t>(wayland::color_manager_v1_render_intent::perceptual));
  EXPECT_EQ(NormalizeCapabilityTransfer(wayland::color_manager_v1_transfer_function::ext_linear),
            WaylandColorCapabilityTransfer::LINEAR);
  EXPECT_EQ(callbacks.supportedFeature(wayland::color_manager_v1_feature::parametric),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(callbacks.supportedTransfer(wayland::color_manager_v1_transfer_function::ext_linear),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(callbacks.supportedFeature(wayland::color_manager_v1_feature::set_luminances),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(callbacks.supportedPrimaries(wayland::color_manager_v1_primaries::srgb),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(callbacks.supportedIntent(wayland::color_manager_v1_render_intent::perceptual),
            WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_TRUE(state->GetPublication().snapshot.supportsPerceptualRenderingIntent);
  EXPECT_FALSE(state->GetPublication().SupportsLinearSdrImageDescription());
  ASSERT_EQ(callbacks.done(), WaylandColorCapabilityUpdateStatus::UPDATED);
  const auto publication = state->GetPublication();
  EXPECT_TRUE(publication.SupportsLinearSdrImageDescription());
  EXPECT_FALSE(publication.SupportsLinearHdrImageDescription());
  auto hdr = publication;
  hdr.snapshot.supportsBt2020Primaries = true;
  hdr.snapshot.supportsBt709Primaries = false;
  EXPECT_TRUE(hdr.SupportsLinearHdrImageDescription());
  EXPECT_FALSE(hdr.SupportsLinearSdrImageDescription());
  EXPECT_FALSE(hdr.SupportsPqImageDescription());
  auto unavailableHdr = hdr;
  unavailableHdr.snapshot.supportsLinearTransfer = false;
  EXPECT_FALSE(unavailableHdr.SupportsLinearHdrImageDescription());
  unavailableHdr = hdr;
  unavailableHdr.snapshot.supportsSetLuminances = false;
  EXPECT_FALSE(unavailableHdr.SupportsLinearHdrImageDescription());
  unavailableHdr = hdr;
  unavailableHdr.snapshot.supportsPerceptualRenderingIntent = false;
  EXPECT_FALSE(unavailableHdr.SupportsLinearHdrImageDescription());
  unavailableHdr = hdr;
  unavailableHdr.activeBindingGeneration = 0;
  EXPECT_FALSE(unavailableHdr.SupportsLinearHdrImageDescription());
  EXPECT_FALSE(publication.SupportsPqImageDescription());
  EXPECT_FALSE(publication.snapshot.supportsSdrTransfer);
  auto missing = publication;
  missing.snapshot.supportsSetLuminances = false;
  EXPECT_FALSE(missing.SupportsLinearSdrImageDescription());
  missing = publication;
  missing.snapshot.supportsLinearTransfer = false;
  EXPECT_FALSE(missing.SupportsLinearSdrImageDescription());
  missing = publication;
  missing.snapshot.supportsBt709Primaries = false;
  EXPECT_FALSE(missing.SupportsLinearSdrImageDescription());
  missing = publication;
  missing.snapshot.supportsPerceptualRenderingIntent = false;
  EXPECT_FALSE(missing.SupportsLinearSdrImageDescription());
  EXPECT_EQ(state->RemoveBinding(81, binding), WaylandColorCapabilityUpdateStatus::UPDATED);
  EXPECT_FALSE(state->GetPublication().SupportsLinearSdrImageDescription());
  EXPECT_EQ(callbacks.supportedTransfer(wayland::color_manager_v1_transfer_function::ext_linear),
            WaylandColorCapabilityUpdateStatus::STALE_BINDING);
  EXPECT_FALSE(state->GetPublication().snapshot.supportsLinearTransfer);
}

} // namespace KODI::WINDOWING::WAYLAND
