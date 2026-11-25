/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/KWinManualModeRequest.h"
#include "windowing/wayland/KWinNativeProxyRevalidation.h"
#include "windowing/wayland/KWinOutputPolicyProjection.h"
#include "windowing/wayland/KWinOutputTransactionCallbackOwner.h"
#include "windowing/wayland/KWinPhysicalDisplayAdaptation.h"
#include "windowing/wayland/KWinPhysicalModeCatalogue.h"

#include <algorithm>

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WAYLAND;
using namespace KODI::WINDOWING;

namespace
{
KWinOutputDeviceEvidence MakeDevice(const std::string& connector,
                                    std::uint64_t lifetime,
                                    std::uint64_t completedGeneration,
                                    std::uint64_t currentModeIdentity = 1)
{
  KWinOutputDeviceEvidence device{connector,
                                  "uuid-" + std::to_string(lifetime),
                                  "edid-" + std::to_string(lifetime),
                                  3840,
                                  2160,
                                  144000,
                                  false,
                                  lifetime,
                                  completedGeneration,
                                  true};
  device.modeCatalogueComplete = true;
  device.currentModeIdentity = currentModeIdentity;
  device.availableModes = {{3840, 2160, 144000, currentModeIdentity},
                           {3840, 2160, 23976, currentModeIdentity + 1},
                           {3840, 2160, 24000, currentModeIdentity + 2}};
  return device;
}

KWinSelectedOutputEvidence MakeSelection(const std::string& connector,
                                         std::uint64_t selectedGeneration = 12,
                                         std::uint64_t surfaceGeneration = 7,
                                         std::uint32_t outputGlobal = 42)
{
  return {connector, 3840, 2160, 144000, selectedGeneration, true, surfaceGeneration, outputGlobal};
}

struct SharedSnapshotFixture
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher cataloguePublisher;
  KWinOutputDeviceEvidence device{MakeDevice("HDMI-A-1", 3, 5)};
  KWinSelectedOutputEvidence selection{MakeSelection("HDMI-A-1")};
  KWinSelectedOutputObservation observation;

  SharedSnapshotFixture()
  {
    device.replicationSourceKnown = true;
    device.completedAt = std::chrono::steady_clock::now();
    observation = resolver.Resolve(selection, {device});
    (void)cataloguePublisher.Update(observation);
  }

  [[nodiscard]] std::optional<QualifiedPhysicalDisplaySnapshot> Snapshot() const
  {
    if (!cataloguePublisher.Get())
      return std::nullopt;
    return BuildKWinPhysicalDisplaySnapshot(*cataloguePublisher.Get(), observation,
                                            {true, true, true, true, true}, 13);
  }
};

PhysicalDisplayModeIntent MakePlaybackIntent(
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    DisplayModeRequestIdentity identity,
    const QualifiedPhysicalDisplayMode& target,
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() +
                                                     std::chrono::seconds{5})
{
  return {identity,
          DisplayModeRequestOrigin::PLAYBACK_POLICY,
          DisplayModeRequestPurpose::PLAYBACK_ADAPTATION,
          PlaybackSessionIdentity{9},
          snapshot.inventory.association,
          target,
          deadline,
          PlaybackContentRevision{4},
          DisplayAdaptationPolicyRevision{6}};
}

KWinManualModeRequest MakeManualRequest(const KWinQualifiedPhysicalModeCatalogue& catalogue,
                                        std::uint64_t sequence,
                                        const KWinQualifiedPhysicalMode& mode)
{
  return {sequence,
          catalogue.presentationSurfaceGeneration,
          catalogue.waylandOutputGlobal,
          catalogue.catalogueGeneration,
          catalogue.uuid,
          catalogue.edidDigest,
          catalogue.deviceLifetime,
          mode.nativeModeIdentity,
          mode.width,
          mode.height,
          mode.refreshMilliHz};
}

PhysicalDisplayTransactionIdentity MakeSharedTransaction(const DisplayModeRequestIdentity& request,
                                                         std::uint64_t transactionSequence)
{
  return {BackendScopedDisplayIdentity{"kwin-native-configuration-owner", "singleton"}, 13,
          transactionSequence, request};
}

PhysicalDisplayBackendCapabilities MakeAdaptationCapabilities()
{
  return {true, true, true, true, true};
}

KWinDisplayAdaptationAvailability MakeAvailability(bool manual = true, bool internal = true)
{
  KWinDisplayAdaptationAvailability availability;
  availability.capabilities = MakeAdaptationCapabilities();
  availability.physicalOutputAvailable = true;
  availability.currentModeExecutable = true;
  availability.manualRequestPermitted = manual;
  availability.internalRequestPermitted = internal;
  return availability;
}

} // namespace

TEST(TestKWinPhysicalModeCatalogue, UniqueSurfaceOutputPublishesExactCatalogue)
{
  CKWinOutputObservationResolver resolver;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  CKWinPhysicalModeCataloguePublisher publisher;

  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->waylandOutputGlobal, 42u);
  EXPECT_EQ(publisher.Get()->presentationSurfaceGeneration, 7u);
  EXPECT_EQ(publisher.Get()->deviceLifetime, 3u);
  EXPECT_EQ(publisher.Get()->modes.size(), 3u);
  EXPECT_EQ(publisher.Get()->currentModeIdentity, 1u);
  EXPECT_TRUE(publisher.Get()->modes.front().current);
}

TEST(TestKWinPhysicalModeCatalogue, ThreeDisplaysRemainIsolatedToEnteredOutput)
{
  CKWinOutputObservationResolver resolver;
  const auto observation = resolver.Resolve(
      MakeSelection("HDMI-A-2", 18, 9, 92),
      {MakeDevice("HDMI-A-1", 1, 4), MakeDevice("HDMI-A-2", 2, 8), MakeDevice("HDMI-A-3", 3, 11)});

  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->connectorName, "HDMI-A-2");
  EXPECT_EQ(catalogue->deviceLifetime, 2u);
  EXPECT_EQ(catalogue->waylandOutputGlobal, 92u);
  EXPECT_EQ(catalogue->modes.size(), 3u);
}

TEST(TestKWinPhysicalModeCatalogue, PhysicalModeExtentIsNotDrawableOrScaledExtent)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  device.height = 2161;
  device.availableModes.front().height = 2161;
  auto selection = MakeSelection("HDMI-A-1");
  selection.height = 2161;
  const auto observation = resolver.Resolve(selection, {device});
  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);

  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->modes.front().width, 3840);
  EXPECT_EQ(catalogue->modes.front().height, 2161);
  // The surface generation is association identity only; logical surface and
  // fractional-scale values are not used to alter physical mode dimensions.
  EXPECT_EQ(catalogue->presentationSurfaceGeneration, 7u);
}

TEST(TestKWinPhysicalModeCatalogue, ConfiguredMonitorCannotOverrideSurfaceAssociation)
{
  CKWinOutputObservationResolver resolver;
  // The resolver has no configured-monitor input. Only the surface-selected
  // connector can supply the device used for this catalogue.
  const auto observation = resolver.Resolve(
      MakeSelection("HDMI-A-3"), {MakeDevice("HDMI-A-1", 1, 4), MakeDevice("HDMI-A-3", 3, 9)});

  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->connectorName, "HDMI-A-3");
  EXPECT_EQ(catalogue->deviceLifetime, 3u);
}

TEST(TestKWinPhysicalModeCatalogue, AmbiguousSurfaceOrDeviceAssociationFailsClosed)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto current = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(current), KWinPhysicalModeCatalogueUpdate::PUBLISHED);

  auto ambiguousSurface = MakeSelection("HDMI-A-1");
  ambiguousSurface.authoritative = false;
  current = resolver.Resolve(ambiguousSurface, {MakeDevice("HDMI-A-1", 3, 5)});
  EXPECT_EQ(current.status, KWinOutputObservationStatus::UNAVAILABLE);
  EXPECT_EQ(publisher.Update(current), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_FALSE(publisher.Get());

  current = resolver.Resolve(MakeSelection("HDMI-A-1"),
                             {MakeDevice("HDMI-A-1", 3, 5), MakeDevice("HDMI-A-1", 4, 1)});
  EXPECT_EQ(current.status, KWinOutputObservationStatus::AMBIGUOUS);
  EXPECT_EQ(publisher.Update(current), KWinPhysicalModeCatalogueUpdate::UNAVAILABLE);
}

TEST(TestKWinPhysicalModeCatalogue, DeviceRemovalInvalidatesPublishedCatalogue)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);

  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_FALSE(publisher.Get());
}

TEST(TestKWinPhysicalModeCatalogue, ModeRemovalReplacesCatalogueAndDropsIdentity)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto previousGeneration = publisher.Get()->catalogueGeneration;

  device.completedGeneration = 6;
  device.availableModes.erase(device.availableModes.begin() + 1);
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::REPLACED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_GT(publisher.Get()->catalogueGeneration, previousGeneration);
  EXPECT_EQ(publisher.Get()->modes.size(), 2u);
  EXPECT_FALSE(std::any_of(publisher.Get()->modes.begin(), publisher.Get()->modes.end(),
                           [](const auto& mode) { return mode.nativeModeIdentity == 2; }));
}

TEST(TestKWinPhysicalModeCatalogue, DeviceLifetimeReplacementRejectsOldModeIdentity)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto oldLifetime = publisher.Get()->deviceLifetime;
  const auto oldModeIdentity = publisher.Get()->modes.front().nativeModeIdentity;

  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 8, 1)});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::REPLACED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_NE(publisher.Get()->deviceLifetime, oldLifetime);
  EXPECT_EQ(publisher.Get()->modes.front().nativeModeIdentity, oldModeIdentity);
  EXPECT_FALSE(publisher.Get()->deviceLifetime == oldLifetime &&
               publisher.Get()->modes.front().nativeModeIdentity == oldModeIdentity);
}

TEST(TestKWinPhysicalModeCatalogue, IncompleteDeviceOrModeCatalogueCannotQualify)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  device.complete = false;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_EQ(observation.status, KWinOutputObservationStatus::INCOMPLETE);
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));

  device.complete = true;
  device.modeCatalogueComplete = false;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(observation.status, KWinOutputObservationStatus::CURRENT);
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));
}

TEST(TestKWinPhysicalModeCatalogue, InvalidOrAmbiguousNativeModeIdentityFailsClosed)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  device.availableModes[1].nativeModeIdentity = 0;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));

  device = MakeDevice("HDMI-A-1", 3, 6);
  device.availableModes[1].nativeModeIdentity = device.availableModes[0].nativeModeIdentity;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));

  device = MakeDevice("HDMI-A-1", 3, 7);
  device.currentModeIdentity = 99;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_FALSE(BuildKWinQualifiedPhysicalModeCatalogue(observation));
}

TEST(TestKWinPhysicalModeCatalogue, OutputGlobalReplacementChangesAuthority)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1", 12, 7, 42), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto oldGeneration = publisher.Get()->catalogueGeneration;

  observation =
      resolver.Resolve(MakeSelection("HDMI-A-1", 12, 7, 43), {MakeDevice("HDMI-A-1", 3, 5)});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::REPLACED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->waylandOutputGlobal, 43u);
  EXPECT_GT(publisher.Get()->catalogueGeneration, oldGeneration);
}

TEST(TestKWinPhysicalModeCatalogue, FractionalAndExactRefreshModesRemainDistinct)
{
  CKWinOutputObservationResolver resolver;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  const auto catalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(catalogue);
  EXPECT_EQ(catalogue->modes[1].refreshMilliHz, 23976);
  EXPECT_EQ(catalogue->modes[2].refreshMilliHz, 24000);
  EXPECT_NE(catalogue->modes[1].nativeModeIdentity, catalogue->modes[2].nativeModeIdentity);
}

TEST(TestKWinPhysicalModeCatalogue, UnrelatedObservationGenerationDoesNotRepublish)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto generation = publisher.Get()->catalogueGeneration;

  device.completedGeneration = 6;
  observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  EXPECT_GT(observation.publicationGeneration, 1u);
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->catalogueGeneration, generation);
  EXPECT_EQ(publisher.Get()->deviceCompletedGeneration, 6u);
}

TEST(TestKWinPhysicalModeCatalogue, CurrentModeChangePreservesStableCatalogueIdentity)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto device = MakeDevice("HDMI-A-1", 3, 5);
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  const auto catalogueGeneration = publisher.Get()->catalogueGeneration;

  device.width = 3840;
  device.height = 2160;
  device.refreshMilliHz = 23976;
  device.currentModeIdentity = 2;
  device.completedGeneration = 6;
  auto selected = MakeSelection("HDMI-A-1");
  selected.refreshMilliHz = 23976;
  observation = resolver.Resolve(selected, {device});

  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::UNCHANGED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->catalogueGeneration, catalogueGeneration);
  EXPECT_EQ(publisher.Get()->deviceCompletedGeneration, 6u);
  EXPECT_EQ(publisher.Get()->currentModeIdentity, 2u);
  EXPECT_TRUE(publisher.Get()->modes[1].current);
}

TEST(TestKWinPhysicalModeCatalogue, UnsupportedObservationRetainsFallbackAndRevokesCatalogue)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);

  // No device protocol/completed snapshot is represented by an empty device list.
  observation = resolver.Resolve(KWinSelectedOutputEvidence{}, {});
  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::INVALIDATED);
  EXPECT_FALSE(publisher.Get());
}

TEST(TestKWinPhysicalModeCatalogue, ReadOnlyCatalogueHasNoConfigurationSubmissionInput)
{
  CKWinOutputObservationResolver resolver;
  CKWinPhysicalModeCataloguePublisher publisher;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});

  EXPECT_EQ(publisher.Update(observation), KWinPhysicalModeCatalogueUpdate::PUBLISHED);
  ASSERT_TRUE(publisher.Get());
  EXPECT_EQ(publisher.Get()->modes.size(), 3u);
  // The publisher accepts only completed observations and returns value data;
  // configuration owner/request APIs are not reachable from this boundary.
}

TEST(TestKWinPhysicalModeCatalogue, NativeRevalidationRequiresExactModeWitnesses)
{
  CKWinOutputObservationResolver resolver;
  const auto observation =
      resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  ASSERT_EQ(observation.status, KWinOutputObservationStatus::CURRENT);

  KWinOutputRequest request;
  request.expectedUuid = observation.device->uuid;
  request.expectedEdidDigest = observation.device->edidDigest;
  request.expectedDeviceLifetime = observation.device->deviceLifetime;
  request.expectedDeviceGeneration = observation.device->completedGeneration;
  request.expectedPublicationGeneration = observation.publicationGeneration;
  request.expectedSelectedGeneration = observation.selectedOutputGeneration;
  request.expectedPresentationSurfaceGeneration = observation.presentationSurfaceGeneration;
  request.expectedWaylandOutputGlobal = observation.waylandOutputGlobal;
  request.expectedCatalogueGeneration = 1;
  request.changeMode = true;
  request.targetMode = {3840, 2160, 23976, 2};

  KWinOutputRequestResult proposal;
  proposal.decision = KWinOutputRequestDecision::PROPOSED;
  proposal.changeMode = true;
  proposal.mode = request.targetMode;

  KWinNativeDeviceView native;
  native.published = *observation.device;
  native.proxyValid = true;
  native.publishedComplete = true;
  for (const auto& mode : observation.device->availableModes)
  {
    native.modes.push_back({{mode.width, mode.height, mode.refreshMilliHz},
                            true,
                            false,
                            true,
                            true,
                            mode.nativeModeIdentity});
  }

  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::ACCEPT);

  native.modes[1].nativeModeIdentity = 99;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::STALE);

  native.modes[1].nativeModeIdentity = native.modes[0].nativeModeIdentity;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::NOT_READY);
}

TEST(TestKWinPhysicalModeCatalogue, DuplicateNumericModesUseRequestedNativeIdentity)
{
  CKWinOutputObservationResolver resolver;
  auto device = MakeDevice("HDMI-A-1", 3, 5, 1);
  device.availableModes[2] = {3840, 2160, 144000, 3};
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {device});
  ASSERT_EQ(observation.status, KWinOutputObservationStatus::CURRENT);

  auto physicalCatalogue = BuildKWinQualifiedPhysicalModeCatalogue(observation);
  ASSERT_TRUE(physicalCatalogue);
  physicalCatalogue->catalogueGeneration = 9;
  EXPECT_EQ(physicalCatalogue->modes[0].width, physicalCatalogue->modes[2].width);
  EXPECT_EQ(physicalCatalogue->modes[0].height, physicalCatalogue->modes[2].height);
  EXPECT_EQ(physicalCatalogue->modes[0].refreshMilliHz,
            physicalCatalogue->modes[2].refreshMilliHz);
  EXPECT_NE(physicalCatalogue->modes[0].nativeModeIdentity,
            physicalCatalogue->modes[2].nativeModeIdentity);

  KWinOutputRequest request;
  request.expectedUuid = observation.device->uuid;
  request.expectedEdidDigest = observation.device->edidDigest;
  request.expectedDeviceLifetime = observation.device->deviceLifetime;
  request.expectedDeviceGeneration = observation.device->completedGeneration;
  request.expectedPublicationGeneration = observation.publicationGeneration;
  request.expectedSelectedGeneration = observation.selectedOutputGeneration;
  request.expectedCatalogueGeneration = 9;
  request.expectedPresentationSurfaceGeneration = observation.presentationSurfaceGeneration;
  request.expectedWaylandOutputGlobal = observation.waylandOutputGlobal;
  request.changeMode = true;
  request.targetMode = {3840, 2160, 144000, 3};
  auto proposal = ResolveKWinObservedRequest(observation, *physicalCatalogue, request, false, false);
  ASSERT_EQ(proposal.decision, KWinOutputRequestDecision::PROPOSED);
  EXPECT_EQ(proposal.mode.nativeModeIdentity, 3u);

  KWinNativeDeviceView native;
  native.published = *observation.device;
  native.proxyValid = true;
  native.publishedComplete = true;
  for (const auto& mode : observation.device->availableModes)
    native.modes.push_back({{mode.width, mode.height, mode.refreshMilliHz}, true, false,
                            true, true, mode.nativeModeIdentity});
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::ACCEPT);
  native.modes[2].nativeModeIdentity = 4;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::STALE);
}

TEST(TestKWinPhysicalModeCatalogue, NativeValidationRequiresCurrentSurfaceAuthority)
{
  CKWinOutputObservationResolver resolver;
  auto observation = resolver.Resolve(MakeSelection("HDMI-A-1"), {MakeDevice("HDMI-A-1", 3, 5)});
  observation.waylandOutputGlobal = 0;

  KWinOutputRequest request;
  request.changeMode = true;
  request.targetMode = {3840, 2160, 23976, 2};
  KWinOutputRequestResult proposal;
  proposal.decision = KWinOutputRequestDecision::PROPOSED;
  proposal.changeMode = true;
  proposal.mode = request.targetMode;
  KWinNativeDeviceView native;
  EXPECT_EQ(ValidateKWinNativeView(observation, request, proposal, native),
            KWinNativeValidation::NOT_READY);
}

namespace
{
KWinTransactionOutput MakeTransactionOutput(std::uint64_t generation,
                                            std::uint64_t modeIdentity,
                                            int width,
                                            int height,
                                            int refresh)
{
  KWinTransactionOutput output;
  output.identity = {"uuid-1", "edid-1", 3};
  output.deviceGeneration = generation;
  output.publicationGeneration = generation;
  output.catalogueGeneration = 9;
  output.presentationSurfaceGeneration = 7;
  output.waylandOutputGlobal = 42;
  output.currentModeIdentity = modeIdentity;
  output.width = width;
  output.height = height;
  output.refreshMilliHz = refresh;
  output.observedAt = std::chrono::steady_clock::now();
  return output;
}

KWinTransactionIntent MakeModeIntent(std::uint64_t modeIdentity,
                                     int width,
                                     int height,
                                     int refresh)
{
  KWinTransactionIntent intent;
  intent.changeMode = true;
  intent.width = width;
  intent.height = height;
  intent.refreshMilliHz = refresh;
  intent.targetNativeModeIdentity = modeIdentity;
  return intent;
}

KWinQualifiedPhysicalModeCatalogue MakeManualCatalogue()
{
  KWinQualifiedPhysicalModeCatalogue catalogue;
  catalogue.catalogueGeneration = 9;
  catalogue.presentationSurfaceGeneration = 7;
  catalogue.waylandOutputGlobal = 42;
  catalogue.deviceLifetime = 3;
  catalogue.deviceCompletedGeneration = 5;
  catalogue.currentModeIdentity = 1;
  catalogue.connectorName = "HDMI-A-1";
  catalogue.uuid = "uuid-1";
  catalogue.edidDigest = "edid-1";
  catalogue.replicationSourceKnown = true;
  catalogue.modes = {{1, 3840, 2160, 144000, true},
                     {2, 4096, 2160, 60000, false},
                     {3, 3840, 2160, 144000, false}};
  return catalogue;
}

std::vector<KWinOutputDeviceEvidence> MakeManualInventory()
{
  auto selected = MakeDevice("HDMI-A-1", 3, 5, 1);
  selected.uuid = "uuid-1";
  selected.edidDigest = "edid-1";
  selected.replicationSourceKnown = true;
  auto other = MakeDevice("DP-1", 4, 2, 1);
  other.replicationSourceKnown = true;
  return {selected, other};
}
} // namespace

TEST(TestKWinManualModeRequest, ParsesExactRequestAndKeepsActuationExplicitlyGated)
{
  const auto request = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000\n");
  ASSERT_TRUE(request);
  EXPECT_EQ(request->requestSequence, 17u);
  EXPECT_EQ(request->presentationSurfaceGeneration, 7u);
  EXPECT_EQ(request->waylandOutputGlobal, 42u);
  EXPECT_EQ(request->catalogueGeneration, 9u);
  EXPECT_EQ(request->uuid, "uuid-1");
  EXPECT_EQ(request->edidDigest, "edid-1");
  EXPECT_EQ(request->deviceLifetime, 3u);
  EXPECT_EQ(request->nativeModeIdentity, 2u);
  EXPECT_EQ(request->width, 4096);
  EXPECT_EQ(request->height, 2160);
  EXPECT_EQ(request->refreshMilliHz, 60000);

  EXPECT_FALSE(ParseKWinManualModeRequest("17 7 42 9 uuid-1 edid-1 3 2 4096 2160"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 extra"));
  EXPECT_FALSE(ParseKWinManualModeRequest("17 7 42 9 uuid-1 edid-1 -3 2 4096 2160 60000"));
  EXPECT_FALSE(ParseKWinManualModeRequest("17 7 42 9 uuid-1 edid-1 3 2 4096 2160 0"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 2147483648 2160 60000"));
  EXPECT_FALSE(ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000 18"));

  EXPECT_FALSE(KWinNativeTransactionGateEnabled(nullptr));
  EXPECT_FALSE(KWinNativeTransactionGateEnabled("1"));
  EXPECT_FALSE(KWinNativeTransactionGateEnabled("QUALIFIED_MANUAL"));
  EXPECT_TRUE(KWinNativeTransactionGateEnabled("QUALIFIED_MANUAL_REQUESTS"));
  EXPECT_TRUE(KWinRequestSequenceIsNew(*request, 16));
  EXPECT_FALSE(KWinRequestSequenceIsNew(*request, 17));
}

TEST(TestKWinManualModeRequest, InternalPermissionRequiresBothOptInGates)
{
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_POLICY, false, "QUALIFIED_INTERNAL_REQUESTS"));
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION, true, nullptr));
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_POLICY, true, "1"));
  EXPECT_TRUE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_POLICY, true, "QUALIFIED_INTERNAL_REQUESTS"));
  EXPECT_TRUE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION, true,
      "QUALIFIED_INTERNAL_REQUESTS"));
  EXPECT_TRUE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL, true, nullptr));
  EXPECT_FALSE(KWinPhysicalModeRequestPermissionEnabled(
      DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL, false,
      "QUALIFIED_INTERNAL_REQUESTS"));
}

TEST(TestKWinManualModeRequest, PlaybackPermissionIsIndependentOfManualRequestFileGate)
{
  EXPECT_FALSE(KWinPlaybackModeRequestPermissionEnabled(false, "QUALIFIED_INTERNAL_REQUESTS"));
  EXPECT_FALSE(KWinPlaybackModeRequestPermissionEnabled(true, nullptr));
  EXPECT_FALSE(KWinPlaybackModeRequestPermissionEnabled(true, "1"));
  EXPECT_TRUE(KWinPlaybackModeRequestPermissionEnabled(true, "QUALIFIED_INTERNAL_REQUESTS"));
}

TEST(TestKWinManualModeRequest, RequiresExactAuthorityAndNativeModeFacts)
{
  const auto request = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000");
  ASSERT_TRUE(request);
  const auto catalogue = MakeManualCatalogue();
  const auto inventory = MakeManualInventory();
  const KWinQualifiedPhysicalMode* target{};

  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::ACCEPT);
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(target->nativeModeIdentity, 2u);

  auto stale = *request;
  ++stale.catalogueGeneration;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::STALE_AUTHORITY);
  stale = *request;
  ++stale.presentationSurfaceGeneration;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::STALE_AUTHORITY);
  stale = *request;
  ++stale.deviceLifetime;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::STALE_AUTHORITY);
  stale = *request;
  ++stale.width;
  EXPECT_EQ(ValidateKWinManualModeRequest(stale, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::MODE_NOT_FOUND);

  EXPECT_EQ(ValidateKWinManualModeRequest(*request, false, catalogue, inventory, target),
            KWinManualModeRequestStatus::DISABLED);

  auto ambiguousCatalogue = catalogue;
  ambiguousCatalogue.modes.push_back({2, 4096, 2160, 60000, false});
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, ambiguousCatalogue, inventory, target),
            KWinManualModeRequestStatus::AMBIGUOUS_MODE);
}

TEST(TestKWinManualModeRequest, RejectsMirroredAndUnknownPhysicalRelationships)
{
  const auto request = ParseKWinManualModeRequest(
      "17 7 42 9 uuid-1 edid-1 3 2 4096 2160 60000");
  ASSERT_TRUE(request);
  const auto catalogue = MakeManualCatalogue();
  auto inventory = MakeManualInventory();
  const KWinQualifiedPhysicalMode* target{};

  inventory[0].replicationSourceKnown = false;
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::OUTPUT_REPLICATED);
  inventory = MakeManualInventory();
  inventory[0].replicationSourceUuid = "uuid-source";
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::OUTPUT_REPLICATED);
  inventory = MakeManualInventory();
  inventory[1].replicationSourceUuid = "uuid-1";
  EXPECT_EQ(ValidateKWinManualModeRequest(*request, true, catalogue, inventory, target),
            KWinManualModeRequestStatus::OUTPUT_REPLICATED);
}

TEST(TestKWinManualModeTransaction, AckAndPhysicalConfirmationAreSeparate)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(17, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  const auto callbacks = owner.MakeCallbacks(17);
  ASSERT_TRUE(owner.MarkSubmitted(17));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  EXPECT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_FALSE(owner.VerifiedObservation(17));
  EXPECT_FALSE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  const auto exact = MakeTransactionOutput(6, 2, 4096, 2160, 60000);
  EXPECT_TRUE(owner.Observe(17, exact));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
  const auto witness = owner.VerifiedObservation(17);
  ASSERT_TRUE(witness);
  EXPECT_EQ(witness->deviceGeneration, exact.deviceGeneration);
  EXPECT_EQ(witness->currentModeIdentity, exact.currentModeIdentity);
  EXPECT_EQ(witness->observedAt, exact.observedAt);
}

TEST(TestKWinManualModeTransaction, AppliedCallbackPublishesExactCachedVerificationWitness)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  const auto completedBeforeAck = MakeTransactionOutput(6, 2, 4096, 2160, 60000);
  ASSERT_TRUE(owner.Begin(18, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  ASSERT_TRUE(owner.MarkSubmitted(18));
  EXPECT_FALSE(owner.Observe(18, completedBeforeAck));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  const auto callbacks = owner.MakeCallbacks(18);
  ASSERT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
  const auto witness = owner.VerifiedObservation(18);
  ASSERT_TRUE(witness);
  EXPECT_EQ(witness->deviceGeneration, completedBeforeAck.deviceGeneration);
  EXPECT_EQ(witness->publicationGeneration, completedBeforeAck.publicationGeneration);
  EXPECT_EQ(witness->currentModeIdentity, completedBeforeAck.currentModeIdentity);
  EXPECT_EQ(witness->observedAt, completedBeforeAck.observedAt);
}

TEST(TestKWinManualModeTransaction, PreAckMismatchReplayDoesNotBecomePostAckFailure)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(19, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  ASSERT_TRUE(owner.MarkSubmitted(19));
  auto firstMismatch = MakeTransactionOutput(6, 3, 3840, 2160, 144000);
  EXPECT_FALSE(owner.Observe(19, firstMismatch));
  const auto callbacks = owner.MakeCallbacks(19);
  ASSERT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  EXPECT_FALSE(owner.Observe(19, firstMismatch));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  auto completedBeforeAckButReadLater =
      MakeTransactionOutput(7, 3, 3840, 2160, 144000);
  completedBeforeAckButReadLater.observedAt = std::chrono::steady_clock::now() -
                                               std::chrono::seconds{1};
  EXPECT_FALSE(owner.Observe(19, completedBeforeAckButReadLater));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);

  const auto newPostAckMismatch = MakeTransactionOutput(8, 3, 3840, 2160, 144000);
  EXPECT_FALSE(owner.Observe(19, newPostAckMismatch));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::FAILED);
}

TEST(TestKWinManualModeTransaction, TimeoutAndSupersessionKeepLateOutcomeReconciliable)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(17, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  const auto oldCallbacks = owner.MakeCallbacks(17);
  ASSERT_TRUE(owner.MarkSubmitted(17));
  ASSERT_TRUE(owner.MarkTimedOut(17));
  ASSERT_TRUE(owner.MarkSuperseded(17));
  EXPECT_TRUE(owner.TimedOut());
  EXPECT_TRUE(owner.Superseded());
  EXPECT_FALSE(owner.Begin(18, baseline, MakeModeIntent(3, 3840, 2160, 120000)));

  EXPECT_TRUE(oldCallbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_TRUE(owner.Observe(17, MakeTransactionOutput(6, 2, 4096, 2160, 60000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);

  ASSERT_TRUE(owner.Begin(18, MakeTransactionOutput(6, 2, 4096, 2160, 60000),
                          MakeModeIntent(3, 3840, 2160, 120000)));
  const auto nextCallbacks = owner.MakeCallbacks(18);
  EXPECT_FALSE(oldCallbacks.applied());
  ASSERT_TRUE(owner.MarkSubmitted(18));
  EXPECT_TRUE(nextCallbacks.failed());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::FAILED);
  EXPECT_FALSE(nextCallbacks.applied());
}

TEST(TestKWinManualModeTransaction, ForwardAndReverseRequireExactPhysicalModeIdentity)
{
  KWinOutputTransactionCallbackOwner owner;
  ASSERT_TRUE(owner.Begin(31, MakeTransactionOutput(5, 1, 3840, 2160, 144000),
                          MakeModeIntent(2, 4096, 2160, 60000)));
  const auto forward = owner.MakeCallbacks(31);
  ASSERT_TRUE(owner.MarkSubmitted(31));
  ASSERT_TRUE(forward.applied());
  EXPECT_FALSE(owner.Observe(31, MakeTransactionOutput(6, 3, 3840, 2160, 144000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::FAILED);

  ASSERT_TRUE(owner.Begin(32, MakeTransactionOutput(6, 2, 4096, 2160, 60000),
                          MakeModeIntent(1, 3840, 2160, 144000)));
  const auto reverse = owner.MakeCallbacks(32);
  ASSERT_TRUE(owner.MarkSubmitted(32));
  ASSERT_TRUE(reverse.applied());
  EXPECT_TRUE(owner.Observe(32, MakeTransactionOutput(7, 1, 3840, 2160, 144000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
}

TEST(TestKWinManualModeTransaction, OnlyUnsubmittedPreparationCanBeCancelledLocally)
{
  KWinOutputTransactionCallbackOwner owner;
  const auto baseline = MakeTransactionOutput(5, 1, 3840, 2160, 144000);
  ASSERT_TRUE(owner.Begin(41, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  EXPECT_TRUE(owner.Cancel(41));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::CANCELLED);

  ASSERT_TRUE(owner.Begin(42, baseline, MakeModeIntent(2, 4096, 2160, 60000)));
  const auto callbacks = owner.MakeCallbacks(42);
  ASSERT_TRUE(owner.MarkSubmitted(42));
  EXPECT_TRUE(owner.Cancel(42));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::SUBMITTED);
  EXPECT_TRUE(owner.Superseded());
  EXPECT_FALSE(owner.Begin(43, baseline, MakeModeIntent(3, 3840, 2160, 120000)));

  EXPECT_TRUE(callbacks.applied());
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::ACKED);
  EXPECT_TRUE(owner.Observe(42, MakeTransactionOutput(6, 2, 4096, 2160, 60000)));
  EXPECT_EQ(owner.Phase(), KWinTransactionPhase::VERIFIED);
}

TEST(TestKWinPhysicalDisplayAdaptation, SnapshotProjectsExactInventoryAndCurrentObservation)
{
  SharedSnapshotFixture fixture;
  ASSERT_EQ(fixture.observation.status, KWinOutputObservationStatus::CURRENT);
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  ASSERT_TRUE(snapshot->IsStructurallyValid());
  ASSERT_EQ(snapshot->inventory.modes.size(), 3u);

  const auto& association = snapshot->inventory.association;
  EXPECT_EQ(
      association.output.stablePhysicalIdentity,
      (std::optional{BackendScopedDisplayIdentity{"kwin-physical-display", "uuid-3:edid-3"}}));
  EXPECT_EQ(association.output.backendOutputIdentity,
            (BackendScopedDisplayIdentity{"kwin-wayland-output", "42"}));
  EXPECT_EQ(association.output.outputLifetime, 3u);
  EXPECT_EQ(association.presentationSurfaceIdentity,
            (BackendScopedDisplayIdentity{"wayland-presentation-surface", "7"}));
  EXPECT_EQ(snapshot->inventory.modes[1].nativeModeIdentity,
            (BackendScopedDisplayIdentity{"kwin-native-mode:3", "2"}));
  EXPECT_EQ(snapshot->inventory.modes[1].mode.refreshMilliHz, 23976);
  EXPECT_EQ(snapshot->inventory.modes[2].mode.refreshMilliHz, 24000);
  EXPECT_FALSE(snapshot->inventory.modes[0].mode.current);
  ASSERT_TRUE(snapshot->currentObservation);
  EXPECT_EQ(snapshot->currentObservation->currentNativeModeIdentity,
            (std::optional{BackendScopedDisplayIdentity{"kwin-native-mode:3", "1"}}));
  EXPECT_TRUE(snapshot->currentObservation->currentMode->current);
  EXPECT_TRUE(snapshot->HasFreshCurrentMode(std::chrono::steady_clock::now(),
                                            KWIN_MAX_PHYSICAL_OBSERVATION_AGE));
}

TEST(TestKWinPhysicalDisplayAdaptation, CurrentModeRefreshDoesNotReplaceSupportedInventory)
{
  SharedSnapshotFixture fixture;
  const auto original = fixture.Snapshot();
  ASSERT_TRUE(original);
  const auto originalCatalogue = original->inventory.catalogue;

  fixture.device.completedGeneration = 6;
  fixture.device.currentModeIdentity = 2;
  fixture.device.refreshMilliHz = 23976;
  fixture.device.completedAt = std::chrono::steady_clock::now();
  fixture.selection.refreshMilliHz = 23976;
  fixture.observation = fixture.resolver.Resolve(fixture.selection, {fixture.device});
  EXPECT_EQ(fixture.cataloguePublisher.Update(fixture.observation),
            KWinPhysicalModeCatalogueUpdate::UNCHANGED);

  const auto refreshed = fixture.Snapshot();
  ASSERT_TRUE(refreshed);
  EXPECT_EQ(refreshed->inventory.catalogue, originalCatalogue);
  EXPECT_EQ(refreshed->inventory.modes.size(), original->inventory.modes.size());
  EXPECT_FALSE(refreshed->inventory.modes[0].mode.current);
  EXPECT_EQ(refreshed->currentObservation->currentNativeModeIdentity,
            (std::optional{BackendScopedDisplayIdentity{"kwin-native-mode:3", "2"}}));
  EXPECT_EQ(refreshed->currentObservation->currentMode->refreshMilliHz, 23976);
  EXPECT_TRUE(refreshed->HasFreshCurrentMode(std::chrono::steady_clock::now(),
                                             KWIN_MAX_PHYSICAL_OBSERVATION_AGE));
}

TEST(TestKWinPhysicalDisplayAdaptation, SnapshotRejectsStaleOrMismatchedSourceGenerations)
{
  SharedSnapshotFixture fixture;
  ASSERT_TRUE(fixture.Snapshot());

  auto staleSelection = fixture.observation;
  ++staleSelection.selectedOutputGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), staleSelection,
                                                MakeAdaptationCapabilities(), 13));

  auto stalePublication = fixture.observation;
  ++stalePublication.publicationGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), stalePublication,
                                                MakeAdaptationCapabilities(), 13));

  auto staleDevice = fixture.observation;
  ++staleDevice.device->completedGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), staleDevice,
                                                MakeAdaptationCapabilities(), 13));

  auto unavailable = fixture.observation;
  unavailable.status = KWinOutputObservationStatus::UNAVAILABLE;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(*fixture.cataloguePublisher.Get(), unavailable,
                                                MakeAdaptationCapabilities(), 13));

  auto staleCatalogue = *fixture.cataloguePublisher.Get();
  ++staleCatalogue.selectedOutputGeneration;
  EXPECT_FALSE(BuildKWinPhysicalDisplaySnapshot(staleCatalogue, fixture.observation,
                                                MakeAdaptationCapabilities(), 13));
}

TEST(TestKWinPhysicalDisplayAdaptation, CompletedObservationMustMatchStablePhysicalIdentity)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto completed =
      BuildKWinCompletedPhysicalObservation(snapshot->inventory.association, fixture.device);
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->currentNativeModeIdentity,
            (std::optional{BackendScopedDisplayIdentity{"kwin-native-mode:3", "1"}}));

  auto otherDevice = fixture.device;
  otherDevice.edidDigest = "different-edid";
  EXPECT_FALSE(BuildKWinCompletedPhysicalObservation(snapshot->inventory.association, otherDevice));
}

TEST(TestKWinPhysicalDisplayAdaptation, VerifiedReconcilerWitnessPreservesExactObservationFacts)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  auto witness = MakeTransactionOutput(9, 2, 4096, 2160, 60000);
  witness.identity.uuid = fixture.device.uuid;
  witness.identity.edidDigest = fixture.device.edidDigest;
  const auto observation =
      BuildKWinVerifiedPhysicalObservation(snapshot->inventory.association, witness);
  ASSERT_TRUE(observation);
  EXPECT_EQ(observation->identity.publisher,
            (BackendScopedDisplayIdentity{"kwin-output-device-done", "3"}));
  EXPECT_EQ(observation->identity.generation, witness.deviceGeneration);
  EXPECT_EQ(observation->currentMode->pixelExtent, (CSizeInt{4096, 2160}));
  EXPECT_EQ(observation->currentMode->refreshMilliHz, witness.refreshMilliHz);
  EXPECT_EQ(observation->currentNativeModeIdentity,
            std::optional{KWinNativeModeContractIdentity(3, witness.currentModeIdentity)});
  EXPECT_EQ(observation->observedAt, witness.observedAt);

  auto wrongOutput = snapshot->inventory.association;
  wrongOutput.output.outputLifetime++;
  EXPECT_FALSE(BuildKWinVerifiedPhysicalObservation(wrongOutput, witness));
  auto incomplete = witness;
  incomplete.observedAt = {};
  EXPECT_FALSE(BuildKWinVerifiedPhysicalObservation(snapshot->inventory.association, incomplete));
}

TEST(TestKWinPhysicalDisplayAdaptation, ManualAndInternalRequestsProjectToSameNativeBoundary)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  const auto manual = MakeManualRequest(catalogue, 21, catalogue.modes[1]);
  const DisplayModeRequestIdentity manualIdentity{13, manual.requestSequence};
  const auto manualIntent = BuildManualPhysicalModeIntent(
      manual, manualIdentity, std::chrono::steady_clock::now() + std::chrono::seconds{5}, catalogue,
      fixture.observation, *snapshot);
  ASSERT_TRUE(manualIntent);
  const auto fromManual =
      ProjectKWinIntentToNativeRequest(*manualIntent, *snapshot, catalogue, fixture.observation);
  ASSERT_TRUE(fromManual);
  EXPECT_EQ(*fromManual, manual);

  const DisplayModeRequestIdentity internalIdentity{91, 4};
  const auto internalIntent =
      MakePlaybackIntent(*snapshot, internalIdentity, snapshot->inventory.modes[1]);
  const auto fromInternal =
      ProjectKWinIntentToNativeRequest(internalIntent, *snapshot, catalogue, fixture.observation);
  ASSERT_TRUE(fromInternal);
  EXPECT_EQ(fromInternal->presentationSurfaceGeneration, fromManual->presentationSurfaceGeneration);
  EXPECT_EQ(fromInternal->waylandOutputGlobal, fromManual->waylandOutputGlobal);
  EXPECT_EQ(fromInternal->catalogueGeneration, fromManual->catalogueGeneration);
  EXPECT_EQ(fromInternal->deviceLifetime, fromManual->deviceLifetime);
  EXPECT_EQ(fromInternal->nativeModeIdentity, fromManual->nativeModeIdentity);
  EXPECT_EQ(fromInternal->width, fromManual->width);
  EXPECT_EQ(fromInternal->height, fromManual->height);
  EXPECT_EQ(fromInternal->refreshMilliHz, fromManual->refreshMilliHz);
  EXPECT_NE(fromInternal->requestSequence, fromManual->requestSequence);

  const KWinQualifiedPhysicalMode* manualTarget = nullptr;
  const KWinQualifiedPhysicalMode* internalTarget = nullptr;
  EXPECT_EQ(
      ValidateKWinManualModeRequest(*fromManual, true, catalogue, {fixture.device}, manualTarget),
      KWinManualModeRequestStatus::ACCEPT);
  EXPECT_EQ(ValidateKWinManualModeRequest(*fromInternal, true, catalogue, {fixture.device},
                                          internalTarget),
            KWinManualModeRequestStatus::ACCEPT);
  ASSERT_NE(manualTarget, nullptr);
  ASSERT_NE(internalTarget, nullptr);
  EXPECT_EQ(manualTarget->nativeModeIdentity, internalTarget->nativeModeIdentity);
  EXPECT_EQ(manualTarget->width, internalTarget->width);
  EXPECT_EQ(manualTarget->height, internalTarget->height);
  EXPECT_EQ(manualTarget->refreshMilliHz, internalTarget->refreshMilliHz);

  auto staleIntent = internalIntent;
  staleIntent.output.presentationSurfaceIdentity.value = "stale-surface";
  EXPECT_FALSE(
      ProjectKWinIntentToNativeRequest(staleIntent, *snapshot, catalogue, fixture.observation));
}

TEST(TestKWinPhysicalDisplayAdaptation, ManualBindingPreservesOriginDeadlineAndExactNativeMode)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  const auto request = MakeManualRequest(catalogue, 22, catalogue.modes[1]);
  const DisplayModeRequestIdentity identity{13, request.requestSequence};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};

  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  ASSERT_EQ(adapter.PublishManual(request, identity, deadline), KWinIntentPublishResult::ACCEPTED);
  const auto exact = BuildManualPhysicalModeIntent(request, identity, deadline, catalogue,
                                                   fixture.observation, *snapshot);
  ASSERT_TRUE(exact);
  EXPECT_TRUE(adapter.SetPendingIntent(identity, *exact));
  const auto pending = adapter.Pending();
  ASSERT_TRUE(pending);
  EXPECT_TRUE(pending->manualIngress);
  EXPECT_EQ(pending->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);
  EXPECT_TRUE(pending->IsValid());
  ASSERT_TRUE(pending->intent);
  EXPECT_EQ(pending->intent->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);
  EXPECT_EQ(pending->deadline, deadline);
  EXPECT_EQ(pending->intent->target.nativeModeIdentity, exact->target.nativeModeIdentity);

  auto alteredTarget = *exact;
  alteredTarget.target = snapshot->inventory.modes[0];
  EXPECT_FALSE(adapter.SetPendingIntent(identity, alteredTarget));
  auto alteredDeadline = *exact;
  alteredDeadline.admissionDeadline += std::chrono::seconds{1};
  EXPECT_FALSE(adapter.SetPendingIntent(identity, alteredDeadline));
  auto wrongOrigin = *exact;
  wrongOrigin.origin = DisplayModeRequestOrigin::PLAYBACK_POLICY;
  wrongOrigin.purpose = DisplayModeRequestPurpose::PLAYBACK_ADAPTATION;
  wrongOrigin.session = PlaybackSessionIdentity{9};
  wrongOrigin.contentRevision = PlaybackContentRevision{4};
  wrongOrigin.policyRevision = DisplayAdaptationPolicyRevision{6};
  EXPECT_FALSE(adapter.SetPendingIntent(identity, wrongOrigin));
}

TEST(TestKWinPhysicalDisplayAdaptation, ConvertedManualRequestRetainsPriorityAcrossDeferredOwnerPass)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  const auto request = MakeManualRequest(catalogue, 23, catalogue.modes[1]);
  const DisplayModeRequestIdentity manualIdentity{13, request.requestSequence};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};

  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  ASSERT_EQ(adapter.PublishManual(request, manualIdentity, deadline),
            KWinIntentPublishResult::ACCEPTED);
  const auto intent = BuildManualPhysicalModeIntent(request, manualIdentity, deadline, catalogue,
                                                     fixture.observation, *snapshot);
  ASSERT_TRUE(intent);
  ASSERT_TRUE(adapter.SetPendingIntent(manualIdentity, *intent));

  const DisplayModeRequestIdentity internalIdentity{90, 1};
  EXPECT_EQ(adapter.PublishIntent(MakePlaybackIntent(*snapshot, internalIdentity,
                                                     snapshot->inventory.modes[2])),
            KWinIntentPublishResult::LOWER_PRIORITY);
  ASSERT_TRUE(adapter.Pending());
  EXPECT_EQ(adapter.Pending()->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);

  // Model the owner pass that cannot proceed until its exact presentation authority is available.
  const auto ownerPass = [&](bool presentationAuthorityReady)
  {
    if (!presentationAuthorityReady)
      return KWinPendingSubmissionResult::BUSY;
    return adapter.BeginNativePreparation(manualIdentity, std::chrono::steady_clock::now());
  };
  EXPECT_EQ(ownerPass(false), KWinPendingSubmissionResult::BUSY);
  EXPECT_EQ(adapter.Pending()->identity, manualIdentity);
  EXPECT_EQ(ownerPass(true), KWinPendingSubmissionResult::CLAIMED);
  const auto preparing = adapter.Pending();
  EXPECT_FALSE(preparing);
  EXPECT_EQ(adapter.RequestOrigin(manualIdentity),
            std::optional{DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL});

  const DisplayModeRequestIdentity internalDuringPreparation{90, 2};
  EXPECT_EQ(adapter.PublishIntent(MakePlaybackIntent(*snapshot, internalDuringPreparation,
                                                     snapshot->inventory.modes[2])),
            KWinIntentPublishResult::LOWER_PRIORITY);
  EXPECT_FALSE(adapter.Pending());
  EXPECT_EQ(adapter.CommitNativeSubmission(manualIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);

  const auto transaction = MakeSharedTransaction(manualIdentity, 14);
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = manualIdentity;
  outcome.origin = DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_EQ(adapter.Outcome(manualIdentity)->origin, DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL);
  EXPECT_TRUE(adapter.FinishNativeSubmission(manualIdentity));
}

TEST(TestKWinPhysicalDisplayAdaptation, PreSubmissionFailureWaitsForNativeConfigurationRelease)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{92, 1};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[1])),
      KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 31);
  PhysicalDisplayTransactionOutcome prepared;
  prepared.request = request;
  prepared.origin = DisplayModeRequestOrigin::PLAYBACK_POLICY;
  prepared.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  prepared.transaction = transaction;
  prepared.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(prepared));

  auto prematureFailure = prepared;
  prematureFailure.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
  EXPECT_FALSE(adapter.PublishOutcome(prematureFailure));
  const auto retained = adapter.Outcome(request);
  ASSERT_TRUE(retained);
  EXPECT_EQ(retained->outcome, PhysicalDisplayTransactionOutcomeKind::PREPARED);
  EXPECT_EQ(retained->nativeConfiguration, NativeConfigurationReleaseState::OWNED);

  auto releasedFailure = prematureFailure;
  releasedFailure.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(releasedFailure));
  const auto terminal = adapter.Outcome(request);
  ASSERT_TRUE(terminal);
  EXPECT_EQ(terminal->outcome, PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION);
  EXPECT_EQ(terminal->nativeConfiguration, NativeConfigurationReleaseState::RELEASED);
  EXPECT_TRUE(terminal->CanStartAnotherNativeTransaction());
}

TEST(TestKWinPhysicalDisplayAdaptation, RequestArbitrationPrioritisesManualAndBoundsPendingState)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity internalOne{90, 1};
  const DisplayModeRequestIdentity internalTwo{90, 2};
  auto first = MakePlaybackIntent(*snapshot, internalOne, snapshot->inventory.modes[1]);
  ASSERT_EQ(adapter.PublishIntent(first), KWinIntentPublishResult::ACCEPTED);

  const auto manual = MakeManualRequest(*fixture.cataloguePublisher.Get(), 8,
                                        fixture.cataloguePublisher.Get()->modes[1]);
  const DisplayModeRequestIdentity manualIdentity{13, 8};
  const auto manualResult = adapter.PublishManual(
      manual, manualIdentity, std::chrono::steady_clock::now() + std::chrono::seconds{5});
  EXPECT_EQ(manualResult, KWinIntentPublishResult::SUPERSEDED_PENDING);
  ASSERT_TRUE(adapter.Pending());
  EXPECT_EQ(adapter.Pending()->identity, manualIdentity);
  ASSERT_TRUE(adapter.Outcome(internalOne));
  EXPECT_EQ(adapter.Outcome(internalOne)->outcome,
            PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION);

  auto second = MakePlaybackIntent(*snapshot, internalTwo, snapshot->inventory.modes[1]);
  EXPECT_EQ(adapter.PublishIntent(second), KWinIntentPublishResult::LOWER_PRIORITY);
  EXPECT_EQ(adapter.Pending()->identity, manualIdentity);
}

TEST(TestKWinPhysicalDisplayAdaptation,
     PlaybackContextAndPolicyRevocationLinearizeBeforeNativeSubmission)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);

  const auto stage = [&](CKWinPhysicalDisplayAdaptation& adapter,
                         const DisplayModeRequestIdentity& identity)
  {
    adapter.PublishSnapshot(snapshot, MakeAvailability());
    adapter.PublishPlaybackAuthorization({{9}, {4}, false, false});
    adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});
    ASSERT_EQ(adapter.PublishIntent(
                  MakePlaybackIntent(*snapshot, identity, snapshot->inventory.modes[1])),
              KWinIntentPublishResult::ACCEPTED);
    ASSERT_EQ(adapter.BeginNativePreparation(identity, std::chrono::steady_clock::now()),
              KWinPendingSubmissionResult::CLAIMED);
  };

  CKWinPhysicalDisplayAdaptation contentRevoked;
  const DisplayModeRequestIdentity contentIdentity{90, 31};
  stage(contentRevoked, contentIdentity);
  contentRevoked.PublishPlaybackAuthorization({{9}, {5}, false, false});
  EXPECT_EQ(contentRevoked.CommitNativeSubmission(contentIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_TRUE(contentRevoked.FinishNativeSubmission(contentIdentity));

  CKWinPhysicalDisplayAdaptation boundaryRevoked;
  const DisplayModeRequestIdentity boundaryIdentity{90, 32};
  stage(boundaryRevoked, boundaryIdentity);
  boundaryRevoked.PublishPlaybackAuthorization({{9}, {4}, true, false});
  EXPECT_EQ(boundaryRevoked.CommitNativeSubmission(boundaryIdentity,
                                                    std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_TRUE(boundaryRevoked.FinishNativeSubmission(boundaryIdentity));

  CKWinPhysicalDisplayAdaptation policyRevoked;
  const DisplayModeRequestIdentity policyIdentity{90, 33};
  stage(policyRevoked, policyIdentity);
  policyRevoked.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{7});
  EXPECT_EQ(policyRevoked.CommitNativeSubmission(policyIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_TRUE(policyRevoked.FinishNativeSubmission(policyIdentity));

  CKWinPhysicalDisplayAdaptation claimed;
  const DisplayModeRequestIdentity claimedIdentity{90, 34};
  stage(claimed, claimedIdentity);
  ASSERT_EQ(claimed.CommitNativeSubmission(claimedIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  claimed.PublishPlaybackAuthorization({{9}, {5}, true, false});
  EXPECT_EQ(claimed.WithdrawIntent(claimedIdentity),
            KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::ALREADY_SUBMITTED);
  EXPECT_TRUE(claimed.FinishNativeSubmission(claimedIdentity));
}

TEST(TestKWinPhysicalDisplayAdaptation, NewIntentDuringPreparationCancelsOnlyBeforeSubmission)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  adapter.PublishPlaybackAuthorization({{9}, {4}, false, false});
  adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});

  const DisplayModeRequestIdentity firstIdentity{90, 11};
  const DisplayModeRequestIdentity nextIdentity{90, 12};
  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, firstIdentity, snapshot->inventory.modes[1])),
            KWinIntentPublishResult::ACCEPTED);
  ASSERT_EQ(adapter.BeginNativePreparation(firstIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);

  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, nextIdentity, snapshot->inventory.modes[2])),
            KWinIntentPublishResult::ACCEPTED);
  EXPECT_EQ(adapter.CommitNativeSubmission(firstIdentity, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::SUPERSEDED);
  EXPECT_EQ(
      adapter.ClassifyUnsubmitted(firstIdentity, std::chrono::steady_clock::now(),
                                  PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION),
      PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION);
  EXPECT_TRUE(adapter.FinishNativeSubmission(firstIdentity));
  EXPECT_EQ(adapter.Pending()->identity, nextIdentity);
}

TEST(TestKWinPhysicalDisplayAdaptation, SubmittedRequestSurvivesNewerPendingIntent)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());
  adapter.PublishPlaybackAuthorization({{9}, {4}, false, false});
  adapter.PublishPlaybackPolicyRevision(DisplayAdaptationPolicyRevision{6});

  const DisplayModeRequestIdentity request{90, 21};
  const DisplayModeRequestIdentity nextRequest{90, 22};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[1])),
      KWinIntentPublishResult::ACCEPTED);
  ASSERT_EQ(adapter.BeginNativePreparation(request, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);
  ASSERT_EQ(adapter.CommitNativeSubmission(request, std::chrono::steady_clock::now()),
            KWinPendingSubmissionResult::CLAIMED);

  const auto transaction = MakeSharedTransaction(request, 5);
  PhysicalDisplayTransactionOutcome prepared;
  prepared.request = request;
  prepared.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
  prepared.transaction = transaction;
  prepared.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(prepared));
  prepared.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(prepared));
  ASSERT_TRUE(adapter.FinishNativeSubmission(request));

  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, nextRequest, snapshot->inventory.modes[2])),
            KWinIntentPublishResult::ACCEPTED);
  ASSERT_TRUE(adapter.Outcome(request));
  EXPECT_EQ(adapter.Outcome(request)->outcome, PhysicalDisplayTransactionOutcomeKind::SUBMITTED);
  EXPECT_EQ(adapter.Outcome(request)->transaction, std::optional{transaction});
  EXPECT_FALSE(adapter.Outcome(request)->CanStartAnotherNativeTransaction());
  EXPECT_EQ(adapter.Pending()->identity, nextRequest);
}

TEST(TestKWinPhysicalDisplayAdaptation, VerificationAndNativeReleaseRemainSeparate)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{90, 31};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[0])),
      KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 7);

  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.verifiedPhysicalState = *snapshot->currentObservation;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));

  auto observed = adapter.Outcome(request);
  ASSERT_TRUE(observed);
  EXPECT_TRUE(observed->IsPhysicallyVerified());
  EXPECT_TRUE(observed->HasOutstandingNativeConfiguration());
  EXPECT_FALSE(observed->CanStartAnotherNativeTransaction());
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(request));

  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  observed = adapter.Outcome(request);
  ASSERT_TRUE(observed);
  EXPECT_TRUE(observed->CanStartAnotherNativeTransaction());
  EXPECT_EQ(observed->nativeConfiguration, NativeConfigurationReleaseState::RELEASED);
  const auto consumed = adapter.ConsumeTerminalOutcome(request);
  ASSERT_TRUE(consumed);
  EXPECT_EQ(consumed->outcome, PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED);
  EXPECT_EQ(consumed->nativeConfiguration, NativeConfigurationReleaseState::RELEASED);
}

TEST(TestKWinPhysicalDisplayAdaptation, UncertainSubmissionIsRetainedUntilExactResolution)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{90, 41};
  ASSERT_EQ(
      adapter.PublishIntent(MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[0])),
      KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 8);
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(request));

  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK, transaction, std::nullopt};
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_FALSE(adapter.Outcome(request)->CanStartAnotherNativeTransaction());
  EXPECT_FALSE(adapter.ConsumeTerminalOutcome(request));
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  EXPECT_TRUE(adapter.Outcome(request)->CanStartAnotherNativeTransaction());
  const auto consumed = adapter.ConsumeTerminalOutcome(request);
  ASSERT_TRUE(consumed);
  EXPECT_EQ(consumed->outcome,
            PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED);
}

TEST(TestKWinPhysicalDisplayAdaptation, ManualTerminalOutcomesRetireWithinBoundedCapacity)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  for (std::uint64_t sequence = 1; sequence <= 40; ++sequence)
  {
    const auto request = MakeManualRequest(catalogue, sequence, catalogue.modes[1]);
    const DisplayModeRequestIdentity identity{13, sequence};
    ASSERT_EQ(adapter.PublishManual(request, identity,
                                    std::chrono::steady_clock::now() + std::chrono::seconds{5}),
              KWinIntentPublishResult::ACCEPTED);
    auto outcome = adapter.Outcome(identity);
    ASSERT_TRUE(outcome);
    outcome->outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
    outcome->origin = DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
    ASSERT_TRUE(adapter.PublishOutcome(*outcome));
    ASSERT_TRUE(adapter.ClearPending(identity));
  }

  EXPECT_EQ(CKWinPhysicalDisplayAdaptation::MAX_RETAINED_OUTCOMES, 32u);
  EXPECT_FALSE(adapter.Outcome(DisplayModeRequestIdentity{13, 1}));
  EXPECT_FALSE(adapter.Outcome(DisplayModeRequestIdentity{13, 8}));
  EXPECT_TRUE(adapter.Outcome(DisplayModeRequestIdentity{13, 9}));
  EXPECT_TRUE(adapter.Outcome(DisplayModeRequestIdentity{13, 40}));
}

TEST(TestKWinPhysicalDisplayAdaptation, CapacityPressureNeverEvictsOwnedNativeObligations)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  for (std::uint64_t sequence = 1; sequence <= 32; ++sequence)
  {
    const DisplayModeRequestIdentity request{300, sequence};
    PhysicalDisplayTransactionOutcome outcome;
    outcome.request = request;
    outcome.transaction = MakeSharedTransaction(request, sequence);
    outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
    if (sequence <= 8)
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PREPARED;
    else if (sequence <= 16)
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
    else if (sequence <= 24)
    {
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
      outcome.verifiedPhysicalState = *snapshot->currentObservation;
    }
    else
    {
      outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
      outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
          PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK,
          *outcome.transaction, std::nullopt};
    }
    ASSERT_TRUE(adapter.PublishOutcome(outcome));
  }

  const auto manual = MakeManualRequest(catalogue, 1, catalogue.modes[1]);
  EXPECT_EQ(adapter.PublishManual(manual, DisplayModeRequestIdentity{13, 1},
                                  std::chrono::steady_clock::now() + std::chrono::seconds{5}),
            KWinIntentPublishResult::RESULT_CAPACITY);
  for (std::uint64_t sequence = 1; sequence <= 32; ++sequence)
  {
    const auto retained = adapter.Outcome(DisplayModeRequestIdentity{300, sequence});
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->nativeConfiguration, NativeConfigurationReleaseState::OWNED);
  }
}

TEST(TestKWinPhysicalDisplayAdaptation, RequestIdentityAndTransactionIdentityRemainImmutable)
{
  SharedSnapshotFixture fixture;
  const auto snapshot = fixture.Snapshot();
  ASSERT_TRUE(snapshot);
  const auto& catalogue = *fixture.cataloguePublisher.Get();
  CKWinPhysicalDisplayAdaptation adapter;
  adapter.PublishSnapshot(snapshot, MakeAvailability());

  const DisplayModeRequestIdentity request{90, 71};
  ASSERT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[1])),
            KWinIntentPublishResult::ACCEPTED);
  const auto transaction = MakeSharedTransaction(request, 11);
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUBMITTED;
  outcome.transaction = transaction;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));

  auto changedTransaction = outcome;
  changedTransaction.transaction = MakeSharedTransaction(request, 12);
  EXPECT_FALSE(adapter.PublishOutcome(changedTransaction));
  auto changedOrigin = outcome;
  changedOrigin.origin = DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION;
  EXPECT_FALSE(adapter.PublishOutcome(changedOrigin));

  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK, transaction, std::nullopt};
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(adapter.PublishOutcome(outcome));
  ASSERT_TRUE(adapter.ConsumeTerminalOutcome(request));

  EXPECT_EQ(adapter.PublishIntent(
                MakePlaybackIntent(*snapshot, request, snapshot->inventory.modes[2])),
            KWinIntentPublishResult::NON_MONOTONIC_IDENTITY);
  const auto collidingManual = MakeManualRequest(catalogue, request.sequence + 1,
                                                 catalogue.modes[1]);
  EXPECT_EQ(adapter.PublishManual(collidingManual,
                                  DisplayModeRequestIdentity{request.issuerLifetime,
                                                             request.sequence + 1},
                                  std::chrono::steady_clock::now() + std::chrono::seconds{5}),
            KWinIntentPublishResult::IDENTITY_ORIGIN_COLLISION);
}
